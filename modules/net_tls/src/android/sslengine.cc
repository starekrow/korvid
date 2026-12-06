// Korvid net_tls on Android: the platform's own TLS, javax.net.ssl.SSLEngine (Conscrypt, the
// "AndroidOpenSSL" provider: BoringSSL inside), driven over JNI from C++ (docs/design/net.md,
// TLS; net slice 5). Nothing of Java is built or shipped: every class used is the system's,
// found by name, and called through method IDs cached at the first context.
//
// The Java VM is the app's (an app's process has one before the game's main runs, and
// JNI_GetCreatedJavaVMs finds it). A test under adb's shell has none: the first context makes
// one, with libnativehelper's JniInvocation and JNI_CreateJavaVM, on a thread of its own that
// then parks for the life of the process (the thread that makes a VM may not leave it). Each
// thread that steps a session is attached as a daemon the first time, and detached when it
// ends (a pthread key's destructor).
//
// The filter is the engine's wrap and unwrap over four direct ByteBuffers that wrap this
// session's own memory: ciphertext in (net's `cin`, copied, a record and more), ciphertext
// out (a record, copied to `cout` as it has room), plaintext in (a record's, copied to the
// holder as it has room) and plaintext out (up to a record of the holder's). Backpressure
// holds as with OpenSSL: nothing is wrapped while a record waits for `cout`, nothing is
// unwrapped while a record's plaintext waits for the holder.
//
// The checks are the engine's, made during the handshake: the chain against the trust
// store, the name against the certificate (endpoint identification "HTTPS"), so a refusal
// is an alert to the peer as OpenSSL's is. Pins are checked once the handshake is up,
// against the chain the trust manager verified (X509TrustManagerExtensions).
#if defined(__ANDROID__)
#include "korvid/net_tls/module.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/sha256.h"
#include "korvid/core/time.h"
#include "korvid/platform/io.h"
#include <dlfcn.h>
#include <jni.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

namespace kv {

namespace {

// ---- What is called, by method ID --------------------------------------------------------------

#define KV_JCLASSES(X) \
    X(SSLContext, "javax/net/ssl/SSLContext") \
    X(SSLEngine, "javax/net/ssl/SSLEngine") \
    X(SSLParameters, "javax/net/ssl/SSLParameters") \
    X(Result, "javax/net/ssl/SSLEngineResult") \
    X(Enum, "java/lang/Enum") \
    X(Session, "javax/net/ssl/SSLSession") \
    X(Cert, "java/security/cert/Certificate") \
    X(X509, "java/security/cert/X509Certificate") \
    X(Key, "java/security/Key") \
    X(Buffer, "java/nio/Buffer") \
    X(Runnable, "java/lang/Runnable") \
    X(KeyStore, "java/security/KeyStore") \
    X(Enumeration, "java/util/Enumeration") \
    X(CertFactory, "java/security/cert/CertificateFactory") \
    X(Collection, "java/util/Collection") \
    X(Bais, "java/io/ByteArrayInputStream") \
    X(Tmf, "javax/net/ssl/TrustManagerFactory") \
    X(Kmf, "javax/net/ssl/KeyManagerFactory") \
    X(X509Tm, "javax/net/ssl/X509TrustManager") \
    X(Ext, "android/net/http/X509TrustManagerExtensions") \
    X(List, "java/util/List") \
    X(Throwable, "java/lang/Throwable") \
    X(String, "java/lang/String") \
    X(Expired, "java/security/cert/CertificateExpiredException") \
    X(NotYet, "java/security/cert/CertificateNotYetValidException") \
    X(CertExc, "java/security/cert/CertificateException") \
    X(PathExc, "java/security/cert/CertPathValidatorException") \
    X(BasicReason, "java/security/cert/CertPathValidatorException$BasicReason")

// (class, field, static, name, signature)
#define KV_JMETHODS(X) \
    X(SSLContext, ctx_get, 1, "getInstance", "(Ljava/lang/String;)Ljavax/net/ssl/SSLContext;") \
    X(SSLContext, ctx_init, 0, "init", "([Ljavax/net/ssl/KeyManager;[Ljavax/net/ssl/TrustManager;Ljava/security/SecureRandom;)V") \
    X(SSLContext, ctx_engine_for, 0, "createSSLEngine", "(Ljava/lang/String;I)Ljavax/net/ssl/SSLEngine;") \
    X(SSLContext, ctx_engine, 0, "createSSLEngine", "()Ljavax/net/ssl/SSLEngine;") \
    X(SSLEngine, eng_client_mode, 0, "setUseClientMode", "(Z)V") \
    X(SSLEngine, eng_protocols, 0, "setEnabledProtocols", "([Ljava/lang/String;)V") \
    X(SSLEngine, eng_params_get, 0, "getSSLParameters", "()Ljavax/net/ssl/SSLParameters;") \
    X(SSLEngine, eng_params_set, 0, "setSSLParameters", "(Ljavax/net/ssl/SSLParameters;)V") \
    X(SSLEngine, eng_begin, 0, "beginHandshake", "()V") \
    X(SSLEngine, eng_hs, 0, "getHandshakeStatus", "()Ljavax/net/ssl/SSLEngineResult$HandshakeStatus;") \
    X(SSLEngine, eng_task, 0, "getDelegatedTask", "()Ljava/lang/Runnable;") \
    X(SSLEngine, eng_wrap, 0, "wrap", "(Ljava/nio/ByteBuffer;Ljava/nio/ByteBuffer;)Ljavax/net/ssl/SSLEngineResult;") \
    X(SSLEngine, eng_unwrap, 0, "unwrap", "(Ljava/nio/ByteBuffer;Ljava/nio/ByteBuffer;)Ljavax/net/ssl/SSLEngineResult;") \
    X(SSLEngine, eng_close_out, 0, "closeOutbound", "()V") \
    X(SSLEngine, eng_out_done, 0, "isOutboundDone", "()Z") \
    X(SSLEngine, eng_in_done, 0, "isInboundDone", "()Z") \
    X(SSLEngine, eng_session, 0, "getSession", "()Ljavax/net/ssl/SSLSession;") \
    X(SSLEngine, eng_alpn, 0, "getApplicationProtocol", "()Ljava/lang/String;") \
    X(SSLParameters, par_ident, 0, "setEndpointIdentificationAlgorithm", "(Ljava/lang/String;)V") \
    X(SSLParameters, par_alpn, 0, "setApplicationProtocols", "([Ljava/lang/String;)V") \
    X(SSLParameters, par_need_auth, 0, "setNeedClientAuth", "(Z)V") \
    X(Result, res_status, 0, "getStatus", "()Ljavax/net/ssl/SSLEngineResult$Status;") \
    X(Result, res_hs, 0, "getHandshakeStatus", "()Ljavax/net/ssl/SSLEngineResult$HandshakeStatus;") \
    X(Result, res_consumed, 0, "bytesConsumed", "()I") \
    X(Result, res_produced, 0, "bytesProduced", "()I") \
    X(Enum, ordinal, 0, "ordinal", "()I") \
    X(Session, ses_protocol, 0, "getProtocol", "()Ljava/lang/String;") \
    X(Session, ses_cipher, 0, "getCipherSuite", "()Ljava/lang/String;") \
    X(Session, ses_peer, 0, "getPeerCertificates", "()[Ljava/security/cert/Certificate;") \
    X(Session, ses_packet, 0, "getPacketBufferSize", "()I") \
    X(Session, ses_app, 0, "getApplicationBufferSize", "()I") \
    X(Cert, cert_encoded, 0, "getEncoded", "()[B") \
    X(Cert, cert_key, 0, "getPublicKey", "()Ljava/security/PublicKey;") \
    X(Key, key_encoded, 0, "getEncoded", "()[B") \
    X(Buffer, buf_position, 0, "position", "(I)Ljava/nio/Buffer;") \
    X(Buffer, buf_limit, 0, "limit", "(I)Ljava/nio/Buffer;") \
    X(Runnable, run, 0, "run", "()V") \
    X(KeyStore, ks_get, 1, "getInstance", "(Ljava/lang/String;)Ljava/security/KeyStore;") \
    X(KeyStore, ks_default, 1, "getDefaultType", "()Ljava/lang/String;") \
    X(KeyStore, ks_load, 0, "load", "(Ljava/io/InputStream;[C)V") \
    X(KeyStore, ks_load_param, 0, "load", "(Ljava/security/KeyStore$LoadStoreParameter;)V") \
    X(KeyStore, ks_set_cert, 0, "setCertificateEntry", "(Ljava/lang/String;Ljava/security/cert/Certificate;)V") \
    X(KeyStore, ks_aliases, 0, "aliases", "()Ljava/util/Enumeration;") \
    X(KeyStore, ks_cert, 0, "getCertificate", "(Ljava/lang/String;)Ljava/security/cert/Certificate;") \
    X(KeyStore, ks_size, 0, "size", "()I") \
    X(Enumeration, en_more, 0, "hasMoreElements", "()Z") \
    X(Enumeration, en_next, 0, "nextElement", "()Ljava/lang/Object;") \
    X(CertFactory, cf_get, 1, "getInstance", "(Ljava/lang/String;)Ljava/security/cert/CertificateFactory;") \
    X(CertFactory, cf_certs, 0, "generateCertificates", "(Ljava/io/InputStream;)Ljava/util/Collection;") \
    X(Collection, coll_array, 0, "toArray", "()[Ljava/lang/Object;") \
    X(Bais, bais_new, 0, "<init>", "([B)V") \
    X(Tmf, tmf_algorithm, 1, "getDefaultAlgorithm", "()Ljava/lang/String;") \
    X(Tmf, tmf_get, 1, "getInstance", "(Ljava/lang/String;)Ljavax/net/ssl/TrustManagerFactory;") \
    X(Tmf, tmf_init, 0, "init", "(Ljava/security/KeyStore;)V") \
    X(Tmf, tmf_managers, 0, "getTrustManagers", "()[Ljavax/net/ssl/TrustManager;") \
    X(Kmf, kmf_algorithm, 1, "getDefaultAlgorithm", "()Ljava/lang/String;") \
    X(Kmf, kmf_get, 1, "getInstance", "(Ljava/lang/String;)Ljavax/net/ssl/KeyManagerFactory;") \
    X(Kmf, kmf_init, 0, "init", "(Ljava/security/KeyStore;[C)V") \
    X(Kmf, kmf_managers, 0, "getKeyManagers", "()[Ljavax/net/ssl/KeyManager;") \
    X(Ext, ext_new, 0, "<init>", "(Ljavax/net/ssl/X509TrustManager;)V") \
    X(Ext, ext_check, 0, "checkServerTrusted", "([Ljava/security/cert/X509Certificate;Ljava/lang/String;Ljava/lang/String;)Ljava/util/List;") \
    X(List, list_size, 0, "size", "()I") \
    X(List, list_get, 0, "get", "(I)Ljava/lang/Object;") \
    X(Throwable, thr_cause, 0, "getCause", "()Ljava/lang/Throwable;") \
    X(Throwable, thr_text, 0, "toString", "()Ljava/lang/String;") \
    X(String, str_chars, 0, "toCharArray", "()[C") \
    X(PathExc, path_reason, 0, "getReason", "()Ljava/security/cert/CertPathValidatorException$Reason;")

struct J {
#define X(name, path) jclass name;
    KV_JCLASSES(X)
#undef X
#define X(cls, field, is_static, name, sig) jmethodID field;
    KV_JMETHODS(X)
#undef X
};

// SSLEngineResult's enums, by ordinal.
enum : int { kUnderflow = 0, kOverflow = 1, kOk = 2, kClosed = 3 };                          // Status
enum : int { kNotHandshaking = 0, kFinished = 1, kNeedTask = 2, kNeedWrap = 3, kNeedUnwrap = 4 }; // HandshakeStatus
enum : int { kReasonExpired = 1, kReasonNotYetValid = 2 };                                    // CertPathValidatorException.BasicReason

J             g_j;
JavaVM*       g_vm = nullptr;
pthread_key_t g_attached;
// Atomic. 0: nothing yet; 1: g_load_lock being made, a few instructions; 2: the lock made,
// nothing loaded (or the load failed, to be tried again); 3: loaded. As openssl.cc's.
u32           g_state = 0;
OsMutex       g_load_lock; // made once, by whoever moves g_state from 0; never destroyed
bool          g_own_vm = false;  // made here (a program under adb's shell), not an app's
char          g_roots[80] = "";  // the system's roots, once counted

// A thread that attached itself here leaves the VM as it ends.
void detach(void*) { if (g_vm) g_vm->DetachCurrentThread(); }

// This thread's JNIEnv, attaching it (a daemon) the first time. Null only if the VM refuses.
JNIEnv* env() {
    JNIEnv* e = nullptr;
    if (g_vm->GetEnv((void**)&e, JNI_VERSION_1_6) == JNI_OK) return e;
    JavaVMAttachArgs a{JNI_VERSION_1_6, (char*)"korvid net_tls", nullptr};
    if (g_vm->AttachCurrentThreadAsDaemon(&e, &a) != JNI_OK) {
        KV_ERROR("net_tls", "this thread could not be attached to the Java VM: TLS cannot run on it");
        return nullptr;
    }
    pthread_setspecific(g_attached, (void*)1);
    return e;
}

// A VM of this process's own: made on a thread that stays (a VM's maker may not leave it).
struct VmStart {
    void*   nh;
    i32     result;
    u32     done; // atomic
    OsEvent ready; // set with `done`: what load() waits on
};

void* vm_thread(void* arg) {
    os_thread_name("tls vm"); // started by pthread_create, detached, which OsThread cannot say
    VmStart& v = *(VmStart*)arg;
    using CreateFn = void* (*)();
    using InitFn = bool (*)(void*, const char*);
    using MakeFn = jint (*)(JavaVM**, JNIEnv**, void*);
    auto create = (CreateFn)dlsym(v.nh, "JniInvocationCreate");
    auto init = (InitFn)dlsym(v.nh, "JniInvocationInit");
    auto make = (MakeFn)dlsym(v.nh, "JNI_CreateJavaVM");
    JavaVMInitArgs a{};
    a.version = JNI_VERSION_1_6;
    a.ignoreUnrecognized = JNI_TRUE;
#if !defined(NDEBUG)
    // A VM of our own is a test's or a tool's: CheckJNI on, as a debuggable app's is, so a
    // misuse of JNI here aborts with its words rather than passing (it found the server name
    // Conscrypt hands on unchecked: hello()).
    JavaVMOption check{(char*)"-Xcheck:jni", nullptr};
    a.nOptions = 1;
    a.options = &check;
#endif
    JavaVM* vm = nullptr;
    JNIEnv* e = nullptr;
    if (!create || !init || !make) v.result = -100;
    else if (!init(create(), nullptr)) v.result = -101; // the runtime library (libart) not found
    else v.result = make(&vm, &e, &a);
    if (v.result == JNI_OK) g_vm = vm;
    atomic_store(&v.done, 1u, MO_RELEASE);
    os_event_set(&v.ready); // nothing of v is touched after: load() may make it again
    if (v.result != JNI_OK) return nullptr;
    for (;;) pause();
}

// Every class and method, as global references, from this thread.
bool cache(JNIEnv* e) {
    J j{};
#define X(name, path) \
    if (jclass c = e->FindClass(path)) { j.name = (jclass)e->NewGlobalRef(c); e->DeleteLocalRef(c); } \
    else { e->ExceptionClear(); KV_WARN("net_tls", "the Java VM has no %s: TLS cannot be done", path); return false; } \
    if (!j.name) { e->ExceptionClear(); KV_WARN("net_tls", "no memory in the Java VM to hold %s: TLS cannot be done", path); return false; }
    KV_JCLASSES(X)
#undef X
#define X(cls, field, is_static, name, sig) \
    j.field = is_static ? e->GetStaticMethodID(j.cls, name, sig) : e->GetMethodID(j.cls, name, sig); \
    if (!j.field) { e->ExceptionClear(); KV_WARN("net_tls", "the Java VM has no %s.%s%s: TLS cannot be done", #cls, name, sig); return false; }
    KV_JMETHODS(X)
#undef X
    g_j = j;
    return true;
}

// The VM, the attaching key and every method ID, once; again at the next context if it
// failed. 0, or Err::NoTls with a log line saying what was missing.
i32 load() {
    if (atomic_load(&g_state, MO_ACQUIRE) == 3) return 0;
    u32 none = 0;
    if (atomic_compare_exchange(&g_state, &none, 1u, false, MO_ACQ_REL, MO_ACQUIRE)) {
        os_mutex_init(&g_load_lock);
        atomic_store(&g_state, 2u, MO_RELEASE);
    } else {
        while (atomic_load(&g_state, MO_ACQUIRE) == 1) atomic_pause(); // the init, not the load
    }
    // Who comes while another loads waits here, asleep, for the VM.
    os_mutex_lock(&g_load_lock);
    i32 err = 0;
    if (atomic_load(&g_state, MO_ACQUIRE) != 3) {
        f64 t0 = time_now();
        io_blocking_meant(true); // the runtime's files, once: allowed on the net thread
        void* nh = dlopen("libnativehelper.so", RTLD_NOW | RTLD_LOCAL);
        using GetFn = jint (*)(JavaVM**, jsize, jsize*);
        auto get = nh ? (GetFn)dlsym(nh, "JNI_GetCreatedJavaVMs") : nullptr;
        jsize n = 0;
        JavaVM* vm = nullptr;
        if (!get) {
            KV_WARN("net_tls", "libnativehelper.so would not load (%s): TLS needs the Java VM", dlerror());
            err = Err::NoTls;
        } else if (get(&vm, 1, &n) == JNI_OK && n == 1) {
            g_vm = vm; // the app's
        } else {
            static VmStart v; // the thread reads it after this returns
            static bool v_made = false; // its event, once: a failed VM is tried again with the same
            if (!v_made) { os_event_init(&v.ready); v_made = true; }
            v.nh = nh;
            v.result = 0;
            atomic_store(&v.done, 0u, MO_RELAXED);
            pthread_t t;
            pthread_attr_t at;
            pthread_attr_init(&at);
            pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&t, &at, vm_thread, &v) != 0) { v.result = -102; atomic_store(&v.done, 1u, MO_RELEASE); }
            pthread_attr_destroy(&at);
            while (!atomic_load(&v.done, MO_ACQUIRE)) os_event_wait(&v.ready, 1.0); // as long as the VM takes
            if (v.result != JNI_OK) {
                KV_WARN("net_tls", "no Java VM in this process, and one could not be made (%d): TLS needs one", (int)v.result);
                err = Err::NoTls;
            } else g_own_vm = true;
        }
        if (!err && pthread_key_create(&g_attached, detach) != 0) err = Err::NoTls;
        JNIEnv* e = err ? nullptr : env();
        if (!err && (!e || !cache(e))) err = Err::NoTls;
        io_blocking_meant(false);
        if (!err) {
            KV_INFO("net_tls", "TLS by the platform's SSLEngine, in %s Java VM (%.0f ms)", g_own_vm ? "a" : "the app's", (time_now() - t0) * 1e3);
            atomic_store(&g_state, 3u, MO_RELEASE);
        }
    }
    os_mutex_unlock(&g_load_lock);
    return err;
}

// A pending exception, taken: true if there was one. Its text into `words` (the chain,
// cause after cause), when given.
bool caught(JNIEnv* e, char* words = nullptr, u32 cap = 0, jthrowable* keep = nullptr) {
    jthrowable t = e->ExceptionOccurred();
    if (!t) return false;
    e->ExceptionClear();
    if (words) {
        u32 at = 0;
        words[0] = 0;
        jthrowable c = t;
        for (u32 depth = 0; c && depth < 6 && at + 8 < cap; ++depth) {
            jstring s = (jstring)e->CallObjectMethod(c, g_j.thr_text);
            if (e->ExceptionCheck()) { e->ExceptionClear(); break; }
            const char* u = s ? e->GetStringUTFChars(s, nullptr) : nullptr;
            at += (u32)format(words + at, cap - at, "%s%s", depth ? " <- " : "", u ? u : "?");
            if (u) e->ReleaseStringUTFChars(s, u);
            jthrowable next = (jthrowable)e->CallObjectMethod(c, g_j.thr_cause);
            if (e->ExceptionCheck()) { e->ExceptionClear(); next = nullptr; }
            if (next && e->IsSameObject(next, c)) next = nullptr;
            c = next;
        }
    }
    if (keep) *keep = t;
    return true;
}

// A Java string's bytes into `out` (modified UTF-8, which is ASCII for every name here).
void text_of(JNIEnv* e, jstring s, char* out, u32 cap) {
    out[0] = 0;
    if (!s) return;
    const char* u = e->GetStringUTFChars(s, nullptr);
    if (u) { format(out, cap, "%s", u); e->ReleaseStringUTFChars(s, u); }
}

jstring jstr(JNIEnv* e, const char* s) { return e->NewStringUTF(s); }

jobject bytes_stream(JNIEnv* e, Span<const u8> b) {
    jbyteArray a = e->NewByteArray((jsize)b.len);
    if (!a) return nullptr;
    e->SetByteArrayRegion(a, 0, (jsize)b.len, (const jbyte*)b.data);
    return e->NewObject(g_j.Bais, g_j.bais_new, a);
}

// ---- Contexts ----------------------------------------------------------------------------

struct Ctx {
    jobject ssl;         // SSLContext
    jobject tm;          // the X509TrustManager a client's chain is verified by, for pins; null if none
    jobjectArray alpn;   // String[], or null
    bool    server;
    bool    require_peer;
    Span<const u8> pins; // the NetTls's, which lives as long as the context
};

// PEM certificates into `store` under kv0, kv1...: false (and *err) when there is none or
// one does not parse.
bool add_roots(JNIEnv* e, jobject store, Span<const u8> pem, i32* err) {
    jobject cf = e->CallStaticObjectMethod(g_j.CertFactory, g_j.cf_get, jstr(e, "X.509"));
    jobject in = cf ? bytes_stream(e, pem) : nullptr;
    jobject coll = in ? e->CallObjectMethod(cf, g_j.cf_certs, in) : nullptr;
    char words[300];
    if (caught(e, words, sizeof words) || !coll) {
        KV_WARN("net_tls", "NetTls roots: not PEM certificates (%s)", words);
        *err = Err::Malformed;
        return false;
    }
    jobjectArray certs = (jobjectArray)e->CallObjectMethod(coll, g_j.coll_array);
    jsize n = certs ? e->GetArrayLength(certs) : 0;
    if (!n) {
        KV_WARN("net_tls", "NetTls roots: no PEM certificate in %u bytes", pem.len);
        *err = Err::Malformed;
        return false;
    }
    for (jsize i = 0; i < n; ++i) {
        char alias[24];
        format(alias, sizeof alias, "kv%d", (int)i);
        jstring a = jstr(e, alias);
        jobject c = e->GetObjectArrayElement(certs, i);
        e->CallVoidMethod(store, g_j.ks_set_cert, a, c);
        e->DeleteLocalRef(c);
        e->DeleteLocalRef(a);
    }
    if (caught(e, words, sizeof words)) {
        KV_WARN("net_tls", "NetTls roots: %s", words);
        *err = Err::Malformed;
        return false;
    }
    return true;
}

// An empty store of the platform's default type.
jobject empty_store(JNIEnv* e) {
    jstring type = (jstring)e->CallStaticObjectMethod(g_j.KeyStore, g_j.ks_default);
    jobject ks = type ? e->CallStaticObjectMethod(g_j.KeyStore, g_j.ks_get, type) : nullptr;
    if (ks) e->CallVoidMethod(ks, g_j.ks_load, (jobject)nullptr, (jobject)nullptr);
    return caught(e) ? nullptr : ks;
}

// The system's roots (AndroidCAStore) copied into `store`, for SystemAnd: its own
// certificates and the user's, as the system's trust manager takes them. The count, said once.
bool add_system_roots(JNIEnv* e, jobject store) {
    jobject sys = e->CallStaticObjectMethod(g_j.KeyStore, g_j.ks_get, jstr(e, "AndroidCAStore"));
    if (sys) e->CallVoidMethod(sys, g_j.ks_load_param, (jobject)nullptr);
    jobject names = sys && !e->ExceptionCheck() ? e->CallObjectMethod(sys, g_j.ks_aliases) : nullptr;
    char words[300];
    if (caught(e, words, sizeof words) || !names) {
        KV_WARN("net_tls", "the system's roots (AndroidCAStore) could not be read (%s)", words);
        return false;
    }
    u32 n = 0;
    while (e->CallBooleanMethod(names, g_j.en_more)) {
        jobject a = e->CallObjectMethod(names, g_j.en_next);
        jobject c = a ? e->CallObjectMethod(sys, g_j.ks_cert, a) : nullptr;
        if (c) { e->CallVoidMethod(store, g_j.ks_set_cert, a, c); ++n; }
        if (c) e->DeleteLocalRef(c);
        if (a) e->DeleteLocalRef(a);
        if (caught(e, words, sizeof words)) { KV_WARN("net_tls", "the system's roots: %s", words); return false; }
    }
    static u32 said = 0;
    if (!atomic_exchange(&said, 1u, MO_RELAXED)) {
        format(g_roots, sizeof g_roots, "AndroidCAStore, %u certificates", n);
        KV_INFO("net_tls", "the system's roots: %s", g_roots);
    }
    return true;
}

// A trust manager over `store` (null: the system's): the factory's managers, and the
// X509TrustManager among them into *tm.
jobjectArray trust_over(JNIEnv* e, jobject store, jobject* tm) {
    jstring alg = (jstring)e->CallStaticObjectMethod(g_j.Tmf, g_j.tmf_algorithm);
    jobject f = alg ? e->CallStaticObjectMethod(g_j.Tmf, g_j.tmf_get, alg) : nullptr;
    if (f) e->CallVoidMethod(f, g_j.tmf_init, store);
    jobjectArray tms = f && !e->ExceptionCheck() ? (jobjectArray)e->CallObjectMethod(f, g_j.tmf_managers) : nullptr;
    char words[300];
    if (caught(e, words, sizeof words) || !tms) {
        KV_WARN("net_tls", "no trust manager (%s)", words);
        return nullptr;
    }
    *tm = nullptr;
    for (jsize i = 0, n = e->GetArrayLength(tms); i < n && !*tm; ++i) {
        jobject m = e->GetObjectArrayElement(tms, i);
        if (e->IsInstanceOf(m, g_j.X509Tm)) *tm = m;
    }
    return tms;
}

// The identity: a PKCS#12 blob's key and chain, as a key manager's.
jobjectArray identity_of(JNIEnv* e, const NetIdentity& id, i32* err) {
    if (id.stored) {
        KV_WARN("net_tls", "NetIdentity::stored names one the OS holds: Android's (KeyChain) is asked through an activity, which net does not have; give a PKCS#12 blob");
        *err = Err::NotSupported;
        return nullptr;
    }
    jcharArray pw = (jcharArray)e->CallObjectMethod(jstr(e, id.password ? id.password : ""), g_j.str_chars);
    jobject ks = e->CallStaticObjectMethod(g_j.KeyStore, g_j.ks_get, jstr(e, "PKCS12"));
    jobject in = bytes_stream(e, id.pkcs12);
    if (ks && in && !e->ExceptionCheck()) e->CallVoidMethod(ks, g_j.ks_load, in, pw);
    char words[300];
    if (caught(e, words, sizeof words) || !ks) {
        KV_WARN("net_tls", "NetIdentity: not a PKCS#12 blob this password opens (%s)", words);
        *err = Err::Malformed;
        return nullptr;
    }
    jstring alg = (jstring)e->CallStaticObjectMethod(g_j.Kmf, g_j.kmf_algorithm);
    jobject f = alg ? e->CallStaticObjectMethod(g_j.Kmf, g_j.kmf_get, alg) : nullptr;
    if (f) e->CallVoidMethod(f, g_j.kmf_init, ks, pw);
    jobjectArray kms = f && !e->ExceptionCheck() ? (jobjectArray)e->CallObjectMethod(f, g_j.kmf_managers) : nullptr;
    if (caught(e, words, sizeof words) || !kms) {
        KV_WARN("net_tls", "NetIdentity: the key would not be taken (%s)", words);
        *err = Err::Malformed;
        return nullptr;
    }
    return kms;
}

// "kv/2,kv/1" as a String[]. False for a name past 255 bytes or the list past 255 (ALPN's
// wire form, as OpenSSL's backend counts it), or with *err for a Java heap that refused.
bool alpn_list(JNIEnv* e, const char* list, jobjectArray* out, i32* err) {
    *out = nullptr;
    char names[16][256];
    u32 count = 0, wire = 0;
    for (const char* p = list; *p;) {
        const char* end = strchr(p, ',');
        u32 n = end ? (u32)(end - p) : (u32)strlen(p);
        if (n > 255 || wire + 1 + n > 256 || count == 16) return false;
        if (n) { memcpy(names[count], p, n); names[count][n] = 0; ++count; wire += 1 + n; }
        p += n + (end ? 1 : 0);
    }
    if (!count) return true;
    jobjectArray a = e->NewObjectArray((jsize)count, g_j.String, nullptr);
    for (u32 i = 0; a && i < count; ++i) {
        jstring s = jstr(e, names[i]);
        if (!s) { a = nullptr; break; } // OutOfMemoryError pending: no JNI call but caught's
        e->SetObjectArrayElement(a, (jsize)i, s);
        e->DeleteLocalRef(s);
    }
    if (!a) { caught(e); *err = Err::NoMemory; return false; }
    *out = a;
    return true;
}

void* ctx_build(JNIEnv* e, const NetTls& tls, bool server, i32* err) {
    jobjectArray alpn = nullptr;
    if (tls.alpn && !alpn_list(e, tls.alpn, &alpn, err)) {
        if (*err) return nullptr; // the Java heap's
        KV_WARN("net_tls", "NetTls::alpn \"%s\": a name past 255 bytes, or the list past 255", tls.alpn);
        *err = Err::Invalid;
        return nullptr;
    }
    // Trust: a listener's, for a client's certificate under require_peer (its roots alone; the
    // name is not checked: who it is is its fingerprint, the owner's to judge); a client's,
    // by NetTrust.
    jobjectArray tms = nullptr;
    jobject tm = nullptr;
    if (server && tls.require_peer) {
        jobject store = empty_store(e);
        if (!store || !add_roots(e, store, tls.roots, err)) return nullptr;
        tms = trust_over(e, store, &tm);
    } else if (!server) {
        jobject store = nullptr;
        if (tls.trust == NetTrust::Only) {
            store = empty_store(e);
            if (!store || !add_roots(e, store, tls.roots, err)) return nullptr;
        } else if (tls.trust == NetTrust::SystemAnd && tls.roots.len) {
            store = empty_store(e);
            if (!store || !add_system_roots(e, store) || !add_roots(e, store, tls.roots, err)) {
                if (!*err) *err = Err::NoTls;
                return nullptr;
            }
        } else if (!g_roots[0]) {
            // The system's alone: the store is the factory's own choice (null). Counted once, for /net/tls.
            jobject sys = e->CallStaticObjectMethod(g_j.KeyStore, g_j.ks_get, jstr(e, "AndroidCAStore"));
            if (sys) e->CallVoidMethod(sys, g_j.ks_load_param, (jobject)nullptr);
            jint n = sys && !e->ExceptionCheck() ? e->CallIntMethod(sys, g_j.ks_size) : -1;
            caught(e);
            static u32 said = 0;
            if (n >= 0 && !atomic_exchange(&said, 1u, MO_RELAXED)) {
                format(g_roots, sizeof g_roots, "AndroidCAStore, %d certificates", (int)n);
                KV_INFO("net_tls", "the system's roots: %s", g_roots);
            }
        }
        tms = trust_over(e, store, &tm);
    }
    if (!tms && (!server || tls.require_peer)) { *err = Err::NoTls; return nullptr; }
    jobjectArray kms = nullptr;
    if (server || tls.identity.pkcs12.len || tls.identity.stored) {
        kms = identity_of(e, tls.identity, err);
        if (!kms) return nullptr;
    }
    jobject ssl = e->CallStaticObjectMethod(g_j.SSLContext, g_j.ctx_get, jstr(e, "TLS"));
    if (ssl) e->CallVoidMethod(ssl, g_j.ctx_init, kms, tms, (jobject)nullptr);
    char words[300];
    if (caught(e, words, sizeof words) || !ssl) {
        KV_WARN("net_tls", "no SSLContext (%s)", words);
        *err = Err::NoTls;
        return nullptr;
    }
    Ctx* c = mem_push<Ctx>();
    if (!c) { *err = Err::NoMemory; return nullptr; }
    c->ssl = e->NewGlobalRef(ssl);
    c->tm = tm && c->ssl ? e->NewGlobalRef(tm) : nullptr;
    c->alpn = alpn && c->ssl && (!tm || c->tm) ? (jobjectArray)e->NewGlobalRef(alpn) : nullptr;
    if (!c->ssl || (tm && !c->tm) || (alpn && !c->alpn)) {
        caught(e);
        jobject refs[] = {c->ssl, c->tm, c->alpn};
        for (jobject r : refs) if (r) e->DeleteGlobalRef(r);
        mem_free(c);
        *err = Err::NoMemory;
        return nullptr;
    }
    c->server = server;
    c->require_peer = tls.require_peer;
    c->pins = tls.pins;
    return c;
}

void* ctx_make(const NetTls& tls, bool server, i32* err) {
    const char* invalid = nullptr;
    if (tls.pins.len % 32) invalid = "NetTls::pins is SHA-256 hashes, 32 bytes each";
#if KV_DEV
    else if (tls.trust == NetTrust::None && tls.pins.len) invalid = "pins narrow a verified chain, and NetTrust::None verifies nothing";
#endif
    else if (server && tls.require_peer && !tls.roots.len) invalid = "require_peer needs the roots a client's certificate must chain to";
    else if (!server && tls.require_peer) invalid = "require_peer is a listener's";
    else if (!server && tls.trust == NetTrust::Only && !tls.roots.len) invalid = "NetTrust::Only with no roots trusts nothing";
    else if (server && !tls.identity.pkcs12.len && !tls.identity.stored) invalid = "a TLS listener needs an identity (NetTls::identity): its certificate and key";
    if (invalid) {
        KV_WARN("net_tls", "NetTls: %s", invalid);
        *err = Err::Invalid;
        return nullptr;
    }
#if KV_DEV
    if (!server && tls.trust == NetTrust::None) {
        // A trust manager that takes anything is a Java class of its own, and nothing of
        // Java is built here: the dev server's root, as NetTrust::Only, does the same job.
        KV_WARN("net_tls", "NetTrust::None has no Android form: give the dev server's root as NetTls::roots with NetTrust::Only");
        *err = Err::NotSupported;
        return nullptr;
    }
#endif
    if ((*err = load())) return nullptr;
    JNIEnv* e = env();
    if (!e) { *err = Err::NoTls; return nullptr; }
    if (e->PushLocalFrame(64) != 0) { caught(e); *err = Err::NoMemory; return nullptr; }
    void* c = ctx_build(e, tls, server, err);
    e->PopLocalFrame(nullptr);
    return c;
}

void ctx_free(void* p) {
    Ctx* c = (Ctx*)p;
    if (JNIEnv* e = env()) {
        e->DeleteGlobalRef(c->ssl);
        if (c->tm) e->DeleteGlobalRef(c->tm);
        if (c->alpn) e->DeleteGlobalRef(c->alpn);
    }
    mem_free(c);
}

// ---- Sessions ----------------------------------------------------------------------------

constexpr u32 kSrc = 16384; // the holder's plaintext a wrap takes: one record's

struct Session {
    const Ctx* ctx;
    jobject engine;
    jobject bin, bout, bapp, bsrc; // direct ByteBuffers over `in`, `out`, `app`, `src`
    u8*  in;  u32 in_len, in_cap;             // ciphertext from net, not yet unwrapped
    u8*  out; u32 out_len, out_at, out_cap;   // ciphertext wrapped, not yet in `cout`
    u8*  app; u32 app_len, app_at, app_cap;   // plaintext unwrapped, not yet the holder's
    u8*  src;
    u32  underflow_len;  // `in`'s length when unwrap last wanted more: not tried again until it grows
    bool server, began, up, peer_closed, end_said, shut_called, shut_said, underflow;
    char host[kNetAddrText + 256]; // what the engine was made for: SNI and the name checked
    char who[300];                 // for log lines: the name, or the address
};

// An address as Conscrypt writes the one in a certificate (inet_ntop's, with no scope): the
// hostname verifier compares the two as text.
void java_address(const NetAddr& a, char* out, u32 cap) {
    net_addr_format(a, out, cap, false);
    if (char* pct = strchr(out, '%')) *pct = 0;
}

void* begin_on(JNIEnv* e, Ctx& c, const char* name, const NetAddr& peer, bool server, i32* err) {
    char addr[kNetAddrText];
    net_addr_format(peer, addr, sizeof addr);
    jobject engine;
    char host[sizeof Session::host] = "";
    if (server) engine = e->CallObjectMethod(c.ssl, g_j.ctx_engine);
    else {
        // The name is always checked: a host name against the certificate's names, sent as
        // SNI; an address against its IP entries, and no SNI (the engine sends none for one).
        NetAddr literal;
        if (name && !net_addr_parse(name, &literal)) format(host, sizeof host, "%s", name);
        else java_address(name ? literal : peer, host, sizeof host);
        engine = e->CallObjectMethod(c.ssl, g_j.ctx_engine_for, jstr(e, host), (jint)peer.port);
    }
    char words[300];
    if (!engine || caught(e, words, sizeof words)) {
        KV_WARN("net_tls", "TLS %s %s: no SSLEngine (%s)", server ? "from" : "to", name ? name : addr, words);
        *err = Err::NoTls;
        return nullptr;
    }
    e->CallVoidMethod(engine, g_j.eng_client_mode, (jboolean)!server);
    jobjectArray protos = e->NewObjectArray(2, g_j.String, nullptr);
    jstring v12 = protos ? jstr(e, "TLSv1.2") : nullptr; // 1.2 the floor; nothing lowers it
    jstring v13 = v12 ? jstr(e, "TLSv1.3") : nullptr;
    if (!v13) {
        caught(e);
        KV_WARN("net_tls", "TLS %s %s: no memory in the Java heap", server ? "from" : "to", name ? name : addr);
        *err = Err::NoMemory;
        return nullptr;
    }
    e->SetObjectArrayElement(protos, 0, v12);
    e->SetObjectArrayElement(protos, 1, v13);
    e->CallVoidMethod(engine, g_j.eng_protocols, protos);
    jobject params = e->CallObjectMethod(engine, g_j.eng_params_get);
    if (params && !server) e->CallVoidMethod(params, g_j.par_ident, jstr(e, "HTTPS"));
    if (params && c.alpn) e->CallVoidMethod(params, g_j.par_alpn, c.alpn);
    if (params && server && c.require_peer) e->CallVoidMethod(params, g_j.par_need_auth, (jboolean)true);
    if (params) e->CallVoidMethod(engine, g_j.eng_params_set, params);
    jobject ses = e->CallObjectMethod(engine, g_j.eng_session);
    jint packet = ses ? e->CallIntMethod(ses, g_j.ses_packet) : 0;
    jint app = ses ? e->CallIntMethod(ses, g_j.ses_app) : 0;
    if (caught(e, words, sizeof words) || packet <= 0 || app <= 0) {
        KV_WARN("net_tls", "TLS %s %s: the engine would not be set up (%s)", server ? "from" : "to", name ? name : addr, words);
        *err = Err::Invalid;
        return nullptr;
    }
    u32 in_cap = 2 * (u32)packet, out_cap = (u32)packet, app_cap = (u32)app;
    u8* mem = (u8*)mem_alloc(in_cap + out_cap + app_cap + kSrc);
    if (!mem) { *err = Err::NoMemory; return nullptr; }
    Session* s = mem_push<Session>();
    if (!s) { mem_free(mem); *err = Err::NoMemory; return nullptr; }
    s->ctx = &c;
    s->server = server;
    s->in = mem;
    s->in_cap = in_cap;
    s->out = mem + in_cap;
    s->out_cap = out_cap;
    s->app = s->out + out_cap;
    s->app_cap = app_cap;
    s->src = s->app + app_cap;
    format(s->host, sizeof s->host, "%s", host);
    format(s->who, sizeof s->who, "%s", name ? name : addr);
    // Each only after the last was had: a refusal leaves an OutOfMemoryError pending, and
    // nothing but caught may run with one.
    auto global = [&](jobject o) -> jobject { return o ? e->NewGlobalRef(o) : nullptr; };
    s->engine = global(engine);
    s->bin = s->engine ? global(e->NewDirectByteBuffer(s->in, in_cap)) : nullptr;
    s->bout = s->bin ? global(e->NewDirectByteBuffer(s->out, out_cap)) : nullptr;
    s->bapp = s->bout ? global(e->NewDirectByteBuffer(s->app, app_cap)) : nullptr;
    s->bsrc = s->bapp ? global(e->NewDirectByteBuffer(s->src, kSrc)) : nullptr;
    if (!s->bsrc) {
        caught(e);
        KV_WARN("net_tls", "TLS %s %s: no memory in the Java heap for its buffers", server ? "from" : "to", s->who);
        *err = Err::NoMemory;
        return s; // with *err: begin() ends it
    }
    // A listener begins once the client's hello is read (hello); a client now.
    if (server) return s;
    e->CallVoidMethod(engine, g_j.eng_begin);
    s->began = true;
    if (caught(e, words, sizeof words)) {
        KV_WARN("net_tls", "TLS %s %s: the handshake would not begin (%s)", server ? "from" : "to", s->who, words);
        *err = Err::TlsProtocol;
        return s; // with *err: begin() ends it
    }
    return s;
}

void end_on(JNIEnv* e, Session* s) {
    if (e) {
        jobject refs[] = {s->engine, s->bin, s->bout, s->bapp, s->bsrc};
        for (jobject r : refs) if (r) e->DeleteGlobalRef(r);
    }
    mem_free(s->in);
    mem_free(s);
}

void* begin(void* ctx, const char* name, const NetAddr& peer, bool server, i32* err) {
    JNIEnv* e = env();
    if (!e) { *err = Err::NoTls; return nullptr; }
    if (e->PushLocalFrame(64) != 0) { caught(e); *err = Err::NoMemory; return nullptr; }
    *err = 0;
    Session* s = (Session*)begin_on(e, *(Ctx*)ctx, name, peer, server, err);
    if (s && *err) { end_on(e, s); s = nullptr; }
    e->PopLocalFrame(nullptr);
    return s;
}

// A failure the engine threw, by name, with its words in a log line: the certificate's
// checks by the exceptions in the chain, the peer's alerts about this end's certificate by
// BoringSSL's words for them, the rest the protocol's.
i32 failed(JNIEnv* e, Session& s, const char* doing) {
    char words[700] = "";
    jthrowable t = nullptr;
    if (!caught(e, words, sizeof words, &t)) return 0;
    i32 err = Err::TlsProtocol;
    bool cert = false;
    for (jthrowable c = t; c && err == Err::TlsProtocol;) {
        if (e->IsInstanceOf(c, g_j.Expired) || e->IsInstanceOf(c, g_j.NotYet)) err = Err::TlsExpired;
        else if (e->IsInstanceOf(c, g_j.PathExc)) {
            cert = true;
            jobject r = e->CallObjectMethod(c, g_j.path_reason);
            if (r && !e->ExceptionCheck() && e->IsInstanceOf(r, g_j.BasicReason)) {
                jint o = e->CallIntMethod(r, g_j.ordinal);
                if (o == kReasonExpired || o == kReasonNotYetValid) err = Err::TlsExpired;
            }
            e->ExceptionClear();
        } else if (e->IsInstanceOf(c, g_j.CertExc)) cert = true;
        jthrowable next = (jthrowable)e->CallObjectMethod(c, g_j.thr_cause);
        if (e->ExceptionCheck()) { e->ExceptionClear(); next = nullptr; }
        if (next && e->IsSameObject(next, c)) next = nullptr;
        c = next;
    }
    if (err == Err::TlsProtocol && cert) {
        // The hostname verifier's refusal is a CertificateException of its own words.
        if (strstr(words, "subjectAltName") || strstr(words, "ostname") || strstr(words, "not verified")) err = Err::TlsName;
        else err = Err::TlsUntrusted;
    }
    if (err == Err::TlsProtocol) {
        // The peer's alert about this end's certificate: bad, unsupported, revoked, expired,
        // unknown, unknown CA, access denied, certificate required.
        static const char* const kAboutOurs[] = {"ALERT_BAD_CERTIFICATE", "ALERT_UNSUPPORTED_CERTIFICATE", "ALERT_CERTIFICATE_REVOKED",
                                                 "ALERT_CERTIFICATE_EXPIRED", "ALERT_CERTIFICATE_UNKNOWN", "ALERT_UNKNOWN_CA",
                                                 "ALERT_ACCESS_DENIED", "CERTIFICATE_REQUIRED"};
        for (const char* k : kAboutOurs) if (strstr(words, k)) { err = Err::TlsIdentity; break; }
    }
    KV_INFO("net_tls", "TLS %s %s: %s at %s (%s)", s.server ? "from" : "to", s.who, os_error_text(err), doing, words);
    return err;
}

// Pins (T7): the SHA-256 of a SubjectPublicKeyInfo in the verified chain, leaf to root. Run
// once the handshake is up, never instead of the engine's checks: a narrowing, not a trust.
// A listener's (a client's certificate under require_peer) hashes the chain the client sent.
bool pinned(JNIEnv* e, Session& s) {
    jobject ses = e->CallObjectMethod(s.engine, g_j.eng_session);
    jobjectArray sent = ses ? (jobjectArray)e->CallObjectMethod(ses, g_j.ses_peer) : nullptr;
    char words[300];
    if (caught(e, words, sizeof words) || !sent) {
        KV_INFO("net_tls", "TLS %s %s: no certificate to check the pins against (%s)", s.server ? "from" : "to", s.who, words);
        return false;
    }
    jsize n = e->GetArrayLength(sent);
    jobject chain = nullptr; // a List of the verified chain, or null for the sent one
    if (!s.server && s.ctx->tm) {
        jobjectArray x509 = e->NewObjectArray(n, g_j.X509, nullptr);
        if (!x509) { // no pin matches what was never checked
            caught(e);
            KV_INFO("net_tls", "TLS to %s: no memory in the Java heap to check the pins", s.who);
            return false;
        }
        for (jsize i = 0; i < n; ++i) e->SetObjectArrayElement(x509, i, e->GetObjectArrayElement(sent, i));
        jobject ext = e->NewObject(g_j.Ext, g_j.ext_new, s.ctx->tm);
        chain = ext ? e->CallObjectMethod(ext, g_j.ext_check, x509, jstr(e, "GENERIC"), jstr(e, s.host)) : nullptr;
        if (caught(e, words, sizeof words) || !chain) {
            KV_INFO("net_tls", "TLS to %s: the chain would not verify again for the pins (%s)", s.who, words);
            return false;
        }
        n = e->CallIntMethod(chain, g_j.list_size);
    }
    for (jsize i = 0; i < n; ++i) {
        jobject cert = chain ? e->CallObjectMethod(chain, g_j.list_get, i) : e->GetObjectArrayElement(sent, i);
        jobject key = cert ? e->CallObjectMethod(cert, g_j.cert_key) : nullptr;
        jbyteArray der = key ? (jbyteArray)e->CallObjectMethod(key, g_j.key_encoded) : nullptr;
        if (caught(e) || !der) continue;
        jsize len = e->GetArrayLength(der);
        jbyte* b = e->GetByteArrayElements(der, nullptr);
        if (!b) { caught(e); continue; } // a key not looked at matches no pin
        u8 hash[32];
        sha256(b, (usize)len, hash);
        e->ReleaseByteArrayElements(der, b, JNI_ABORT);
        e->DeleteLocalRef(der);
        e->DeleteLocalRef(key);
        e->DeleteLocalRef(cert);
        for (u32 k = 0; k + 32 <= s.ctx->pins.len; k += 32)
            if (!memcmp(hash, s.ctx->pins.data + k, 32)) return true;
    }
    KV_INFO("net_tls", "TLS %s %s: no key in its %d certificates is one of the %u pinned", s.server ? "from" : "to", s.who, (int)n, s.ctx->pins.len / 32);
    return false;
}

// A buffer's window: [position, limit). Each call answers the buffer again, a local
// reference let go at once (a step makes hundreds).
void window(JNIEnv* e, jobject b, u32 position, u32 limit) {
    e->DeleteLocalRef(e->CallObjectMethod(b, g_j.buf_limit, (jint)limit));
    e->DeleteLocalRef(e->CallObjectMethod(b, g_j.buf_position, (jint)position));
}

// What a wrap or unwrap came to.
struct Did {
    int status, hs;
    u32 consumed, produced;
};

Did result_of(JNIEnv* e, jobject r) {
    Did d{};
    jobject st = e->CallObjectMethod(r, g_j.res_status);
    jobject hs = e->CallObjectMethod(r, g_j.res_hs);
    d.status = e->CallIntMethod(st, g_j.ordinal);
    d.hs = e->CallIntMethod(hs, g_j.ordinal);
    d.consumed = (u32)e->CallIntMethod(r, g_j.res_consumed);
    d.produced = (u32)e->CallIntMethod(r, g_j.res_produced);
    e->DeleteLocalRef(st);
    e->DeleteLocalRef(hs);
    e->DeleteLocalRef(r);
    return d;
}

// Moves what is staged on to net: ciphertext to `cout`, plaintext to the holder; and takes
// what net has of `cin`, as `in` has room.
void shuttle(Session& s, NetTlsIo& io) {
    u32 n = s.out_len - s.out_at;
    if (n > io.cout_cap - io.cout_made) n = io.cout_cap - io.cout_made;
    if (n) { memcpy(io.cout + io.cout_made, s.out + s.out_at, n); io.cout_made += n; s.out_at += n; }
    if (s.out_at == s.out_len) s.out_len = s.out_at = 0;
    n = s.app_len - s.app_at;
    if (n > io.pin_cap - io.pin_made) n = io.pin_cap - io.pin_made;
    if (n) { memcpy(io.pin + io.pin_made, s.app + s.app_at, n); io.pin_made += n; s.app_at += n; }
    if (s.app_at == s.app_len) s.app_len = s.app_at = 0;
    n = io.cin_len - io.cin_used;
    if (n > s.in_cap - s.in_len) n = s.in_cap - s.in_len;
    if (n) { memcpy(s.in + s.in_len, io.cin + io.cin_used, n); s.in_len += n; io.cin_used += n; }
}

// A fatal alert of this end's, in plain text (the handshake has no keys yet), and the error.
i32 refuse(Session& s, u8 alert, const char* why) {
    const u8 record[] = {0x15, 0x03, 0x03, 0x00, 0x02, 0x02, alert};
    memcpy(s.out, record, sizeof record);
    s.out_len = sizeof record;
    s.out_at = 0;
    KV_INFO("net_tls", "TLS from %s: %s (%s)", s.who, os_error_text(Err::TlsProtocol), why);
    return Err::TlsProtocol;
}

// A listener reads the client's hello, still in `in`, before the engine has it; the engine
// begins after (*ready). Two things are decided here:
//   - The server name, which must be ASCII (RFC 6066; a name past ASCII is sent as IDNA's
//     A-labels). Conscrypt hands the client's bytes to NewStringUTF unchecked, which a
//     debuggable app's CheckJNI aborts the process on (found by the fault tests' flips).
//   - ALPN. Conscrypt's own answer to nothing in common is to leave ALPN out, where
//     OpenSSL's and SChannel's refuse: the listener's first that the client offers is the
//     one protocol the engine is given; none in common is refused with
//     no_application_protocol; a client that offers no ALPN is taken, with none.
// A hello this cannot read, or one past its first record (a real client's is a few hundred
// bytes to two thousand), is refused: decode_error. A first record that is not a handshake
// is the engine's to refuse.
i32 hello(JNIEnv* e, Session& s, bool* ready) {
    *ready = false;
    const u8* r = s.in;
    if (s.in_len < 5) return 0;
    u32 rec = (u32)r[3] << 8 | r[4];
    if (r[0] == 0x16) {
        if (rec > 16384 + 256) return refuse(s, 0x32, "a hello's record past TLS's largest");
        if (s.in_len < 5 + rec) return 0; // the rest of the record, first
        bool readable = rec >= 4 && r[5] == 1;
        u32 len = readable ? ((u32)r[6] << 16 | (u32)r[7] << 8 | r[8]) : 0;
        if (!readable || 4 + len > rec) return refuse(s, 0x32, "not a hello in one record");
        const u8* p = r + 9;
        const u8* end = p + len;
        auto skip = [&](u32 n) { if ((u32)(end - p) < n) { readable = false; p = end; } else p += n; };
        auto u8_at = [&]() -> u32 { if (p >= end) { readable = false; return 0; } return *p++; };
        auto u16_at = [&]() -> u32 { u32 hi = u8_at(); return hi << 8 | u8_at(); };
        skip(2 + 32);  // the version, the random
        skip(u8_at()); // the session id
        skip(u16_at()); // the cipher suites
        skip(u8_at()); // the compression methods
        const u8* ext_end = p;
        if (readable && p < end) {
            u32 n = u16_at();
            if (n > (u32)(end - p)) readable = false;
            ext_end = p + n;
        }
        const char* chosen = nullptr;
        char pick[256];
        bool offered = false;
        while (readable && p < ext_end) {
            u32 type = u16_at(), n = u16_at();
            if (!readable || n > (u32)(ext_end - p)) { readable = false; break; }
            const u8* data = p;
            p += n;
            if (type == 0 && n >= 2) { // server_name: a list of (type, name); a host name is type 0
                for (const u8* q = data + 2; q + 3 <= data + n;) {
                    u32 kind = q[0], name_len = (u32)q[1] << 8 | q[2];
                    q += 3;
                    if (name_len > (u32)(data + n - q)) { readable = false; break; }
                    for (u32 i = 0; kind == 0 && i < name_len; ++i)
                        if (q[i] < 0x21 || q[i] > 0x7e) return refuse(s, 0x32, "a server name that is not ASCII");
                    q += name_len;
                }
            } else if (type == 16 && s.ctx->alpn && n >= 2) { // ALPN: the listener's in its order; the first the client's list holds
                offered = true;
                const u8* list = data + 2;
                jsize count = e->GetArrayLength(s.ctx->alpn);
                for (jsize i = 0; i < count && !chosen; ++i) {
                    char ours[256];
                    jstring o = (jstring)e->GetObjectArrayElement(s.ctx->alpn, i);
                    text_of(e, o, ours, sizeof ours);
                    e->DeleteLocalRef(o);
                    u32 ours_len = (u32)strlen(ours);
                    for (const u8* q = list; q < data + n && q + 1 + *q <= data + n; q += 1 + *q)
                        if (*q == ours_len && !memcmp(q + 1, ours, ours_len)) { format(pick, sizeof pick, "%s", ours); chosen = pick; break; }
                }
            }
        }
        if (!readable) return refuse(s, 0x32, "a hello that does not parse");
        if (offered && !chosen) {
            KV_INFO("net_tls", "TLS from %s: none of the protocols it offers is one this listener takes", s.who);
            return refuse(s, 0x78, "no_application_protocol");
        }
        if (chosen) {
            jobject params = e->CallObjectMethod(s.engine, g_j.eng_params_get);
            jstring js = jstr(e, chosen);
            jobjectArray one = js ? e->NewObjectArray(1, g_j.String, js) : nullptr;
            if (!one) { caught(e); return refuse(s, 0x50, "no memory in the Java heap for the protocol"); } // internal_error
            if (params) {
                e->CallVoidMethod(params, g_j.par_alpn, one);
                e->CallVoidMethod(s.engine, g_j.eng_params_set, params);
            }
        }
    }
    e->CallVoidMethod(s.engine, g_j.eng_begin);
    s.began = true;
    *ready = true;
    char words[300];
    if (caught(e, words, sizeof words)) {
        KV_INFO("net_tls", "TLS from %s: the handshake would not begin (%s)", s.who, words);
        return Err::TlsProtocol;
    }
    return 0;
}

// The handshake's end: the pins, if any.
i32 now_up(JNIEnv* e, Session& s) {
    if (s.ctx->pins.len && !pinned(e, s)) return Err::TlsPin; // never up: the connect fails
    s.up = true;
    return 0;
}

i32 step_on(JNIEnv* e, Session& s, NetTlsIo& io) {
    for (u32 round = 0; round < 64; ++round) {
        shuttle(s, io);
        bool moved = false;
        jobject hso = e->CallObjectMethod(s.engine, g_j.eng_hs);
        int hs = e->CallIntMethod(hso, g_j.ordinal);
        e->DeleteLocalRef(hso);
        if (hs == kNeedTask) {
            while (jobject task = e->CallObjectMethod(s.engine, g_j.eng_task)) {
                e->CallVoidMethod(task, g_j.run);
                e->DeleteLocalRef(task);
                if (i32 err = failed(e, s, "a task")) return err;
            }
            continue;
        }
        if (!s.up && s.began && (hs == kNotHandshaking || hs == kFinished))
            if (i32 err = now_up(e, s)) return err;
        // A wrap: what the handshake sends, the holder's plaintext, this end's close. Only
        // once the last record has gone on to `cout`.
        if (!s.out_len) {
            u32 n = 0;
            bool data = s.up && !s.shut_called && io.pout_used < io.pout_len;
            bool closing = false;
            if (data) {
                n = io.pout_len - io.pout_used < kSrc ? io.pout_len - io.pout_used : kSrc;
                memcpy(s.src, io.pout + io.pout_used, n);
            } else if (s.up && io.shut && !s.shut_called && io.pout_used == io.pout_len) {
                e->CallVoidMethod(s.engine, g_j.eng_close_out); // close_notify, next wrap; the peer's is not waited for
                if (i32 err = failed(e, s, "the close")) return err;
                s.shut_called = closing = true;
            }
            if (data || closing || hs == kNeedWrap) {
                window(e, s.bsrc, 0, n);
                window(e, s.bout, 0, s.out_cap);
                jobject r = e->CallObjectMethod(s.engine, g_j.eng_wrap, s.bsrc, s.bout);
                if (i32 err = failed(e, s, "a wrap")) return err;
                Did d = result_of(e, r);
                if (d.status == kOverflow) {
                    KV_INFO("net_tls", "TLS %s %s: a record past %u bytes", s.server ? "from" : "to", s.who, s.out_cap);
                    return Err::TlsProtocol;
                }
                io.pout_used += data ? d.consumed : 0;
                s.out_len = d.produced;
                s.out_at = 0;
                if (data && d.status == kClosed) {
                    // The engine answered the peer's close with its own (its close_notify is in
                    // `out`, and goes): Conscrypt has no half-close, so a write after the
                    // peer's end has nobody to read it (docs/design/net.md, TLS).
                    shuttle(s, io);
                    KV_INFO("net_tls", "TLS %s %s: written to after the peer's close, which on Android closes both ways", s.server ? "from" : "to", s.who);
                    return Err::Pipe;
                }
                if (d.consumed || d.produced || closing) moved = true;
                if (d.hs == kFinished && !s.up)
                    if (i32 err = now_up(e, s)) { shuttle(s, io); return err; }
                shuttle(s, io);
            }
        }
        // An unwrap: what came, once the last record's plaintext has gone on to the holder,
        // and not again on the same bytes after it wanted more.
        if (!s.began) {
            bool ready = false;
            if (i32 err = hello(e, s, &ready)) return err;
            if (!ready) break;
            continue;
        }
        if (!s.app_len && s.in_len && !s.peer_closed && !(s.underflow && s.in_len == s.underflow_len) && (s.up || hs == kNeedUnwrap)) {
            window(e, s.bin, 0, s.in_len);
            window(e, s.bapp, 0, s.app_cap);
            jobject r = e->CallObjectMethod(s.engine, g_j.eng_unwrap, s.bin, s.bapp);
            if (i32 err = failed(e, s, "an unwrap")) return err;
            Did d = result_of(e, r);
            if (d.consumed) {
                memmove(s.in, s.in + d.consumed, s.in_len - d.consumed);
                s.in_len -= d.consumed;
            }
            s.app_len = d.produced;
            s.app_at = 0;
            s.underflow = d.status == kUnderflow;
            s.underflow_len = s.in_len;
            if (d.status == kOverflow) {
                KV_INFO("net_tls", "TLS %s %s: a record's plaintext past %u bytes", s.server ? "from" : "to", s.who, s.app_cap);
                return Err::TlsProtocol;
            }
            if (d.status == kClosed || e->CallBooleanMethod(s.engine, g_j.eng_in_done)) s.peer_closed = true;
            if (d.consumed || d.produced || s.peer_closed) moved = true;
            if (d.hs == kFinished && !s.up)
                if (i32 err = now_up(e, s)) { shuttle(s, io); return err; }
            shuttle(s, io);
        }
        if (!moved) break;
    }
    // The socket's end with no close_notify, once everything before it is given out.
    if (s.up && !s.peer_closed && io.sock_end && io.cin_used == io.cin_len && !s.app_len && (!s.in_len || s.underflow)) {
        KV_INFO("net_tls", "TLS %s %s: the connection ended without TLS's close", s.server ? "from" : "to", s.who);
        return Err::TlsTruncated;
    }
    return 0;
}

i32 step(void* p, NetTlsIo& io, u32* flags) {
    Session& s = *(Session*)p;
    JNIEnv* e = env();
    if (!e) return Err::NoTls;
    if (e->PushLocalFrame(32) != 0) { caught(e); return Err::NoMemory; }
    i32 err = step_on(e, s, io);
    if (err && err != Err::TlsPin && err != Err::TlsTruncated && !s.out_len) {
        // The alert the engine has for its peer, after a failure: wrapped, and sent before
        // the error ends the connection.
        window(e, s.bsrc, 0, 0);
        window(e, s.bout, 0, s.out_cap);
        jobject r = e->CallObjectMethod(s.engine, g_j.eng_wrap, s.bsrc, s.bout);
        if (!caught(e) && r) {
            Did d = result_of(e, r);
            s.out_len = d.produced;
            s.out_at = 0;
        }
    }
    shuttle(s, io);
    if (s.up) *flags |= kNetTlsUp;
    if (s.shut_called && !s.shut_said && !s.out_len && e->CallBooleanMethod(s.engine, g_j.eng_out_done)) { s.shut_said = true; *flags |= kNetTlsShutSent; }
    if (s.peer_closed && !s.end_said && !s.app_len) { s.end_said = true; *flags |= kNetTlsPeerEnd; }
    caught(e);
    e->PopLocalFrame(nullptr);
    return err;
}

void info(void* p, NetConnInfo* out) {
    Session& s = *(Session*)p;
    JNIEnv* e = env();
    if (!e || e->PushLocalFrame(16) != 0) return;
    jobject ses = e->CallObjectMethod(s.engine, g_j.eng_session);
    char proto[32] = "";
    if (ses) {
        text_of(e, (jstring)e->CallObjectMethod(ses, g_j.ses_protocol), proto, sizeof proto);
        text_of(e, (jstring)e->CallObjectMethod(ses, g_j.ses_cipher), out->cipher, sizeof out->cipher);
    }
    out->tls_version = !strcmp(proto, "TLSv1.3") ? 0x0304 : !strcmp(proto, "TLSv1.2") ? 0x0303 : 0;
    jstring alpn = (jstring)e->CallObjectMethod(s.engine, g_j.eng_alpn);
    caught(e);
    text_of(e, alpn, out->alpn, sizeof out->alpn);
    // The peer's certificate: none from a client a listener did not ask (the call throws).
    jobjectArray certs = ses ? (jobjectArray)e->CallObjectMethod(ses, g_j.ses_peer) : nullptr;
    if (!caught(e) && certs && e->GetArrayLength(certs)) {
        jbyteArray der = (jbyteArray)e->CallObjectMethod(e->GetObjectArrayElement(certs, 0), g_j.cert_encoded);
        if (!caught(e) && der) {
            jsize len = e->GetArrayLength(der);
            jbyte* b = e->GetByteArrayElements(der, nullptr);
            if (b) {
                sha256(b, (usize)len, out->peer_sha256);
                e->ReleaseByteArrayElements(der, b, JNI_ABORT);
            }
        }
    }
    caught(e);
    e->PopLocalFrame(nullptr);
}

void end(void* p) { end_on(env(), (Session*)p); }

void describe(char* out, u32 cap) {
    if (atomic_load(&g_state, MO_ACQUIRE) != 3) { format(out, cap, "SSLEngine (Conscrypt) not loaded yet: at the first TLS context"); return; }
    format(out, cap, "SSLEngine (Conscrypt) by JNI, in %s Java VM; the system's roots: %s", g_own_vm ? "a" : "the app's",
           g_roots[0] ? g_roots : "not asked for yet");
}

constinit const NetTlsBackend k_sslengine = {"sslengine", ctx_make, ctx_free, begin, step, info, end, describe};

} // namespace

const NetTlsBackend* net_tls_os() { return &k_sslengine; }

void net_tls_library_names(const char*, const char*) {}

} // namespace kv
#endif
