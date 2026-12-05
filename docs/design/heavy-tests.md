# Heavy tests: the backlog

Nov 28, 2026 · @starekrow · a running list

The tests too slow, too large or too dependent on one machine to run in `kormake test`, and
what each is owed. `kormake test` stays fast enough to run after every change. What it cannot
cover is written here, so the gap is known and not forgotten. Add a row when a PRD settles for
less than it asked; strike it out with the date it ran, and where its result was recorded.

**Principles:** [5. Fail loudly, with names](../principles.md#5-fail-loudly-with-names): a
decoder that reads a stranger's bytes is where a silent failure costs most.

## How the fuzzers run

Fuzzing is a heavy test, never part of `kormake test` (engine slice 16, Decided 4). Each of the
engine's fuzzers is a mutation loop in its module's test binary: a few small files, each with
one to six bytes set, flipped, inserted or cut, decoded again and again. Every refusal must
come with a reason. The regular suite runs each module's hand-made bad inputs instead: each
cap, each check, a file cut in each of its parts.

A loop runs only when `KV_FUZZ_SECONDS=N` is set, for N seconds, with its seed taken from the
clock and printed at the start, so a failure can be run again with `KV_FUZZ_SEED`. A slice's
checks run each loop it touches for 60 seconds under `--sanitize address,undefined`.

The loops: `image_tests` (JPEG, PNG, BMP), `xml_tests` and `platform_tests` (D-Bus, a zip
mount). Run one
for a minute under the sanitizers from its build directory:

```
kormake test --sanitize address,undefined
KV_FUZZ_SECONDS=60 build/linux-debug+address+undefined/bin/image_tests
```

There is no libFuzzer target: it needs clang, and the Linux toolchain builds with gcc.
Coverage-guided fuzzing would find what a mutation loop's few seeds never reach.

## The backlog

| what | owed | from | why it is not in `kormake test` |
|---|---|---|---|
| Every fuzz loop for a minute | each loop a slice touches, 60 seconds, `address,undefined`. Last run Nov 28, 2026 (engine slice 16 M2 and M4): JPEG, PNG, BMP, XML, D-Bus, a zip mount clean | engine slice 16, Decided 4 | random by design: a regular run is the same run each time |
| The HTTP response fuzzer for hours | `KV_FUZZ_SECONDS=3600 http_tests` under `address,undefined`; a minute clean Dec 5, 2026 (net slice 4 M1) | net slice 4, H20 | time |
| BMP decoder fuzzed for hours | hours under `address,undefined`; then a libFuzzer run | KR51, engine slice 16 | time |
| PNG decoder fuzzed for hours | as BMP | engine slice 16 | time; PNG had no fuzzer before slice 16 |
| JPEG decoder fuzzed for hours | as BMP | KR25, engine slice 11 | time |
| A zip mount fuzzed from the archive's bytes, for hours | under `address,undefined` and, mount and read together, `thread` | KR58, engine slice 16 | time |
| Blackwing's skin corpus through BMP and the zip mount | every `.wsz` decoded and mounted, against the reference hashes | KR51, KR58 | the corpus is Blackwing's, and large; run from Blackwing's checkout |
| A libFuzzer target per decoder | `-fsanitize=fuzzer` builds of the same entry points | engine slice 16, Decided 4 | needs a clang toolchain on Linux |
| XML and D-Bus fuzzers for hours | as BMP | engine slices before 16 | time |
| The net soak | `KV_FUZZ_SECONDS=600 net_tests` under `thread` and `address,undefined` after net slice 2's milestones 5 and 7 (milestone 5's: Dec 3, 2026, clean under both, recorded in the slice's PRD); for hours before the TLS slice | net slice 2, N20 | random by design, and minutes long |

## See also

- [Engine slice 16](../PRDs/Engine-Slice-16-PRD.md): where the minute's runs and most of
  these rows came from.
- [kormake's README](../../tools/kormake/README.md): `--sanitize` and the build directories it
  makes.
