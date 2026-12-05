// The C ABI sketch (docs/design/c-abi.md): the sprite world, the camera and sprite's table
// through kv_sprite.h alone.
#include "korvid_abi/sprite/kv_sprite.h"
#include "korvid_abi/core/kv_engine.h"
#include "korvid/sprite/module.h"
#include "korvid/core/test.h"
#include <string.h>

void test_c_sprite(kv::TestCtx& c) {
    c.begin("c_sprite");
    const kv_module* list[] = {(const kv_module*)&kv::sprite_module}; // a C++ module's record is a kv_module
    kv_engine* e = kv_engine_create(list, 1, nullptr);
    KV_CHECK(c, e != nullptr);
    if (!e) return;

    kv_transform2 at;
    kv_sprite look;
    kv_transform2_init(&at, 3.0f, 4.0f);
    kv_sprite_init(&look);
    KV_CHECK(c, at.scale.x == 1.0f && at.scale.y == 1.0f && at.rotation == 0.0f);
    KV_CHECK(c, look.size.x == 64.0f && look.uv.w == 1.0f && look.tint.a == 1.0f && look.space == KV_SPRITE_SPACE_WORLD && look.material == 0);
    look.layer = 5;
    look.anchor = KV_SCREEN_ANCHOR_BOTTOM_RIGHT;
    kv_handle h = kv_sprite_create(e, &at, &look);
    KV_CHECK(c, h && kv_sprite_valid(e, h) && kv_sprite_live(e) == 1);
    KV_CHECK(c, kv_sprite_transform(e, h)->position.x == 3.0f && kv_sprite_prev_transform(e, h)->position.y == 4.0f);
    KV_CHECK(c, kv_sprite_look(e, h)->layer == 5 && kv_sprite_look(e, h)->anchor == KV_SCREEN_ANCHOR_BOTTOM_RIGHT);

    // The engine's field table for Sprite describes kv_sprite: what a binding builds its struct from.
    kv_type_info info;
    KV_CHECK(c, kv_engine_component_info(e, kv_engine_component_id(e, "Sprite"), &info) && info.size == sizeof(kv_sprite));
    for (uint32_t i = 0; i < info.field_count; ++i)
        if (!strcmp(info.fields[i].name, "layer")) KV_CHECK(c, info.fields[i].offset == offsetof(kv_sprite, layer) && info.fields[i].type == KV_FIELD_I32);
    // And the same entity through the generic calls.
    KV_CHECK(c, kv_entity_get(e, h, kv_engine_component_id(e, "Sprite")) == (void*)kv_sprite_look(e, h));

    kv_camera2* cam = kv_sprite_camera(e);
    KV_CHECK(c, cam && cam->zoom == 1.0f && !cam->pixel_snap);
    cam->follow = h;

    KV_CHECK(c, kv_sprite_destroy(e, h) && !kv_sprite_valid(e, h) && !kv_sprite_transform(e, h) && !kv_sprite_destroy(e, h));
    kv_engine_destroy(e);

    const kv_abi_table* t = kv_abi_sprite();
    KV_CHECK(c, t && !strcmp(t->module, "sprite") && t->fn_count == 13 && t->record_count == 3);
    // A component's struct names the component; the camera's, a resource, names nothing.
    KV_CHECK(c, t->records[0].of && !strcmp(t->records[0].of, "Transform2") && t->records[1].of && !strcmp(t->records[1].of, "Sprite") && !t->records[2].of);
    const kv_abi_const* layer_min = nullptr;
    for (uint32_t i = 0; i < t->const_count; ++i) if (!strcmp(t->consts[i].name, "KV_SPRITE_LAYER_MIN")) layer_min = &t->consts[i];
    KV_CHECK(c, layer_min && layer_min->value == -128);
}
