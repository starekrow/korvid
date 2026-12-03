# idna

A host name as people write it (`bücher.example`), as the name DNS has
(`xn--bcher-kva.example`), and back. DNS, a certificate and an HTTP `Host` header all hold
the ASCII form, and every OS's own conversion differs (under the 2003 rules `faß.de` is
`fass.de`; under today's it is `xn--fa-hia.de`, another host), so the rules are the
engine's own: a name means one host on every platform.

## How it works

Two steps: Unicode's mapping and checks (UTS 46, nontransitional), then Punycode (RFC
3492) for each label that is not ASCII. This module holds the rules and Punycode, and no
Unicode table. What the rules need to know about each code point is data, and a program
links the data it wants beside this module, or none
([Net Slice 1](../../docs/PRDs/Net-Slice-1-PRD.md#idna-the-tables-are-the-programs-choice-n11)):

| the program links | a name that is not ASCII |
|---|---|
| `idna` | refused: `Err::NotSupported`, and one log line naming the modules to add |
| `idna`, `idna_small` | Latin, Greek, Cyrillic, Chinese, Japanese and Korean converted; the rest refused |
| `idna`, `idna_full` | every name, as UTS 46 has it |

An ASCII name with no `xn--` label never touches a table: it is lower-cased and held to
the STD3 rules (letters, digits, hyphens), the hyphen rules and DNS's lengths.

**Built so far:** Punycode, the ASCII path, and the refusal of everything else. The two
table modules, and with them the rules for names beyond ASCII, are not built yet
(net slice 1, milestone 5).

## Using it

**Turn a name someone typed into the name to look up:**

```cpp
#include "korvid/idna/idna.h"

LocalPath host;
const char* why = nullptr;
i32 err = 0;
if (!idna_to_ascii(typed, host, &why, &err)) {
    KV_WARN("lobby", "'%s' is not a host name: %s", typed, why);   // label 2 ("b c"): a character that is not ...
    return false;
}
net_lookup_now(host.c_str(), 443, &found, 5.0);
```

**Show a name to a person:** `idna_to_unicode(host.c_str(), shown)`. It never fails: a
label it cannot decode and check stays as it is.

## Quick reference

Header `korvid/idna/idna.h`:

| name | kind | what |
|---|---|---|
| `idna_to_ascii(name, out, &why, &err)` | function | the name DNS has; false with `Err::Invalid` (a rule broken, `why` saying which label and rule) or `Err::NotSupported` (beyond the tables linked) |
| `idna_to_unicode(name, out)` | function | the other way, for showing; never fails |
| `kIdnaMaxName` | constant | 1,024: bytes of a name `idna_to_ascii` will look at |
| `punycode_encode(cps, count, out, cap, &len)`, `punycode_decode(text, len, out, cap, &count)` | functions | RFC 3492 on one label, code points in and out, without `xn--` |
| `IdnaTables`, `idna_use(tables)`, `idna_tables()` | record, functions | a table module's record (`name`, `version`, `rank`), installing it, and which is in use: `"none"`, `"small"`, `"full"` |

The module registers nothing with the engine.

## Behaviour worth knowing

- **One dot at the end is kept.** `example.com.` is a name with the root's dot, and comes
  back with it. An empty label anywhere else is refused.
- **`why` is the calling thread's.** It is static text or a buffer that lasts until the
  thread's next conversion, as `os_error_text`'s is. Copy it to keep it.
- **`xn--a` is Punycode.** It stands for U+0080, which no name may hold: refusing it is
  the tables' job. With no tables an `xn--` label that decodes is `Err::NotSupported`, and
  one that does not decode is `Err::Invalid`.
- **Punycode keeps the case of ASCII letters.** `punycode_encode` writes them as given;
  lower-casing is `idna_to_ascii`'s.
- **A label that starts with a hyphen and has no other is not Punycode here** (`-abc`):
  the RFC's reading. Some decoders take it.

## Not in this module

- **The Unicode tables**: `idna_small` and `idna_full`, not built yet.
- **The lookup**: [platform](../platform/README.md)'s `net_lookup_now`, which takes the
  ASCII name this module makes and refuses any other.
- **Look-alike names** (a Cyrillic `а` in a Latin word). Not refused: that is a policy for
  whoever shows a name to a person and asks them to trust it.
- **Normalization for paths.** A path that differs only in normalization is another path.

## Seen in

Nothing in the engine calls it yet. The `net` module will, for every name it is given
(net slice 2).

## See also

- [docs/design/net.md](../../docs/design/net.md#international-names-idna): why the rules
  are the engine's own, and where the ASCII form is used.
- [platform](../platform/README.md): addresses, sockets and the lookup.
- [core](../core/README.md): `utf8.h`, the engine's one text encoding and its case folding.
