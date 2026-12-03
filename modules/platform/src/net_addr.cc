// Korvid platform: NetAddr read from text and written back (net.h, net slice 1 N1). The
// engine's own parser: inet_pton and inet_aton differ between the C libraries on exactly
// the forms refused here (short and hex dotted forms, leading zeros), and neither does a
// scope or a port. The one thing asked of the OS is an interface's index for a scope given
// by name (net_scope_index, net_internal.h).
#include "net_internal.h"
#include "korvid/core/format.h"
#include <string.h>

namespace kv {

namespace {

constexpr u32 kScopeName = 64; // an interface's name, its NUL included: longer is no interface

bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }

i32 hex_value(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

// A decimal number of at most `max_digits` digits and no leading zero (but "0" itself), at
// most `max`. The count of characters read, or 0.
u32 read_decimal(const char* s, const char* end, u32 max_digits, u32 max, u32* out) {
    u32 n = 0, v = 0;
    while (s + n < end && is_digit(s[n])) {
        if (n == max_digits) return 0;
        v = v * 10 + (u32)(s[n] - '0');
        ++n;
    }
    if (n == 0 || (n > 1 && s[0] == '0') || v > max) return 0;
    *out = v;
    return n;
}

// Four dotted parts, the whole of [s, end).
bool read_v4(const char* s, const char* end, u8* ip) {
    for (u32 i = 0; i < 4; ++i) {
        u32 v = 0;
        u32 n = read_decimal(s, end, 3, 255, &v);
        if (!n) return false;
        ip[i] = (u8)v;
        s += n;
        if (i < 3) { if (s >= end || *s != '.') return false; ++s; }
    }
    return s == end;
}

// An IPv6 address without its scope, the whole of [s, end): groups of one to four hex
// digits, `::` once for one or more zero groups, the last 32 bits dotted if written so.
bool read_v6(const char* s, const char* end, u8* ip) {
    u16 groups[8];
    u32 count = 0;
    i32 gap = -1; // the index of the group `::` stands before
    if (end - s >= 2 && s[0] == ':' && s[1] == ':') { gap = 0; s += 2; }
    else if (s < end && *s == ':') return false; // one leading colon
    while (s < end) {
        if (count == 8) return false;
        // The dotted tail: only where 32 bits are left to fill, and only at the end.
        const char* p = s;
        while (p < end && is_digit(*p)) ++p;
        if (p < end && *p == '.') {
            u8 v4[4];
            if (count > 6 || !read_v4(s, end, v4)) return false;
            groups[count++] = (u16)(v4[0] << 8 | v4[1]);
            groups[count++] = (u16)(v4[2] << 8 | v4[3]);
            s = end;
            break;
        }
        u32 v = 0, n = 0;
        while (s + n < end && hex_value(s[n]) >= 0) {
            if (n == 4) return false;
            v = v << 4 | (u32)hex_value(s[n]);
            ++n;
        }
        if (n == 0) return false;
        groups[count++] = (u16)v;
        s += n;
        if (s == end) break;
        if (*s != ':') return false;
        ++s;
        if (s < end && *s == ':') {
            if (gap >= 0) return false; // a second `::`
            gap = (i32)count;
            ++s;
        } else if (s == end) {
            return false; // a trailing single colon
        }
    }
    if (gap < 0) { if (count != 8) return false; }
    else if (count > 7) return false; // `::` stands for at least one group
    u16 full[8] = {};
    u32 before = gap < 0 ? count : (u32)gap;
    for (u32 i = 0; i < before; ++i) full[i] = groups[i];
    for (u32 i = before; i < count; ++i) full[8 - (count - i)] = groups[i];
    for (u32 i = 0; i < 8; ++i) { ip[i * 2] = (u8)(full[i] >> 8); ip[i * 2 + 1] = (u8)full[i]; }
    return true;
}

// ::ffff:a.b.c.d
bool is_v4_mapped(const u8* ip) {
    for (u32 i = 0; i < 10; ++i) if (ip[i]) return false;
    return ip[10] == 0xff && ip[11] == 0xff;
}

// An interface's index, or its name asked of the OS. False for neither.
bool read_scope(const char* s, const char* end, u32* scope) {
    if (s == end) return false;
    bool digits = true;
    for (const char* p = s; p < end; ++p) if (!is_digit(*p)) digits = false;
    if (digits) return read_decimal(s, end, 10, 0xffffffffu, scope) != 0 && *scope != 0;
    char name[kScopeName];
    if ((usize)(end - s) >= sizeof name) return false;
    memcpy(name, s, (usize)(end - s));
    name[end - s] = 0;
    *scope = net_scope_index(name);
    return *scope != 0;
}

bool parse(const char* text, NetAddr* out, u16 default_port) {
    const char* end = text + strlen(text);
    const char* addr = text;
    const char* addr_end = end;
    const char* port_at = nullptr; // the first digit of a port, when one is written
    bool v6 = false;
    if (*text == '[') {
        const char* close = (const char*)memchr(text, ']', (usize)(end - text));
        if (!close) return false;
        addr = text + 1;
        addr_end = close;
        v6 = true; // brackets are an IPv6 address's
        if (close + 1 != end) {
            if (close[1] != ':') return false;
            port_at = close + 2;
        }
    } else {
        u32 colons = 0;
        const char* last = nullptr;
        for (const char* p = text; p < end; ++p) if (*p == ':') { ++colons; last = p; }
        if (colons == 1) { addr_end = last; port_at = last + 1; } // a.b.c.d:port
        else if (colons > 1) v6 = true;                            // a bare IPv6 address: no port follows
    }
    u32 port = default_port;
    if (port_at) {
        u32 n = read_decimal(port_at, end, 5, 65535, &port);
        if (!n || port_at + n != end) return false;
    }
    out->port = (u16)port;
    if (!v6) {
        if (!read_v4(addr, addr_end, out->ip)) return false;
        out->family = NetFamily::V4;
        return true;
    }
    const char* percent = (const char*)memchr(addr, '%', (usize)(addr_end - addr));
    const char* ip_end = percent ? percent : addr_end;
    if (!read_v6(addr, ip_end, out->ip)) return false;
    if (is_v4_mapped(out->ip)) {
        if (percent) return false; // an IPv4 address has no scope
        memmove(out->ip, out->ip + 12, 4);
        memset(out->ip + 4, 0, 12);
        out->family = NetFamily::V4;
        return true;
    }
    if (percent && !read_scope(percent + 1, addr_end, &out->scope)) return false;
    out->family = NetFamily::V6;
    return true;
}

} // namespace

bool NetAddr::is_loopback() const {
    if (family == NetFamily::V4) return ip[0] == 127;
    if (family != NetFamily::V6) return false;
    for (u32 i = 0; i < 15; ++i) if (ip[i]) return false;
    return ip[15] == 1;
}

bool NetAddr::is_any() const {
    if (family == NetFamily::None) return false;
    u32 n = family == NetFamily::V4 ? 4 : 16;
    for (u32 i = 0; i < n; ++i) if (ip[i]) return false;
    return true;
}

bool NetAddr::is_link_local() const {
    if (family == NetFamily::V4) return ip[0] == 169 && ip[1] == 254;
    return family == NetFamily::V6 && ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80;
}

bool NetAddr::is_multicast() const {
    if (family == NetFamily::V4) return (ip[0] & 0xf0) == 224;
    return family == NetFamily::V6 && ip[0] == 0xff;
}

bool net_addr_parse(const char* text, NetAddr* out, u16 default_port) {
    *out = NetAddr{};
    if (!text || !*text) return false;
    if (parse(text, out, default_port)) return true;
    *out = NetAddr{};
    return false;
}

void net_addr_format(const NetAddr& a, char* out, u32 cap, bool with_port) {
    if (cap == 0) return;
    char ip[48];
    if (a.family == NetFamily::V4) {
        format(ip, sizeof ip, "%u.%u.%u.%u", a.ip[0], a.ip[1], a.ip[2], a.ip[3]);
        if (with_port) format(out, cap, "%s:%u", ip, a.port);
        else format(out, cap, "%s", ip);
        return;
    }
    if (a.family != NetFamily::V6) { format(out, cap, "none"); return; }
    u16 g[8];
    for (u32 i = 0; i < 8; ++i) g[i] = (u16)(a.ip[i * 2] << 8 | a.ip[i * 2 + 1]);
    // RFC 5952: the longest run of zero groups, two at least, the first of equals.
    u32 best = 8, best_len = 1;
    for (u32 i = 0; i < 8;) {
        u32 j = i;
        while (j < 8 && g[j] == 0) ++j;
        if (j - i > best_len) { best = i; best_len = j - i; }
        i = j > i ? j : i + 1;
    }
    u32 n = 0;
    for (u32 i = 0; i < 8;) {
        if (i == best) {
            ip[n++] = ':'; ip[n++] = ':';
            i += best_len;
            continue;
        }
        if (i != 0 && i != best + best_len) ip[n++] = ':';
        n += (u32)format(ip + n, sizeof ip - n, "%x", g[i]);
        ++i;
    }
    ip[n] = 0;
    char scope[16] = "";
    if (a.scope) format(scope, sizeof scope, "%%%u", a.scope);
    if (with_port) format(out, cap, "[%s%s]:%u", ip, scope, a.port);
    else format(out, cap, "%s%s", ip, scope);
}

bool net_addr_equal(const NetAddr& a, const NetAddr& b, bool with_port) {
    if (a.family != b.family || a.scope != b.scope) return false;
    if (with_port && a.port != b.port) return false;
    return memcmp(a.ip, b.ip, a.family == NetFamily::V4 ? 4 : 16) == 0;
}

NetAddr net_addr_loopback(NetFamily f, u16 port) {
    NetAddr a;
    a.family = f;
    a.port = port;
    if (f == NetFamily::V4) { a.ip[0] = 127; a.ip[3] = 1; }
    else if (f == NetFamily::V6) a.ip[15] = 1;
    else a.port = 0;
    return a;
}

NetAddr net_addr_any(NetFamily f, u16 port) {
    NetAddr a;
    a.family = f;
    a.port = f == NetFamily::None ? (u16)0 : port;
    return a;
}

static_assert(sizeof(NetAddr) == 24, "NetAddr is 24 bytes of plain data");

} // namespace kv
