// Korvid idna: a host name as people write it (`bücher.example`), as the name DNS has
// (`xn--bcher-kva.example`), and back.
//
// DNS, a certificate and an HTTP Host header all hold the ASCII form. Getting there is
// Unicode's mapping and checks (UTS 46, nontransitional: ß and ς stay themselves, as every
// current browser has it) and then Punycode (RFC 3492). Every OS has its own answer and no
// two agree, so the rules are written once, here: a name means one host on every platform
// (docs/design/net.md, International names).
//
// This module is the rules. What they need to know about each code point is data, and the
// data is the program's choice (net slice 1, N11):
//
//   links idna alone       an ASCII name is checked and lower-cased; any other is refused,
//                          Err::NotSupported, and the log says which module to add
//   and idna_small         Latin, Greek, Cyrillic, Chinese, Japanese, Korean
//   and idna_full          every name, as UTS 46 has it
//
// Nothing here touches a network, and nothing allocates but the PathBuf handed in.
// modules/idna/README.md has the whole picture.
#pragma once
#include "korvid/core/path.h"

namespace kv {

// ---- Names -------------------------------------------------------------------------------
// The name DNS has for `name` (UTF-8), in `out`: each label mapped, checked and, where it
// is not ASCII, written as `xn--` and its Punycode. The rules are UTS 46's with the STD3
// ASCII rules (letters, digits and hyphens), no hyphen at a label's start or end or in
// both its third and fourth places, and DNS's lengths: 63 bytes a label, 253 a name. One
// dot at the end, the root's, is kept. An ASCII name with no `xn--` label takes a short
// path: lower-cased and checked, no table touched.
//
// False with `out` empty and:
//   *err Err::Invalid       the name breaks a rule. *why says which label and which rule,
//                           in words for a log: `label 2 ("xn--a"): not valid Punycode`
//   *err Err::NotSupported  the name is beyond the tables this program links. *why names
//                           what would be needed; the first such refusal is also logged
// *why is static text or the calling thread's buffer, good until its next call here, as
// os_error_text's is. A name past kIdnaMaxName bytes is refused before any work.
bool idna_to_ascii(const char* name, PathBuf& out, const char** why = nullptr, i32* err = nullptr);
// The other way, for showing a person: each `xn--` label that decodes and passes the checks
// becomes what it stands for, and every other label stays as it is (lower-cased, where the
// label is ASCII; a label beyond ASCII is not mapped). The bidi rule is the whole name's:
// beside a right-to-left label, one that breaks it stays `xn--`. Never fails: a name it can
// do nothing with comes back as it came.
void idna_to_unicode(const char* name, PathBuf& out);

// The longest name, in bytes of UTF-8, idna_to_ascii will look at.
constexpr u32 kIdnaMaxName = 1024;

// ---- Punycode (RFC 3492) -----------------------------------------------------------------
// One label's code points as Punycode, without the `xn--` in front: the code points below
// U+0080 as they are (their case kept), a hyphen if there were any, then the rest as
// digits, lower case. NUL-ended, *len its length. False if it does not fit in `cap`, or a
// code point is a surrogate or past U+10FFFF. Public because a tool may want them: the
// calls above are what a program uses.
bool punycode_encode(const u32* cps, u32 count, char* out, u32 cap, u32* len = nullptr);
// The code points `len` bytes of Punycode stand for (no `xn--` in front). False if it is
// not Punycode (a byte that is not ASCII, a digit that is none, a number that overflows, a
// code point that is a surrogate or past U+10FFFF), or there are more than `cap` of them.
bool punycode_decode(const char* text, u32 len, u32* out, u32 cap, u32* count);

// ---- The tables --------------------------------------------------------------------------
// What a table module gives the rules: idna_small's k_idna_small, idna_full's k_idna_full.
// A program with an engine names the module in its deps and does nothing more (each is an
// engine module whose startup installs its record). A tool with no engine installs one at
// its start: idna_use(&k_idna_full).
struct IdnaFull; // korvid/idna/tables.h: the table modules' business
struct IdnaTables {
    const char* name    = "none"; // "small", "full"
    const char* version = "";     // the Unicode version the tables were made from: "16.0.0"
    u8          rank    = 0;      // the larger wins when two are installed: small 1, full 2
    // idna_small's: the code points from U+0080 up that a label can hold with nothing more
    // than core's case folding, as sorted ranges (first | ((how many - 1) << 21)).
    const u32*  simple       = nullptr;
    u32         simple_count = 0;
    // idna_full's: the mapping, NFC and the classes the bidi and joiner rules read.
    const IdnaFull* full = nullptr;
};
// Installs `tables`, unless tables of a higher rank are in use already: with both linked,
// the full ones win whatever the order. Null: none again (a test's). Not for a thread
// that races a conversion: at startup.
void idna_use(const IdnaTables* tables);
// Which are in use: "none", "small" or "full". For a log and the CLI.
const char* idna_tables();

} // namespace kv
