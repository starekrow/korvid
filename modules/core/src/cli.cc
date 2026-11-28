#include "korvid/core/cli.h"
#include "korvid/core/format.h"
#include "korvid/core/engine.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

namespace kv {

void CliContext::vprint(const char* fmt, va_list args) {
    char line[1024];
    vformat(line, sizeof line, fmt, args);
    if (sink) sink(user, line);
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
    vformat(error, sizeof error, fmt, args);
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
    const char* base = arg && arg[0] == '/' ? "" : (ctx.cwd && !ctx.cwd->empty() ? ctx.cwd->c_str() : "/");
    LocalPath joined;
    joined.setf("%s/%s", base, arg ? arg : "");
    // Walk the components, applying "." and ".." (clamped at the root, as a shell's are).
    out.set("/");
    const char* p = joined.c_str();
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char* start = p;
        while (*p && *p != '/') ++p;
        usize clen = (usize)(p - start);
        if (clen == 1 && start[0] == '.') continue;
        if (clen == 2 && start[0] == '.' && start[1] == '.') {
            u32 len = out.len();
            while (len > 1 && out.c_str()[len - 1] != '/') --len; // drop the last component
            if (len > 1) --len;                                    // and its slash
            out.truncate(len ? len : 1);
            continue;
        }
        if (out.len() > 1) out.append('/');
        out.append(start, clen);
    }
    return true;
}

bool CliTree::add(const char* full_name, bool container, const char* summary) {
    if (!more) return false;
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
