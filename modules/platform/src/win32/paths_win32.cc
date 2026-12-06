// The executable's directory from GetModuleFileNameW; the preference directory under the
// roaming application data folder (%APPDATA%/org/app/), the same place SDL puts it. Paths
// come back with '/' separators, as the engine writes them everywhere else. When the engine
// is a DLL some other program loaded (a language's interpreter: docs/design/c-abi.md), the
// program is the DLL, as on Linux: hello.dll finds hello.assets beside it as hello.exe would.
#include "../os_paths.h"
#include "korvid/platform/io.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "wide.h"
#include <shlobj.h>
#include <string.h>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace kv {

namespace {

// The program's path, '/' separated: the module this code is in, the DLL the engine was
// loaded as or the executable. GetModuleFileNameW's own limit is the OS's: 32,767 UTF-16
// units, the longest path Windows has.
bool exe_path(PathBuf& out) {
    static wchar_t w[32768];
    HMODULE here = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void*)&exe_path, &here))
        here = nullptr;
    DWORD n = GetModuleFileNameW(here, w, (DWORD)(sizeof w / sizeof w[0]));
    if (n == 0 || n >= sizeof w / sizeof w[0]) return false;
    return narrow(w, out, true);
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
    usize len = strlen(name);
    if (len > 4 && (_stricmp(name + len - 4, ".exe") == 0 || _stricmp(name + len - 4, ".dll") == 0)) len -= 4;
    if (len > 3 && !strncmp(name, "lib", 3) && _stricmp(name + len, ".dll") == 0) { name += 3; len -= 3; } // libhello.dll, a MinGW habit, is hello too
    if (!len) return false;
    out.set(name, len);
    return true;
}

// Settings and data roam with the user (%APPDATA%); a cache stays on the machine
// (%LOCALAPPDATA%), in a directory of its own.
bool os_user_dir(UserDir which, const char* org, const char* app, PathBuf& out) {
    PWSTR dir = nullptr;
    bool cache = which == UserDir::Cache;
    if (FAILED(SHGetKnownFolderPath(cache ? FOLDERID_LocalAppData : FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &dir))) {
        KV_WARN("platform", "no preference path: Windows has no %s application data folder for this user", cache ? "local" : "roaming");
        return false;
    }
    LocalPath base;
    bool ok = narrow(dir, base, true);
    CoTaskMemFree(dir);
    if (!ok) { KV_WARN("platform", "no preference path: the folder's name is not UTF-16"); return false; }
    out.setf(cache ? "%s/%s%s%s/cache/" : "%s/%s%s%s/", base.c_str(), org, os_org_sep(org), app);
    if (!io_make_dirs(out.c_str())) { KV_WARN("platform", "no preference path: cannot create %s", out.c_str()); return false; }
    return true;
}

} // namespace kv
