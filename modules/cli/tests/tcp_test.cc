// The CLI over TCP (engine slice 15, P12): cat's bytes framed as `bytes N` and then the N bytes
// as they are, the request's id on the frame's line and on its status; and a request line of
// thousands of bytes taken whole, its path in the answer whole.
#include "korvid/cli/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/array.h"
#include "korvid/core/path.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include "korvid/platform/net.h"
#include <string.h>

namespace {

using namespace kv;

// Sends one request and reads until a line `<id> ok` or `<id> err...` ends what came back.
bool ask(Engine& e, NetSocket& sock, const char* id, const char* line, Array<char>& got) {
    got.len = 0;
    sock.write_str(id);
    sock.write_str(" ");
    sock.write_str(line);
    sock.write_str("\n");
    LocalPath ok, err;
    ok.setf("%s ok\n", id); // after a frame's bytes, which need not end in a newline
    err.setf("\n%s err", id);
    f64 t0 = time_now();
    while (time_now() - t0 < 5.0) {
        sock.flush();
        engine_frame(e, 1.0 / 60.0);
        char buf[4096];
        i32 n = sock.read(buf, sizeof buf);
        if (n < 0) return false;
        if (n > 0) memcpy(got.push_n((u32)n), buf, (usize)n);
        else time_sleep(0.002);
        got.push(0);
        --got.len;
        if (got.len >= ok.len() && !memcmp(got.data + got.len - ok.len(), ok.c_str(), ok.len())) return true;
        const char* bad = nullptr;
        for (u32 at = 0; at + err.len() <= got.len; ++at) if (!memcmp(got.data + at, err.c_str(), err.len())) { bad = got.data + at; break; }
        if (bad && got.data[got.len - 1] == '\n') return false;
    }
    return false;
}

} // namespace

void test_cli_tcp(kv::TestCtx& c) {
    using namespace kv;
    c.begin("cli over tcp");
    LocalPath dir, file;
    KV_CHECK(c, io_make_temp_dir("korvid-clitcp", dir));
    u8 bin[300];
    for (u32 i = 0; i < sizeof bin; ++i) bin[i] = (u8)(i * 7); // newlines and NULs among them
    file.setf("%s/b.bin", dir.c_str());
    KV_CHECK(c, io_write_file(file.c_str(), bin, sizeof bin));
    // And one past the session's 64 KiB queue: framed whole, not dropped in part.
    Array<u8> big{};
    for (u32 i = 0; i < 200 * 1024; ++i) big.push((u8)(i * 31 + (i >> 8)));
    file.setf("%s/big.bin", dir.c_str());
    KV_CHECK(c, io_write_file(file.c_str(), big.data, big.len));

    CliConfig cfg;
    cfg.port = 0; // the OS's pick: never one another test, or a socket in TIME-WAIT, holds
    cfg.no_stdin = true;
    cli_configure(cfg);
    const ModuleDesc* const list[] = {&platform_module, &cli_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    u16 port = cli_port(e);
    KV_CHECK(c, port != 0);
    KV_CHECK(c, platform_io(e)->mount(dir.c_str(), "/assets"));
    NetSocket sock;
    KV_CHECK(c, net_connect_local_now(port, &sock, 2.0));
    Array<char> got{};

    // `#7 bytes 300`, the 300 bytes, `#7 ok`.
    KV_CHECK(c, ask(e, sock, "#7", "cat /assets/b.bin", got));
    const char head[] = "#7 bytes 300\n";
    usize hl = sizeof head - 1;
    KV_CHECK(c, got.len == hl + 300 + 6 && !memcmp(got.data, head, hl) && !memcmp(got.data + hl, bin, 300) && !memcmp(got.data + hl + 300, "#7 ok\n", 6));

    // 200 KiB: the frame's line, every byte, the status.
    KV_CHECK(c, ask(e, sock, "#11", "cat /assets/big.bin", got));
    const char bhead[] = "#11 bytes 204800\n";
    usize bl = sizeof bhead - 1;
    KV_CHECK(c, got.len == bl + big.len + 7 && !memcmp(got.data, bhead, bl) && !memcmp(got.data + bl, big.data, big.len) && !memcmp(got.data + bl + big.len, "#11 ok\n", 7));
    big.free();

    // An object is refused: no frame, the reason on the status line.
    KV_CHECK(c, !ask(e, sock, "#8", "cat /clock/rate", got) && strstr(got.data, "#8 err /clock/rate is an object") && !strstr(got.data, "bytes"));

    // A line of 6,000 bytes, past the 1,023 the protocol once had: the path comes back whole.
    LocalPath line, path;
    path.set("/assets");
    while (path.len() < 6000) path.append("/abcdefghi");
    line.setf("print %s", path.c_str());
    KV_CHECK(c, !ask(e, sock, "#9", line.c_str(), got) && strstr(got.data, path.c_str()));
    // And the session still answers after it.
    KV_CHECK(c, ask(e, sock, "#10", "pwd", got) && !strcmp(got.data, "#10 /\n#10 ok\n"));

    // A peer that asks and half-closes (`echo ... | nc -N`) still gets its whole answer,
    // 200 KiB of it queued when its end was read, and then the session's end.
    NetSocket once;
    KV_CHECK(c, net_connect_local_now(port, &once, 2.0) && once.write_str("#12 cat /assets/big.bin\n") && once.shut_write(2.0));
    got.len = 0;
    bool ended = false;
    for (f64 t0 = time_now(); !ended && time_now() - t0 < 5.0;) {
        engine_frame(e, 1.0 / 60.0);
        char buf[4096];
        for (i32 n; (n = once.read(buf, sizeof buf)) != 0;) {
            if (n < 0) { ended = true; break; }
            memcpy(got.push_n((u32)n), buf, (usize)n);
        }
        if (!ended) time_sleep(0.002);
    }
    const char ohead[] = "#12 bytes 204800\n";
    usize ol = sizeof ohead - 1;
    KV_CHECK(c, ended && once.closed && once.error == 0);
    KV_CHECK(c, got.len == ol + 204800 + 7 && !memcmp(got.data, ohead, ol) && !memcmp(got.data + got.len - 7, "#12 ok\n", 7));
    once.close();
    once.out.free();

    sock.close();
    sock.out.free();
    got.free();
    engine_shutdown(e);
    cli_configure(CliConfig{});
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}
