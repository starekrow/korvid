#include "korvid/core/cli.h"
#include "korvid/core/format.h"
#include "korvid/core/engine.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

namespace kv {

void CliContext::vprint(const char* fmt, va_list args) {
    if (!sink) return;
    LocalPath line;
    line.vappendf(fmt, args);
    sink(user, line.c_str());
}

void CliContext::bytes(const void* data, usize n) {
    if (bytes_sink) { bytes_sink(user, data, n); return; }
    const u8* p = (const u8*)data;
    for (usize at = 0; at < n; at += 16) {
        char line[96];
        int k = format(line, sizeof line, "%08llx ", (unsigned long long)at);
        for (usize i = at; i < at + 16; ++i) k += i < n ? format(line + k, sizeof line - (usize)k, " %02x", p[i]) : format(line + k, sizeof line - (usize)k, "   ");
        k += format(line + k, sizeof line - (usize)k, "  ");
        for (usize i = at; i < at + 16 && i < n; ++i) line[k++] = p[i] >= 32 && p[i] < 127 ? (char)p[i] : '.';
        line[k] = 0;
        if (sink) sink(user, line);
    }
}

void CliContext::print(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprint(fmt, args);
    va_end(args);
}

void CliContext::fail(const char* fmt, ...) {
    if (failed) return; // the first reason stands
    failed = true;
    va_list args;
    va_start(args, fmt);
    error.clear();
    error.vappendf(fmt, args);
    va_end(args);
}

bool cli_arg_f32(CliContext& ctx, const char* arg, const char* what, f32* out) {
    char* end = nullptr;
    errno = 0;
    double v = strtod(arg ? arg : "", &end);
    if (!arg || end == arg || *end || errno) { ctx.fail("%s: '%s' is not a number", what, arg ? arg : ""); return false; }
    *out = (f32)v;
    return true;
}

bool cli_arg_u32(CliContext& ctx, const char* arg, const char* what, u32* out) {
    char* end = nullptr;
    errno = 0;
    unsigned long v = strtoul(arg ? arg : "", &end, 10);
    if (!arg || end == arg || *end || errno || v > 0xFFFFFFFFul) { ctx.fail("%s: '%s' is not a count", what, arg ? arg : ""); return false; }
    *out = (u32)v;
    return true;
}

} // namespace kv

namespace kv {

bool cli_resolve(CliContext& ctx, const char* arg, PathBuf& out) {
    // "@name[/rest]": the named entity's row under /ktables.
    LocalPath named;
    if (arg && arg[0] == '@') {
        const char* slash = strchr(arg, '/');
        LocalPath name;
        name.set(arg + 1, slash ? (usize)(slash - arg - 1) : strlen(arg + 1));
        Handle h = engine_entity_find(*ctx.engine, name.c_str());
        KTable* t = h.is_null() ? nullptr : engine_ktable_of(*ctx.engine, h);
        if (!t) { ctx.fail("nothing is called '%s'", name.c_str()); return false; }
        char ktable[KV_KTABLE_NAME_MAX];
        usize i = 0;
        for (; t->name[i] && i + 1 < sizeof ktable; ++i) ktable[i] = t->name[i] == '.' ? '/' : t->name[i];
        ktable[i] = 0;
        named.setf("/ktables/%s/%u%s", ktable, h.index(), slash ? slash : "");
        arg = named.c_str();
    }
    // The tree's one rule (path_resolve), clamped at "/" as a shell's cd is: a session is not a file.
    const char* base = ctx.cwd && !ctx.cwd->empty() ? ctx.cwd->c_str() : "/";
    PathError e = path_resolve(base, arg ? arg : "", out, PathClampAtRoot);
    if (e != PathError::None) { ctx.fail("%s: %s", arg ? arg : "", path_error_name(e)); return false; }
    return true;
}

bool CliTree::add(const char* full_name, bool container, const char* summary) {
    if (!more) return false;
    if (full_name[0] == '/') ++full_name; // an asset's path, listed from its root
    usize dlen = strlen(dir);
    if (strncmp(full_name, dir, dlen) != 0) return true;
    const char* rest = full_name + dlen;
    if (!*rest) return true;
    const char* slash = strchr(rest, '/');
    if (!slash && !container) { more = emit(user, rest, summary ? summary : ""); return more; }
    // A directory: the first component, whole, once.
    LocalPath name;
    name.set(rest, slash ? (usize)(slash - rest) : strlen(rest));
    name.append('/');
    for (u32 at = 0; at < seen.len; at += (u32)strlen(seen.data + at) + 1)
        if (strcmp(seen.data + at, name.c_str()) == 0) return true;
    memcpy(seen.push_n(name.len() + 1), name.c_str(), name.len() + 1);
    more = emit(user, name.c_str(), slash ? "" : (summary ? summary : ""));
    return more;
}

void cli_dots_to_slashes(const char* name, char* out, usize cap) {
    usize i = 0;
    for (; name[i] && i + 1 < cap; ++i) out[i] = name[i] == '.' ? '/' : name[i];
    out[i] = 0;
}

void cli_slashes_to_dots(const char* name, char* out, usize cap) {
    usize i = 0;
    for (; name[i] && i + 1 < cap; ++i) out[i] = name[i] == '/' ? '.' : name[i];
    out[i] = 0;
}

} // namespace kv
