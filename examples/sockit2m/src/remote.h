// sockit2m --to PORT: a client of another program's CLI, timing one line at a time (remote.cc).
#pragma once
#include "korvid/core/types.h"

namespace kv {

struct RemoteOptions {
    u16         port     = 0;
    f64         every_ms = 10.0; // from one line's send to the next's, at least; 0: back to back
    u32         count    = 300;
    const char* line     = "wake-numbers"; // a command the CLI refuses: the least it can be made to do
};

// Sends the lines, prints one line of round trips, and returns the exit code.
int run_remote(const RemoteOptions& o);

} // namespace kv
