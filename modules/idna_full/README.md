# idna_full

The Unicode tables for host names in any script. [idna](../idna/README.md) holds the rules
for turning a name as people write it into the name DNS has; this module holds everything
those rules need to know about each code point, so that with it linked `idna_from_utf8`
converts every name UTS 46 allows: Arabic, Hebrew, the Indic scripts, Thai, names typed
with their accents apart, full-width letters.

It costs about 66 KB in a ship build. A program whose names are Latin, Greek, Cyrillic,
Chinese, Japanese or Korean can link [idna_small](../idna_small/README.md) for 3.5 KB
instead, and one that only talks to `api.example.com` needs neither.

## How it works

Three kinds of data, all made by `data/idna.lua` from Unicode 16.0.0's own files, which are
checked in beside the script:

- **The mapping** (`IdnaMappingTable.txt`): for every code point, whether a name may hold
  it, whether it is dropped, or what it becomes. Capitals become small letters, full-width
  forms their plain ones, `。` a dot.
- **NFC** (`UnicodeData.txt`, `DerivedNormalizationProps.txt`): Unicode's Normalization
  Form C, so `e` followed by a combining acute accent is the same name as `é`. It is in
  `src/nfc.cc` and is private: nothing else in the engine normalizes.
- **Classes** (`UnicodeData.txt`, `DerivedJoiningType.txt`): which direction a character
  runs and how it joins its neighbours, for the bidi rule and the two zero width joiners.

The tables are runs searched by halving, 63,306 bytes together:

| table | bytes | what |
|---|---|---|
| mapping | 28,214 | 3,860 runs and a pool of what they map to |
| NFC | 28,876 | 2,081 decompositions, 961 compositions, combining classes |
| classes | 6,216 | 1,554 runs, only for code points a name may hold |

Two things keep the mapping small. A run of code points that UTS 46 treats exactly as
core's simple case folding does (every cased alphabet) is one entry that asks
`utf8_fold_cp`, which the program has already. And a code point UTS 46 maps to its own
canonical decomposition (the thousand CJK compatibility ideographs) is an entry that asks
the NFC table, so those are stored once.

## Using it

**In a program with an engine**, name it in the module's deps beside `idna`:

```lua
module "mygame" {
  deps = { "core", "idna", "idna_full" },
}
```

Its startup installs the tables. There is nothing to call.

**In a tool with no engine**, install them at the start:

```cpp
#include "korvid/idna_full/module.h"

idna_use(&k_idna_full);
```

**Make the tables again** when the Unicode files are replaced by a newer version's (all of
them, and core's `CaseFolding.txt`, together):

```bash
kormake exec modules/idna_full/data/idna.lua
```

The script refuses files of different versions, writes this module's two tables and
idna_small's list, and prints their sizes.

## Quick reference

Header `korvid/idna_full/module.h`:

| name | kind | what |
|---|---|---|
| `idna_full_module` | module | installs the tables at startup; fails startup if core's case folding is another Unicode version's |
| `k_idna_full` | `IdnaTables` | the tables, rank 2, for `idna_use` in a tool with no engine |

## Behaviour worth knowing

- **With idna_small linked too, these are the ones in use**, whichever starts first.
- **The tables and core's case folding must be one Unicode version.** Part of the mapping
  is "what folding gives". The script checks it when it makes the tables, the module when
  it starts, and the tests against the data files.
- **A lookup is a search by halving**, a dozen steps. A name is converted once a
  connection, so nothing here is a two-stage table or tuned.
- **NFC has no quick check.** It decomposes, orders and composes every time.

## Not in this module

- **The rules**: [idna](../idna/README.md). This module has no call of its own.
- **Normalization for paths or text.** NFC is here for names and is not a public header.
  A path that differs only in normalization is another path.
- **Transitional processing** (ß as `ss`). The rules are nontransitional, as every current
  browser is.

## Seen in

No program in the repository links it yet: the `net` module's users will choose (net
slice 2). Its tests are where it runs today. `idna_full_tests` reads the two Unicode test files beside the script, every line:
`NormalizationTest.txt` for NFC (and every code point the file does not list, which NFC
must leave alone), and `IdnaTestV2.txt` for names, twice, the second time with idna_small
linked as well. A fuzz loop runs when `KV_FUZZ_SECONDS` is set.

## See also

- [idna](../idna/README.md): the rules and the calls.
- [idna_small](../idna_small/README.md): the 3.5 KB choice.
- [UTS 46](https://www.unicode.org/reports/tr46/) and
  [UAX 15](https://www.unicode.org/reports/tr15/): what the tables are for.
