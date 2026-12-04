# idna_small

A small Unicode table for host names: with it linked beside [idna](../idna/README.md),
`idna_from_utf8` converts names in Latin (with its accented letters), Greek, Cyrillic,
Chinese, Japanese and Korean, for about 3.5 KB in a ship build where
[idna_full](../idna_full/README.md) is 66 KB.

What it converts, it converts exactly as the full tables would. Every other name it
refuses, saying which code point needs `idna_full`. It never guesses.

## How it works

The table is one list: the 145,005 code points for which UTS 46's whole answer is "what
core's simple case folding gives". For a label made only of those, folding each code point
and writing the result as Punycode *is* the full rules' answer: there is nothing to map
that folding does not, nothing normalization could change, no right-to-left character to
bring the bidi rule in, and no combining mark or joiner to check.

A code point is in the list only if all of this holds, which `modules/idna_full/data/idna.lua`
checks for every one when it makes the list:

- UTS 46 leaves it alone, or maps it to exactly what `utf8_fold_cp` gives.
- The result is valid in a name, and folding it again gives itself.
- The result can neither change nor combine under NFC (quick check Yes, combining class 0).
- The result is not a combining mark, not a zero width joiner, and not right-to-left.

So an approximation's mistake cannot happen here. Lower-casing a name and writing it as
Punycode gives a *different host* for `ｆaß.de` typed with a full-width `ｆ`, or for `é` typed
as `e` and an accent: the lookup, and the certificate check, would be for a name that is
not the one the full rules give. This module refuses those instead.

## Using it

**In a program with an engine**, name it in the module's deps beside `idna`:

```lua
module "mygame" {
  deps = { "core", "idna", "idna_small" },
}
```

**In a tool with no engine:** `idna_use(&k_idna_small);` at its start.

**Tell a name that is wrong from one this table cannot answer** by the error:

```cpp
if (!idna_from_utf8(typed, host, &why, &err)) {
    if (err == Err::NotSupported) { /* a real name, perhaps: this build cannot say. why: label 1 ("אב"): U+05D0 needs idna_full */ }
    else                          { /* Err::Invalid: no name with any tables */ }
}
```

## Quick reference

Header `korvid/idna_small/module.h`:

| name | kind | what |
|---|---|---|
| `idna_small_module` | module | installs the table at startup; fails startup if core's case folding is another Unicode version's |
| `k_idna_small` | `IdnaTables` | the table, rank 1, for `idna_use` in a tool with no engine |

## Behaviour worth knowing

- **What it refuses**, as `Err::NotSupported`:
  - Arabic and Hebrew, for the bidi rule.
  - Any word with a combining mark. That is most words in the Indic scripts, and Thai
    words with a vowel sign above or below or a tone mark (`ที่`); a Thai word of plain
    letters converts (`ไทย`).
  - A name typed in decomposed form, as one copied from a macOS file name can be.
  - What the full rules would map: full-width letters, ligatures, `。` for a dot.
  - Final sigma, `ς`. Folding makes it `σ` and UTS 46 keeps it, so the list leaves it out.
- **`ß` converts**, and stays `ß`: `faß.de` is `xn--fa-hia.de`.
- **Nothing is called wrong while a code point outside the list is in the label.** The
  full tables might map it to ASCII or drop it, and then the label is another label. So
  `Err::Invalid` from this table is always the full tables' answer too.
- **The first refusal is logged once**, naming `idna_full`.
- **With idna_full linked too, the full tables are in use.**
- **On Unicode's own test file** it converts 141 of the 598 names beyond ASCII that the
  file takes. That file is made of hard cases (bidi, joiners, marks); it says the list is
  exact there, not how many real names it covers.

## Not in this module

- **The rules**: [idna](../idna/README.md).
- **Every other script**: [idna_full](../idna_full/README.md).

## Seen in

No program in the repository links it yet: the `net` module's users will choose (net
slice 2). Its tests are where it runs today. `idna_small_tests` links idna_full as well and holds every answer to it: each line of
`IdnaTestV2.txt`, every code point alone as a label, and a fuzz loop when
`KV_FUZZ_SECONDS` is set. An answer is right if it is the full tables' name, or a
refusal as beyond the table, or a refusal the full tables make too.

## See also

- [idna](../idna/README.md): the rules and the calls.
- [idna_full](../idna_full/README.md): every name, and the script that makes this list.
