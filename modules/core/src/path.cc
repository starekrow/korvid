// Korvid core: PathBuf (path.h).
#include "korvid/core/path.h"
#include "korvid/core/array.h"
#include "korvid/core/format.h"
#include "korvid/core/utf8.h"
#include <string.h>

namespace kv {

void PathBuf::reserve(usize chars, Allocator* a) {
    if (chars + 1 <= capacity()) return;
    Allocator* al = cap ? h.alloc : (a ? a : mem_general());
    if (chars + 1 > 0xffffffffu) array_grow_failed(al, chars + 1);
    usize want = capacity() * 2;
    if (want < chars + 1) want = chars + 1;
    if (want > 0xffffffffu) want = chars + 1;
    char* p = (char*)alloc_in(al, want, 1);
    if (!p) array_grow_failed(al, want);
    memcpy(p, c_str(), (usize)n + 1);
    if (cap) free_in(h.alloc, h.heap, cap);
    h.alloc = al;
    h.heap  = p;
    cap     = (u32)want;
}

void PathBuf::set(const char* s, Allocator* a) { set(s, s ? strlen(s) : 0, a); }

void PathBuf::set(const char* s, usize len, Allocator* a) {
    // s may be inside this buffer (p.set(p.c_str() + 3)): kept through a growth by the copy
    // reserve makes first, then moved down.
    if (len && s >= c_str() && s < c_str() + capacity()) {
        usize off = (usize)(s - c_str());
        memmove(data(), data() + off, len);
        n = (u32)len;
        data()[n] = 0;
        return;
    }
    n = 0;
    data()[0] = 0;
    append(s, len, a);
}

void PathBuf::append(const char* s, Allocator* a) { if (s) append(s, strlen(s), a); }

void PathBuf::append(const char* s, usize len, Allocator* a) {
    if (!len) return;
    // s may be inside this buffer (p.append(p.c_str())): its offset survives a growth.
    bool self = s >= c_str() && s < c_str() + capacity();
    usize off = self ? (usize)(s - c_str()) : 0;
    reserve((usize)n + len, a);
    if (self) s = c_str() + off;
    memmove(data() + n, s, len);
    n += (u32)len;
    data()[n] = 0;
}

void PathBuf::append(char c, Allocator* a) {
    reserve((usize)n + 1, a);
    data()[n++] = c;
    data()[n] = 0;
}

void PathBuf::vappendf(const char* fmt, va_list args, Allocator* a) {
    va_list again;
    va_copy(again, args);
    i32 k = vformat(data() + n, capacity() - n, fmt, args);
    if (k > 0 && (usize)n + (usize)k + 1 > capacity()) {
        reserve((usize)n + (usize)k, a);
        vformat(data() + n, capacity() - n, fmt, again);
    }
    va_end(again);
    if (k > 0) n += (u32)k;
    data()[n] = 0;
}

void PathBuf::setf(const char* fmt, ...) {
    clear();
    va_list args;
    va_start(args, fmt);
    vappendf(fmt, args);
    va_end(args);
}

void PathBuf::appendf(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vappendf(fmt, args);
    va_end(args);
}

void PathBuf::truncate(u32 len) {
    if (len >= n) return;
    n = len;
    data()[n] = 0;
}

const char* path_error_name(PathError e) {
    switch (e) {
    case PathError::None:      return "none";
    case PathError::AboveRoot: return "above the root";
    case PathError::NotUtf8:   return "not UTF-8";
    case PathError::Nul:       return "a NUL in it";
    case PathError::NoBase:    return "relative, with no base to read it against";
    }
    return "?";
}

namespace {

// A separator: '/', or '\\' as Windows writes one, so a path written on one OS reads on all.
inline bool sep(char c) { return c == '/' || c == '\\'; }

// Appends `len` bytes of segments onto `out` (absolute, "/" at least), applying "." and "..".
PathError walk(const char* p, usize len, PathBuf& out, u32 flags) {
    const char* end = p + len;
    while (p < end) {
        while (p < end && sep(*p)) ++p;
        if (p == end) break;
        const char* seg = p;
        while (p < end && !sep(*p)) ++p;
        usize n = (usize)(p - seg);
        if (n == 1 && seg[0] == '.') continue;
        if (n == 2 && seg[0] == '.' && seg[1] == '.') {
            u32 k = out.len();
            if (k <= 1) { if (flags & PathClampAtRoot) continue; return PathError::AboveRoot; }
            while (k > 1 && out.c_str()[k - 1] != '/') --k;
            out.truncate(k > 1 ? k - 1 : 1);
            continue;
        }
        if (!utf8_valid(seg, n)) return PathError::NotUtf8;
        if (out.len() > 1) out.append('/');
        out.append(seg, n);
    }
    return PathError::None;
}

} // namespace

PathError path_resolve(const char* base, const char* text, PathBuf& out, u32 flags) {
    return path_resolve(base, text, text ? strlen(text) : 0, out, flags);
}

PathError path_resolve(const char* base, const char* text, usize len, PathBuf& out, u32 flags) {
    out.clear();
    if (!text) text = "";
    if (memchr(text, 0, len)) return PathError::Nul;
    PathError e = PathError::None;
    out.set("/");
    if (!len || !sep(text[0])) {
        if (!base || !sep(base[0])) { out.clear(); return PathError::NoBase; }
        e = walk(base, strlen(base), out, flags);
    }
    if (e == PathError::None) e = walk(text, len, out, flags);
    if (e != PathError::None) out.clear();
    return e;
}

void path_dir(const char* path, PathBuf& out) {
    const char* slash = nullptr;
    if (path) for (const char* p = path; *p; ++p) if (sep(*p)) slash = p;
    if (!slash) { out.clear(); return; }
    out.set(path, slash == path ? 1 : (usize)(slash - path));
}

bool path_within(const char* path, const char* dir) {
    if (!path || !dir) return false;
    usize dn = strlen(dir);
    while (dn > 1 && dir[dn - 1] == '/') --dn;
    if (dn == 1 && dir[0] == '/') return path[0] == '/';
    LocalPath fp, fd;
    utf8_fold(path, strlen(path), fp);
    utf8_fold(dir, dn, fd);
    if (fp.len() < fd.len() || memcmp(fp.c_str(), fd.c_str(), fd.len()) != 0) return false;
    char next = fp.c_str()[fd.len()];
    return next == 0 || next == '/';
}

void PathBuf::free() {
    if (cap) free_in(h.alloc, h.heap, cap);
    cap = 0;
    n = 0;
    inline_[0] = 0;
}

} // namespace kv
