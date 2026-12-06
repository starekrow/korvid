#!/usr/bin/env bash
# The render gate (docs/PRDs/Engine-Slice-9-PRD.md, R9 and R10): what must hold on a
# backend's own machine before and after each milestone of the render core's extraction.
# Nothing here knows which milestone it is: it builds, draws, and compares.
#
#   tools/render-gate.sh linux   [vulkan]     Linux, renderer-vulkan
#   tools/render-gate.sh macos   [metal]      macOS, renderer-metal
#   tools/render-gate.sh windows [d3d12]      Windows under Git Bash; the backend is whichever
#                                             kormake.lua binds, named here for the references
#   tools/render-gate.sh linux cpu            renderer-cpu (and windows cpu): the same steps under
#                                             --renderer cpu, the gallery headless and exact against
#                                             references/cpu and within tolerance of Vulkan's,
#                                             arcfire's replay, the fast objects' check
#                                             (docs/PRDs/CPU-Renderer-PRD.md, SR19)
#   tools/render-gate.sh <platform> <backend> --baseline
#       the same, at the commit before the slice (git checkout main): keeps the shaders'
#       hashes and the bench numbers under build/render-gate/<platform>-<backend>/ for the
#       later runs to be read against, and, where the backend has no committed gallery
#       references yet (d3d12), prints the command that makes them.
#
# Exit status 0: every check passed. The bench numbers are printed, not judged: read them
# against the baseline's (bench.txt beside the hashes), a few runs each.
set -u
cd "$(dirname "$0")/.."

platform=${1:?platform: linux, macos or windows}
case $platform in
    linux)   backend=${2:-vulkan}; exe= ;;
    macos)   backend=${2:-metal};  exe= ;;
    windows) backend=${2:-d3d12};  exe=.exe ;;
    *) echo "render-gate: unknown platform '$platform'"; exit 2 ;;
esac
baseline=0
for a in "$@"; do [ "$a" = "--baseline" ] && baseline=1; done
# The CPU renderer shares the build with the platform's GPU backend: every run below asks for it.
cpu=0; rflag=
[ "$backend" = cpu ] && { cpu=1; rflag="--renderer cpu"; }
# A debug run under the backend's validation. Vulkan's and D3D12's debug builds turn theirs
# on themselves; Metal's is the environment's (MTL_DEBUG_LAYER), so on macOS it is set here,
# for these runs only: the bench below runs the dev build without it, as the baseline did.
validated() { if [ "$platform" = macos ]; then MTL_DEBUG_LAYER=1 "$@"; else "$@"; fi; }

kormake=tools/kormake/bin/$platform/kormake$exe
dev=build/$platform-dev/bin
debug=build/$platform-debug/bin
keep=build/render-gate/$platform-$backend
out=$keep/run
refs=examples/gallery/references/$backend
mkdir -p "$out"
# The run directory as the executables read a path: native on Windows (C:/...; Git Bash's
# /c/... means nothing to them), the same path elsewhere. Redirects are the shell's and take either.
native_out=$(cd "$out" && { pwd -W 2>/dev/null || pwd; })
native_root=$({ pwd -W 2>/dev/null || pwd; }) # the repository, likewise
rm -f "$out"/*.ppm "$out"/*.log

failed=0
step() { printf '\n== %s\n' "$*"; }
fail() { printf 'FAIL %s\n' "$*"; failed=$((failed + 1)); }
pass() { printf 'ok   %s\n' "$*"; }
# By name in byte order: the glob's order follows the locale, and a baseline taken under
# another one must still compare.
# A .dxil.zip (slang's output for D3D12) is summed by its .dxil entries alone, in name order:
# the zip's entry dates and the .slang-module beside the code (which records its sources'
# times) change at every compile of the same source, so the whole file never matched a
# baseline past the next rebuild (Dec 4, 2026: main's nine shaders compiled again gave nine
# other files, with every .dxil the same). Every other file is summed whole.
dxil_sum() { echo "$(unzip -Z1 "$1" | grep '\.dxil$' | LC_ALL=C sort | while read -r e; do unzip -p "$1" "$e"; done | cksum | awk '{print $1, $2}') $1"; }
sums() { (cd "$1" && for f in *; do [ -f "$f" ] || continue; case $f in *.dxil.zip) dxil_sum "$f" ;; *) cksum "$f" ;; esac; done) | LC_ALL=C sort -k3; }

step "build: debug, dev, ship"
for config in debug dev ship; do
    if "$kormake" $config >"$out/build-$config.log" 2>&1; then pass "$platform-$config"
    else fail "$platform-$config does not build (see $out/build-$config.log)"; tail -20 "$out/build-$config.log"; fi
done
[ $failed -ne 0 ] && { echo; echo "render-gate: the build failed; nothing else was run"; exit 1; }

step "tests (dev)"
if "$kormake" test dev >"$out/test.log" 2>&1; then pass "kormake test dev"
else fail "kormake test dev (see $out/test.log)"; tail -20 "$out/test.log"; fi

if [ $cpu -eq 1 ]; then
step "the fast objects share no inline function with the rest (tools/check-fast-objects.sh)"
if sh tools/check-fast-objects.sh "build/$platform-dev" >"$out/fast.log" 2>&1; then pass "$(tail -1 "$out/fast.log")"
else fail "fast objects"; cat "$out/fast.log"; fi
else
step "shaders: unchanged"
# The sources against main, which holds on any machine; the compiled files against the
# baseline taken on this one.
# A shader added since main (the UI primitive's, Krome slice 1) is new, not a change: only
# the sources and compiled shaders main has are held to it.
if git diff --quiet --diff-filter=MDR main -- modules/render/shaders examples/*/shaders 2>/dev/null; then pass "no shader source main has differs from it"
else fail "shader sources differ from main"; git diff --stat --diff-filter=MDR main -- modules/render/shaders examples/*/shaders; fi
sums "$dev/shaders" >"$out/shaders.sum"
if [ $baseline -eq 1 ]; then cp "$out/shaders.sum" "$keep/shaders.sum"; pass "baseline kept: $(wc -l <"$keep/shaders.sum") compiled shaders"
elif [ ! -f "$keep/shaders.sum" ]; then fail "no baseline ($keep/shaders.sum): run with --baseline at main first"
elif LC_ALL=C sort -k3 "$keep/shaders.sum" >"$out/baseline.sum" &&
     awk 'NR == FNR { known[$3] = 1; next } known[$3]' "$keep/shaders.sum" "$out/shaders.sum" | cmp -s - "$out/baseline.sum"; then
    pass "compiled shaders byte-identical to the baseline ($(( $(wc -l <"$out/shaders.sum") - $(wc -l <"$keep/shaders.sum") )) new)"
else fail "compiled shaders differ from the baseline"; diff "$out/baseline.sum" "$out/shaders.sum"; fi
fi

if [ $cpu -eq 1 ]; then
step "gallery (headless): exact against references/cpu, within tolerance of references/vulkan"
(cd "$dev" && ./gallery$exe --headless --out "$native_out" >"$OLDPWD/$out/gallery.log" 2>&1) || fail "gallery did not run (see $out/gallery.log)"
if "$dev/kvimagetool$exe" compare "$out" "$refs" --threshold 0 --max-fraction 0 --max-channel 0 >"$out/compare.log" 2>&1; then
    pass "$(tail -1 "$out/compare.log")"
else fail "gallery differs from references/cpu"; cat "$out/compare.log"; fi
# The 3D scenes (3D slice 1) against Vulkan's by the perceptual measure; the rest as before.
mkdir -p "$out/3d"
for f in "$out"/gallery_*3.ppm "$out"/gallery_*3_*.ppm; do [ -f "$f" ] && mv "$f" "$out/3d/"; done
# 3D slice 2's limits found (its milestone 5): smooth light a level apart here and there, where
# the backends' transcendental functions differ; and texture filtering's own differences, where
# a scene aliases by design (mips3's nearest and level-0 strips) or a texture's hard edges move
# a texel with the last bits of a uv. Each tier against Vulkan's at its own limits.
mkdir -p "$out/3d-gradients" "$out/3d-filtering"
rm -f "$out/3d-gradients"/*.ppm "$out/3d-filtering"/*.ppm
for s in fog3_linear fog3_exp fog3_exp2 pbr3 sky3_gradient; do
    [ -f "$out/3d/gallery_$s.ppm" ] && mv "$out/3d/gallery_$s.ppm" "$out/3d-gradients/"
done
for s in mips3 normal3 models3_alpha models3_mirror models3_emissive; do
    [ -f "$out/3d/gallery_$s.ppm" ] && mv "$out/3d/gallery_$s.ppm" "$out/3d-filtering/"
done
# The mip level's debug view is held to the CPU's own references alone: its bands' edges are
# where each backend's uv derivatives round to the next level, the GPU's a 2 x 2 quad's, the
# CPU's the pixel's own.
mkdir -p "$out/3d-own"
for s in debug3_mips; do
    [ -f "$out/3d/gallery_$s.ppm" ] && mv "$out/3d/gallery_$s.ppm" "$out/3d-own/"
done
if "$dev/kvimagetool$exe" compare "$out" examples/gallery/references/vulkan >"$out/compare-vulkan.log" 2>&1; then
    pass "against Vulkan's: $(tail -1 "$out/compare-vulkan.log")"
else fail "gallery outside the tolerance of Vulkan's"; cat "$out/compare-vulkan.log"; fi
if "$dev/kvimagetool$exe" compare "$out/3d" examples/gallery/references/vulkan --perceptual >"$out/compare-vulkan-3d.log" 2>&1; then
    pass "3D against Vulkan's, perceptual: $(tail -1 "$out/compare-vulkan-3d.log")"
else fail "3D scenes outside the perceptual limits of Vulkan's"; cat "$out/compare-vulkan-3d.log"; fi
if "$dev/kvimagetool$exe" compare "$out/3d-gradients" examples/gallery/references/vulkan --perceptual --max-mean 0.008 >"$out/compare-vulkan-3d-gradients.log" 2>&1; then
    pass "3D gradients against Vulkan's, perceptual (mean 0.008): $(tail -1 "$out/compare-vulkan-3d-gradients.log")"
else fail "3D gradients outside their limits of Vulkan's"; cat "$out/compare-vulkan-3d-gradients.log"; fi
if "$dev/kvimagetool$exe" compare "$out/3d-filtering" examples/gallery/references/vulkan --perceptual --max-mean 0.025 --max-p99 0.16 --max-p999 0.25 \
       >"$out/compare-vulkan-3d-filtering.log" 2>&1; then
    pass "3D filtering against Vulkan's, perceptual (mean 0.025, p99 0.16, p99.9 0.25): $(tail -1 "$out/compare-vulkan-3d-filtering.log")"
else fail "3D filtering outside its limits of Vulkan's"; cat "$out/compare-vulkan-3d-filtering.log"; fi
step "gallery (headless, --cpu-quality fast): the 3D scenes exact against references/cpu-fast"
mkdir -p "$out/fast"
fast_out=$native_out/fast
(cd "$dev" && ./gallery$exe --headless --cpu-quality fast --out "$fast_out" >"$OLDPWD/$out/gallery-fast.log" 2>&1) || fail "gallery did not run (see $out/gallery-fast.log)"
mkdir -p "$out/fast3d"
for f in "$out"/fast/gallery_*3.ppm "$out"/fast/gallery_*3_*.ppm; do [ -f "$f" ] && mv "$f" "$out/fast3d/"; done
if "$dev/kvimagetool$exe" compare "$out/fast3d" examples/gallery/references/cpu-fast --threshold 0 --max-fraction 0 --max-channel 0 >"$out/compare-fast.log" 2>&1; then
    pass "$(tail -1 "$out/compare-fast.log")"
else fail "the fast setting's 3D scenes differ from references/cpu-fast"; cat "$out/compare-fast.log"; fi
else
step "gallery: exact against references/$backend"
(cd "$dev" && ./gallery$exe --out "$native_out" >"$OLDPWD/$out/gallery.log" 2>&1) || fail "gallery did not run (see $out/gallery.log)"
if [ ! -d "$refs" ]; then
    if [ $baseline -eq 1 ]; then
        echo "no committed references for $backend. Make them from this run and commit them:"
        echo "    $dev/kvimagetool$exe png $out $refs"
    else fail "no references in $refs"; fi
elif "$dev/kvimagetool$exe" compare "$out" "$refs" --threshold 0 --max-fraction 0 --max-channel 0 >"$out/compare.log" 2>&1; then
    pass "$(tail -1 "$out/compare.log")"
else fail "gallery differs"; cat "$out/compare.log"; fi
if [ "$backend" != vulkan ]; then
# The 3D scenes (3D slice 1) against Vulkan's by the perceptual measure, as the CPU's are.
# The mean's limit is wider here: another vendor's sRGB encode rounds a value within about
# 0.05 of a half the other way (Apple's does: docs/design/renderer-metal.md, "3D"), and the
# gallery's floors are wide areas of one such color. The percentiles keep their limits.
mkdir -p "$out/3d"
rm -f "$out/3d"/*.ppm
for f in "$out"/gallery_*3.ppm "$out"/gallery_*3_*.ppm; do [ -f "$f" ] && cp "$f" "$out/3d/"; done
# Texture filtering has its own limits here as it has for the CPU renderer (above): another
# driver's footprints differ from Vulkan's on Linux where a scene aliases by design or a
# texture's hard edges lie between texels (D3D12 on the same GPU: mips3 and normal3 are past
# the default percentiles, and nothing else is near them).
mkdir -p "$out/3d-filtering"
rm -f "$out/3d-filtering"/*.ppm
for s in mips3 normal3 models3_alpha models3_mirror models3_emissive; do
    [ -f "$out/3d/gallery_$s.ppm" ] && mv "$out/3d/gallery_$s.ppm" "$out/3d-filtering/"
done
# The mip level's debug view is held to the backend's own references alone (the exact step
# above), as the CPU renderer's is: its bands' edges are where each GPU's quad derivatives
# round to the next level (Metal on Apple's GPU against Vulkan's on AMD: single pixels on the
# edges, FLIP mean 0.001, p99.9 0.21).
rm -f "$out/3d/gallery_debug3_mips.ppm"
if "$dev/kvimagetool$exe" compare "$out/3d" examples/gallery/references/vulkan --perceptual --max-mean 0.02 >"$out/compare-vulkan-3d.log" 2>&1; then
    pass "3D against Vulkan's, perceptual: $(tail -1 "$out/compare-vulkan-3d.log")"
else fail "3D scenes outside the perceptual limits of Vulkan's"; cat "$out/compare-vulkan-3d.log"; fi
if ls "$out/3d-filtering"/*.ppm >/dev/null 2>&1; then
if "$dev/kvimagetool$exe" compare "$out/3d-filtering" examples/gallery/references/vulkan --perceptual --max-mean 0.025 --max-p99 0.16 --max-p999 0.25 \
       >"$out/compare-vulkan-3d-filtering.log" 2>&1; then
    pass "3D filtering against Vulkan's, perceptual (mean 0.025, p99 0.16, p99.9 0.25): $(tail -1 "$out/compare-vulkan-3d-filtering.log")"
else fail "3D filtering outside its limits of Vulkan's"; cat "$out/compare-vulkan-3d-filtering.log"; fi
fi
fi
fi

step "sort check (testbed, debug, validation on)"
(cd "$debug" && validated ./testbed$exe $rflag --check-sort --swarm --run-seconds 6 >"$OLDPWD/$out/testbed.log" 2>&1) || fail "testbed exited with an error"
grep -E "sort checks:|renderer down" "$out/testbed.log"
grep -q "sort checks: [1-9][0-9]* passed, 0 failed" "$out/testbed.log" && pass "sort checks" || fail "sort checks (see $out/testbed.log)"

step "arcfire demo (debug, validation on), with a screenshot"
(cd "$debug" && validated ./arcfire$exe $rflag --demo --check-sort --run-seconds 12 --screenshot "$native_out/arcfire.ppm" --screenshot-frame 300 \
    >"$OLDPWD/$out/arcfire.log" 2>&1) || fail "arcfire exited with an error"
grep -E "sort checks:|renderer down" "$out/arcfire.log"
grep -q "sort checks: [1-9][0-9]* passed, 0 failed" "$out/arcfire.log" && pass "sort checks" || fail "sort checks (see $out/arcfire.log)"
# Vulkan and D3D12 count their validation messages; Metal's validation aborts or logs.
if [ "$platform" = macos ]; then
    grep -q "API validation on" "$out/arcfire.log" && pass "Metal's validation on" || fail "Metal's validation was not on (see $out/arcfire.log)"
    grep -q -i -E "failed assertion|validation error" "$out/arcfire.log" "$out/testbed.log" && fail "validation messages (see $out/arcfire.log)"
fi
if grep -q "validation errors" "$out/arcfire.log"; then
    grep -q " 0 validation errors, 0 warnings" "$out/arcfire.log" && pass "no validation message" || fail "validation messages (see $out/arcfire.log)"
fi
grep -E "^\[(ERROR|FATAL)" "$out/arcfire.log" "$out/testbed.log" && fail "errors logged"
[ -s "$out/arcfire.ppm" ] && pass "screenshot written" || fail "no screenshot"
if [ $cpu -eq 1 ]; then
    grep -q "the cpu renderer draws" "$out/arcfire.log" && pass "the CPU renderer drew" || fail "the CPU renderer did not draw (see $out/arcfire.log)"
    step "arcfire's normal replay (dev, the CPU renderer drawing, its game shaders running)"
    (cd "$dev" && ./arcfire$exe $rflag --replay "$native_root/examples/arcfire/tests/replays/normal.kvr" >"$OLDPWD/$out/replay.log" 2>&1) || fail "the replay exited with an error"
    grep -E "replay: ended" "$out/replay.log"
    grep -q "replay: ended at tick [0-9]*, matched" "$out/replay.log" && pass "replay matched" || fail "replay did not match (see $out/replay.log)"
fi

step "bench (dev): arcfire --bench ring --dial rank=56, the last full report"
(cd "$dev" && ./arcfire$exe $rflag --bench ring --dial rank=56 --run-seconds 10 --no-vsync --prof-report >"$OLDPWD/$out/bench.log" 2>&1) || fail "the bench exited with an error"
# The last report before the run ended: the renderer's zones and the GPU's.
awk '/prof: over [0-9]+ frames/ { n++; block[n] = "" } n { block[n] = block[n] $0 "\n" } END { if (n > 1) n = n - 1; printf "%s", block[n] }' "$out/bench.log" |
    grep -E "prof: over|prof: (render|record|apply|gpu frame|gpu sort|gpu draw|gpu upload|cpu\.raster|cpu\.sort) " | sed 's/^\[ INFO\] prof: //' >"$out/bench.txt"
cat "$out/bench.txt"
if [ $baseline -eq 1 ]; then cp "$out/bench.txt" "$keep/bench.txt"; pass "baseline kept"
elif [ -f "$keep/bench.txt" ]; then echo "-- the baseline's:"; cat "$keep/bench.txt"; fi

echo
if [ $failed -eq 0 ]; then echo "render-gate: $platform $backend: all checks passed"; exit 0; fi
echo "render-gate: $platform $backend: $failed check(s) FAILED"
exit 1
