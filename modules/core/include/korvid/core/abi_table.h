// Korvid core: what a module's C side is written with. SKETCH (docs/design/c-abi.md).
//
// Two things, for the .cc file behind a kv_*.h header. The casts between C's opaque
// pointers and the engine's records. And the macros that make the module's kv_abi_table
// (korvid_abi/core/kv_api.h) from its declarations: a function's row is its name, and the
// compiler works its signature out from the function itself, so a row can't say anything
// the header doesn't (docs/principles.md, 10: say it once).
//
//   constinit const kv_abi_field k_rows_fields[] = {KV_ABI_FIELDS(kv_rows, data, prev, rows, stride)};
//   constinit const kv_abi_record k_records[] = {KV_ABI_RECORD(kv_rows, k_rows_fields)};
//   constinit const kv_abi_fn k_fns[] = {KV_ABI_FN(kv_engine_frame), KV_ABI_FN(kv_ctx_column)};
//   constinit const kv_abi_const k_consts[] = {KV_ABI_CONST(KV_PHASE_SIM)};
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

} // namespace kv

// A struct of a C header as an ABI type: one with a record of its fields, or one C only
// points at. At global scope, once, in a header every user of the type sees.
#define KV_ABI_TYPE_RECORD(T) \
    template <> struct kv::AbiType<T> { static constexpr kv_abi_type desc = {KV_ABI_RECORD, 0, #T, nullptr, nullptr}; }
#define KV_ABI_TYPE_OPAQUE(T) \
    template <> struct kv::AbiType<T> { static constexpr kv_abi_type desc = {KV_ABI_OPAQUE, 0, #T, nullptr, nullptr}; }

// Rows of a module's tables (example at the top).
#define KV_ABI_FN(fn)    {#fn, &::kv::AbiFnSig<decltype(&fn)>::sig}
#define KV_ABI_CONST(c)  {#c, (int64_t)(c)}
#define KV_ABI_FIELD(T, m) {#m, &::kv::AbiType<decltype(T::m)>::desc, (uint32_t)offsetof(T, m)}
#define KV_ABI_RECORD(T, fields) {#T, (uint32_t)sizeof(T), (uint32_t)alignof(T), fields, KV_COUNTOF(fields), nullptr}
// The C struct of a component or an event type: KV_ABI_RECORD_OF(kv_transform2, k_fields, Transform2).
// The engine's name for the type is the C++ type's, so it is said by naming that, and a
// binding finds the struct for "Transform2" without guessing at spellings.
#define KV_ABI_RECORD_OF(T, fields, Engine) \
    {#T, (uint32_t)(sizeof(char[sizeof(T) == sizeof(Engine) ? 1 : -1]) * sizeof(T)), (uint32_t)alignof(T), fields, KV_COUNTOF(fields), #Engine}
// Every member named, in order: KV_ABI_FIELDS(kv_rows, data, prev, rows, stride).
#define KV_ABI_FIELDS(T, ...) __VA_OPT__(KV_ABI_EXPAND_(KV_ABI_FIELDS_(T, __VA_ARGS__)))
#define KV_ABI_FIELDS_(T, m, ...) KV_ABI_FIELD(T, m), __VA_OPT__(KV_ABI_FIELDS_AGAIN_ KV_ABI_PARENS_ (T, __VA_ARGS__))
#define KV_ABI_FIELDS_AGAIN_() KV_ABI_FIELDS_
#define KV_ABI_PARENS_ ()
#define KV_ABI_EXPAND_(...)  KV_ABI_EXPAND3_(KV_ABI_EXPAND3_(KV_ABI_EXPAND3_(__VA_ARGS__)))
#define KV_ABI_EXPAND3_(...) KV_ABI_EXPAND2_(KV_ABI_EXPAND2_(KV_ABI_EXPAND2_(__VA_ARGS__)))
#define KV_ABI_EXPAND2_(...) KV_ABI_EXPAND1_(KV_ABI_EXPAND1_(KV_ABI_EXPAND1_(__VA_ARGS__)))
#define KV_ABI_EXPAND1_(...) __VA_ARGS__

// core's own types.
KV_ABI_TYPE_OPAQUE(kv_engine);
KV_ABI_TYPE_OPAQUE(kv_tick_context);
KV_ABI_TYPE_OPAQUE(kv_module);
KV_ABI_TYPE_OPAQUE(kv_module_instance);
KV_ABI_TYPE_RECORD(kv_abi_type);
KV_ABI_TYPE_RECORD(kv_abi_sig);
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
