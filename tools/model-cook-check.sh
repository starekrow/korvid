#!/usr/bin/env bash
# The model cook's determinism (3D slice 2, TM2): goldberg cooks the glTF sample models
# (tools/viewer3/assets/samples) into a fresh tree, twice, on one thread and on every core;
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
samples=tools/viewer3/assets/samples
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
    line=$(build/$host-dev/bin/goldberg$exe "${args[@]}" cook --root samples=$samples --out "$out" --state "$tmp/state$t" 2>&1 | grep '^goldberg: samples:')
    echo "$line"
    case "$line" in *" 0 failed"*) ;; *) failed=1 ;; esac
    hashes "$out" > "$tmp/h$t"
done
if ! diff -q "$tmp/h1" "$tmp/h0" >/dev/null; then echo "model-cook-check: one thread and every core cook different bytes"; diff "$tmp/h1" "$tmp/h0" | head; failed=1; fi
if [ "${1:-}" = "--update" ]; then cp "$tmp/h1" "$want"; echo "model-cook-check: wrote $want ($(wc -l < "$want") files)"; exit $failed; fi
if diff -q "$want" "$tmp/h1" >/dev/null; then echo "model-cook-check: $(wc -l < "$want") files, the same bytes as Linux's"
else echo "model-cook-check: the cook's bytes differ from $want:"; diff "$want" "$tmp/h1" | head -20; failed=1; fi
[ $failed -eq 0 ] && echo "model-cook-check: ok" || { echo "model-cook-check: failed" >&2; exit 1; }
