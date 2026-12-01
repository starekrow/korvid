// The Apple family's directories, macOS and iOS alike: the executable's directory from dyld;
// the preference directory under ~/Library/Application Support/<org>/<app>/, the same place
// SDL puts it (on iOS, HOME is the app's container, so this is inside it). Inside a macOS
// .app (kormake package) the executable is in Contents/MacOS/ and what sits beside it
// elsewhere (the pack, shaders/, assets/) is in Contents/Resources/: the base path is that,
// when it is there. An iOS app is flat, its resources beside the executable, which is the
// rule everywhere else. Plain POSIX and dyld, no Foundation: nothing here needs NSBundle.
#include "../os_paths.h"
#include "korvid/platform/io.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include <limits.h>
#include <mach-o/dyld.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace kv {

namespace {

// The path dyld reports, whole: asked once for its length when it does not fit.
bool exe_path(PathBuf& out) {
    uint32_t cap = (uint32_t)out.capacity();
    if (_NSGetExecutablePath(out.data(), &cap) != 0) {
        out.reserve(cap);
        cap = (uint32_t)out.capacity();
        if (_NSGetExecutablePath(out.data(), &cap) != 0) { out.clear(); return false; }
    }
    out.n = (u32)strlen(out.c_str());
    return true;
}

} // namespace

bool os_base_path(PathBuf& out) {
    // dyld reports the path the process was started by, which may hold symlinks or "./";
    // realpath makes it the file's own.
    LocalPath raw;
    if (!exe_path(raw)) return false;
    char* real = realpath(raw.c_str(), nullptr);
    if (!real) return false;
    out.set(real);
    free(real);
    const char* slash = strrchr(out.c_str(), '/');
    if (!slash) return false;
    out.truncate((u32)(slash - out.c_str()) + 1);
    // In a bundle: <app>/Contents/MacOS/ -> <app>/Contents/Resources/, if the bundle has one.
    const char* macos = "/Contents/MacOS/";
    usize len = out.len(), tail = strlen(macos);
    if (len >= tail && strcmp(out.c_str() + len - tail, macos) == 0) {
        LocalPath resources;
        resources.setf("%.*s/Contents/Resources/", (int)(len - tail), out.c_str());
        struct stat st;
        if (stat(resources.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) out.set(resources.c_str(), resources.len());
    }
    return true;
}

bool os_exe_name(PathBuf& out) {
    LocalPath raw;
    if (!exe_path(raw)) return false;
    const char* slash = strrchr(raw.c_str(), '/');
    const char* name = slash ? slash + 1 : raw.c_str();
    if (!name[0]) return false;
    out.set(name);
    return true;
}

// Settings beside data in Application Support: Library/Preferences is cfprefsd's, for the
// defaults system's plists, and Apple asks that nothing else be made there. A cache in
// Library/Caches, which backups leave out and iOS may empty.
bool os_user_dir(UserDir which, const char* org, const char* app, PathBuf& out) {
    const char* home = getenv("HOME");
    if (!home || !home[0]) {
        const passwd* pw = getpwuid(getuid());
        home = pw ? pw->pw_dir : nullptr;
    }
    if (!home || !home[0]) { KV_WARN("platform", "no preference path: no home directory"); return false; }
    out.setf("%s/Library/%s/%s%s%s/", home, which == UserDir::Cache ? "Caches" : "Application Support", org, os_org_sep(org), app);
    if (!io_make_dirs(out.c_str())) { KV_WARN("platform", "no preference path: cannot create %s", out.c_str()); return false; }
    return true;
}

} // namespace kv
