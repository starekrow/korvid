// Korvid idna_small: the small Unicode table for host names (README.md). Name it in a
// module's deps beside idna and idna_from_utf8 converts names in Latin, Greek, Cyrillic,
// Chinese, Japanese and Korean, exactly as idna_full would, and refuses the rest by name;
// there is nothing to call. A tool with no engine installs the table itself, at its start:
//
//   idna_use(&k_idna_small);
#pragma once
#include "korvid/core/module.h"
#include "korvid/idna/idna.h"

namespace kv {

KV_MODULE_DECLARE(idna_small_module);

// The table: one list of ranges, at the Unicode version its `version` says.
extern const IdnaTables k_idna_small;

} // namespace kv
