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

// A quantized vertex, as a cooked model (.mok's MokVertex) holds it, 28 bytes: position as
// three 16-bit fractions of the mesh's box, the tangent's handedness (+-32767, or 0 for none);
// normal and tangent octahedral (two snorm16 each); two uv sets as half floats; a linear color.
struct Vertex3Q {
    u16 pos[3];
    i16 handedness;
    i16 normal[2];
    i16 tangent[2];
    u16 uv0[2], uv1[2];
    u8  color[4];
};
static_assert(sizeof(Vertex3Q) == 28, "the GPU's quantized vertex, packed");

// A skinned vertex's joints and weights (3D slice 4), beside its Vertex3Q, as a cooked model
// (.mok's MokSkinVertex) holds them: four joints into its skin's palette, four unorm weights
// that sum to 255.
struct SkinVertex3 {
    u8 joints[4];
    u8 weights[4];
};
static_assert(sizeof(SkinVertex3) == 8, "the GPU's skin stream vertex, packed");

// Triangles, counter-clockwise seen from the front. Either `vertices` (made in code) or
// `qvertices` with the box their positions are fractions of (a cooked model's). Exactly one of
// indices16 and indices32 is non-empty (or neither: the vertices are a list of triangles).
// Copied.
struct MeshDesc {
    Span<const Vertex3>  vertices;
    Span<const Vertex3Q> qvertices;
    f32                  qmin[3] = {}, qmax[3] = {}; // qvertices' box
    Span<const SkinVertex3> skin;        // with qvertices, one each: a skinned mesh (3D slice 4)
    Span<const u16>      indices16;
    Span<const u32>      indices32;
    const char*          name = ""; // for tools and the log
};

// ---- materials ------------------------------------------------------------------------
// Opaque; Mask, cut out at alpha_cutoff; Blend (3D slice 5), drawn after the opaque and the
// sky, far to near by each instance's center, premultiplied over what is behind, not writing
// depth. A backend that does not blend yet draws Blend as Mask at 0.5, logged once by name.
enum class AlphaMode3 : u8 { Opaque, Mask, Blend };
// How a map is sampled: magnified Nearest or Linear; minified Nearest or Linear (from level 0)
// or Trilinear (between levels, anisotropic where the device has it).
enum class Filter3 : u8 { Nearest, Linear, Trilinear };
enum class Wrap3 : u8 { Repeat, Clamp, Mirror };

// A texture as a material binds it: the renderer's texture, how it is sampled, which uv set,
// and KHR_texture_transform's offset, rotation (radians) and scale, applied to the uv.
struct TextureMap3 {
    Handle  texture;                  // null: none
    Filter3 mag = Filter3::Linear;
    Filter3 min = Filter3::Trilinear;
    Wrap3   wrap_s = Wrap3::Repeat, wrap_t = Wrap3::Repeat;
    u8      uv_set = 0;               // 0 or 1
    f32     offset[2] = {0.0f, 0.0f};
    f32     rotation = 0.0f;
    f32     scale[2] = {1.0f, 1.0f};
};

// A map sampled Nearest or Linear, as slice 1's materials were.
inline TextureMap3 texture_map3(Handle texture, Filter3 filter = Filter3::Linear) {
    TextureMap3 m;
    m.texture = texture;
    m.mag = m.min = filter == Filter3::Nearest ? Filter3::Nearest : Filter3::Linear;
    return m;
}

// glTF's metal/roughness material. The base color factor (linear) times the vertex color times
// the base color map's texel (sRGB, decoded by the sampler); mask discards what falls below the
// cutoff; single-sided materials are culled from behind. Unlit (the default): the base color is
// the light. Lit: metallic and roughness (the metal/rough map's B and G times the factors), the
// normal map (scaled), occlusion (its R, by strength), and emission (factor times map times
// strength) shape the light 3D slice 2's lights bring.
struct Material3Desc {
    color       base_color{1.0f, 1.0f, 1.0f, 1.0f};
    TextureMap3 base_color_map;
    AlphaMode3  alpha_mode   = AlphaMode3::Opaque;
    f32         alpha_cutoff = 0.5f;
    bool        double_sided = false;
    bool        unlit        = true;
    f32         metallic = 1.0f, roughness = 1.0f;
    TextureMap3 metal_rough_map;
    TextureMap3 normal_map;
    f32         normal_scale = 1.0f;
    TextureMap3 occlusion_map;
    f32         occlusion_strength = 1.0f;
    f32         emissive[3] = {0.0f, 0.0f, 0.0f}; // linear
    f32         emissive_strength = 1.0f;
    TextureMap3 emissive_map;
    const char* name         = "";
    // Blend only (3D slice 5): added to what is behind rather than laid over it, its alpha
    // scaling what it adds (a sprite material's Additive, on a billboard or a particle).
    bool        additive     = false;
};

// ---- instances ------------------------------------------------------------------------
// How a billboard's quad is turned (3D slice 5). None: a mesh, as placed. Camera: facing the
// view, its up the view's up (spherical). Axis: about the placement's up axis toward the camera
// (cylindrical: trees, characters). Fixed: a billboard as placed (a sprite lying on a wall).
enum class Billboard3Facing : u8 { None, Camera, Axis, Fixed };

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
    // A skinned mesh's pose (3D slice 4): the palette set this frame for (skin_owner,
    // skin_node) by renderer3_palette_set. None set, or a mesh with no skin: drawn as cooked.
    Handle     skin_owner;
    u32        skin_node = 0xFFFFFFFFu;
    // A blended instance's sort point moved this many meters toward the camera (3D slice 5):
    // a candle in a glass case drawn after the case. Nothing for the rest.
    f32        sort_bias = 0.0f;
    // A billboard (3D slice 5; billboard3 writes these): a quad mesh in its xy plane, its corners
    // at +-0.5, turned each frame by the cull to face the camera or about its own up axis, or
    // left as placed. Its uv rect (x, y, width, height; v runs down the texture, as a sprite's),
    // a tint (linear) that multiplies its color, and its pivot: the point of the quad, as
    // fractions from its bottom left, that sits at the placement's position.
    Billboard3Facing facing = Billboard3Facing::None;
    f32        uv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    kv::color  tint{1.0f, 1.0f, 1.0f, 1.0f};
    f32        pivot[2] = {0.5f, 0.5f};
    // Whether decals land on it (3D slice 5): false marks its pixels in the stencil as the opaque
    // pass draws it, and the decal pass leaves them alone (the hero's boots under a blob shadow).
    // Opaque and cut-out instances only: blended ones never take decals.
    bool       decals = true;
};

enum class Mesh3DeltaKind : u8 { Tick, Set, Remove };

struct Mesh3Delta {
    Mesh3DeltaKind   kind;
    Handle           entity;
    RenderMesh3State state; // for Set
};

// ---- particles (3D slice 5) -----------------------------------------------------------
// What particle3 hands the renderer each frame: every live particle, and a run for each emitter
// of them (its particles consecutive in the list). Not rows: the frame's lists replace the last
// frame's whole. A particle is a quad in the view's plane (or stretched along its velocity), of
// its run's material (render3's, blended), drawn in the blended list.

// How a run's quads stand: facing the camera, turned by `rotation`; along the velocity seen
// on the screen, `stretch` times the speed longer; along the run's `axis`, turned about it
// toward the camera (a beam, a Y-axis billboard); or Fixed in the world, up along the
// particle's velocity, across along particle3_fixed_across(up, rotation).
enum class ParticleFacing3 : u8 { Camera, Velocity, Axis, Fixed };

// A Fixed quad's way across: `angle` radians about its unit `up` from the basis both renderers
// and particle3 build from it (Duff et al. 2017's); particle3_fixed_angle the angle of `across`.
inline void particle3_fixed_basis(vec3 up, vec3& b1, vec3& b2) {
    f32 sign = up.z >= 0.0f ? 1.0f : -1.0f;
    f32 a = -1.0f / (sign + up.z), b = up.x * up.y * a;
    b1 = vec3{1.0f + sign * up.x * up.x * a, sign * b, -sign * up.x};
    b2 = vec3{b, sign + up.y * up.y * a, -up.y};
}
inline vec3 particle3_fixed_across(vec3 up, f32 angle) {
    vec3 b1, b2;
    particle3_fixed_basis(up, b1, b2);
    return b1 * cos(angle) + b2 * sin(angle);
}
inline f32 particle3_fixed_angle(vec3 up, vec3 across) {
    vec3 b1, b2;
    particle3_fixed_basis(up, b1, b2);
    return atan2(dot(across, b2), dot(across, b1));
}
// How a run's particles join the blended list: each one an item with its own distance (Each),
// or the run one item at its bounds' center, its particles drawn in list order (Group). Auto is
// particle3's to settle: Group for additive, Each for the rest.
enum class ParticleSort3 : u8 { Auto, Each, Group };

// A particle (the GPU's row: mirrored by render3's shaders), 64 bytes.
struct Particle3 {
    f32 position[3];
    f32 size;        // meters across
    f32 color[4];    // linear; times the material's base color
    f32 velocity[3]; // m/s, for Velocity; the way up (unit), for Axis and Fixed
    f32 rotation;    // radians, in the view's plane, for Camera; about the velocity, for Fixed
    u32 frame;       // the flipbook cell, row by row
    u32 run;         // its run's place in the frame's runs (set by the renderer)
    f32 aspect;      // its height over its width (1: square); a stretched one's length is times it too
    u32 pad;
};
static_assert(sizeof(Particle3) == 64, "the GPU's particle row");

struct ParticleRun3 {
    u32             first = 0, count = 0; // its particles in the frame's list
    Handle          material;             // render3's; Blend (additive or not), else drawn as it is
    ParticleFacing3 facing = ParticleFacing3::Camera;
    ParticleSort3   sort = ParticleSort3::Each; // Each or Group (Auto is drawn as Each)
    u8              cols = 1, rows = 1;   // its texture's flipbook cells
    f32             stretch = 0.0f;       // Velocity: seconds of travel the quad's length adds
    f32             axis[3] = {0.0f, 1.0f, 0.0f}; // Axis: the quads' length along it, in the world (need not be unit)
    f32             pivot[2] = {0.0f, 0.0f};      // the quad's center from the particle, in widths and lengths (0.5 y: its base at the particle)
    // A ribbon (drawn whole, as a Group): its particles points of strips, each from one to the
    // next. Its particles' fields then: size the width there; velocity the width's way (zero:
    // across the view); rotation the texture's v there (u runs across, 0 to 1 left to right);
    // frame bit 0 its strip's last point, bit 1 its first. pivot[0] moves the strip across
    // itself, in widths.
    bool            ribbon = false;
    f32             center[3] = {0.0f, 0.0f, 0.0f}; // its particles' bounds this frame: a Group's sort point and its cull
    f32             radius = 0.0f;
    u32             view_mask = 0xFFFFFFFFu;
    // Meters over which its quads fade out where they near the opaque behind them, by the view's
    // depth (3D slice 5: soft particles); 0: cut off hard where they meet it.
    f32             soft = 0.0f;
};

// ---- decals (3D slice 5) --------------------------------------------------------------
// What decal3 hands the renderer each frame: every decal to draw, replacing the last frame's
// whole. A decal is a box in the world (its placement: the box's center, turn and size, a unit
// box scaled) that projects its texture down its -y onto the opaque surfaces inside it, after the
// opaque and before the sky and the blended list. Blended surfaces, billboards drawn blended and
// particles never take decals; an instance whose RenderMesh3State::decals is false does not either.

// Alpha: laid over the surface (premultiplied), lit by the view's ambient and suns when `lit`,
// fogged. Multiply: the surface times its color, unlit, fading to white in fog (a shadow, a stain).
enum class DecalBlend3 : u8 { Alpha, Multiply };

struct RenderDecal3 {
    Placement3 placement;                      // the box: its scale the box's size, projecting down its -y
    Handle     material;                       // render3's: its base color map and base color; null: white
    f32        uv[4] = {0.0f, 0.0f, 1.0f, 1.0f}; // the texture's rect it shows (x, y, width, height); u along the box's +x, v along its +z
    kv::color  color{1.0f, 1.0f, 1.0f, 1.0f};  // linear, times the texel; its alpha the decal's strength
    DecalBlend3 blend = DecalBlend3::Alpha;
    // The angle fade, radians between the surface's normal and the box's +y: whole up to
    // `fade_start`, gone at `fade_end` (a decal on a floor that reaches a wall leaves the wall alone).
    f32        fade_start = 1.0f, fade_end = 1.4f;
    bool       lit = true;                     // Alpha only
    bool       round = false;                  // its texel a soft disc of the engine's, not the texture's (blob shadows)
    bool       height_fade = false;            // fading from whole at the box's top to nothing at its bottom (blob shadows)
    u32        view_mask = 0xFFFFFFFFu;
};

// ---- lights (3D slice 2) ---------------------------------------------------------------
// Light in physical units, as glTF's KHR_lights_punctual has it: a directional light's
// illuminance in lux, a point light's intensity in candela; colors linear. With exposure 1, a
// white Lambert surface facing a directional light of pi lux is white.

// A directional light, the view's: the way its light travels (normalized when used).
struct DirLight3 {
    vec3      direction{0.0f, -1.0f, 0.0f};
    kv::color color{1.0f, 1.0f, 1.0f, 1.0f};
    f32       lux = 0.0f;
};

// A point light as a row, written by deltas as instances are: a Tick begins a tick, a Set
// makes or changes a row (its previous and current position, interpolated by the view's
// alpha), a Remove ends one. Its light falls off by the inverse square, windowed to zero at its
// range (glTF's falloff); range 0 is the inverse square alone, reaching everything. Each
// instance is lit by the four that light it most (chosen in the cull).
struct RenderLight3State {
    point3    position;
    kv::color color{1.0f, 1.0f, 1.0f, 1.0f};
    f32       candela = 0.0f;
    f32       range = 0.0f;
    u32       view_mask = 0xFFFFFFFFu;
    bool      snap = false; // a teleport: not interpolated from where it was
};

enum class Light3DeltaKind : u8 { Tick, Set, Remove };

struct Light3Delta {
    Light3DeltaKind   kind;
    Handle            entity;
    RenderLight3State state; // for Set
};

// Distance fog, in linear light, by distance from the camera: linear from `fog_start` to
// `fog_end`, or 1 - exp(-d * density), or 1 - exp(-(d * density)^2).
enum class Fog3 : u8 { None, Linear, Exp, Exp2 };
// What the world shows where nothing was drawn: the clear (or nothing), a gradient from the
// ground through the horizon to the zenith, or six images (+x, -x, +y, -y, +z, -z: a cubemap's
// faces, each looked at from the inside with +y up, the y faces with -z and +z up).
enum class Sky3 : u8 { None, Gradient, Cubemap };

// A view's light, fog and sky (3D slice 2); camera3 carries one for its view.
struct Environment3 {
    // The ambient, linear: a color, or a hemisphere (`ambient` above, `ambient_ground` below,
    // blended by the normal along `ambient_up`). Black, and no directional light, by default:
    // a lit material in such a view is its emission alone.
    kv::color   ambient{0.0f, 0.0f, 0.0f, 1.0f};
    kv::color   ambient_ground{0.0f, 0.0f, 0.0f, 1.0f};
    vec3        ambient_up{0.0f, 1.0f, 0.0f};
    bool        hemisphere = false;
    DirLight3   suns[4];
    u32         sun_count = 0;
    // Fog.
    Fog3        fog = Fog3::None;
    kv::color   fog_color{0.5f, 0.5f, 0.5f, 1.0f};
    f32         fog_start = 0.0f, fog_end = 100.0f; // Linear, meters
    f32         fog_density = 0.02f;                 // Exp and Exp2, per meter
    // The sky, drawn where nothing else was; unlit. With `sky_fog`, fogged toward the horizon
    // in the fog's color (the fog itself need not be on).
    Sky3        sky = Sky3::None;
    kv::color   sky_zenith{0.2f, 0.35f, 0.7f, 1.0f}, sky_horizon{0.7f, 0.75f, 0.8f, 1.0f}, sky_ground{0.25f, 0.23f, 0.2f, 1.0f};
    f32         sky_sharpness = 1.0f; // > 1 holds the horizon's color higher
    Handle      sky_faces[6];         // Cubemap: the renderer's textures, sRGB
    bool        sky_fog = false;
};

// ---- the view -------------------------------------------------------------------------
enum class Projection3 : u8 { Perspective, Orthographic };
// What takes the world's linear light to the output's [0, 1]. Neutral (Khronos PBR Neutral)
// leaves colors below about 0.8 as they are; Filmic is an ACES fit; None clamps.
enum class Tonemap3 : u8 { None, Neutral, Filmic };

// A debug view (3D slice 2): what a lit material shows in place of its shading, the passes
// unchanged. A value in [0, 1] shows as itself on the screen (exposure 1, no tonemap); counts
// and levels as colors: dark navy 0 (for mips, magnified), then blue, green, yellow, red,
// magenta, white. An unlit material shows its color as base color and emissive, gray
// otherwise. Fog is off.
enum class Debug3View : u8 { None, BaseColor, Normals, Roughness, Metallic, Occlusion, Emissive, Lights, MipLevel, Count };
const char* debug3_view_name(Debug3View v); // "base color", "normals", ...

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

    // Samples a pixel in the world target and its depth (3D slice 2): 1, 2, 4 or 8, the most
    // the device has at or below it; resolved before the tonemap. Mask materials take
    // coverage from their alpha under more than one.
    u32         samples = 4;
    Environment3 env;                 // its light, fog and sky (3D slice 2)
    // What lit materials show (Debug3View): their shading, or one of its inputs; camera3's F7
    // cycles it in dev builds. Not None: exposure 1, no tonemap, no fog.
    Debug3View  debug = Debug3View::None;

    // Where in the window it is drawn (3D slice 5): x, y, width, height as fractions of the
    // window's size, from its top left. The whole window by default; the aspect is the
    // rectangle's.
    f32         rect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    // Drawn into the view before it, in its rectangle (this one's `rect` is ignored), its
    // depth cleared and its color kept, and composited with it: a first-person weapon over the
    // world. Its exposure, tonemap and layer are the one before's. Ignored on the first view.
    bool        over_previous = false;
};

// At most this many views a frame (renderer3_views).
constexpr u32 kR3MaxViews = 4;

// A view's rectangle in a window of `width` by `height` pixels: [x0, x1) by [y0, y1), from
// the top left, each edge the nearest pixel edge to its fraction, clamped to the window. Two
// views that share an edge's fraction share its pixel, so views that tile the window cover
// every pixel once. Empty (x0 == x1 or y0 == y1) for a rectangle outside the window.
struct ViewPixels3 { u32 x0, y0, x1, y1; };
ViewPixels3 view3_pixels(const View3& v, u32 width, u32 height);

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
    u32 instances = 0, groups = 0, draws = 0, meshes = 0, materials = 0, lights = 0;
    u64 rows_uploaded = 0;    // instance rows copied to the GPU since the renderer was made
};

} // namespace kv
