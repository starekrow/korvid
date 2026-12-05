#!/usr/bin/env bash
# Same input, same game (docs/principles.md, 1), checked: rocks --demo hashed every tick
# in the configurations that must agree (debug and ship builds, 1 and 16 threads, early
# reads ordered and from snapshots, the CPU renderer), compared tick by tick, and
# arcfire's recordings replayed; orbit's demo likewise, and warren's recording (3D slice
# 3: collision, a level, paths and clicks) replayed in each. Builds what it runs. Needs a
# display (they open windows); about four minutes.
#
#   tools/determinism-check.sh            everything
#   tools/determinism-check.sh --quick    rocks at debug only: threads and early reads
#   tools/determinism-check.sh --warren   warren's recording only
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 2
quick=0
case "$(uname -s)" in Darwin) host=macos ;; MINGW*|MSYS*|CYGWIN*) host=windows ;; *) host=linux ;; esac
[ "${1:-}" = "--quick" ] && quick=1
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failed=0

# warren (3D slice 3): its recording (a demo's clicks and pointer rays, taken on Linux, with
# the state's hash every 60 ticks) replayed on 1 and 16 threads, with early reads ordered
# and from snapshots, in debug, dev and ship, and on the CPU renderer. A replay says
# whether every hash matched: the character controller, the static world's casts, the
# navmesh's paths and the picks all have to come out as they did.
warren() {
    local c r line
    for c in debug dev ship; do
        (cd examples && kormake warren "$c" >/dev/null 2>&1) || { echo "determinism-check: warren $c does not build" >&2; exit 2; }
    done
    replay() { # name, exe, args...
        local name=$1 exe=$2; shift 2
        for r in examples/warren/tests/replays/*.kvr; do
            # --run-ticks: the recording's length. A replay at its file's end goes on for whoever
            # is watching; warren has no end of its own to quit at.
            # A replay must reach the recording's end, unless it was asked to stop sooner
            # (`ticks`): then what it played must match ("matched so far").
            line=$(SDL_AUDIODRIVER=dummy timeout 90 "$exe" --replay "$r" --rate 4 --no-vsync --run-ticks "${ticks:-3600}" "$@" 2>&1 | grep 'frameloop: replay: ' | tail -1)
            echo "warren $(basename "$r") $name: ${line#*replay: }"
            case "$line" in
                *ended*matched*) ;;
                *"matched so far"*) [ -n "${ticks:-}" ] || failed=1 ;;
                *) failed=1 ;;
            esac
        done
    }
    replay t1        build/$host-debug/bin/warren --threads 1
    replay t16       build/$host-debug/bin/warren --threads 16
    replay order     build/$host-debug/bin/warren --threads 16 --early-reads order
    replay snapshot  build/$host-debug/bin/warren --threads 16 --early-reads snapshot
    replay dev_t16   build/$host-dev/bin/warren --threads 16
    replay ship_t1   build/$host-ship/bin/warren --threads 1
    replay ship_t16  build/$host-ship/bin/warren --threads 16
    # Effects off (3D slice 5): decals and particles are cosmetic, so the hash must not notice.
    replay nofx_t16  build/$host-dev/bin/warren --threads 16 --no-fx
    replay nofx_ship build/$host-ship/bin/warren --threads 1 --no-fx
    # The CPU renderer draws the skinned hero and 20 walkers (3D slice 4) at under a frame a
    # second: it replays the hall's round, the first 1,200 ticks, not the whole recording.
    ticks=1200 replay ship_cpu  build/$host-ship/bin/warren --threads 16 --renderer cpu
}
if [ "${1:-}" = "--warren" ]; then
    warren
    if [ $failed -ne 0 ]; then echo "determinism-check: failed" >&2; exit 1; fi
    echo "determinism-check: ok"
    exit 0
fi

configs=(debug)
[ $quick -eq 0 ] && configs+=(dev ship)
for c in "${configs[@]}"; do
    (cd examples && kormake rocks "$c" >/dev/null 2>&1) || { echo "determinism-check: rocks $c does not build" >&2; exit 2; }
done
[ $quick -eq 0 ] && { (cd examples && kormake arcfire dev >/dev/null 2>&1) || { echo "determinism-check: arcfire dev does not build" >&2; exit 2; }; }

# rocks --demo to sim tick 1,500, each tick hashed: the same run however fast the machine
# draws (--run-ticks counts sim ticks; --no-vsync keeps a hidden window from slowing it).
run() { # name, exe, args...
    local name=$1 exe=$2; shift 2
    timeout 120 "$exe" --demo --rate 4 --no-vsync --run-ticks 1500 --hash "$@" 2>&1 |
        awk '/^\[ INFO\] hash: tick / {print $5, $6}' > "$tmp/$name"
}
run t1        build/$host-debug/bin/rocks --threads 1
run t16       build/$host-debug/bin/rocks --threads 16
run order     build/$host-debug/bin/rocks --threads 16 --early-reads order
run snapshot  build/$host-debug/bin/rocks --threads 16 --early-reads snapshot
if [ $quick -eq 0 ]; then
    run dev_t16   build/$host-dev/bin/rocks --threads 16
    run ship_t1   build/$host-ship/bin/rocks --threads 1
    run ship_t16  build/$host-ship/bin/rocks --threads 16
    run ship_cpu  build/$host-ship/bin/rocks --threads 16 --renderer cpu
fi

failed=0
for f in "$tmp"/*; do
    name=$(basename "$f")
    [ "$name" = t1 ] && continue
    # Ticks both runs reached, compared; a run's own length depends on the machine.
    result=$(awk 'NR == FNR {h[$1] = $2; next} ($1 in h) {n++; if (h[$1] != $2 && !d) d = $1} END {printf "%d %s", n, d ? d : "-"}' "$tmp/t1" "$f")
    common=${result% *}; first=${result#* }
    if [ "$common" -lt 1400 ]; then
        echo "rocks $name: only $common ticks in common with t1: did it run?"; failed=1
    elif [ "$first" != "-" ]; then
        echo "rocks $name: differs from t1 at tick $first"; failed=1
    else
        echo "rocks $name: the same as t1, $common ticks"
    fi
done

if [ $quick -eq 0 ]; then
    for r in examples/arcfire/tests/replays/*.kvr; do
        line=$(timeout 300 build/$host-dev/bin/arcfire --replay "$r" --rate 4 --threads 16 2>&1 | grep 'replay: ' | tail -1)
        echo "arcfire $(basename "$r"): ${line#*replay: }"
        case "$line" in *matched*) ;; *) failed=1 ;; esac
    done
fi

# orbit (3D slice 1): its demo through scene3's composition, every tick hashed, on 1 and 16
# threads, debug and ship, and on the CPU renderer; and its hash at tick 600 against the one
# Linux gave, which every platform must give.
if [ $quick -eq 0 ]; then
    for c in debug ship; do
        (cd examples && kormake orbit "$c" >/dev/null 2>&1) || { echo "determinism-check: orbit $c does not build" >&2; exit 2; }
    done
    orbit() { # name, exe, args...
        local name=$1 exe=$2; shift 2
        timeout 120 "$exe" --demo --bench 500 --rate 4 --no-vsync --run-ticks 700 --hash "$@" 2>&1 |
            awk '/^\[ INFO\] hash: tick / {print $5, $6}' > "$tmp/orbit_$name"
    }
    orbit t1       build/$host-debug/bin/orbit --threads 1
    orbit t16      build/$host-debug/bin/orbit --threads 16
    orbit ship_t16 build/$host-ship/bin/orbit --threads 16
    orbit ship_cpu build/$host-ship/bin/orbit --threads 16 --renderer cpu
    for n in t16 ship_t16 ship_cpu; do
        result=$(awk 'NR == FNR {h[$1] = $2; next} ($1 in h) {n++; if (h[$1] != $2 && !d) d = $1} END {printf "%d %s", n, d ? d : "-"}' "$tmp/orbit_t1" "$tmp/orbit_$n")
        common=${result% *}; first=${result#* }
        if [ "$common" -lt 600 ]; then echo "orbit $n: only $common ticks in common with t1: did it run?"; failed=1
        elif [ "$first" != "-" ]; then echo "orbit $n: differs from t1 at tick $first"; failed=1
        else echo "orbit $n: the same as t1, $common ticks"; fi
    done
    want=ced437a2798c100d
    got=$(awk '$1 == "600" {print $2}' "$tmp/orbit_t1")
    if [ "$got" = "$want" ]; then echo "orbit: tick 600 hashes to $got, as on Linux"
    else echo "orbit: tick 600 hashes to ${got:-nothing}, not $want (Linux's)"; failed=1; fi
fi

[ $quick -eq 0 ] && warren

if [ $failed -ne 0 ]; then echo "determinism-check: failed" >&2; exit 1; fi
echo "determinism-check: ok"
