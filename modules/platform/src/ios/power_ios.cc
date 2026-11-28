// Korvid platform, iOS: keep-awake is not offered yet (power.h).
// idleTimerDisabled is UIKit's, which is platform_hid's: engine slice 14 left it for later.
#include "../power_internal.h"
#include "korvid/core/format.h"

namespace kv {

OsPower* os_power_start(char* why, u32 cap) {
    format(why, cap, "not yet on iOS");
    return nullptr;
}
void os_power_stop(OsPower*) {}
void os_power_want(OsPower*, bool, const char*, bool, const char*) {}
void os_power_state(OsPower*, AwakeState*) {}

} // namespace kv
