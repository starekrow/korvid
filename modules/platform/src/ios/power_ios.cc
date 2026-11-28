// Korvid platform, iOS: keep-awake and the machine's sleep are not offered yet (power.h): the app's
// lifecycle (going to the background) is what a program hears of sleep here.
// idleTimerDisabled is UIKit's, which is platform_hid's: engine slice 14 left it for later.
#include "../power_internal.h"
#include "korvid/core/format.h"

namespace kv {

OsPower* os_power_start(PowerWakeFn, void*, char* why, u32 cap) {
    format(why, cap, "not offered on iOS");
    return nullptr;
}
void os_power_stop(OsPower*) {}
void os_power_want(OsPower*, bool, const char*, bool, const char*) {}
void os_power_state(OsPower*, AwakeState*) {}
u32  os_power_take(OsPower*, PowerNote*, u32) { return 0; }
void os_power_sleep_ok(OsPower*) {}

} // namespace kv
