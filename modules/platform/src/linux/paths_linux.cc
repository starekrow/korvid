// The executable's directory from /proc/self/exe; the user's directories under the XDG
// base directories (the data one is where SDL put its preference path).
#include "../os_paths.h"
#include "korvid/platform/io.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace kv {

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
    if (!exe_path(out)) return false;
    const char* slash = strrchr(out.c_str(), '/');
    if (!slash) return false;
    out.truncate((u32)(slash - out.c_str()) + 1);
    return true;
}

bool os_exe_name(PathBuf& out) {
    LocalPath path;
    if (!exe_path(path)) return false;
    const char* slash = strrchr(path.c_str(), '/');
    const char* name = slash ? slash + 1 : path.c_str();
    if (!name[0]) return false;
    out.set(name);
    return true;
}

// The XDG base directories: the variable when it is an absolute path (the spec says to
// ignore a relative one), else its default under $HOME.
bool os_user_dir(UserDir which, const char* org, const char* app, PathBuf& out) {
    const char* var  = which == UserDir::Settings ? "XDG_CONFIG_HOME" : which == UserDir::Cache ? "XDG_CACHE_HOME" : "XDG_DATA_HOME";
    const char* dflt = which == UserDir::Settings ? ".config" : which == UserDir::Cache ? ".cache" : ".local/share";
    const char* xdg  = getenv(var);
    const char* home = getenv("HOME");
    if (xdg && xdg[0] == '/') out.setf("%s/%s%s%s/", xdg, org, os_org_sep(org), app);
    else if (home && home[0]) out.setf("%s/%s/%s%s%s/", home, dflt, org, os_org_sep(org), app);
    else { KV_WARN("platform", "no preference path: neither %s nor HOME is set", var); return false; }
    if (!io_make_dirs(out.c_str())) { KV_WARN("platform", "no preference path: cannot create %s", out.c_str()); return false; }
    return true;
}

} // namespace kv
