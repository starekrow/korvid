// PathBuf (path.h): inline while it fits, on the heap past 119 bytes, whole at 5,000 bytes,
// relocatable by memcpy in either form, its own bytes taken by set and append, formatted to
// any length, and nothing left on the heap once freed.
#include "korvid/core/path.h"
#include "korvid/core/array.h"
#include "korvid/core/test.h"
#include <string.h>

void test_path(kv::TestCtx& c) {
    using namespace kv;
    c.begin("path");

    // Empty, zero-initialized; inline up to 119 bytes.
    PathBuf p;
    KV_CHECK(c, p.empty() && p.len() == 0 && p.c_str()[0] == 0 && p.capacity() == KV_PATHBUF_INLINE);
    p.set("assets/");
    p.append("krome");
    p.append('/');
    p.appendf("%s.%s", "std", "kimb");
    KV_CHECK(c, !strcmp(p.c_str(), "assets/krome/std.kimb") && p.len() == 21 && p.cap == 0);
    char fill[400];
    memset(fill, 'a', sizeof fill);
    p.set(fill, 119);
    KV_CHECK(c, p.len() == 119 && p.cap == 0 && p.c_str()[119] == 0);

    // One more byte: the heap, the bytes kept.
    p.append('b');
    KV_CHECK(c, p.len() == 120 && p.cap >= 121 && p.c_str()[119] == 'b' && p.c_str()[120] == 0 && !memcmp(p.c_str(), fill, 119));

    // 5,000 bytes, a segment at a time; then truncated and formatted past the inline size.
    PathBuf q;
    for (u32 i = 0; i < 500; ++i) q.appendf("/seg%06u", i);
    KV_CHECK(c, q.len() == 5000 && strlen(q.c_str()) == 5000 && !strncmp(q.c_str() + 4990, "/seg000499", 10));
    q.truncate(10);
    KV_CHECK(c, q.len() == 10 && !strcmp(q.c_str(), "/seg000000") && q.cap > KV_PATHBUF_INLINE); // the heap stays
    q.setf("%.*s|%d", 300, fill, 7);
    KV_CHECK(c, q.len() == 302 && q.c_str()[300] == '|' && q.c_str()[301] == '7');

    // Relocatable: moved by memcpy, inline and on the heap, it reads the same.
    PathBuf small;
    small.set("a/b.png");
    alignas(PathBuf) unsigned char moved[2][sizeof(PathBuf)];
    memcpy(moved[0], (const void*)&small, sizeof small);
    memset((void*)&small, 0xcd, sizeof small);
    memcpy(moved[1], (const void*)&q, sizeof q);
    const PathBuf& m0 = *(const PathBuf*)moved[0];
    const PathBuf& m1 = *(const PathBuf*)moved[1];
    KV_CHECK(c, !strcmp(m0.c_str(), "a/b.png") && m1.len() == 302 && m1.c_str()[300] == '|');
    // In an Array that grows (memcpy), each element's bytes go with it.
    Array<PathBuf> list{};
    for (u32 i = 0; i < 40; ++i) { PathBuf e; e.setf("item/%u/%.*s", i, (int)(i * 5), fill); list.push(e); }
    bool all = true;
    for (u32 i = 0; i < 40; ++i) all = all && list[i].len() == (u32)(strlen("item//") + (i < 10 ? 1 : 2) + i * 5) && !strncmp(list[i].c_str(), "item/", 5);
    KV_CHECK(c, all);
    for (PathBuf& e : list) e.free();
    list.free();

    // Its own bytes: a suffix set, itself appended, across the move to the heap.
    PathBuf s;
    s.set("abc/def");
    s.set(s.c_str() + 4);
    KV_CHECK(c, !strcmp(s.c_str(), "def"));
    s.set(fill, 100);
    s.append(s.c_str(), s.len()); // 200 bytes: grows while reading itself
    KV_CHECK(c, s.len() == 200 && !memcmp(s.c_str(), fill, 200));

    // Freed: empty and inline, ready again.
    p.free();
    *(PathBuf*)moved[1] = PathBuf{}; // q's heap block is now m1's: freed once, through q
    q.free();
    s.free();
    KV_CHECK(c, p.empty() && p.cap == 0 && q.cap == 0 && s.cap == 0 && !strcmp(p.c_str(), ""));
    p.set(nullptr);
    KV_CHECK(c, p.empty());
}
