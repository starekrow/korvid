// What an error is called (os_error.h): every name Err has, held to its words and its
// name, and Err's own range (net slice 1, N6), which no errno is behind.
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include <string.h>

// Every name in Err but None, Own (a mark, not an error) and Again (WouldBlock's number on
// POSIX, and its name everywhere). A name added to Err is added here.
#define KV_ERR_NAMES(X) \
    X(NotFound) X(Denied) X(Exists) X(NotDir) X(IsDir) X(NotEmpty) X(NameTooLong) X(CrossDevice) \
    X(NoSpace) X(ReadOnly) X(TooBig) X(TooManyOpen) X(Busy) X(Io) X(Malformed) X(Invalid) \
    X(BadHandle) X(NoMemory) X(NotSupported) X(Cancelled) X(WouldBlock) X(Interrupted) X(TimedOut) \
    X(Pipe) X(AddrInUse) X(Refused) X(Reset) X(NotConnected) X(Unreachable) X(NoName) \
    X(NoTls) X(TlsUntrusted) X(TlsExpired) X(TlsName) X(TlsPin) X(TlsIdentity) X(TlsProtocol) X(TlsTruncated) \
    X(HttpTruncated) X(HttpRedirect) X(HttpProxy) X(HashMismatch)

void test_os_error(kv::TestCtx& c) {
    using namespace kv;
    c.begin("os_error");

    // Each has its own name, and words that are not the fallback's.
    static const struct { i32 value; const char* name; } all[] = {
#define X(n) {Err::n, #n},
        KV_ERR_NAMES(X)
#undef X
    };
    const u32 count = sizeof all / sizeof all[0];
    for (u32 i = 0; i < count; ++i) {
        const char* text = os_error_text(all[i].value);
        bool named = !strcmp(os_error_name(all[i].value), all[i].name);
        bool worded = text && text[0] && strncmp(text, "error ", 6) != 0;
        if (!named || !worded) KV_ERROR("test", "Err::%s: name \"%s\", words \"%s\"", all[i].name, os_error_name(all[i].value), text);
        KV_CHECK(c, named && worded);
        for (u32 j = 0; j < i; ++j) KV_CHECK(c, all[j].value != all[i].value); // no two names one number
    }
    KV_CHECK(c, !strcmp(os_error_name(Err::None), "None") && !strcmp(os_error_text(0), "no error"));
    KV_CHECK(c, !strcmp(os_error_name(Err::Again), "WouldBlock"));

    // Err's own: one number on every OS, above anything an OS hands back, with words.
    KV_CHECK(c, Err::Own == 1 << 20 && Err::NoName == Err::Own + 1);
    KV_CHECK(c, !strcmp(os_error_text(Err::NoName), "no such host"));
    KV_CHECK(c, Err::NoTls == Err::Own + 2 && Err::TlsTruncated == Err::Own + 9);
    KV_CHECK(c, !strcmp(os_error_text(Err::TlsName), "certificate is for another name"));
    KV_CHECK(c, !strcmp(os_error_text(Err::TlsTruncated), "connection ended without TLS close"));
    KV_CHECK(c, Err::HttpTruncated == Err::Own + 10 && Err::HashMismatch == Err::Own + 13);
    KV_CHECK(c, !strcmp(os_error_text(Err::HttpRedirect), "redirect refused"));
    // A number nobody named, in either range.
    KV_CHECK(c, !strcmp(os_error_name(-7), "Error") && !strcmp(os_error_name(Err::Own + 4000), "Error"));
    KV_CHECK(c, !strcmp(os_error_text(Err::Own + 4000), "error 1052576"));
}
