// Korvid idna: what a table module gives the rules (idna.h, IdnaTables). A program reads
// none of this: idna_small and idna_full fill it in, and idna's rules ask it.
#pragma once
#include "korvid/core/types.h"

namespace kv {

// The most code points UTS 46 maps one to (U+FDFA, to 18).
constexpr u32 kIdnaMapMax = 18;

// What IdnaFull::map says of a code point that is not mapped; else it is how many code
// points it wrote, 1 to kIdnaMapMax.
constexpr i32 kIdnaValid      = 0;  // itself (a deviation too: the rules are nontransitional)
constexpr i32 kIdnaIgnored    = -1; // dropped from the name
constexpr i32 kIdnaDisallowed = -2; // no name may hold it

// A code point's classes, as IdnaFull::classes packs them. They are zero for a code point
// no name may hold: the rules refuse it before they ask.
constexpr u32 kIdnaBidiMask   = 0xF;      // an IdnaBidi
constexpr u32 kIdnaJoinShift  = 4;        // then three bits, an IdnaJoin
constexpr u32 kIdnaJoinMask   = 0x7;
constexpr u32 kIdnaMark       = 1u << 7;  // General_Category Mark
constexpr u32 kIdnaVirama     = 1u << 8;  // combining class 9
enum IdnaBidi : u32 { kBidiL, kBidiR, kBidiAL, kBidiAN, kBidiEN, kBidiES, kBidiCS, kBidiET, kBidiON, kBidiBN, kBidiNSM, kBidiOther };
enum IdnaJoin : u32 { kJoinNone, kJoinL, kJoinR, kJoinD, kJoinT };

// The full tables' answers.
struct IdnaFull {
    // UTS 46's mapping of `cp`: kIdnaValid, kIdnaIgnored, kIdnaDisallowed, or the count of
    // code points written to `to`, which has room for kIdnaMapMax.
    i32 (*map)(u32 cp, u32* to) = nullptr;
    // `count` code points in NFC, in `out`, which has room for `cap`. The count written, or
    // ~0u if the decomposed form on the way there is more than `cap`.
    u32 (*nfc)(const u32* in, u32 count, u32* out, u32 cap) = nullptr;
    u32 (*classes)(u32 cp) = nullptr;
};

} // namespace kv
