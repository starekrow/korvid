// The directories of an Android process. An app (platform_android_app was called): its
// files are inside its package, which os_bundle_archive names and the mounts and
// io_read_bundled read; there is no base path; the preference directory is under the app's
// private files directory. A test under adb's shell is a Linux program: the executable's
// directory from /proc/self/exe, the preference directory under TMPDIR (the shell has no
// home it can write).
#include "../os_paths.h"
#include "korvid/platform/android.h"
#include "korvid/platform/io.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace kv {

namespace {

// The package's path and the files directory, each any length; set once, before main.
constinit PathBuf g_package_buf;
constinit PathBuf g_internal_buf;
const char* g_package = "";
const char* g_internal = "";
pthread_mutex_t g_fg_lock = PTHREAD_MUTEX_INITIALIZER;
void (*g_fg_listener)(bool) = nullptr;
bool g_foreground = true;

} // namespace

void platform_android_app(const char* package, const char* internal) {
    g_package_buf.set(package);
    g_internal_buf.set(internal);
    g_package = g_package_buf.c_str(); // read again after each set: the bytes may have moved to the heap
    g_internal = g_internal_buf.c_str();
}

void platform_android_foreground(bool foreground) {
    pthread_mutex_lock(&g_fg_lock);
    g_foreground = foreground;
    void (*fn)(bool) = g_fg_listener;
    pthread_mutex_unlock(&g_fg_lock);
    if (fn) fn(foreground);
}

void platform_android_on_foreground(void (*fn)(bool foreground)) {
    pthread_mutex_lock(&g_fg_lock);
    g_fg_listener = fn;
    bool now = g_foreground;
    pthread_mutex_unlock(&g_fg_lock);
    if (fn && !now) fn(false); // opened while away: starts when the app is back
}

const char* os_bundle_archive() { return g_package[0] ? g_package : nullptr; }

namespace {

// The executable's own path, whole: readlink into a buffer that grows until it fits.
bool exe_path(PathBuf& out) {
    for (usize cap = KV_PATHBUF_INLINE;; cap *= 2) {
        out.reserve(cap);
        ssize_t n = readlink("/proc/self/exe", out.data(), out.capacity() - 1);
        if (n <= 0) { out.clear(); return false; }
        if ((usize)n < out.capacity() - 1) { out.data()[n] = 0; out.n = (u32)n; return true; }
    }
}

} // namespace

bool os_base_path(PathBuf& out) {
    if (g_package[0] || !exe_path(out)) return false; // an app has no directory of its own files
    const char* slash = strrchr(out.c_str(), '/');
    if (!slash) return false;
    out.truncate((u32)(slash - out.c_str()) + 1);
    return true;
}

bool os_exe_name(PathBuf& out) {
    if (g_package[0]) return false; // an app: its files are in its package
    LocalPath path;
    if (!exe_path(path)) return false;
    const char* slash = strrchr(path.c_str(), '/');
    const char* name = slash ? slash + 1 : path.c_str();
    if (!name[0]) return false;
    out.set(name);
    return true;
}

// Settings and data in the app's files directory (getFilesDir, internalDataPath); a cache in
// its cache directory beside it (getCacheDir: <data>/cache), which Android may empty.
bool os_user_dir(UserDir which, const char* org, const char* app, PathBuf& out) {
    const char* root = g_internal[0] ? g_internal : getenv("TMPDIR");
    if (!root || !root[0]) { KV_WARN("platform", "no preference path: not an app, and TMPDIR is not set"); return false; }
    const char* slash = g_internal[0] ? strrchr(g_internal, '/') : nullptr;
    if (which == UserDir::Cache && slash) out.setf("%.*s/cache/%s%s%s/", (int)(slash - g_internal), g_internal, org, os_org_sep(org), app);
    else if (which == UserDir::Cache) out.setf("%s/cache/%s%s%s/", root, org, os_org_sep(org), app);
    else out.setf("%s/%s%s%s/", root, org, os_org_sep(org), app);
    if (!io_make_dirs(out.c_str())) { KV_WARN("platform", "no preference path: cannot create %s", out.c_str()); return false; }
    return true;
}

} // namespace kv
