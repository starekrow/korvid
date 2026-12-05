// The executable's directory from /proc/self/exe; the user's directories under the XDG
// base directories (the data one is where SDL put its preference path). When the engine is
// a shared library some other program loaded (a language's interpreter: docs/design/
// c-abi.md), the program is the library: its directory is the base, and its name without
// "lib" and ".so" is the name, so libhello.so finds hello.assets beside it as hello would.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../os_paths.h"
#include "korvid/platform/io.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include <dlfcn.h>
#include <link.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace kv {

namespace {

// The executable's own path, whole: readlink into a buffer that grows until it fits.
bool exe_file_path(PathBuf& out) {
    for (usize cap = KV_PATHBUF_INLINE;; cap *= 2) {
        out.reserve(cap);
        ssize_t n = readlink("/proc/self/exe", out.data(), out.capacity() - 1);
        if (n <= 0) { out.clear(); return false; }
        if ((usize)n < out.capacity() - 1) { out.data()[n] = 0; out.n = (u32)n; return true; }
    }
}

// The first object the loader lists is the program itself.
int first_object(struct dl_phdr_info* info, size_t, void* data) {
    *(uintptr_t*)data = (uintptr_t)info->dlpi_addr;
    return 1;
}

// The shared library this code is in, when it is in one: its real path. False in an
// executable, where the code's object is the program.
bool library_path(PathBuf& out) {
    Dl_info here;
    uintptr_t program = 0;
    if (!dladdr((void*)&first_object, &here) || !here.dli_fname) return false;
    dl_iterate_phdr(first_object, &program);
    if ((uintptr_t)here.dli_fbase == program) return false;
    char* real = realpath(here.dli_fname, nullptr);
    if (!real) return false;
    out.set(real);
    free(real);
    return true;
}

// The program's file: the library the engine was loaded as, or the executable.
bool exe_path(PathBuf& out) { return library_path(out) || exe_file_path(out); }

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
    // A library's name is its program's: libhello.so is hello.
    usize len = strlen(name);
    if (len > 6 && !strncmp(name, "lib", 3) && !strcmp(name + len - 3, ".so")) {
        out.set(name + 3, len - 6);
        return true;
    }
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
