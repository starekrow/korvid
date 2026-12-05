// Korvid render3: the 3D render interface as the game sees it (docs/PRDs/3D-Slice-1-PRD.md).
// Meshes made from plain data, glTF's materials, instances and point lights written by delta as
// sprites are, and up to four views a frame, each with its ambient, directional lights, fog and
// sky. Like render, it knows nothing of ktables: mesh3 turns components into Mesh3Deltas and
// camera3 makes the View3s. Every call takes the process's renderer
// (renderer_get) and works on whichever backend draws. The types are render's
// (korvid/render/types3.h), so the backends' 3D halves see them.
#pragma once
#include "korvid/render/types3.h"

namespace kv {

struct Renderer;

// Whether the backend drawing now has its 3D half: false, and every view is skipped (the
// meshes, materials and instances are still kept).
bool renderer3_supported(const Renderer* r);

// ---- meshes ---------------------------------------------------------------------------
// Null when the description is empty or malformed (an index past the vertices), logged.
// Its bounds are computed now; the GPU has it before the next frame that draws it.
Handle renderer3_mesh_create(Renderer* r, const MeshDesc& desc);
// Deferred past the frames in flight; instances that use it draw nothing.
void   renderer3_mesh_destroy(Renderer* r, Handle mesh);
// The mesh's box and sphere in its own space. False for a stale handle.
bool   renderer3_mesh_bounds(const Renderer* r, Handle mesh, aabb3* box, sphere3* sphere);

// ---- materials ------------------------------------------------------------------------
// A texture in the base color slot is decoded as sRGB; one that is RGBA8_UNORM is logged once
// by name and read as it is.
Handle renderer3_material_create(Renderer* r, const Material3Desc& desc);
bool   renderer3_material_set(Renderer* r, Handle material, const Material3Desc& desc);
void   renderer3_material_destroy(Renderer* r, Handle material); // its instances fall back to the default
Handle renderer3_default_material(const Renderer* r);           // row 0: white, opaque

// ---- instances ------------------------------------------------------------------------
void renderer3_apply(Renderer* r, Span<const Mesh3Delta> deltas);
u32  renderer3_instance_count(const Renderer* r);

// ---- poses (3D slice 4) ---------------------------------------------------------------
// A frame's skinned poses: begin forgets the last frame's, then each skinned node of each
// posed entity gets its joint matrices (the joint's placement in the model times its inverse
// bind, brought into the skinned node's space), at most kR3MaxPalette (render/world3.h) in a
// frame. An instance whose RenderMesh3State names (skin_owner, skin_node) is drawn by them;
// one with none this frame is drawn as cooked. anim3 sets them every frame.
void renderer3_palette_begin(Renderer* r);
bool renderer3_palette_set(Renderer* r, Handle owner, u32 node, Span<const affine3> joints);

// ---- particles (3D slice 5) -----------------------------------------------------------
// The frame's particles and their runs (types3.h), replacing the last call's whole: particle3
// calls it once a frame, with nothing when nothing is alive. Copied; at most kR3MaxParticles
// particles and kR3MaxRuns runs (render/world3.h), the rest logged and left out. Each run's
// particles, or the run whole, join each view's blended list.
void renderer3_particles(Renderer* r, Span<const ParticleRun3> runs, Span<const Particle3> particles);

// ---- decals (3D slice 5) --------------------------------------------------------------
// The frame's decals (types3.h's RenderDecal3), replacing the last call's whole: decal3 calls it
// once a frame. Copied; at most kR3MaxDecals (render/world3.h), the rest logged and left out.
// Drawn after the opaque, onto the opaque surfaces in each box, before the sky and the blended
// list: the multiply ones, then the alpha ones, each kind in the order given.
void renderer3_decals(Renderer* r, Span<const RenderDecal3> decals);

// ---- point lights (3D slice 2) --------------------------------------------------------
// Written by deltas as instances are (types3.h, Light3Delta); light3 turns components into
// them. The view's own light (the ambient, the directional lights), fog and sky are View3's.
void renderer3_lights(Renderer* r, Span<const Light3Delta> deltas);
u32  renderer3_light_count(const Renderer* r);

// ---- the view -------------------------------------------------------------------------
// The view the next frames draw (copied); null: no 3D view, and the frame is the 2D one.
void renderer3_view(Renderer* r, const View3* view);
// The views the next frames draw, in order (3D slice 5): each into its rectangle of the window
// (View3::rect), culled, lit and composited on its own, at most kR3MaxViews (the rest logged
// once and left out). Rows are uploaded once a frame whatever the views. An empty span: no 3D
// view. renderer3_view(r, &v) is this with one view.
void renderer3_views(Renderer* r, Span<const View3> views);

Render3Stats renderer3_stats(const Renderer* r);

// ---- debug lines (dev and debug builds) -----------------------------------------------
// Lines the next frame with a view draws after the composite, then forgets; debug3 hands its
// shapes over through this. In a ship build it does nothing and draws nothing.
#if KV_DEV
void renderer3_debug_lines(Renderer* r, Span<const DebugLine3> lines);
#else
inline void renderer3_debug_lines(Renderer*, Span<const DebugLine3>) {}
#endif

} // namespace kv
