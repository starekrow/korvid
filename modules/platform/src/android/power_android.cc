// Korvid platform, Android: keep-awake and the machine's sleep are not offered yet (power.h): the app's
// lifecycle (going to the background) is what a program hears of sleep here.
// A wake lock wants the permission in the manifest, and the display's flag the activity's
// window, which is platform_hid's: engine slice 14 left both for later.
#include "../power_internal.h"
#include "korvid/core/format.h"

namespace kv {

OsPower* os_power_start(PowerWakeFn, void*, char* why, u32 cap) {
    format(why, cap, "not offered on Android");
    return nullptr;
}
void os_power_stop(OsPower*) {}
void os_power_want(OsPower*, bool, const char*, bool, const char*) {}
void os_power_state(OsPower*, AwakeState*) {}
u32  os_power_take(OsPower*, PowerNote*, u32) { return 0; }
void os_power_sleep_ok(OsPower*) {}

} // namespace kv
