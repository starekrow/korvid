// Korvid sprite: kv_sprite.h. SKETCH (docs/design/c-abi.md).
//
// The C structs are the C++ ones byte for byte (asserted below), so a pointer to one is a
// pointer to the other and nothing is copied across the ABI.
#include "korvid_abi/sprite/kv_sprite.h"
#include "korvid/math/abi.h"
#include "korvid/sprite/camera.h"
#include "korvid/sprite/layers.h"
#include "korvid/sprite/module.h"
#include "korvid/sprite/world.h"

KV_ABI_TYPE_RECORD(kv_transform2);
KV_ABI_TYPE_RECORD(kv_sprite);
KV_ABI_TYPE_RECORD(kv_camera2);

namespace kv {

namespace {

#define KV_CS_SAME(C, CXX, m) (offsetof(C, m) == offsetof(CXX, m) && sizeof(((C*)nullptr)->m) == sizeof(((CXX*)nullptr)->m))
static_assert(sizeof(kv_transform2) == sizeof(Transform2) && alignof(kv_transform2) == alignof(Transform2) &&
              KV_CS_SAME(kv_transform2, Transform2, position) && KV_CS_SAME(kv_transform2, Transform2, rotation) && KV_CS_SAME(kv_transform2, Transform2, scale));
static_assert(sizeof(kv_sprite) == sizeof(Sprite) && alignof(kv_sprite) == alignof(Sprite) &&
              KV_CS_SAME(kv_sprite, Sprite, material) && KV_CS_SAME(kv_sprite, Sprite, uv) && KV_CS_SAME(kv_sprite, Sprite, size) &&
              KV_CS_SAME(kv_sprite, Sprite, tint) && KV_CS_SAME(kv_sprite, Sprite, layer) && KV_CS_SAME(kv_sprite, Sprite, space) &&
              KV_CS_SAME(kv_sprite, Sprite, anchor) && KV_CS_SAME(kv_sprite, Sprite, sort) && KV_CS_SAME(kv_sprite, Sprite, order));
static_assert(sizeof(kv_camera2) == sizeof(Camera2) && alignof(kv_camera2) == alignof(Camera2) &&
              KV_CS_SAME(kv_camera2, Camera2, center) && KV_CS_SAME(kv_camera2, Camera2, zoom) && KV_CS_SAME(kv_camera2, Camera2, rotation) &&
              KV_CS_SAME(kv_camera2, Camera2, follow) && KV_CS_SAME(kv_camera2, Camera2, offset) && KV_CS_SAME(kv_camera2, Camera2, bounds) &&
              KV_CS_SAME(kv_camera2, Camera2, pixel_snap));
#undef KV_CS_SAME
static_assert((u32)SpriteSpace::Screen == KV_SPRITE_SPACE_SCREEN && (u32)ScreenAnchor::BottomRight == KV_SCREEN_ANCHOR_BOTTOM_RIGHT &&
              (u32)ScreenAnchor::Left == KV_SCREEN_ANCHOR_LEFT && (u32)SpriteSort::Feet == KV_SPRITE_SORT_FEET);

} // namespace

extern "C" {

KV_API void kv_transform2_init(kv_transform2* out, float x, float y) { *(Transform2*)out = transform2_at(point2{x, y}); }
KV_API void kv_sprite_init(kv_sprite* out) { *(Sprite*)out = Sprite{}; }

KV_API kv_handle kv_sprite_create(kv_engine* engine, const kv_transform2* transform, const kv_sprite* sprite) {
    SpriteWorld* w = sprite_world(abi_engine(engine));
    return w && transform && sprite ? w->create(*(const Transform2*)transform, *(const Sprite*)sprite).bits : 0;
}

KV_API bool kv_sprite_destroy(kv_engine* engine, kv_handle entity) {
    SpriteWorld* w = sprite_world(abi_engine(engine));
    return w && w->destroy(Handle{entity});
}

KV_API bool kv_sprite_valid(kv_engine* engine, kv_handle entity) {
    SpriteWorld* w = sprite_world(abi_engine(engine));
    return w && w->valid(Handle{entity});
}

KV_API uint32_t kv_sprite_live(kv_engine* engine) {
    SpriteWorld* w = sprite_world(abi_engine(engine));
    return w ? w->live() : 0;
}

KV_API kv_transform2* kv_sprite_transform(kv_engine* engine, kv_handle entity) {
    SpriteWorld* w = sprite_world(abi_engine(engine));
    return w ? (kv_transform2*)w->transform(Handle{entity}) : nullptr;
}

KV_API kv_transform2* kv_sprite_prev_transform(kv_engine* engine, kv_handle entity) {
    SpriteWorld* w = sprite_world(abi_engine(engine));
    return w ? (kv_transform2*)w->ktable->prev<Transform2>(Handle{entity}) : nullptr;
}

KV_API kv_sprite* kv_sprite_look(kv_engine* engine, kv_handle entity) {
    SpriteWorld* w = sprite_world(abi_engine(engine));
    return w ? (kv_sprite*)w->sprite(Handle{entity}) : nullptr;
}

KV_API kv_camera2* kv_sprite_camera(kv_engine* engine) { return (kv_camera2*)sprite_camera(abi_engine(engine)); }

KV_API kv_camera2* kv_sprite_ctx_camera(kv_tick_context* ctx, bool write) {
    TickContext& c = abi_ctx(ctx);
    return write ? (kv_camera2*)c.resource<Camera2>("sprite.camera") : (kv_camera2*)c.resource<const Camera2>("sprite.camera");
}

KV_API bool kv_sprite_ctx_layer_set(kv_tick_context* ctx, int32_t layer, float x, float y, bool snap) {
    SpriteLayers* layers = abi_ctx(ctx).resource<SpriteLayers>("sprite.layers");
    if (!layers || layer < KV_SPRITE_LAYER_MIN || layer > KV_SPRITE_LAYER_MAX) return false;
    layers->set(layer, vec2{x, y}, snap);
    return true;
}

} // extern "C"

namespace {

constexpr kv_abi_field k_cs_transform2[] = {KV_ABI_FIELDS(kv_transform2, position, rotation, scale)};
constexpr kv_abi_field k_cs_sprite[]     = {KV_ABI_FIELDS(kv_sprite, material, uv, size, tint, layer, (space, .of = "KV_SPRITE_SPACE"),
                                                                (anchor, .of = "KV_SCREEN_ANCHOR"), (sort, .of = "KV_SPRITE_SORT"), order)};
constexpr kv_abi_field k_cs_camera2[]    = {KV_ABI_FIELDS(kv_camera2, center, zoom, rotation, follow, offset, bounds, pixel_snap)};

constinit const kv_abi_record k_cs_records[] = {
    KV_ABI_RECORD_OF(kv_transform2, k_cs_transform2, Transform2), KV_ABI_RECORD_OF(kv_sprite, k_cs_sprite, Sprite),
    KV_ABI_RECORD(kv_camera2, k_cs_camera2),
};

// A pointer these return is null for a stale handle or a module that is not started.
KV_ABI_PARAMS(kv_transform2_init, (out, .dir = KV_ABI_DIR_OUT, .flags = KV_ABI_FLAG_INIT), x, y);
KV_ABI_PARAMS(kv_sprite_init, (out, .dir = KV_ABI_DIR_OUT, .flags = KV_ABI_FLAG_INIT));
KV_ABI_PARAMS(kv_sprite_create, engine, transform, sprite);
KV_ABI_PARAMS(kv_sprite_destroy, engine, entity);
KV_ABI_PARAMS(kv_sprite_valid, engine, entity);
KV_ABI_PARAMS(kv_sprite_live, engine);
KV_ABI_PARAMS_RET(kv_sprite_transform, (.flags = KV_ABI_FLAG_NULLABLE), engine, entity);
KV_ABI_PARAMS_RET(kv_sprite_prev_transform, (.flags = KV_ABI_FLAG_NULLABLE), engine, entity);
KV_ABI_PARAMS_RET(kv_sprite_look, (.flags = KV_ABI_FLAG_NULLABLE), engine, entity);
KV_ABI_PARAMS_RET(kv_sprite_camera, (.flags = KV_ABI_FLAG_NULLABLE), engine);
KV_ABI_PARAMS_RET(kv_sprite_ctx_camera, (.flags = KV_ABI_FLAG_NULLABLE), ctx, write);
KV_ABI_PARAMS(kv_sprite_ctx_layer_set, ctx, layer, x, y, snap);
KV_ABI_PARAMS(kv_abi_sprite);

constinit const kv_abi_fn k_cs_fns[] = {
    KV_ABI_FN(kv_transform2_init), KV_ABI_FN(kv_sprite_init),
    KV_ABI_FN(kv_sprite_create), KV_ABI_FN(kv_sprite_destroy), KV_ABI_FN(kv_sprite_valid), KV_ABI_FN(kv_sprite_live),
    KV_ABI_FN(kv_sprite_transform), KV_ABI_FN(kv_sprite_prev_transform), KV_ABI_FN(kv_sprite_look),
    KV_ABI_FN(kv_sprite_camera), KV_ABI_FN(kv_sprite_ctx_camera), KV_ABI_FN(kv_sprite_ctx_layer_set), KV_ABI_FN(kv_abi_sprite),
};

constinit const kv_abi_const k_cs_consts[] = {
    KV_ABI_ENUM(KV_SPRITE_SPACE, KV_SPRITE_SPACE_WORLD, KV_SPRITE_SPACE_SCREEN),
    KV_ABI_ENUM(KV_SCREEN_ANCHOR, KV_SCREEN_ANCHOR_CENTER, KV_SCREEN_ANCHOR_TOP_LEFT, KV_SCREEN_ANCHOR_TOP,
                KV_SCREEN_ANCHOR_TOP_RIGHT, KV_SCREEN_ANCHOR_LEFT, KV_SCREEN_ANCHOR_RIGHT,
                KV_SCREEN_ANCHOR_BOTTOM_LEFT, KV_SCREEN_ANCHOR_BOTTOM, KV_SCREEN_ANCHOR_BOTTOM_RIGHT),
    KV_ABI_ENUM(KV_SPRITE_SORT, KV_SPRITE_SORT_ROW, KV_SPRITE_SORT_KEY, KV_SPRITE_SORT_FEET),
    KV_ABI_CONST(KV_SPRITE_LAYER_MIN), KV_ABI_CONST(KV_SPRITE_LAYER_MAX),
};

constinit const kv_abi_table k_cs_table = {
    "sprite", KV_ABI_VERSION,
    k_cs_fns, KV_COUNTOF(k_cs_fns), k_cs_records, KV_COUNTOF(k_cs_records), k_cs_consts, KV_COUNTOF(k_cs_consts),
};

} // namespace

extern "C" KV_API const kv_abi_table* kv_abi_sprite(void) { return &k_cs_table; }

} // namespace kv
