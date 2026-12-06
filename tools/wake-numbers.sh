#!/bin/sh
# What a wake costs on this machine: a program asleep in platform_wait, idle and then sent a
# CLI line every 10 ms, read from the outside. The table docs/design/thread-event-refactor.md
# was written from, taken again by a script so every Events slice can quote it before and
# after: the program's threads by name and each one's wakeups (voluntary context switches,
# from /proc) a second idle and a line under load; the round trip of a line (least, p50, p90,
# p99), spaced and back to back; and, if strace is here, each thread's syscalls a line by
# name, with main's zero-time polls counted apart. Markdown on stdout.
#
#   tools/wake-numbers.sh [build/<platform>-<config>] [program] [--port N] [--headless] [--pads | --reads DIR] > numbers.md
#
# --pads measures the window's wait in place of the rest: the program idle on the display it
# has and on X11 (SDL_VIDEO_DRIVER=x11, by XWayland under Wayland), each with no gamepad and
# with one open. The gamepad is a virtual one made by uinput where /dev/uinput can be written
# (a udev rule or an ACL: python3 makes it), or one plugged in. About 4 wakeups a second of
# main's is the window's wait holding; hundreds are a library sleeping a millisecond at a time.
#
# The build is linux-dev unless named; the program is ticker (--hidden --pacing demand), built
# if it is not. With no display (neither WAYLAND_DISPLAY nor DISPLAY) ticker cannot open its
# window, and the same is run against goldberg headless, watching ticker's roots: the wait
# with no window. --headless does that whether or not there is a display, so the no-window
# numbers can be taken on a desktop. The client is sockit2m --to (examples/sockit2m/src/remote.cc).
#
# --reads DIR measures a tool reading cold files through the ring in place of the rest: kpack
# packs DIR (made, 64 files of 1 MB, if it is not there; put it under build/, not on a tmpfs),
# each file evicted from the page cache first (dd iflag=nocache count=0). It prints the ticks,
# the wall time, and, if strace is here, main's clock_nanosleep and io_uring_enter, three runs.
#
# Linux only: /proc is what it reads. Takes about 40 seconds, more under strace.
set -e
[ "$(uname -s)" = Linux ] || { echo "wake-numbers: Linux only (it reads /proc)" >&2; exit 2; }
cd "$(dirname "$0")/.."

build=build/linux-dev
prog=ticker
port=47311
pads=
reads=
force_headless=
video=   # SDL_VIDEO_DRIVER for the program, when set
while [ $# -gt 0 ]; do
  case $1 in
    build/*) build=$1 ;;
    --port) port=$2; shift ;;
    --pads) pads=1 ;;
    --headless) force_headless=1 ;;
    --reads) reads=$2; shift ;;
    -*) echo "usage: tools/wake-numbers.sh [build/<platform>-<config>] [program] [--port N] [--headless] [--pads | --reads DIR]" >&2; exit 2 ;;
    *) prog=$1 ;;
  esac
  shift
done
config=${build##*-}
kormake=tools/kormake/bin/linux/kormake

headless=
if [ -n "$reads" ]; then
  prog=kpack
elif [ -n "$force_headless" ]; then
  echo "wake-numbers: --headless, so goldberg headless (watching $prog's roots) in place of $prog" >&2
  headless=$prog
  prog=goldberg
elif [ -z "${WAYLAND_DISPLAY:-}" ] && [ -z "${DISPLAY:-}" ]; then
  echo "wake-numbers: no display, so goldberg headless (watching $prog's roots) in place of $prog" >&2
  headless=$prog
  prog=goldberg
fi
for p in "$prog" sockit2m; do
  [ -x "$build/bin/$p" ] || "$kormake" "$p" "$config" >&2 || { echo "wake-numbers: could not build $p" >&2; exit 2; }
done
client="$build/bin/sockit2m"

tmp=$(mktemp -d)
pid=
pad=
cleanup() { [ -n "$pid" ] && kill "$pid" 2>/dev/null; [ -n "$pad" ] && kill "$pad" 2>/dev/null; rm -rf "$tmp"; }
trap cleanup EXIT INT TERM

# Starts the program, its CLI on `port` when the first argument is "cli", in the background:
# $pid is the program's own (under strace, strace's child). The rest of the arguments go before it.
start() {
  cli=; [ "$1" = cli ] && { cli="--cli-port $port"; shift; }
  if [ -n "$headless" ]; then
    # shellcheck disable=SC2086
    "$@" "$build/bin/goldberg" $cli watch --roots "$build/goldberg/$headless.roots" --out "$tmp/out" >"$tmp/prog.log" 2>&1 &
  else
    # shellcheck disable=SC2086
    "$@" env ${video:+SDL_VIDEO_DRIVER=$video} "$build/bin/$prog" --hidden --pacing demand --run-seconds 120 $cli >"$tmp/prog.log" 2>&1 &
  fi
  pid=$!
  if [ $# -gt 0 ]; then # under a tracer: its child is the program
    i=0; while [ $i -lt 100 ]; do c=$(pgrep -P "$pid" | head -1); [ -n "$c" ] && break; sleep 0.05; i=$((i + 1)); done
    tracer=$pid; pid=$c
  fi
}
# The program first, so a tracer sees it go and exits with it.
stop() {
  main=$pid
  kill "$pid" 2>/dev/null || true
  i=0; while kill -0 "$pid" 2>/dev/null && [ $i -lt 100 ]; do sleep 0.05; i=$((i + 1)); done
  kill -9 "$pid" 2>/dev/null || true
  wait "${tracer:-$pid}" 2>/dev/null || true
  pid=; tracer=
}
# Each thread: tid, name, voluntary switches; tab-separated, since names hold spaces.
snapshot() {
  for t in /proc/"$pid"/task/*; do
    v=$(sed -n 's/^voluntary_ctxt_switches:[[:space:]]*//p' "$t/status" 2>/dev/null) || continue
    [ -n "$v" ] && printf '%s\t%s\t%s\n' "${t##*/}" "$(cat "$t/comm" 2>/dev/null)" "$v"
  done
}
# Waits for the CLI to answer, by one line of the client's.
wait_cli() {
  i=0
  until "$client" --to "$port" --count 1 --every 0 >/dev/null 2>&1; do
    i=$((i + 1)); [ $i -lt 100 ] || { echo "wake-numbers: $prog's CLI never answered on $port" >&2; cat "$tmp/prog.log" >&2; exit 1; }
    sleep 0.1
  done
}
# Two snapshots, and how each thread changed between them divided by $3: a row a thread-group.
# $main is the program's pid, which stop() keeps.
# The main thread (tid = pid) is "main"; the rest are grouped by name with a trailing number
# taken off ("job 1" … "job 15" are "job", 15 of them), so twenty threads called "ticker" are
# one row before they have names. A thread born between the two counts from zero.
wakeups() {
  awk -F '\t' -v pid="$main" -v per="$3" -v unit="$4" '
    FNR == NR { before[$1] = $3; next }
    {
      name = $1 == pid ? "main" : $2
      if ($1 != pid) sub(/[ :_-]?[0-9]+$/, "", name)
      d = $3 - before[$1]
      n[name]++; w[name] += d; total += d; threads++
    }
    END {
      printf "| thread | count | wakeups %s |\n|---|---:|---:|\n", unit
      # main first, then the busiest
      if ("main" in n) printf "| main | 1 | %.2f |\n", w["main"] / per
      while (1) {
        best = ""; for (k in n) if (k != "main" && !(k in shown) && (best == "" || w[k] > w[best])) best = k
        if (best == "") break
        shown[best] = 1
        printf "| %s | %d | %.2f |\n", best, n[best], w[best] / per
      }
      printf "| **all** | %d | %.2f |\n", threads, total / per
    }' "$1" "$2"
}

case $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null) in "") power=unknown ;; *) power="governor $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)" ;; esac
echo "## Wake numbers"
echo
echo "- Machine: $(sed -n 's/^model name[^:]*: //p' /proc/cpuinfo | head -1) ($(nproc) threads)"
if [ -n "$reads" ]; then display="no window"
elif [ -n "$headless" ]; then display=$( [ -n "$force_headless" ] && echo "no window (--headless)" || echo "no display" )
elif [ -n "${WAYLAND_DISPLAY:-}" ]; then display=Wayland
else display=X11; fi
if [ -n "$reads" ]; then what="kpack pack, over $reads"
elif [ -n "$headless" ]; then what="goldberg headless, watching $headless's roots"
else what="$prog --hidden --pacing demand"; fi
echo "- OS: $(uname -sr), $display"
echo "- Power: $power"
echo "- Program: $what"
echo "- Build: ${build#build/}, at $(git rev-parse --short HEAD 2>/dev/null || echo unknown)$(git diff --quiet 2>/dev/null || echo ', with uncommitted changes')"
echo "- Date: $(date +%Y-%m-%d)"
echo

# --reads: kpack over cold files, three runs.
if [ -n "$reads" ]; then
  if [ ! -d "$reads" ]; then
    mkdir -p "$reads"
    i=1; while [ $i -le 64 ]; do head -c 1048576 /dev/urandom >"$reads/f$i"; i=$((i + 1)); done
  fi
  case $(stat -f -c %T "$reads" 2>/dev/null) in tmpfs|ramfs) echo "wake-numbers: $reads is on a $(stat -f -c %T "$reads"): nothing to evict, so nothing is cold" >&2; exit 2 ;; esac
  files=$(find "$reads" -type f | wc -l | tr -d ' ')
  bytes=$(du -sb "$reads" | cut -f1)
  evict() { find "$reads" -type f -exec dd if={} iflag=nocache count=0 status=none \; ; }
  echo "### Cold reads"
  echo
  echo "\`kpack --prof-report pack\` over $files files, $((bytes / 1048576)) MB, each evicted from the page"
  echo "cache before the run. Main's calls are counted under \`strace -f\`, in a run of their own."
  echo
  echo "| run | ticks | wall, s | main's clock_nanosleep | main's io_uring_enter |"
  echo "|---|---:|---:|---:|---:|"
  r=1
  while [ $r -le 3 ]; do
    evict
    t0=$(date +%s.%N)
    "$build/bin/kpack" --prof-report pack "$tmp/out.kpak" "$reads" >"$tmp/pack.out" 2>&1 || { cat "$tmp/pack.out" >&2; exit 1; }
    t1=$(date +%s.%N)
    ticks=$(sed -n 's/.*profile over \([0-9]*\) ticks.*/\1/p' "$tmp/pack.out")
    sleeps=; enters=
    if command -v strace >/dev/null 2>&1; then
      evict
      strace -f -o "$tmp/trace" "$build/bin/kpack" pack "$tmp/out.kpak" "$reads" >/dev/null 2>&1 || true
      main=$(awk 'NR == 1 { print $1 }' "$tmp/trace")
      sleeps=$(awk -v m="$main" '$1 == m && $2 ~ /^clock_nanosleep\(/' "$tmp/trace" | wc -l | tr -d ' ')
      enters=$(awk -v m="$main" '$1 == m && $2 ~ /^io_uring_enter\(/' "$tmp/trace" | wc -l | tr -d ' ')
    fi
    echo "| $r | $ticks | $(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.3f", b - a }') | ${sleeps:-—} | ${enters:-—} |"
    r=$((r + 1))
  done
  exit 0
fi

# --pads: the window's wait, idle, on each display server, with no gamepad and with one.
if [ -n "$pads" ]; then
  [ -z "$headless" ] || { echo "wake-numbers: --pads needs a display"; exit 2; }
  # A virtual gamepad, made by uinput: buttons and two sticks, as SDL maps one on its own.
  cat >"$tmp/pad.py" <<'PAD'
import fcntl, os, struct, time
fd = os.open("/dev/uinput", os.O_WRONLY | os.O_NONBLOCK)
UI_SET_EVBIT, UI_SET_KEYBIT, UI_SET_ABSBIT = 0x40045564, 0x40045565, 0x40045567
UI_DEV_SETUP, UI_ABS_SETUP, UI_DEV_CREATE = 0x405c5503, 0x401c5504, 0x5501
fcntl.ioctl(fd, UI_SET_EVBIT, 1)  # EV_KEY: south, east, north, west, the shoulders, select, start, mode, the sticks
for b in (0x130, 0x131, 0x133, 0x134, 0x136, 0x137, 0x13a, 0x13b, 0x13c, 0x13d, 0x13e):
    fcntl.ioctl(fd, UI_SET_KEYBIT, b)
fcntl.ioctl(fd, UI_SET_EVBIT, 3)  # EV_ABS: two sticks and two triggers
for a in (0, 1, 2, 3, 4, 5):
    fcntl.ioctl(fd, UI_SET_ABSBIT, a)
    lo, hi = (0, 255) if a in (2, 5) else (-32768, 32767)
    fcntl.ioctl(fd, UI_ABS_SETUP, struct.pack("HHiiiiii", a, 0, 0, lo, hi, 16, 128, 0))
fcntl.ioctl(fd, UI_DEV_SETUP, struct.pack("HHHH80sI", 0x03, 0x1209, 0x0001, 1, b"korvid wake-numbers pad", 0))
fcntl.ioctl(fd, UI_DEV_CREATE)
print("up", flush=True)
while True:
    time.sleep(60)  # the pad goes when the process does
PAD
  # One idle run: main's wakeups a second and all threads', and whether a gamepad was opened.
  idle_row() {
    start
    sleep 3; snapshot >"$tmp/a"
    sleep 4; snapshot >"$tmp/b"
    stop
    opened=$(grep -c "input: gamepad" "$tmp/prog.log" || true)
    wakeups "$tmp/a" "$tmp/b" 4 "a second" >"$tmp/t"
    m=$(sed -n 's/^| main | 1 | \(.*\) |$/\1/p' "$tmp/t")
    all=$(sed -n 's/^| \*\*all\*\* | [0-9]* | \(.*\) |$/\1/p' "$tmp/t")
    echo "| $1 | $2 | $([ "$opened" -gt 0 ] && echo yes || echo no) | $m | $all |"
  }
  here=$([ -n "${WAYLAND_DISPLAY:-}" ] && echo Wayland || echo X11)
  echo "### The window's wait"
  echo
  echo "Idle, wakeups a second over 4 s from 3 s after the start. \"opened\" is whether the"
  echo "program said it opened a gamepad."
  echo
  echo "| display | gamepad | opened | main | all threads |"
  echo "|---|---|---|---:|---:|"
  for v in "" x11; do
    [ -z "$v" ] && [ "$here" = X11 ] && continue # X11 already: one row of it
    video=$v; name=$([ -n "$v" ] && echo "X11 (SDL_VIDEO_DRIVER=x11)" || echo "$here")
    idle_row "$name" none
    if [ -w /dev/uinput ] && command -v python3 >/dev/null 2>&1; then
      python3 -I "$tmp/pad.py" >"$tmp/pad.out" 2>&1 &
      pad=$!
      i=0; until grep -q up "$tmp/pad.out" 2>/dev/null || [ $i -ge 50 ]; do sleep 0.1; i=$((i + 1)); done
      sleep 0.5 # udev's tagging, before the program looks
      idle_row "$name" "virtual (uinput)"
      kill "$pad" 2>/dev/null; wait "$pad" 2>/dev/null || true; pad=
    elif ls /dev/input/js* >/dev/null 2>&1; then
      idle_row "$name" "plugged in"
    else
      echo "| $name | none to open: /dev/uinput cannot be written and none is plugged in | | | |"
    fi
  done
  video=
  exit 0
fi

# 1. Idle: from 3 s to 7 s after the start.
start
sleep 3; snapshot >"$tmp/a"
sleep 4; snapshot >"$tmp/b"
stop
echo "### Idle"
echo
echo "$(wc -l <"$tmp/b" | tr -d ' ') threads. Wakeups a second, over 4 s from 3 s after the start."
echo
wakeups "$tmp/a" "$tmp/b" 4 "a second"
echo

# 2. A line every 10 ms, then back to back.
lines=300
start cli
wait_cli
sleep 1
snapshot >"$tmp/a"
spaced=$("$client" --to "$port" --every 10 --count $lines)
snapshot >"$tmp/b"
back=$("$client" --to "$port" --every 0 --count 2000)
stop
echo "### A CLI line every 10 ms"
echo
echo "$lines lines, each sent 10 ms after the last was sent and once it was answered; then 2,000"
echo "back to back. The round trip is from the client's write to the answer's newline."
echo
echo "| round trip, ms | least | p50 | p90 | p99 | most |"
echo "|---|---:|---:|---:|---:|---:|"
echo "$spaced" | awk '{ printf "| every 10 ms | %s | %s | %s | %s | %s |\n", $6, $7, $8, $9, $10 }'
echo "$back" | awk '{ printf "| back to back | %s | %s | %s | %s | %s |\n", $6, $7, $8, $9, $10 }'
echo
echo "Wakeups a line, over the $lines spaced lines (the heartbeat's included):"
echo
wakeups "$tmp/a" "$tmp/b" $lines "a line"
echo

# 3. The syscalls: the spaced run again, under strace.
if command -v strace >/dev/null 2>&1; then
  start cli strace -f -ttt -o "$tmp/trace"
  wait_cli
  sleep 1
  snapshot >"$tmp/names"
  t0=$(date +%s.%N)
  "$client" --to "$port" --every 10 --count $lines >/dev/null
  t1=$(date +%s.%N)
  stop
  echo "### Syscalls a line"
  echo
  echo "The spaced run again under \`strace -f -ttt\`, the calls made between the first line's"
  echo "send and the last one's answer. A zero-time poll is a \`poll\` with a timeout of 0, or a"
  echo "\`ppoll\` or \`epoll_pwait2\` with a zero \`timespec\`: a look that does not wait."
  echo
  awk -v t0="$t0" -v t1="$t1" -v pid="$main" -v per=$lines '
    FNR == NR { split($0, f, "\t"); name[f[1]] = f[1] == pid ? "main" : f[2]; next }
    $2 + 0 < t0 + 0 || $2 + 0 > t1 + 0 { next }
    $3 == "<..." { next }                     # the end of a call already counted
    {
      call = $3; sub(/\(.*/, "", call)
      if (call == "" || call ~ /^[-+]/) next  # signals, exits
      tid = $1; who = tid in name ? name[tid] : "?"
      if (who != "main") sub(/[ :_-]?[0-9]+$/, "", who)
      c[who] += 1; k[who, call] += 1; calls[call] = 1
      if (who == "main" && (($0 ~ /^[0-9]+ +[0-9.]+ poll\(/ && $0 ~ /, 0\)/) || (($0 ~ / ppoll\(/ || $0 ~ / epoll_pwait2\(/) && $0 ~ /tv_sec=0, tv_nsec=0}/))) zero++
    }
    END {
      printf "| thread | syscalls a line | the most common |\n|---|---:|---|\n"
      while (1) {                             # main first, then the busiest
        who = ""; for (x in c) if (!(x in shown) && (who == "" || x == "main" || (who != "main" && c[x] > c[who]))) who = x
        if (who == "") break
        shown[who] = 1
        top = ""
        for (i = 0; i < 4; i++) {
          best = ""; for (cl in calls) if (k[who, cl] > 0 && !((who, cl) in used) && (best == "" || k[who, cl] > k[who, best])) best = cl
          if (best == "" || k[who, best] / per < 0.05) break
          used[who, best] = 1
          top = top (top == "" ? "" : ", ") sprintf("%s %.1f", best, k[who, best] / per)
        }
        printf "| %s | %.1f | %s |\n", who, c[who] / per, top
      }
      printf "\nMain'"'"'s zero-time polls a line: %.1f\n", zero / per
    }' "$tmp/names" "$tmp/trace"
  echo
else
  echo "(No strace here: the syscalls a line are not counted.)"
fi
