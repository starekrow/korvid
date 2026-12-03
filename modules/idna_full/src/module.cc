// Korvid idna_full: UTS 46's mapping and the classes its rules read, over tables made by
// data/idna.lua, and the module that installs them (module.h).
#include "korvid/idna_full/module.h"
#include "korvid/idna/tables.h"
#include "korvid/core/log.h"
#include "korvid/core/utf8.h"
#include "nfc.h"
#include <string.h>

namespace kv {

namespace {

#include "idna_tables.inl"

template <class T, usize N> constexpr u32 length_of(const T (&)[N]) { return (u32)N; }

// The run `cp` is in: the last entry that starts at or before it.
u32 run_of(const u32* runs, u32 count, u32 cp) {
    u32 lo = 0, hi = count;
    while (hi - lo > 1) {
        u32 mid = (lo + hi) / 2;
        if ((runs[mid] & 0x1FFFFF) <= cp) lo = mid; else hi = mid;
    }
    return lo;
}

u32 pool_cps(const u16* p, u32 units, u32* to) {
    u32 n = 0;
    for (u32 i = 0; i < units; ++i) {
        u32 u = p[i];
        if (u - 0xD800 < 0x400) { u = 0x10000 + ((u - 0xD800) << 10) + (p[i + 1] - 0xDC00); ++i; }
        to[n++] = u;
    }
    return n;
}

i32 full_map(u32 cp, u32* to) {
    if (cp > 0x10FFFF) return kIdnaDisallowed;
    u32 i = run_of(k_idna_map, length_of(k_idna_map), cp);
    u32 entry = k_idna_map[i], first = entry & 0x1FFFFF, units = entry >> 24;
    switch ((entry >> 21) & 7) {
    case 0: return kIdnaValid;
    case 1: return kIdnaDisallowed;
    case 2: return kIdnaIgnored;
    case 3: { // as core's simple case folding has it
        u32 folded = utf8_fold_cp(cp);
        if (folded == cp) return kIdnaValid;
        to[0] = folded;
        return 1;
    }
    case 4: return (i32)nfc_decompose(cp, to);
    case 5: return (i32)pool_cps(k_idna_map_pool + k_idna_map_at[i], units, to);
    default: // 6: one code point each, counting up from the run's first
        pool_cps(k_idna_map_pool + k_idna_map_at[i], units, to);
        to[0] += cp - first;
        return 1;
    }
}

u32 full_classes(u32 cp) {
    if (cp > 0x10FFFF) return 0;
    return k_idna_props[run_of(k_idna_props, length_of(k_idna_props), cp)] >> 21;
}

constinit const IdnaFull k_full = {.map = full_map, .nfc = nfc, .classes = full_classes};

// Some of the mapping is "what core's folding gives": the two must be one Unicode's.
bool full_startup(Engine&, ModuleInstance&) {
    if (strcmp(utf8_fold_version(), k_idna_version) != 0) {
        KV_ERROR("idna_full", "the tables are Unicode %s and core's case folding %s: run modules/idna_full/data/idna.lua", k_idna_version, utf8_fold_version());
        return false;
    }
    idna_use(&k_idna_full);
    return true;
}

} // namespace

constinit const IdnaTables k_idna_full = {.name = "full", .version = k_idna_version, .rank = 2, .full = &k_full};

KV_MODULE_DEFINE(idna_full_module) = {.name = "idna_full", .startup = full_startup};

} // namespace kv
