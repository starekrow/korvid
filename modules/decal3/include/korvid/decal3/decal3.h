// Korvid decal3: the components (3D slice 5). A decal is a box in the world that projects a
// texture down its -y onto the opaque surfaces inside it, after the opaque and before the sky and
// the blended list: a scorch mark, a footprint, a stain, a blob shadow. A mesh with NoDecals3
// (mesh3) takes none; blended surfaces, billboards drawn blended and particles never do.
// modules/decal3/README.md has the whole model.
#pragma once
#include "korvid/math/fields.h"
#include "korvid/render/types3.h"

namespace kv {

// On a row with Transform3: the box is the row's placement (its scale the box's size). Cosmetic.
// Also what decal3_spawn takes.
struct Decal3 {
    Handle      texture;                          // the renderer's; null: white (the color alone)
    rect2       uv{0.0f, 0.0f, 1.0f, 1.0f};       // the texture's rect it shows; u along the box's +x, v along its +z
    kv::color   color{1.0f, 1.0f, 1.0f, 1.0f};    // linear, times the texel; its alpha the decal's strength
    DecalBlend3 blend = DecalBlend3::Alpha;       // Alpha: laid over, lit and fogged; Multiply: the surface times it, unlit, white in fog
    f32         fade_start = 1.0f, fade_end = 1.4f; // radians from the box's +y: whole up to the start, gone at the end
    bool        lit = true;                       // Alpha only: lit by the view's ambient and suns; else its color as it is
    u32         view_mask = 0xFFFFFFFFu;          // drawn by views whose mask shares a bit
};

// Beside a row's Transform3: a round, soft multiply decal under it each frame, looking straight
// down (to surfaces a little past upright: a wall beside it too), `radius` across its middle, darkening what is under it by `strength` at the row's own
// height and fading to nothing `height` below it: a row that rises off the floor loses its
// shadow. Cosmetic. A mesh standing in its own shadow wants NoDecals3.
struct BlobShadow3 {
    f32 radius = 0.5f;
    f32 strength = 0.6f;
    f32 height = 2.0f;
    u32 view_mask = 0xFFFFFFFFu;
};

} // namespace kv
