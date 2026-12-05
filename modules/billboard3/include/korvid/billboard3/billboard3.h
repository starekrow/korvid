// Korvid billboard3: the component (3D slice 5). A row with Transform3, Sprite and Billboard3 is
// a sprite standing in the 3D world: a quad of the Sprite's size (now meters, times the
// Transform3's scale), its material, uv rect and tint, turned each frame by the renderer's cull
// as `facing` says, depth-tested, fogged, lit or not. modules/billboard3/README.md has the
// whole model.
//
// The Sprite's material decides how it is drawn: Opaque is cut out at half its texels' alpha
// (with the opaque, writing depth, alpha to coverage under MSAA), so a forest of trees needs no
// sort; Alpha and Additive are blended, sorted far to near with every other blended thing. A
// material's game fragment shader is not run on a billboard (said once, by name). The Sprite's
// layer, space, anchor and sort mean nothing here, and sprite's own extract leaves the row
// alone (it has no Transform2), so nothing is drawn twice.
#pragma once
#include "korvid/math/vec2.h"
#include "korvid/render/types3.h"

namespace kv {

struct Billboard3 {
    Billboard3Facing facing = Billboard3Facing::Camera; // Camera, Axis (about the Transform3's up) or Fixed (as placed)
    bool             lit = false;                       // lit by the view's ambient, its suns and four point lights, a normal toward the camera; else its texel times its tint
    vec2             pivot{0.5f, 0.5f};                 // the quad's point at the Transform3's position, as fractions from its bottom left: (0.5, 0) for a tree
    u32              view_mask = 0xFFFFFFFFu;           // drawn by views whose mask shares a bit
};

} // namespace kv
