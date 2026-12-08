// Korvid core: kv_abi_dump, the C ABI's tables as JSON text (korvid_abi/core/kv_api.h).
// SKETCH (docs/design/c-abi.md). No memory is taken: the text goes into the caller's
// buffer, and what does not fit is counted and dropped.
#include "korvid/core/abi_table.h"

namespace kv {

namespace {

// Text on its way into a buffer of `cap` bytes: `n` is how many it has been handed.
struct CdOut {
    char* p;
    u32   cap;
    u32   n = 0;
    bool  comma = false; // the next member of the object or array being written wants one before it

    void put(char ch) {
        if (n < cap) p[n] = ch;
        ++n;
    }
    void raw(const char* s) { for (; *s; ++s) put(*s); }
    // A JSON string. The tables' names are C identifiers and module names; a quote, a
    // backslash or a control byte is escaped all the same.
    void str(const char* s) {
        put('"');
        for (; *s; ++s) {
            unsigned char ch = (unsigned char)*s;
            if (ch == '"' || ch == '\\') { put('\\'); put((char)ch); }
            else if (ch < 0x20) { static const char k_hex[] = "0123456789abcdef"; raw("\\u00"); put(k_hex[ch >> 4]); put(k_hex[ch & 15]); }
            else put((char)ch);
        }
        put('"');
    }
    void num(i64 v) {
        char digits[20];
        u32  count = 0;
        u64  u = v < 0 ? 0 - (u64)v : (u64)v;
        do { digits[count++] = (char)('0' + u % 10); u /= 10; } while (u);
        if (v < 0) put('-');
        while (count) put(digits[--count]);
    }
    // "key": after the comma the member before it left owing.
    void key(const char* k) {
        if (comma) raw(", ");
        str(k);
        raw(": ");
        comma = true;
    }
    void item() { if (comma) raw(", "); comma = true; }
    // The next item or member starts a line of its own.
    void line(const char* indent) { if (comma) put(','); raw(indent); comma = false; }
    void open(char ch) { put(ch); comma = false; }
    void close(char ch) { put(ch); comma = true; }
    void member(const char* k, const char* v) { if (v) { key(k); str(v); } }
    void member(const char* k, i64 v) { key(k); num(v); }
};

constinit const char* const k_cd_kinds[] = {
    "void", "bool", "char", "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "f32", "f64",
    "pointer", "array", "record", "opaque", "function",
};
static_assert(KV_COUNTOF(k_cd_kinds) == KV_ABI_FUNCTION + 1 && KV_ABI_VOID == 0 && KV_ABI_F64 == 12 && KV_ABI_POINTER == 13);
constinit const char* const k_cd_dirs[] = {"in", "out", "inout"};
static_assert(KV_ABI_DIR_IN == 0 && KV_ABI_DIR_OUT == 1 && KV_ABI_DIR_INOUT == 2);
// By bit, lowest first.
constinit const char* const k_cd_flags[] = {"nullable", "kept", "bits", "bytes", "total", "init"};
static_assert(KV_ABI_FLAG_NULLABLE == 1 && KV_ABI_FLAG_KEPT == 2 && KV_ABI_FLAG_BITS == 4 && KV_ABI_FLAG_BYTES == 8 &&
              KV_ABI_FLAG_TOTAL == 16 && KV_ABI_FLAG_INIT == 32);

void cd_type(CdOut& o, const kv_abi_type* t);

void cd_sig(CdOut& o, const kv_abi_sig* s) {
    o.key("ret");
    cd_type(o, s->ret);
    o.key("args");
    o.open('[');
    for (u32 i = 0; i < s->argc; ++i) { o.item(); cd_type(o, s->args[i]); }
    o.close(']');
}

void cd_type(CdOut& o, const kv_abi_type* t) {
    o.open('{');
    o.member("kind", t->kind < KV_COUNTOF(k_cd_kinds) ? k_cd_kinds[t->kind] : "unknown");
    switch (t->kind) {
        case KV_ABI_POINTER: o.key("to"); cd_type(o, t->pointee); break;
        case KV_ABI_ARRAY:   o.member("count", (i64)t->count); o.key("to"); cd_type(o, t->pointee); break;
        case KV_ABI_RECORD:
        case KV_ABI_OPAQUE:  o.member("name", t->name); break;
        case KV_ABI_FUNCTION: cd_sig(o, t->sig); break;
        default: break;
    }
    o.close('}');
}

// What a parameter, a return value and a member share: the notes that are not the default.
void cd_notes(CdOut& o, u8 dir, u8 flags, const char* len, const char* of) {
    if (dir != KV_ABI_DIR_IN) o.member("dir", dir < KV_COUNTOF(k_cd_dirs) ? k_cd_dirs[dir] : "unknown");
    if (flags) {
        o.key("flags");
        o.open('[');
        for (u32 bit = 0; bit < KV_COUNTOF(k_cd_flags); ++bit) if (flags & (1u << bit)) { o.item(); o.str(k_cd_flags[bit]); }
        o.close(']');
    }
    o.member("len", len);
    o.member("of", of);
}

void cd_param(CdOut& o, const kv_abi_type* t, const kv_abi_param& p) {
    o.open('{');
    o.member("name", p.name);
    o.key("type");
    cd_type(o, t);
    cd_notes(o, p.dir, p.flags, p.len, p.of);
    o.close('}');
}

void cd_table(CdOut& o, const kv_abi_table& t) {
    o.open('{');
    o.member("module", t.module);
    o.key("consts");
    o.open('[');
    for (u32 i = 0; i < t.const_count; ++i) {
        o.line("\n    ");
        o.open('{');
        o.member("name", t.consts[i].name);
        o.member("value", t.consts[i].value);
        o.member("group", t.consts[i].group);
        o.close('}');
    }
    o.close(']');
    o.line("\n  ");
    o.key("records");
    o.open('[');
    for (u32 i = 0; i < t.record_count; ++i) {
        const kv_abi_record& r = t.records[i];
        o.line("\n    ");
        o.open('{');
        o.member("name", r.name);
        o.member("size", (i64)r.size);
        o.member("align", (i64)r.align);
        o.member("of", r.of);
        o.key("fields");
        o.open('[');
        for (u32 k = 0; k < r.field_count; ++k) {
            const kv_abi_field& f = r.fields[k];
            o.line("\n      ");
            o.open('{');
            o.member("name", f.name);
            o.key("type");
            cd_type(o, f.type);
            o.member("offset", (i64)f.offset);
            cd_notes(o, KV_ABI_DIR_IN, f.flags, f.len, f.of);
            o.close('}');
        }
        o.close(']');
        o.close('}');
    }
    o.close(']');
    o.line("\n  ");
    o.key("fns");
    o.open('[');
    for (u32 i = 0; i < t.fn_count; ++i) {
        const kv_abi_fn& f = t.fns[i];
        o.line("\n    ");
        o.open('{');
        o.member("name", f.name);
        o.key("ret");
        cd_param(o, f.sig->ret, *f.ret);
        o.key("params");
        o.open('[');
        for (u32 k = 0; k < f.sig->argc; ++k) { o.line("\n      "); cd_param(o, f.sig->args[k], f.params[k]); }
        o.close(']');
        o.close('}');
    }
    o.close(']');
    o.close('}');
}

} // namespace

extern "C" KV_API uint32_t kv_abi_dump(const kv_abi_table* const* tables, uint32_t count, char* out, uint32_t cap) {
    CdOut o{out, out ? cap : 0};
    o.open('{');
    o.member("abi", (i64)KV_ABI_VERSION);
    o.key("modules");
    o.open('[');
    for (u32 i = 0; i < count; ++i) {
        if (!tables[i]) continue;
        o.line("\n  ");
        cd_table(o, *tables[i]);
    }
    o.close(']');
    o.close('}');
    o.put('\n');
    o.put('\0');
    if (o.cap) o.p[o.n <= o.cap ? o.n - 1 : o.cap - 1] = '\0'; // cut short, it still ends
    return o.n;
}

} // namespace kv
