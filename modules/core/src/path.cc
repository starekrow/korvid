// Korvid core: PathBuf (path.h).
#include "korvid/core/path.h"
#include "korvid/core/array.h"
#include "korvid/core/format.h"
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

void PathBuf::free() {
    if (cap) free_in(h.alloc, h.heap, cap);
    cap = 0;
    n = 0;
    inline_[0] = 0;
}

} // namespace kv
