// Korvid core: PathBuf, a path of any length (docs/design/paths.md, Decided 4). Inline while
// it fits, which nearly every path does, so keeping one allocates nothing; on the heap when
// it does not, so a path twelve directories down a network share works, a little slower.
//
//   PathBuf p;                      // zero-initialized: empty, ""
//   p.set(dir);
//   p.append("/");
//   p.append(name);
//   p.appendf("@%g", px);
//   use(p.c_str(), p.len());
//   p.free();                       // gives back the heap's bytes, if it took any
//
// Plain data, like Array: copying one copies its heap pointer, and only free() gives the
// bytes back, so a copy is a view until one of them is freed or grows. It is relocatable: a
// record holding one may be moved by memcpy (a Pool's or an Array's growth, a Map's values).
// Out of memory, a growth stops the program (array_grow_failed), as Array::push does.
#pragma once
#include "korvid/core/memory.h"
#include <stdarg.h>

namespace kv {

constexpr u32 KV_PATHBUF_INLINE = 120; // bytes held inline, NUL included: the struct is 128

struct PathBuf {
    u32 n   = 0; // bytes, not counting the NUL
    u32 cap = 0; // 0: inline; else the heap block's size, NUL included
    union {
        char inline_[KV_PATHBUF_INLINE] = {};
        struct { Allocator* alloc; char* heap; } h;
    };

    // The bytes, NUL-ended. Tests `cap` on every read rather than keeping a pointer to
    // inline_: a pointer into the struct itself would be left behind when the struct is moved
    // by memcpy, and the test is what keeps a PathBuf relocatable.
    const char* c_str() const { return cap ? h.heap : inline_; }
    char*       data() { return cap ? h.heap : inline_; }
    u32         len() const { return n; }
    bool        empty() const { return n == 0; }
    u32         capacity() const { return cap ? cap : KV_PATHBUF_INLINE; } // NUL included

    // Room for `chars` bytes and a NUL. A growth past the inline bytes takes them from `a`
    // (null: the general allocator); one already on the heap grows on its own allocator.
    void reserve(usize chars, Allocator* a = nullptr);
    // set and append take bytes from anywhere, this PathBuf's own included.
    void set(const char* s, Allocator* a = nullptr);              // null: ""
    void set(const char* s, usize len, Allocator* a = nullptr);   // len bytes of s, which may hold no NUL
    void append(const char* s, Allocator* a = nullptr);
    void append(const char* s, usize len, Allocator* a = nullptr);
    void append(char c, Allocator* a = nullptr);
    // format(), grown to the result. No argument may point into this PathBuf.
    void setf(const char* fmt, ...) KV_PRINTF(2, 3);
    void appendf(const char* fmt, ...) KV_PRINTF(2, 3);
    void vappendf(const char* fmt, va_list args, Allocator* a = nullptr);
    void truncate(u32 len);                                       // no-op when len >= len()
    void clear() { truncate(0); }
    // Gives back the heap's bytes; empty and inline after.
    void free();
};

// A PathBuf for a function's own use, freed when it goes out of scope: what a local
// `char path[N]` becomes. Not copied or moved; a record keeps a PathBuf.
//   LocalPath full;
//   full.setf("%s%s", dir, name);
//   if (os_path_kind(full.c_str()) == OsPathKind::File) ...
struct LocalPath : PathBuf {
    LocalPath() = default;
    explicit LocalPath(const char* s) { set(s); }
    LocalPath(const LocalPath&) = delete;
    LocalPath& operator=(const LocalPath&) = delete;
    ~LocalPath() { free(); }
};

// ---- resolving (docs/design/paths.md, "Read where it is written") ----------------------

// What a path resolved to, or why it did not.
enum class PathError : u8 {
    None,
    AboveRoot,   // a ".." past "/": a file's path that leaves its tree
    NotUtf8,     // a segment that is not valid UTF-8
    Nul,         // a NUL inside the text (the length form)
    NoBase,      // a relative path with no base, or a base that is not absolute
};
const char* path_error_name(PathError e); // "above the root", ...

enum PathResolveFlags : u32 {
    PathClampAtRoot = 1, // ".." at "/" stays at "/", as a shell's cd does (the CLI); else AboveRoot
};

// The one rule for a path in the tree (engine slice 15, P3). `text` starting with '/' is
// absolute, from the root; otherwise it is read against `base`, an absolute directory (the
// directory of the file it is written in; "/assets" for C++). Repeated '/' are folded, "."
// dropped, ".." takes one segment off. '/' and '\\' are both separators, so a path written
// on Windows reads on macOS and Linux as it does there; `out` is written with '/'. It is the absolute
// result ("/" for the root itself), of any length; on an error it is empty.
//
//   path_resolve("/assets/mygame", "../stylepacks/brown.kimb", out)  /assets/stylepacks/brown.kimb
//   path_resolve("/assets/mygame", "/assets/krome/std.kimb", out)    /assets/krome/std.kimb
//   path_resolve("/assets", "../../x", out)                          AboveRoot
PathError path_resolve(const char* base, const char* text, PathBuf& out, u32 flags = 0);
PathError path_resolve(const char* base, const char* text, usize len, PathBuf& out, u32 flags = 0);
// The directory of an absolute path: "/assets/a/b.kim" is "/assets/a"; "/x" is "/".
void      path_dir(const char* path, PathBuf& out);
// Whether an absolute, resolved path is the directory `dir` (absolute, resolved) or under it,
// without regard to case, as the tree finds files: "/assets/Skins/blue/a.png" is within
// "/assets/skins/blue"; "/assets/skins/bluer/a.png" is not. "/" holds everything.
bool      path_within(const char* path, const char* dir);

static_assert(sizeof(PathBuf) == 128, "PathBuf is 128 bytes");
static_assert(__is_trivially_copyable(PathBuf), "PathBuf is plain data, moved by memcpy");

} // namespace kv
