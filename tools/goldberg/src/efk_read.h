// goldberg: a reader of Effekseer's compiled effects, the BIN_ chunk of an .efkefc, binary
// versions 1500 to 1800 (Effekseer 1.5 to 1.8: 1.80.8 writes 1800; its samples are 1500 and 1610). It mirrors the loader of EffekseerForCpp
// 1.80.8 (MIT), EffectImplemented::LoadBody and the node loaders it calls, block by block,
// so the read position is right through every node; it keeps the raw values a converter can
// use and reads past the rest. Reading only: nothing here simulates.
//
// The values are as the file stores them: times in frames at 60 fps, distances in
// Effekseer's units before the effect's magnification (EfkEffect::magnification, which the
// runtime multiplies into positions, velocities, spawn radii, sprite corners and depth
// offsets), angles as stored, colors as 0..255 bytes. A random value is stored max first,
// then min, and is kept that way.
#pragma once
#include "korvid/core/array.h"

namespace kv {

// The binary versions efk_read reads, from the first to the last; any other is refused by number.
constexpr i32 KV_EFK_VERSION_15 = 1500; // Effekseer 1.5
constexpr i32 KV_EFK_VERSION_18 = 1800; // Effekseer 1.8 (Version18Alpha1, what 1.80.8 writes)

// A random float or int as Effekseer stores it: max, then min.
struct EfkRandF {
    f32 max = 0.0f;
    f32 min = 0.0f;
};
struct EfkRandI {
    i32 max = 0;
    i32 min = 0;
};
// A random vector: the max corner, then the min corner (x, y, z each).
struct EfkRandV3 {
    f32 max[3] = {};
    f32 min[3] = {};
};

// A color byte per channel, 0..255.
struct EfkRgba {
    u8 r = 255, g = 255, b = 255, a = 255;
};
// A random color, as random_color::load reads it.
struct EfkRandColor {
    u8      mode = 0; // 0 RGBA, 1 HSVA (the channels are then hue, saturation, value, alpha)
    EfkRgba max;
    EfkRgba min;
};

// Position, velocity and acceleration (PVA): each a random vector, per frame and per frame
// squared for the last two.
struct EfkPva {
    EfkRandV3 p, v, a;
};

// An easing of a vector, as ParameterEasing<SIMD::Vec3f>::Load reads it. Before 1600 only
// start, end and the three speed terms are stored, and `kind` is 0.
struct EfkEasingV3 {
    EfkRandV3 start, end;
    EfkRandV3 middle;            // when has_middle (1600 and later)
    bool      has_middle = false;
    i32       kind = 0;          // Easing3Type: 0 start-end speed (with `speed`), 1 linear, 10.. the named curves
    f32       speed[3] = {};     // kind 0: the cubic's terms a, b, c (t^3, t^2, t)
    i32       channels = 0;      // 1600 and later: which channel each axis follows, a byte each
    bool      individual = false; // 1600 and later: each axis has its own kind
    i32       kinds[3] = {};     // when individual
};
// An easing of one float, as ParameterEasingFloat reads it; the fields as in EfkEasingV3.
struct EfkEasingF {
    EfkRandF start, end;
    EfkRandF middle;
    bool     has_middle = false;
    i32      kind = 0;
    f32      speed[3] = {};
};

// One F-curve, as FCurve::Load reads it. Its keys are EfkEffect::keys[first_key, +key_count),
// one a `freq` frames from `offset`, over `length` frames.
struct EfkFCurve {
    i32 start_edge = 0; // before the curve: 0 constant, 1 loop, 2 loop inversely
    i32 end_edge = 0;   // after it, likewise
    f32 offset_max = 0.0f, offset_min = 0.0f; // a random offset added to every value
    i32 offset = 0;     // frames before the first key
    i32 length = 0;     // frames
    i32 freq = 0;       // frames between keys
    u32 first_key = 0;
    u32 key_count = 0;
};

// A gradient, as LoadGradient reads it: up to 8 color keys and 8 alpha keys.
struct EfkGradient {
    struct ColorKey {
        f32 position = 0.0f;
        f32 rgb[3] = {};
        f32 intensity = 1.0f;
    };
    struct AlphaKey {
        f32 position = 0.0f;
        f32 alpha = 1.0f;
    };
    i32      color_count = 0;
    ColorKey colors[8];
    i32      alpha_count = 0;
    AlphaKey alphas[8];
};

// The kinds of node, EffectNodeType's values.
enum class EfkNodeType : i32 {
    Root = -1,
    None = 0, // a node that only spawns its children
    Sprite = 2,
    Ribbon = 3,
    Ring = 4,
    Model = 5,
    Track = 6,
};

// CommonValues, as ParameterCommonValues::Load reads it (the 1500 to 1801 layout).
struct EfkCommon {
    i32       max_generation = 1;     // how many the node spawns over its parent's life
    bool      infinite = false;       // max_generation past INT32_MAX / 2, as the runtime counts it
    i32       translation_bind = 2;   // TranslationParentBindType: 0 not bound, 1 when created, 2 always, 3 not bound (root), 4, 5 follow the parent
    i32       rotation_bind = 2;      // BindType: 0 not bound, 1 when created, 2 always, 3 not bound (root)
    i32       scaling_bind = 2;       // BindType, likewise
    EfkRandI  life;                   // frames
    EfkRandF  generation_time;        // frames between spawns
    EfkRandF  generation_offset;      // frames before the first spawn
    bool      remove_when_life_ends = true;
    bool      remove_when_parent_removed = false;
    bool      remove_when_children_gone = false;
};

// The translation's kinds, ParameterTranslationType's values.
enum class EfkTranslationType : i32 {
    Fixed = 0, Pva = 1, Easing = 2, FCurve = 3, NurbsCurve = 4, ViewOffset = 5,
    None = 0x7ffffffe,
};
// Translation, as TranslationParameter::Load reads it. Only the field of `type` is set.
struct EfkTranslation {
    EfkTranslationType type = EfkTranslationType::None;
    f32         fixed[3] = {};
    EfkPva      pva;
    EfkEasingV3 easing;
};

// The rotation's kinds, ParameterRotationType's values.
enum class EfkRotationType : i32 {
    Fixed = 0, Pva = 1, Easing = 2, AxisPva = 3, AxisEasing = 4, FCurve = 5,
    RotateToViewpoint = 6, Velocity = 7,
    None = 0x7ffffffe,
};
// Rotation, as RotationParameter::Load reads it: the type, and Fixed's, PVA's and Easing's values.
struct EfkRotation {
    EfkRotationType type = EfkRotationType::None;
    f32         fixed[3] = {};
    EfkPva      pva;
    EfkEasingV3 easing;
};

// The scaling's kinds, ParameterScalingType's values.
enum class EfkScalingType : i32 {
    Fixed = 0, Pva = 1, Easing = 2, SinglePva = 3, SingleEasing = 4, FCurve = 5, SingleFCurve = 6,
    None = 0x7ffffffe,
};
// Scaling, as ScalingParameter::Load reads it. Only the field of `type` is set.
struct EfkScaling {
    EfkScalingType type = EfkScalingType::None;
    f32         fixed[3] = {};
    EfkPva      pva;
    EfkEasingV3 easing;
    EfkRandF    single_pva[3]; // SinglePva: position, velocity, acceleration of one uniform scale
    EfkEasingF  single_easing;
};

// The spawn shapes, ParameterGenerationLocation's types.
enum class EfkSpawnType : i32 { Point = 0, Sphere = 1, Model = 2, Circle = 3, Line = 4 };
// The generation location (where a particle spawns), as ParameterGenerationLocation::load
// reads it. Only the field of `type` is set.
struct EfkSpawn {
    EfkSpawnType type = EfkSpawnType::Point;
    bool         rotates = false; // EffectsRotation: the shape turns the particle (sphere, circle, line)
    EfkRandV3    point;
    struct {
        EfkRandF radius, rotation_x, rotation_y;
    } sphere;
    struct {
        i32      division = 0;
        EfkRandF radius, angle_start, angle_end;
        i32      order = 0; // 0 random, 1 in order, 2 in reverse order
        i32      axis = 2;  // 0 x, 1 y, 2 z
        EfkRandF angle_noise;
    } circle;
    struct {
        i32       division = 0;
        EfkRandV3 start, end;
        EfkRandF  noise;
        i32       order = 0; // 0 random, 1 in order
    } line;
    struct {
        i32 reference = 0; // 0 a model file, 1 a procedural model, 2 external
        i32 index = 0;
        i32 kind = 0;      // 0 random, 1 vertex, 2 random vertex, 3 face, 4 random face
    } model;
};

// UV parameter 0 (the color texture's), as UVParameter::Load reads it.
struct EfkUv {
    i32      type = 0;           // 0 default, 1 fixed, 2 animation (a flipbook), 3 scroll, 4 F-curve
    f32      rect[4] = {};       // fixed and animation: x, y, w, h of the area (animation: of one frame), in texels
    i32      frame_length = 0;   // animation: frames each cell shows
    i32      frames_x = 0, frames_y = 0;
    i32      loop = 0;           // animation: 0 once, 1 loop, 2 reverse loop
    EfkRandI start_frame;        // animation: the cell it starts at
    i32      interpolation = 0;  // animation, 1600 and later: 0 none, 1 blend between cells
};

// RendererCommon, as ParameterRendererCommon::load reads it.
struct EfkRenderer {
    i32   material = 0;          // RendererMaterialType: 0 default, 6 back distortion, 7 lighting, 128 a material file
    i32   material_index = -1;   // a material file's index
    i32   color_texture = -1;    // the color image's index, or -1
    i32   alpha_blend = 1;       // 0 opaque, 1 blend, 2 add, 3 subtract, 4 multiply
    i32   filter = 0;            // the color texture's: 0 nearest, 1 linear
    i32   wrap = 0;              // 0 repeat, 1 clamp, 2 mirror
    bool  zwrite = false, ztest = false;
    i32   fade_in_type = 0;      // 0 off, 1 on
    f32   fade_in_frames = 0.0f;
    f32   fade_in_speed[3] = {}; // the easing's a, b, c
    i32   fade_out_type = 0;     // 0 none, 1 within the life, 2 after removal
    f32   fade_out_frames = 0.0f;
    f32   fade_out_speed[3] = {};
    EfkUv uv0;
    u32   other_uvs = 0;         // bit i set: UV parameter i (1..5, 1600 and later) is not default
    bool  distortion = false;    // material is back distortion
    f32   distortion_intensity = 0.0f;
    f32   emissive_scaling = 1.0f; // 1600 and later, default and lighting materials
    i32   color_bind = 0;        // BindType of the parent's color
    i32   custom_data[2] = {};   // ParameterCustomDataType of each, 0 none
};

// The color of a sprite, ribbon, ring or model, as AllTypeColorParameter::load reads it.
struct EfkColor {
    i32          type = 0; // 0 fixed, 1 random, 2 easing, 3 F-curve (RGBA), 4 gradient
    EfkRgba      fixed;
    EfkRandColor random;
    struct {
        EfkRandColor start, end;
        f32          speed[3] = {}; // a, b, c
    } easing;
    i32          fcurve_timeline = 0; // 0 frames, 1 percent of the life
    EfkFCurve    fcurve[4];           // r, g, b, a, in 0..255
    EfkGradient  gradient;
};

// The sprite renderer, as EffectNodeSprite::LoadRendererParameter reads it.
struct EfkSprite {
    i32      rendering_order = 0;  // 0 first to last, 1 last to first
    i32      billboard = 0;        // 0 billboard, 1 Y axis fixed, 2 fixed, 3 rotated billboard, 4 directional
    EfkColor color;                // the "all color"
    i32      vertex_color_mode = 0; // 0 default (white), 1 fixed
    EfkRgba  vertex_colors[4];     // fixed: lower left, lower right, upper left, upper right
    i32      vertex_position_mode = 0; // 0 default, 1 fixed; both store the corners from version 8
    f32      vertex_positions[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f}}; // ll, lr, ul, ur
};

// How a ribbon or a track lays its texture along it (TextureUVTypeParameter).
struct EfkUvType {
    i32 type = 0;            // 0 stretched over its length, 1 tiled with fixed ends, 2 tiled every `tile_length`
    f32 tile_length = 0.0f;  // type 2
};

// The ribbon renderer, as EffectNodeRibbon::LoadRendererParameter reads it.
struct EfkRibbon {
    EfkUvType uv;
    bool      viewpoint = true; // its width across the view (true), or along each point's x axis
    EfkColor  color;            // the all color
    i32       color_mode = 0;   // 0 default, 1 fixed left and right
    EfkRgba   left_color, right_color;
    f32       left = -0.5f, right = 0.5f; // its edges along x
};

// The track renderer, as EffectNodeTrack::LoadRendererParameter reads it: a strip through its
// points across the view, its width at the front (the newest), the middle and the back.
struct EfkTrack {
    EfkUvType uv;
    f32       sizes[3] = {1.0f, 1.0f, 1.0f}; // front, middle, back
    EfkColor  colors[6];                     // left, left middle, center, center middle, right, right middle
};

// One of a ring's values, as EffectNodeRing::LoadSingleParameter reads it.
struct EfkRingValue {
    i32        type = 0; // 0 fixed, 1 random, 2 easing
    f32        fixed = 0.0f;
    EfkRandF   random;
    EfkEasingF easing;
};
// A random 2D vector: max, then min.
struct EfkRandV2 {
    f32 max[2] = {};
    f32 min[2] = {};
};
// One of a ring's edges, as EffectNodeRing::LoadLocationParameter reads it: x its radius, y its
// height off the ring's plane.
struct EfkRingLocation {
    i32       type = 0; // 0 fixed, 1 PVA, 2 easing
    f32       fixed[2] = {};
    EfkRandV2 p, v, a;  // PVA, per frame
    EfkRandV2 start, end; // easing
    f32       speed[3] = {};
};
// The ring renderer, as EffectNodeRing::LoadRendererParameter reads it: a flat ring in the
// node's XY plane, VertexCount segments around from the starting to the ending angle (degrees,
// 0 on +Y, counterclockwise), the texture's u around and v from outer (0) to inner (1).
struct EfkRing {
    i32             billboard = 0;   // as the sprite's
    i32             shape = 0;       // 0 donut (0 to 360), 1 crescent
    f32             starting_fade = 0.0f, ending_fade = 0.0f; // crescent: degrees faded in and out
    EfkRingValue    starting_angle, ending_angle;
    i32             vertex_count = 16;
    EfkRingLocation outer, inner;
    EfkRingValue    center_ratio;    // where the center color sits, 0 inner to 1 outer
    EfkColor        outer_color, center_color, inner_color;
};

// A node of the effect, in pre-order in EfkEffect::nodes.
struct EfkNode {
    EfkNodeType type = EfkNodeType::None;
    bool        rendered = true;
    i32         rendering_priority = -1;
    u32         parent = ~0u;      // the parent's index; ~0u for the root
    u32         first_child = 0;   // EfkEffect::children[first_child, +child_count) are the children's indexes, in order
    u32         child_count = 0;
    bool        uses_equations = false; // a dynamic equation (RefEq) drives a kept value

    EfkCommon      common;
    EfkTranslation translation;
    EfkRotation    rotation;
    EfkScaling     scaling;
    EfkSpawn       spawn;
    bool           force_fields = false; // any local force field (or 1500's location abs) is on
    u32            force_field_kinds = 0; // bit k: LocalForceFieldType k (1 turbulence, 2 force, 3 wind, 4 vortex, 7 drag, 8 gravity, 9 attraction)

    f32  depth_offset = 0.0f;
    i32  zsort = 0;
    i32  drawing_priority = 0;
    f32  soft_particle = 0.0f;
    i32  kill_rule = 0;           // 1704 and later: 0 none, 1 box, 2 plane, 3 sphere

    EfkRenderer renderer;
    bool  alpha_cutoff = false;   // 1600 and later
    i32   alpha_cutoff_type = 0;  // 0 fixed, 1 four points, 2 easing, 3 F-curve
    f32   alpha_cutoff_threshold = 0.0f; // fixed
    f32   edge_threshold = 0.0f;
    EfkRgba edge_color;
    f32   edge_color_scaling = 0.0f;
    bool  falloff = false;        // 1602 and later
    i32   falloff_blend = 0;      // 0 add, 1 subtract, 2 multiply
    EfkRgba falloff_begin, falloff_end;
    f32   falloff_pow = 1.0f;
    f32   soft_far = 0.0f;        // 1603 and later
    f32   soft_near = 0.0f;       // 1604 and later
    f32   soft_near_offset = 0.0f;

    EfkSprite sprite;             // type Sprite
    EfkRibbon ribbon;             // type Ribbon
    EfkTrack  track;              // type Track
    EfkRing   ring;               // type Ring
    bool  sound = false;
    bool  gpu_particles = false;  // 1800 and later, in the runtime's layout
    bool  collisions = false;     // 1800 in the samples' layout: ground collisions are on
};

// A compiled effect, read: the effect's own values and its nodes. Its arrays come from the
// general allocator; efk_free gives them back.
struct EfkEffect {
    i32        version = 0;
    f32        magnification = 1.0f; // the runtime multiplies this into distances (see the file comment)
    Array<u32> color_textures;       // each an offset into `text`: a UTF-8 path, NUL-terminated
    Array<char> text;
    u32        normal_textures = 0, distortion_textures = 0, sounds = 0, models = 0, materials = 0,
               curves = 0, procedural_models = 0, dynamic_equations = 0;
    Array<EfkNode> nodes;            // pre-order; nodes[0] is the root
    Array<u32>  children;            // see EfkNode::first_child
    Array<f32>  keys;                // the F-curves' keys, see EfkFCurve
    usize       end = 0;             // the read position after the root node: the BIN_ body's size when nothing trails it
    bool        samples_1800_layout = false; // read in the 1800 samples' layout (see efk_read)
};

// The BIN_ body of an .efkefc ("EFKE", u32 0, then chunks of a 4-byte tag, a u32 size and the
// body): the first BIN_, as the runtime takes it (some files carry a 1610 one, then an older
// 1500 copy that does not read). False, with why in `err`, when there is none or its version is
// not one efk_read reads. The body points into `data`.
bool efk_find_bin(const u8* data, usize size, const u8** body, usize* body_size, char* err, usize err_cap);

// Reads a BIN_ body ("SKFE", the binary version, then the effect) into `out`, which should
// be empty. False on any failure, with where and why in `err` ("node 0/2/1: rotation: ...");
// `out` may then hold part of the effect and still wants efk_free. Allocates from the general
// allocator.
//
// Version 1800 has two layouts. EffekseerForCpp 1.80.8 reads a GPU particles flag on every
// node and no collisions; the 1800 files Effekseer's tool wrote have 16 bytes of collisions
// (on, bounce, height, world space) after the kill rules and no GPU flag. A 1800 body that
// fails in the runtime's layout is read again in the samples' (samples_1800_layout).
bool efk_read(const u8* bin, usize size, EfkEffect* out, char* err, usize err_cap);

// Gives back what efk_read allocated and empties `fx`.
void efk_free(EfkEffect* fx);

// Color texture i's path, UTF-8.
inline const char* efk_color_texture(const EfkEffect& fx, u32 i) { return fx.text.data + fx.color_textures[i]; }

} // namespace kv
