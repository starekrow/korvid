// Korvid platform: the directories the OS gives a process, one source per OS.
#pragma once
#include "korvid/core/path.h"
#include "korvid/platform/paths.h"

namespace kv {

// The running executable's directory with a trailing separator: where the build puts what
// it needs beside it (shaders/, assets/, its pack). In a macOS .app that is the bundle's
// Contents/Resources/, not Contents/MacOS/. False if the OS will not say.
bool os_base_path(PathBuf& out);
// The running executable's file name, without ".exe". False where a program has no file
// of its own to name (an Android app).
bool os_exe_name(PathBuf& out);
// One of the per-user directories for (org, app) (platform_user_dir has which is where),
// created if missing, with a trailing separator. False with a log line if there is no home
// to put it in.
enum class UserDir : u8;
bool os_user_dir(UserDir which, const char* org, const char* app, PathBuf& out);
// What is between an org and an app in that path: nothing after an empty org (KR70).
inline const char* os_org_sep(const char* org) { return org[0] ? "/" : ""; }

// The archive the program's own files are inside, when they are not in a directory: on
// Android the installed package (an .apk, a zip), whose entries under "assets/" are what
// a desktop build has beside its executable. Null everywhere else, and for a program that
// is not an app (a test under adb's shell).
#if defined(__ANDROID__)
const char* os_bundle_archive();
#else
inline const char* os_bundle_archive() { return nullptr; }
#endif
constexpr const char* kBundlePrefix = "assets/";
// Lets go of what io_read_bundled keeps open (the archive and its table): the platform
// module's shutdown calls it. The next bundled read opens it again.
void io_bundle_close();

} // namespace kv
