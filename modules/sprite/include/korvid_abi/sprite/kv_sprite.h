/* Korvid sprite: sprites from C. SKETCH (docs/design/c-abi.md).
 *
 * The two components as C structs of the same bytes (korvid/sprite/transform2.h,
 * sprite.h), the sprite world's entities outside the schedule (korvid/sprite/world.h),
 * the camera and the layers' scroll. Inside a system a sprite is rows like any other: the
 * columns "Transform2" and "Sprite" of whichever ktable has them, through kv_ctx_column
 * (korvid_abi/core/kv_engine.h), read as kv_transform2 and kv_sprite.
 *
 *   kv_transform2 at;  kv_transform2_init(&at, 0.0f, 0.0f);
 *   kv_sprite look;    kv_sprite_init(&look);
 *   look.material = ball;  look.size.x = look.size.y = 128.0f;
 *   kv_handle blob = kv_sprite_create(engine, &at, &look);
 */
#pragma once
#include "korvid_abi/core/kv_api.h"
#include "korvid_abi/math/kv_math.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { KV_SPRITE_SPACE_WORLD, KV_SPRITE_SPACE_SCREEN }; /* kv::SpriteSpace */
/* kv::ScreenAnchor: the window point a screen sprite's position is measured from. */
enum {
    KV_SCREEN_ANCHOR_CENTER, KV_SCREEN_ANCHOR_TOP_LEFT, KV_SCREEN_ANCHOR_TOP, KV_SCREEN_ANCHOR_TOP_RIGHT,
    KV_SCREEN_ANCHOR_LEFT, KV_SCREEN_ANCHOR_RIGHT, KV_SCREEN_ANCHOR_BOTTOM_LEFT, KV_SCREEN_ANCHOR_BOTTOM, KV_SCREEN_ANCHOR_BOTTOM_RIGHT,
};
enum { KV_SPRITE_SORT_ROW, KV_SPRITE_SORT_KEY, KV_SPRITE_SORT_FEET }; /* kv::SpriteSort */

/* The component "Transform2". Keeps a previous-tick copy, for interpolation. */
typedef struct kv_transform2 {
    kv_point2 position;
    float     rotation; /* radians, counter-clockwise */
    kv_vec2   scale;
} kv_transform2;

/* The component "Sprite". kv_sprite_init gives the defaults; zeros are not them. */
typedef struct kv_sprite {
    kv_handle material; /* a renderer material; null: the default material */
    kv_rect2  uv;       /* texture rect; outside [0, 1] repeats */
    kv_vec2   size;     /* world units (pixels in screen space) */
    kv_color  tint;
    int32_t   layer;    /* ascending draw order */
    uint8_t   space;    /* KV_SPRITE_SPACE_* */
    uint8_t   anchor;   /* KV_SCREEN_ANCHOR_*, for a screen sprite */
    uint8_t   sort;     /* KV_SPRITE_SORT_*, within the layer */
    float     order;    /* Key: the key; Feet: added to the position's y */
} kv_sprite;

/* The camera: kv::Camera2 (korvid/sprite/camera.h has what each field does). */
typedef struct kv_camera2 {
    kv_point2 center;
    float     zoom;     /* pixels per world unit */
    float     rotation; /* radians */
    kv_handle follow;   /* an entity with a Transform2, or null */
    kv_vec2   offset;
    kv_rect2  bounds;   /* w or h of 0: no clamp on that axis */
    bool      pixel_snap;
} kv_camera2;

/* A transform at (x, y), unrotated, at scale 1. */
KV_API void kv_transform2_init(kv_transform2* out, float x, float y);
/* A sprite as kv::Sprite's defaults make it: the whole texture, 64 by 64, white, layer 0, in the world. */
KV_API void kv_sprite_init(kv_sprite* out);

/* ---- the sprite world, outside the schedule ------------------------------------------- */
/* The ktable "sprite.entity", for startup and code between frames. A game's own ktable
 * with the two components draws the same way: spawn those with kv_entity_spawn. */

/* A new sprite entity. A null handle if the world is full or the module is not started. */
KV_API kv_handle            kv_sprite_create(kv_engine* engine, const kv_transform2* transform, const kv_sprite* sprite);
/* False if it was already gone. */
KV_API bool                 kv_sprite_destroy(kv_engine* engine, kv_handle entity);
KV_API bool                 kv_sprite_valid(kv_engine* engine, kv_handle entity);
/* How many are alive. */
KV_API uint32_t             kv_sprite_live(kv_engine* engine);
/* One entity's components, to read or write in place; null for a stale handle. Valid
 * until the world next spawns. Writing the previous transform too marks a teleport. */
KV_API kv_transform2*       kv_sprite_transform(kv_engine* engine, kv_handle entity);
KV_API kv_transform2*       kv_sprite_prev_transform(kv_engine* engine, kv_handle entity);
KV_API kv_sprite*           kv_sprite_look(kv_engine* engine, kv_handle entity);

/* ---- the camera and the layers ----------------------------------------------------------- */

/* The camera, for code outside the schedule; null if the module is not started. */
KV_API kv_camera2* kv_sprite_camera(kv_engine* engine);
/* The camera inside a system or handler that declared "sprite.camera" in its reads or
 * (`write`) its writes. Null, logged, when it did not. */
KV_API kv_camera2* kv_sprite_ctx_camera(kv_tick_context* ctx, bool write);
/* Moves every world sprite on `layer` by (x, y) when drawn; `snap`: at once, not
 * interpolated from the last offset. Inside a unit that writes "sprite.layers". */
KV_API bool        kv_sprite_ctx_layer_set(kv_tick_context* ctx, int32_t layer, float x, float y, bool snap);

/* sprite's table of the above (korvid_abi/core/kv_api.h). */
KV_API const kv_abi_table* kv_abi_sprite(void);

#ifdef __cplusplus
}
#endif
