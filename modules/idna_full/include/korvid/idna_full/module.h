// Korvid idna_full: the Unicode tables for every host name (README.md). Name it in a
// module's deps beside idna and idna_from_utf8 converts any name UTS 46 allows; there is
// nothing to call. A tool with no engine installs the tables itself, at its start:
//
//   idna_use(&k_idna_full);
#pragma once
#include "korvid/core/module.h"
#include "korvid/idna/idna.h"

namespace kv {

KV_MODULE_DECLARE(idna_full_module);

// The tables: the mapping, NFC, and the bidi and joining classes, at the Unicode version
// its `version` says.
extern const IdnaTables k_idna_full;

} // namespace kv
