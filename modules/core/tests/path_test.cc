// PathBuf (path.h): inline while it fits, on the heap past 119 bytes, whole at 5,000 bytes,
// relocatable by memcpy in either form, its own bytes taken by set and append, formatted to
// any length, and nothing left on the heap once freed. path_resolve: the design record's
// examples, every way above the root, the CLI's clamp, every refusal, 5,000 bytes.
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

    // path_resolve: the record's examples (docs/design/paths.md, "Read where it is written").
    LocalPath r;
    auto is = [&](const char* base, const char* text, const char* want, u32 flags = 0) {
        return path_resolve(base, text, r, flags) == PathError::None && !strcmp(r.c_str(), want);
    };
    KV_CHECK(c, is("/assets/mygame", "../stylepacks/brown.kimb", "/assets/stylepacks/brown.kimb"));
    KV_CHECK(c, is("/assets/mygame/ui", "../../stylepacks/brown.kimb", "/assets/stylepacks/brown.kimb"));
    KV_CHECK(c, is("/assets/mygame", "/assets/krome/std.kimb", "/assets/krome/std.kimb")); // absolute: the base unread
    KV_CHECK(c, is("/assets", "rocks/rock.png", "/assets/rocks/rock.png"));                 // C++'s base
    KV_CHECK(c, is("/assets", "./rocks//./rock.png", "/assets/rocks/rock.png"));
    KV_CHECK(c, is("/assets", "x/../rocks/rock.png", "/assets/rocks/rock.png"));
    KV_CHECK(c, is("/assets/", "rocks/", "/assets/rocks"));                                // trailing separators folded
    KV_CHECK(c, is("/assets", "", "/assets") && is("/", ".", "/") && is("/a", "..", "/"));
    KV_CHECK(c, is("/a/./b//c", "d", "/a/b/c/d"));                                         // the base walked too
    // A backslash is a separator as '/' is: a path as Windows writes it reads the same everywhere.
    KV_CHECK(c, is("/a", "b\\c.png", "/a/b/c.png") && is("/assets", "ui\\..\\rocks\\\\rock.png", "/assets/rocks/rock.png"));
    KV_CHECK(c, is("/a", "\\x\\y", "/x/y") && is("\\assets\\mygame", "..\\stylepacks/brown.kimb", "/assets/stylepacks/brown.kimb"));
    path_dir("/a\\b.kim", r);
    KV_CHECK(c, !strcmp(r.c_str(), "/a"));
    KV_CHECK(c, is("/assets", "\xC3\xA9t\xC3\xA9/caf\xC3\xA9.png", "/assets/\xC3\xA9t\xC3\xA9/caf\xC3\xA9.png"));
    // Above the root: every way there, from a file's path; the CLI's clamp keeps it at "/".
    KV_CHECK(c, path_resolve("/assets", "../../x", r) == PathError::AboveRoot && r.empty());
    KV_CHECK(c, path_resolve("/", "..", r) == PathError::AboveRoot && path_resolve("/a", "../..", r) == PathError::AboveRoot);
    KV_CHECK(c, path_resolve("/x", "/../y", r) == PathError::AboveRoot && path_resolve("/../x", "y", r) == PathError::AboveRoot);
    KV_CHECK(c, is("/", "..", "/", PathClampAtRoot) && is("/a", "../../../b", "/b", PathClampAtRoot));
    // Refused: no base for a relative path, a base that is not absolute, a NUL, bad UTF-8.
    KV_CHECK(c, path_resolve(nullptr, "a", r) == PathError::NoBase && path_resolve("assets", "a", r) == PathError::NoBase);
    KV_CHECK(c, path_resolve(nullptr, "/a", r) == PathError::None && !strcmp(r.c_str(), "/a")); // absolute: no base needed
    KV_CHECK(c, path_resolve("/a", "b\0c", 3, r) == PathError::Nul);
    KV_CHECK(c, path_resolve("/a", "b/\xFF/c", r) == PathError::NotUtf8 && path_resolve("/a", "\xC3", r) == PathError::NotUtf8);
    KV_CHECK(c, !strcmp(path_error_name(PathError::AboveRoot), "above the root"));
    // Any length: 5,000 bytes of segments and as many "..", back to the base.
    LocalPath deep;
    for (u32 i = 0; i < 500; ++i) deep.append("seg00000/");
    for (u32 i = 0; i < 500; ++i) deep.append("../");
    deep.append("x");
    KV_CHECK(c, deep.len() > 5000 && is("/assets", deep.c_str(), "/assets/x"));
    // path_dir.
    path_dir("/assets/a/b.kim", r); KV_CHECK(c, !strcmp(r.c_str(), "/assets/a"));
    path_dir("/x", r);              KV_CHECK(c, !strcmp(r.c_str(), "/"));
    // path_within: the directory itself or under it, without regard to case.
    KV_CHECK(c, path_within("/assets/skins/blue/a.png", "/assets/skins/blue"));
    KV_CHECK(c, path_within("/assets/Skins/BLUE/img/a.png", "/assets/skins/blue/"));
    KV_CHECK(c, path_within("/assets/skins/blue", "/assets/skins/blue"));
    KV_CHECK(c, !path_within("/assets/skins/bluer/a.png", "/assets/skins/blue"));
    KV_CHECK(c, !path_within("/assets/mygame/save.json", "/assets/skins/blue"));
    KV_CHECK(c, path_within("/anything", "/"));
}
