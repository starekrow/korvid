// sockit2m --to PORT: the "sockets lines" scenario's twin, as a client of another program's
// CLI on 127.0.0.1:PORT. One line at a time: each is sent once the last was answered and
// `--every` milliseconds have passed since it went (0: at once, back to back), and the round
// trip is from the write to the answer's last newline. The line is one the CLI refuses
// (`--line`, "wake-numbers" by default), so the program does the least a command can make it
// do: parse, look up, answer "err: ...". tools/wake-numbers.sh is its user: it reads the other
// program's threads before and after, and this prints the round trip.
#include "remote.h"
#include "torture.h"
#include "korvid/core/format.h"
#include "korvid/core/memory.h"
#include "korvid/core/sort.h"
#include "korvid/core/time.h"
#include "korvid/platform/net.h"
#include <string.h>

namespace kv {

namespace {

int compare_f64(const void* a, const void* b) {
    f64 x = *(const f64*)a, y = *(const f64*)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

// The sorted samples' value at fraction p, nearest rank.
f64 at(const f64* sorted, u32 n, f64 p) {
    u32 i = (u32)(p * (f64)n);
    return sorted[i < n ? i : n - 1];
}

} // namespace

int run_remote(const RemoteOptions& o) {
    NetSocket s;
    i32 err = 0;
    if (!net_connect_local_now(o.port, &s, 2.0, &err)) {
        print_err("sockit2m: nothing answers on 127.0.0.1:%u (error %d)\n", (unsigned)o.port, (int)err);
        return 1;
    }
    char line[256];
    u32 len = (u32)format(line, sizeof line, "%s\n", o.line);
    f64* rtt = (f64*)mem_alloc(sizeof(f64) * o.count);
    u32 done = 0, failed = 0;
    char buf[4096];
    f64 next = time_now();
    for (u32 i = 0; i < o.count; ++i) {
        for (f64 now = time_now(); now < next; now = time_now()) time_sleep(next - now); // the gap, from the last send
        f64 t0 = time_now();
        if (!s.write_now(line, len, 2.0)) { failed = o.count - i; break; }
        // An answer is one line ("err: ..."): read until a newline ends what came.
        bool answered = false;
        while (!answered) {
            i32 n = s.read(buf, sizeof buf, 2.0);
            if (n <= 0) break;
            answered = buf[n - 1] == '\n';
        }
        if (!answered) { failed = o.count - i; break; }
        rtt[done++] = (time_now() - t0) * 1e3;
        next = t0 + o.every_ms * 1e-3;
    }
    s.close();
    if (!done) { print_err("sockit2m: no line was answered\n"); mem_free(rtt); return 1; }
    sort(rtt, done, sizeof(f64), compare_f64);
    f64 sum = 0.0;
    for (u32 i = 0; i < done; ++i) sum += rtt[i];
    // One line the script reads by its words: `lines N every MS rtt_ms min p50 p90 p99 max avg`.
    print("lines %u every %.1f rtt_ms %.3f %.3f %.3f %.3f %.3f %.3f%s\n", done, o.every_ms,
          rtt[0], at(rtt, done, 0.50), at(rtt, done, 0.90), at(rtt, done, 0.99), rtt[done - 1], sum / (f64)done,
          failed ? " (cut short: the connection went or an answer did not come in 2 s)" : "");
    mem_free(rtt);
    return failed ? 1 : 0;
}

} // namespace kv
