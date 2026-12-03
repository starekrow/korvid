// Korvid render: the 3D path's types, which render3's interface (korvid/render3/render3.h)
// takes and the backends' 3D halves read: here so a backend sees them without linking render3
// (docs/design/render3-seam.md). The functions that take them are render3's.
//
// The conventions are the math module's: right-handed, Y up, meters, a camera looks down -z.
// Colors are linear; a texture in a color slot is sRGB (TextureFormat::RGBA8_SRGB).
#pragma once
#include "korvid/core/handle.h"
#include "korvid/core/types.h"
#include "korvid/math/affine3.h"
#include "korvid/math/color.h"
#include "korvid/math/shapes3.h"

namespace kv {

// ---- meshes ---------------------------------------------------------------------------
// A vertex as a mesh made in code holds it. The normal is carried for slice 2's lighting;
// the color is linear and multiplies the material's.
struct Vertex3 {
    f32 position[3];
    f32 normal[3];
    f32 uv[2];
    f32 color[4];
};
static_assert(sizeof(Vertex3) == 48, "Vertex3 is the GPU's vertex, packed");

// Triangles, counter-clockwise seen from the front. Exactly one of indices16 and indices32
// is non-empty (or neither: the vertices are a list of triangles). Copied.
struct MeshDesc {
    Span<const Vertex3> vertices;
    Span<const u16>     indices16;
    Span<const u32>     indices32;
    const char*         name = ""; // for tools and the log
};

// ---- materials ------------------------------------------------------------------------
enum class AlphaMode3 : u8 { Opaque, Mask };
enum class Filter3 : u8 { Nearest, Linear };

// An unlit material: the base color factor (linear) times the vertex color times the base
// color texture's texel (sRGB, decoded by the sampler). Mask discards what falls below the
// cutoff. Single-sided materials are culled from behind. Slice 2's PBR fields arrive beside
// these without moving them.
struct Material3Desc {
    color      base_color{1.0f, 1.0f, 1.0f, 1.0f};
    Handle     base_color_texture;        // null: white
    Filter3    filter       = Filter3::Linear;
    AlphaMode3 alpha_mode   = AlphaMode3::Opaque;
    f32        alpha_cutoff = 0.5f;
    bool       double_sided = false;
    bool       unlit        = true;       // the only kind until slice 2
    const char* name        = "";
};

// ---- instances ------------------------------------------------------------------------
// Persistent rows keyed by entity, written by deltas as sprites are (korvid/render/sprite.h):
// a Tick begins a tick, a Set makes or changes a row, a Remove ends one. A row keeps its
// previous and current placement and the tick it was set in; the frame interpolates rows set
// in the newest tick by the view's alpha, and a row that was not set did not move.
struct RenderMesh3State {
    Handle     mesh;
    Handle     material;              // null or stale: the default
    Placement3 placement;
    u32        view_mask = 0xFFFFFFFFu; // drawn by views whose mask shares a bit
    bool       snap = false;          // a teleport: not interpolated from where it was
};

enum class Mesh3DeltaKind : u8 { Tick, Set, Remove };

struct Mesh3Delta {
    Mesh3DeltaKind   kind;
    Handle           entity;
    RenderMesh3State state; // for Set
};

// ---- the view -------------------------------------------------------------------------
enum class Projection3 : u8 { Perspective, Orthographic };
// What takes the world's linear light to the output's [0, 1]. Neutral (Khronos PBR Neutral)
// leaves colors below about 0.8 as they are; Filmic is an ACES fit; None clamps.
enum class Tonemap3 : u8 { None, Neutral, Filmic };

struct View3 {
    point3      position;              // the camera; it looks down its -z, +y up
    quat        rotation;
    Projection3 projection = Projection3::Perspective;
    f32         fov_y  = 1.0471976f;   // perspective: radians, vertical (60 degrees)
    f32         height = 10.0f;        // orthographic: the view's height in meters
    f32         near_z = 0.1f;
    f32         far_z  = 0.0f;         // 0: perspective's far plane at infinity; orthographic needs one
    // The world layer: sprite layers below it draw first, the world is composited before its
    // buckets, and layers from it up draw over the world.
    i32         layer = 0;
    bool        clear = false;         // true: the world is cleared to clear_color; false: to nothing, so the layers below show
    color       clear_color{0.0f, 0.0f, 0.0f, 1.0f}; // linear
    f32         exposure = 1.0f;       // multiplies the world's light before the tonemap
    Tonemap3    tonemap  = Tonemap3::Neutral;
    u32         view_mask = 0xFFFFFFFFu;
};

// The view's matrices for a window of `aspect` (width / height): world to view, view to
// clip (the clip space ortho2d targets: y down, reverse-Z).
mat4 view3_view(const View3& v);
mat4 view3_projection(const View3& v, f32 aspect);

// ---- debug lines ---------------------------------------------------------------------
// A line segment as debug3 hands it over (dev and debug builds): drawn after the composite
// into the output, `color` exactly as given (not tonemapped), `width` pixels wide, tested
// against the world's depth unless `on_top`. The GPU's row: mirrored by render3's
// shaders/debug3.slang.
struct DebugLine3 {
    f32 a[3];
    f32 width;   // pixels
    f32 b[3];
    f32 on_top;  // 1: drawn over everything; 0: hidden behind the world
    f32 color[4];
};
static_assert(sizeof(DebugLine3) == 48, "the GPU's row");

// ---- counters -------------------------------------------------------------------------
struct Render3Stats {
    u32 instances = 0, groups = 0, draws = 0, meshes = 0, materials = 0;
    u64 rows_uploaded = 0;    // instance rows copied to the GPU since the renderer was made
};

} // namespace kv
