// Korvid platform, Android: keep-awake is not offered yet (power.h).
// A wake lock wants the permission in the manifest, and the display's flag the activity's
// window, which is platform_hid's: engine slice 14 left both for later.
#include "../power_internal.h"
#include "korvid/core/format.h"

namespace kv {

OsPower* os_power_start(char* why, u32 cap) {
    format(why, cap, "not yet on Android");
    return nullptr;
}
void os_power_stop(OsPower*) {}
void os_power_want(OsPower*, bool, const char*, bool, const char*) {}
void os_power_state(OsPower*, AwakeState*) {}

} // namespace kv
