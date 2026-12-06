#!/usr/bin/env bash
# The model cook's determinism (3D slice 2, TM2): goldberg cooks the glTF sample models
# (examples/samples3/assets) into a fresh tree, twice, on one thread and on every core;
# both must be byte for byte what Linux made (cooked.sha256 beside the samples), on every
# platform. Every .mok and .ktex is read back by the cook itself (src/model_cook.cc). The
# helmet is fetched first if it is not there (its script, by hash). Builds what it runs.
#
#   tools/model-cook-check.sh            check
#   tools/model-cook-check.sh --update   write cooked.sha256 from this machine's cook (Linux's is the reference)
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 2
case "$(uname -s)" in Darwin) host=macos ;; MINGW*|MSYS*|CYGWIN*) host=windows ;; *) host=linux ;; esac
exe=; [ $host = windows ] && exe=.exe
samples=examples/samples3/assets
want=$samples/cooked.sha256
(cd tools/goldberg && kormake dev >/dev/null 2>&1) || { echo "model-cook-check: goldberg does not build" >&2; exit 2; }
"$samples/fetch-scifihelmet.sh" >/dev/null || { echo "model-cook-check: the helmet would not fetch" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
hashes() { (cd "$1" && find . -type f ! -name .goldberg | LC_ALL=C sort | while read -r f; do sha256sum "$f" | sed 's/^\([0-9a-f]*\) .*/\1/' | tr -d '\n'; echo "  $f"; done); }
failed=0
for t in 1 0; do
    out=$tmp/cook$t
    args=(); [ $t = 1 ] && args=(--threads 1)
    line=$(build/$host-dev/bin/goldberg$exe ${args[@]+"${args[@]}"} cook --root samples3=$samples --out "$out" --state "$tmp/state$t" 2>&1 | grep "^goldberg: samples3:")
    echo "$line"
    case "$line" in *" 0 failed"*) ;; *) failed=1 ;; esac
    hashes "$out" > "$tmp/h$t"
done
if ! diff -q "$tmp/h1" "$tmp/h0" >/dev/null; then echo "model-cook-check: one thread and every core cook different bytes"; diff "$tmp/h1" "$tmp/h0" | head; failed=1; fi
if [ "${1:-}" = "--update" ]; then cp "$tmp/h1" "$want"; echo "model-cook-check: wrote $want ($(wc -l < "$want") files)"; exit $failed; fi
if diff -q "$want" "$tmp/h1" >/dev/null; then echo "model-cook-check: $(wc -l < "$want") files, the same bytes as Linux's"
else echo "model-cook-check: the cook's bytes differ from $want:"; diff "$want" "$tmp/h1" | head -20; failed=1; fi
# The blend converter, where Blender is (BLENDER, or blender on PATH): a .blend made by script
# (tools/goldberg/tests/blend) cooks twice to the same bytes. Blender's own output may differ by
# version, so it is held to itself, not to a pinned hash.
if command -v "${BLENDER:-blender}" >/dev/null 2>&1; then
    for t in a b; do
        build/$host-dev/bin/goldberg$exe cook --root blend=tools/goldberg/tests/blend --out "$tmp/blend$t" --state "$tmp/bstate$t" 2>&1 | grep '^goldberg: blend:'
        hashes "$tmp/blend$t" > "$tmp/bh$t"
    done
    if diff -q "$tmp/bha" "$tmp/bhb" >/dev/null && [ -s "$tmp/bha" ]; then echo "model-cook-check: the .blend cooks to the same bytes twice ($(wc -l < "$tmp/bha") files)"
    else echo "model-cook-check: the .blend cooked differently, or not at all"; failed=1; fi
else
    echo "model-cook-check: no Blender (BLENDER or blender on PATH): the blend converter not checked"
fi
[ $failed -eq 0 ] && echo "model-cook-check: ok" || { echo "model-cook-check: failed" >&2; exit 1; }
