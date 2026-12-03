// Korvid idna_full: Unicode's Normalization Form C, for names (nfc.cc). Private to this
// module: nothing else in the engine normalizes, and a path that differs only in
// normalization is another path (core utf8.h).
#pragma once
#include "korvid/core/types.h"

namespace kv {

// `count` code points in NFC, in `out` (room for `cap`, and not `in`). The count written,
// or ~0u if the decomposed form on the way there is more than `cap`; four times `count`
// is always enough.
u32 nfc(const u32* in, u32 count, u32* out, u32 cap);
// A code point's full canonical decomposition in `to` (room for 4): the count, or 0 if it
// has none.
u32 nfc_decompose(u32 cp, u32* to);

} // namespace kv
