// Korvid idna_small: the list, and the module that installs it (module.h).
#include "korvid/idna_small/module.h"
#include "korvid/core/log.h"
#include "korvid/core/utf8.h"
#include <string.h>

namespace kv {

namespace {

#include "idna_small.inl"

// The list promises what core's folding gives: the two must be one Unicode's.
bool small_startup(Engine&, ModuleInstance&) {
    if (strcmp(utf8_fold_version(), k_idna_small_version) != 0) {
        KV_ERROR("idna_small", "the list is Unicode %s and core's case folding %s: run modules/idna_full/data/idna.lua", k_idna_small_version, utf8_fold_version());
        return false;
    }
    idna_use(&k_idna_small);
    return true;
}

} // namespace

constinit const IdnaTables k_idna_small = {
    .name = "small", .version = k_idna_small_version, .rank = 1,
    .simple = k_idna_small_ranges, .simple_count = (u32)(sizeof k_idna_small_ranges / sizeof k_idna_small_ranges[0]),
};

KV_MODULE_DEFINE(idna_small_module) = {.name = "idna_small", .startup = small_startup};

} // namespace kv
