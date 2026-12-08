// Korvid core: what a module's C side is written with. SKETCH (docs/design/c-abi.md).
//
// Two things, for the .cc file behind a kv_*.h header. The casts between C's opaque
// pointers and the engine's records. And the macros that make the module's kv_abi_table
// (korvid_abi/core/kv_api.h) from its declarations: a function's row is its name, and the
// compiler works its signature out from the function itself, so a row can't say anything
// the header doesn't (docs/principles.md, 10: say it once).
//
//   constexpr kv_abi_field k_desc_fields[] = {KV_ABI_FIELDS(kv_component_desc, name, size, align,
//       (fields, .len = "field_count"), field_count, (flags, .flags = KV_ABI_FLAG_BITS, .of = "KV_COMP"))};
//   constinit const kv_abi_record k_records[] = {KV_ABI_RECORD(kv_component_desc, k_desc_fields)};
//   KV_ABI_PARAMS(kv_engine_frame, engine, frame_dt);
//   KV_ABI_PARAMS(kv_ctx_alive, ctx, ktable_id, (out, .dir = KV_ABI_DIR_OUT, .flags = KV_ABI_FLAG_TOTAL, .len = "cap"), cap);
//   constinit const kv_abi_fn k_fns[] = {KV_ABI_FN(kv_engine_frame), KV_ABI_FN(kv_ctx_alive)};
//   constinit const kv_abi_const k_consts[] = {KV_ABI_CONST(KV_SPRITE_LAYER_MAX), KV_ABI_ENUM(KV_COMP, KV_COMP_COSMETIC, KV_COMP_PREV)};
//
// A member or a parameter is its name, or (name, notes): the notes are kv_abi_param's
// members after `name`, as designated initializers in the order the struct has them
// (.dir, .flags, .len, .of; a member has no .dir). A function's names are said a second time here, since no
// compiler hands them over; that there is one for each parameter is checked, and so is
// every note against the type it is on. A note that cannot be true does not compile, and
// the error names the rule as a function that is not constexpr (abi_error_...).
//
// A type the tables can't name fails to compile, with AbiType in the message: the ABI
// takes fixed-width integers, float, double, bool, char (in strings), kv_ structs,
// pointers to those, and pointers to functions over those. No int, long or size_t, whose
// widths differ between platforms. A struct joins with KV_ABI_TYPE_RECORD (it has a
// kv_abi_record) or KV_ABI_TYPE_OPAQUE (C sees pointers to it only), at global scope.
#pragma once
#include "korvid/core/engine.h"
#include "korvid_abi/core/kv_engine.h"

namespace kv {

// ---- the casts ---------------------------------------------------------------------------
inline Engine&               abi_engine(kv_engine* e) { return *(Engine*)e; }
inline const Engine&         abi_engine(const kv_engine* e) { return *(const Engine*)e; }
inline TickContext&          abi_ctx(kv_tick_context* c) { return *(TickContext*)c; }
inline const TickContext&    abi_ctx(const kv_tick_context* c) { return *(const TickContext*)c; }
inline ModuleInstance&       abi_instance(kv_module_instance* m) { return *(ModuleInstance*)m; }
inline const kv_module*      abi_module(const ModuleDesc* m) { return (const kv_module*)m; }

// What a C module's state and published resources are typed as: C has no type to give.
struct AbiState {};

// The by-name event slots of every module kv_module_build made, emptied: engine_init
// calls it as it starts, so each is looked up again in the engine being made.
void abi_modules_reset();

// ---- internal: a C type as a kv_abi_type ---------------------------------------------------
template <class T> struct AbiType;
template <class T> struct AbiType<const T> : AbiType<T> {};
#define KV_ABI_SCALAR_(T, K) \
    template <> struct AbiType<T> { static constexpr kv_abi_type desc = {K, 0, #T, nullptr, nullptr}; }
KV_ABI_SCALAR_(void, KV_ABI_VOID);
KV_ABI_SCALAR_(bool, KV_ABI_BOOL);
KV_ABI_SCALAR_(char, KV_ABI_CHAR);
KV_ABI_SCALAR_(int8_t, KV_ABI_I8);
KV_ABI_SCALAR_(int16_t, KV_ABI_I16);
KV_ABI_SCALAR_(int32_t, KV_ABI_I32);
KV_ABI_SCALAR_(int64_t, KV_ABI_I64);
KV_ABI_SCALAR_(uint8_t, KV_ABI_U8);
KV_ABI_SCALAR_(uint16_t, KV_ABI_U16);
KV_ABI_SCALAR_(uint32_t, KV_ABI_U32);
KV_ABI_SCALAR_(uint64_t, KV_ABI_U64);
KV_ABI_SCALAR_(float, KV_ABI_F32);
KV_ABI_SCALAR_(double, KV_ABI_F64);
template <class T> struct AbiType<T*> {
    static constexpr kv_abi_type desc = {KV_ABI_POINTER, 0, nullptr, &AbiType<T>::desc, nullptr};
};
template <class T, usize N> struct AbiType<T[N]> {
    static constexpr kv_abi_type desc = {KV_ABI_ARRAY, (uint32_t)N, nullptr, &AbiType<T>::desc, nullptr};
};
template <class R, class... A> struct AbiSig {
    static constexpr const kv_abi_type* args[sizeof...(A) + 1] = {&AbiType<A>::desc..., nullptr};
    static constexpr kv_abi_sig sig = {&AbiType<R>::desc, args, (uint32_t)sizeof...(A)};
};
template <class R, class... A> struct AbiType<R (*)(A...)> {
    static constexpr kv_abi_type desc = {KV_ABI_FUNCTION, 0, nullptr, nullptr, &AbiSig<R, A...>::sig};
};
template <class F> struct AbiFnSig;
template <class R, class... A> struct AbiFnSig<R (*)(A...)> : AbiSig<R, A...> {};

// ---- internal: the notes, held to the types --------------------------------------------------
// Each is called where a rule is broken, and is no constant expression: the compiler's
// error names it.
void abi_error_one_name_for_each_parameter_and_no_more();
void abi_error_dir_is_for_a_pointer();
void abi_error_nullable_and_kept_are_for_a_pointer();
void abi_error_len_is_for_a_pointer_and_names_a_sibling_that_is_an_integer();
void abi_error_bytes_needs_len();
void abi_error_total_is_for_an_out_array_of_a_function_that_returns_an_integer();
void abi_error_init_is_for_an_out_record();
void abi_error_of_is_for_an_integer_and_bits_needs_of();
void abi_error_a_constant_starts_with_its_groups_name();

constexpr bool abi_same(const char* a, const char* b) {
    for (; *a && *a == *b; ++a, ++b) {}
    return *a == *b;
}
constexpr bool abi_integer(const kv_abi_type* t) { return t->kind >= KV_ABI_I8 && t->kind <= KV_ABI_U64; }
constexpr bool abi_points(const kv_abi_type* t) { return t->kind == KV_ABI_POINTER || t->kind == KV_ABI_FUNCTION; }
// The rules a note of any kind keeps, but for `len`, which wants the siblings.
constexpr bool abi_note_ok(const kv_abi_type* t, uint8_t dir, uint8_t flags, const char* len, const char* of, const kv_abi_type* ret) {
    bool ptr = t->kind == KV_ABI_POINTER;
    if (dir != KV_ABI_DIR_IN && !ptr) abi_error_dir_is_for_a_pointer();
    if ((flags & (KV_ABI_FLAG_NULLABLE | KV_ABI_FLAG_KEPT)) && !abi_points(t)) abi_error_nullable_and_kept_are_for_a_pointer();
    if ((flags & KV_ABI_FLAG_BYTES) && !len) abi_error_bytes_needs_len();
    if ((flags & KV_ABI_FLAG_TOTAL) && !(dir == KV_ABI_DIR_OUT && len && ret && abi_integer(ret))) abi_error_total_is_for_an_out_array_of_a_function_that_returns_an_integer();
    if ((flags & KV_ABI_FLAG_INIT) && !(dir == KV_ABI_DIR_OUT && ptr && t->pointee->kind == KV_ABI_RECORD)) abi_error_init_is_for_an_out_record();
    if ((of && !abi_integer(t)) || ((flags & KV_ABI_FLAG_BITS) && !of)) abi_error_of_is_for_an_integer_and_bits_needs_of();
    return true;
}
// A function's notes: `n` rows, the parameters' and then the return value's.
constexpr bool abi_params_ok(const kv_abi_sig& sig, const kv_abi_param* p, u32 n) {
    if (n != sig.argc + 1 || p[sig.argc].name) { abi_error_one_name_for_each_parameter_and_no_more(); return false; }
    for (u32 i = 0; i < n; ++i) {
        const kv_abi_type* t = i < sig.argc ? sig.args[i] : sig.ret;
        if (i < sig.argc && !p[i].name) abi_error_one_name_for_each_parameter_and_no_more();
        abi_note_ok(t, p[i].dir, p[i].flags, p[i].len, p[i].of, i < sig.argc ? sig.ret : nullptr);
        if (!p[i].len) continue;
        // The count: an integer parameter, or for a return value an Out pointer to one.
        bool found = false;
        for (u32 k = 0; k < sig.argc; ++k) {
            if (k == i || !abi_same(p[k].name, p[i].len)) continue;
            const kv_abi_type* c = sig.args[k];
            found = abi_integer(c) || (i == sig.argc && c->kind == KV_ABI_POINTER && abi_integer(c->pointee) && p[k].dir == KV_ABI_DIR_OUT);
        }
        if (t->kind != KV_ABI_POINTER || !found) abi_error_len_is_for_a_pointer_and_names_a_sibling_that_is_an_integer();
    }
    return true;
}
constexpr bool abi_fields_ok(const kv_abi_field* f, u32 n) {
    for (u32 i = 0; i < n; ++i) {
        abi_note_ok(f[i].type, KV_ABI_DIR_IN, f[i].flags, f[i].len, f[i].of, nullptr);
        if (!f[i].len) continue;
        bool found = false;
        for (u32 k = 0; k < n; ++k) found = found || (k != i && abi_same(f[k].name, f[i].len) && abi_integer(f[k].type));
        if (f[i].type->kind != KV_ABI_POINTER || !found) abi_error_len_is_for_a_pointer_and_names_a_sibling_that_is_an_integer();
    }
    return true;
}
// "KV_PHASE_SIM" is of "KV_PHASE": the group, an underscore, and something more.
constexpr bool abi_grouped(const char* name, const char* group) {
    for (; *group; ++name, ++group) if (*name != *group) { abi_error_a_constant_starts_with_its_groups_name(); return false; }
    if (name[0] != '_' || !name[1]) abi_error_a_constant_starts_with_its_groups_name();
    return true;
}
template <bool> struct AbiOk { static constexpr uint32_t one = 1; };

// What a row's notes are written as: kv_abi_param's members after its name, each with a
// default, so a row names only the ones it has.
struct AbiNote {
    uint8_t     dir   = KV_ABI_DIR_IN;
    uint8_t     flags = 0;
    const char* len   = nullptr;
    const char* of    = nullptr;
};
constexpr kv_abi_param abi_param(const char* name, AbiNote n = {}) { return {name, n.dir, n.flags, n.len, n.of}; }
constexpr kv_abi_field abi_field(const char* name, const kv_abi_type* type, uint32_t offset, AbiNote n = {}) {
    if (n.dir != KV_ABI_DIR_IN) abi_error_dir_is_for_a_pointer(); // and for a parameter: a member has none
    return {name, type, offset, n.flags, n.len, n.of};
}

} // namespace kv

// A struct of a C header as an ABI type: one with a record of its fields, or one C only
// points at. At global scope, once, in a header every user of the type sees.
#define KV_ABI_TYPE_RECORD(T) \
    template <> struct kv::AbiType<T> { static constexpr kv_abi_type desc = {KV_ABI_RECORD, 0, #T, nullptr, nullptr}; }
#define KV_ABI_TYPE_OPAQUE(T) \
    template <> struct kv::AbiType<T> { static constexpr kv_abi_type desc = {KV_ABI_OPAQUE, 0, #T, nullptr, nullptr}; }

// ---- internal: a list whose items are `name` or `(name, notes...)` -----------------------------
#define KV_ABI_CAT_(a, b)         KV_ABI_CAT2_(a, b)
#define KV_ABI_CAT2_(a, b)        a##b
#define KV_ABI_PROBE_(...)        ~, 1
#define KV_ABI_SECOND_(a, b, ...) b
#define KV_ABI_SECOND_X_(...)     KV_ABI_SECOND_(__VA_ARGS__)
#define KV_ABI_NOTED_(x)          KV_ABI_SECOND_X_(KV_ABI_PROBE_ x, 0) // 1 for an item in parentheses
#define KV_ABI_STRIP_(...)        __VA_ARGS__
#define KV_ABI_APPLY_(M, ...)     M(__VA_ARGS__)
#define KV_ABI_ITEM_(LEAF, T, x)  KV_ABI_CAT_(KV_ABI_ITEM_, KV_ABI_NOTED_(x))(LEAF, T, x)
#define KV_ABI_ITEM_0(LEAF, T, x) LEAF(T, x)
#define KV_ABI_ITEM_1(LEAF, T, x) KV_ABI_APPLY_(LEAF, T, KV_ABI_STRIP_ x)
// LEAF(T, item...) for each item, with commas between.
#define KV_ABI_EACH_(LEAF, T, x, ...) KV_ABI_ITEM_(LEAF, T, x) __VA_OPT__(, KV_ABI_EACH_AGAIN_ KV_ABI_PARENS_ (LEAF, T, __VA_ARGS__))
#define KV_ABI_EACH_AGAIN_() KV_ABI_EACH_
#define KV_ABI_PARENS_ ()
#define KV_ABI_EXPAND_(...)  KV_ABI_EXPAND3_(KV_ABI_EXPAND3_(KV_ABI_EXPAND3_(__VA_ARGS__)))
#define KV_ABI_EXPAND3_(...) KV_ABI_EXPAND2_(KV_ABI_EXPAND2_(KV_ABI_EXPAND2_(__VA_ARGS__)))
#define KV_ABI_EXPAND2_(...) KV_ABI_EXPAND1_(KV_ABI_EXPAND1_(KV_ABI_EXPAND1_(__VA_ARGS__)))
#define KV_ABI_EXPAND1_(...) __VA_ARGS__
#define KV_ABI_PARAM_(fn, p, ...)  ::kv::abi_param(#p, ::kv::AbiNote{__VA_ARGS__})
#define KV_ABI_CONST_OF_(G, c)     {#c, (int64_t)(c) * ::kv::AbiOk<::kv::abi_grouped(#c, #G)>::one, #G}

// Rows of a module's tables (example at the top).

// A function's notes, once for each function in the table, before the table: a name for
// every parameter, with what its type leaves unsaid. KV_ABI_FN takes them by the
// function's name, so a function with none does not compile.
//   KV_ABI_PARAMS(kv_action_axis, actions, id, (out, .dir = KV_ABI_DIR_OUT));
// With notes on the return value too, in parentheses, first:
//   KV_ABI_PARAMS_RET(kv_ctx_received, (.flags = KV_ABI_FLAG_NULLABLE, .len = "count"), ctx, event_id, (count, .dir = KV_ABI_DIR_OUT));
#define KV_ABI_PARAMS(fn, ...)          KV_ABI_PARAMS_(fn, (), __VA_ARGS__)
#define KV_ABI_PARAMS_RET(fn, ret, ...) KV_ABI_PARAMS_(fn, ret, __VA_ARGS__)
#define KV_ABI_PARAMS_(fn, ret, ...) \
    constexpr kv_abi_param kv_abi_p_##fn[] = {__VA_OPT__(KV_ABI_EXPAND_(KV_ABI_EACH_(KV_ABI_PARAM_, fn, __VA_ARGS__)),) ::kv::abi_param(nullptr, ::kv::AbiNote{KV_ABI_STRIP_ ret})}; \
    static_assert(::kv::abi_params_ok(::kv::AbiFnSig<decltype(&fn)>::sig, kv_abi_p_##fn, KV_COUNTOF(kv_abi_p_##fn)))
#define KV_ABI_FN(fn)    {#fn, &::kv::AbiFnSig<decltype(&fn)>::sig, kv_abi_p_##fn, kv_abi_p_##fn + (KV_COUNTOF(kv_abi_p_##fn) - 1)}
// A constant that stands alone, and the constants of one enumeration, named whole (the
// group is what their names start with: checked).
//   KV_ABI_ENUM(KV_STATE, KV_STATE_WRITE, KV_STATE_READ, KV_STATE_NONE)
#define KV_ABI_CONST(c)       {#c, (int64_t)(c), nullptr}
#define KV_ABI_ENUM(G, ...)   KV_ABI_EXPAND_(KV_ABI_EACH_(KV_ABI_CONST_OF_, G, __VA_ARGS__))
// One member, with its notes if any: KV_ABI_FIELD(kv_sprite, sort, .of = "KV_SPRITE_SORT").
#define KV_ABI_FIELD(T, m, ...) \
    ::kv::abi_field(#m, &::kv::AbiType<decltype(T::m)>::desc, (uint32_t)offsetof(T, m), ::kv::AbiNote{__VA_ARGS__})
// Every member, in order, each a name or (name, notes): the array is constexpr, since
// KV_ABI_RECORD checks the notes against the members' types.
//   constexpr kv_abi_field k_fields[] = {KV_ABI_FIELDS(kv_rows, data, prev, rows, stride)};
#define KV_ABI_FIELDS(T, ...) __VA_OPT__(KV_ABI_EXPAND_(KV_ABI_EACH_(KV_ABI_FIELD, T, __VA_ARGS__)))
#define KV_ABI_RECORD(T, fields) \
    {#T, (uint32_t)sizeof(T) * ::kv::AbiOk<::kv::abi_fields_ok(fields, KV_COUNTOF(fields))>::one, (uint32_t)alignof(T), fields, KV_COUNTOF(fields), nullptr}
// The C struct of a component or an event type: KV_ABI_RECORD_OF(kv_transform2, k_fields, Transform2).
// The engine's name for the type is the C++ type's, so it is said by naming that, and a
// binding finds the struct for "Transform2" without guessing at spellings.
#define KV_ABI_RECORD_OF(T, fields, Engine) \
    {#T, (uint32_t)(sizeof(char[sizeof(T) == sizeof(Engine) ? 1 : -1]) * sizeof(T)) * ::kv::AbiOk<::kv::abi_fields_ok(fields, KV_COUNTOF(fields))>::one, \
     (uint32_t)alignof(T), fields, KV_COUNTOF(fields), #Engine}

// core's own types.
KV_ABI_TYPE_OPAQUE(kv_engine);
KV_ABI_TYPE_OPAQUE(kv_tick_context);
KV_ABI_TYPE_OPAQUE(kv_module);
KV_ABI_TYPE_OPAQUE(kv_module_instance);
KV_ABI_TYPE_RECORD(kv_abi_type);
KV_ABI_TYPE_RECORD(kv_abi_sig);
KV_ABI_TYPE_RECORD(kv_abi_param);
KV_ABI_TYPE_RECORD(kv_abi_fn);
KV_ABI_TYPE_RECORD(kv_abi_field);
KV_ABI_TYPE_RECORD(kv_abi_record);
KV_ABI_TYPE_RECORD(kv_abi_const);
KV_ABI_TYPE_RECORD(kv_abi_table);
KV_ABI_TYPE_RECORD(kv_field_desc);
KV_ABI_TYPE_RECORD(kv_component_desc);
KV_ABI_TYPE_RECORD(kv_event_desc);
KV_ABI_TYPE_RECORD(kv_ktable_desc);
KV_ABI_TYPE_RECORD(kv_resource_desc);
KV_ABI_TYPE_RECORD(kv_system_desc);
KV_ABI_TYPE_RECORD(kv_handler_desc);
KV_ABI_TYPE_RECORD(kv_module_desc);
KV_ABI_TYPE_RECORD(kv_engine_config);
KV_ABI_TYPE_RECORD(kv_type_info);
KV_ABI_TYPE_RECORD(kv_component_value);
KV_ABI_TYPE_RECORD(kv_rows);
