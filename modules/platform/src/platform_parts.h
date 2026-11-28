// Korvid platform: the pieces module.cc puts in the module's record, defined in files of
// their own: the alert system (alert.cc), the CLI's /dev mount (dev_mount.cc), and its
// /assets and /user (tree_mount.cc).
#pragma once
#include "korvid/core/cli.h"
#include "korvid/core/phase.h"
#include "platform_state.h"

namespace kv {

// Phase Input: every Alertable whose source has something to read gets an Alerted.
void platform_alerts(TickContext& ctx);
// At shutdown: the alerts' waker and watch let go of.
void platform_alerts_shutdown(Engine& e, PlatformState& s);

// `/dev`: what the OS has open for the process, as paths. /dev/handles/<kind>/<slot>.
void platform_dev_list(CliContext& ctx, const char* dir, CliEmitFn emit, void* user);
bool platform_dev_describe(CliContext& ctx, const char* rel);
// `/assets` and `/user`: the tree the IoQueue reads, its mounts merged, newest first.
void platform_assets_list(CliContext& ctx, const char* dir, CliEmitFn emit, void* user);
bool platform_assets_describe(CliContext& ctx, const char* rel);
bool platform_assets_read(CliContext& ctx, const char* rel);
void platform_user_list(CliContext& ctx, const char* dir, CliEmitFn emit, void* user);
bool platform_user_describe(CliContext& ctx, const char* rel);
bool platform_user_read(CliContext& ctx, const char* rel);

} // namespace kv
