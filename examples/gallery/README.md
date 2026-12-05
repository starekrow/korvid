# gallery

The renderer's features in fixed scenes, each drawn and written as a screenshot, so two
backends can be compared picture by picture, or one backend before and after a change.
Slice 7's parity check between renderer-vulkan and renderer-metal
(docs/PRDs/Engine-Slice-7-PRD.md, R9).

It drives the render interface directly: a window, a renderer, a stream of sprite deltas it
builds itself, and views with chosen interpolation points. No sim, no frame loop, no libm in
any position (the textures are made with integer arithmetic), so two backends' pictures
differ only where their GPUs do. Neither of its shaders reads the clock. The window opens at
whatever size in window units gives a framebuffer of exactly 960x540 pixels on the display
(480x270 on a 2x Retina Mac, 960x540 on a 1x desktop), so every backend draws the same
pixels.

    build/macos-dev/bin/gallery --out DIR      # ten PPMs into DIR (a dev or debug build: ship cannot screenshot)
    build/macos-dev/bin/gallery --scene sort   # one scene
    build/macos-dev/bin/kvimagetool compare DIR examples/gallery/references/metal    # against the committed references
    build/macos-dev/bin/kvimagetool png DIR OUT    # a set of PNGs, to keep as references

| Scene | What it draws |
| --- | --- |
| `blends` | alpha discs, additive discs over them, an opaque glyph and a tinted disc over both, on a repeating checker |
| `transform` | an asymmetric glyph ("F") at eight rotations, mirrored each way, stretched, and through three uv rects |
| `filter` | the checker magnified with nearest and with linear sampling; a disc magnified linearly |
| `sort` | discs sorted by key (the reverse of row order), by feet (lower in front), and with tied keys (row order) |
| `interpolate_0`, `_50`, `_90` | glyphs moved, turned and doubled between two ticks, drawn at alpha 0, 0.5 and 0.9; a disc set only before, unmoved |
| `camera` | the view zoomed 2x and turned a sixth of a turn; screen sprites in the four corners and the center, untouched by it |
| `shaders` | a game's sprite shader (`gallery_rings`) and a post shader (`gallery_post`: the right half's channels rotated, a line at the middle, a mark in the top left corner) under a glyph at the post layer |
| `ui` | the UI primitive (`korvid/render/ui.h`): rounded boxes with every corner, 1 and 2 px borders, gradients down, across and diagonal, soft shadows, an image in a box, the middle cell of a sheet at 6x and 11x nearest and at 6x, 11x and 2.75x linear (none of its neighbours' blue may show), the sheet tiled every 12 pixels from a box's top left, its cell greyed, its hue turned, at half and 1.6 times its gain, greyed only where a 2x2 mask is red and only where its red channel is 90 (Krome slice 8), glyphs, a clip cutting a box's corner and glyphs inside a nested clip, shapes rasterized by patherizer as Krome draws them (an icon at 20, 40 and 80 px, white and tinted, and a coloured badge with gradients, a clip, group opacity and dashes), over a sprite background. Vulkan's and D3D12's references are the same picture; Metal's is within one step of one channel of it (rounding). The gallery leaves the scene out where `renderer_caps(r).ui` is false. Since Krome slice 7's regions (Nov 26) Metal's and D3D12's `ui` references are stale until their machines draw them again, and Krome slice 8's masked boxes add to that |
| `cubes3` | (the 3D scenes are drawn where `renderer3_supported` says the backend has its 3D half: Vulkan from 3D slice 1's milestone 2, the CPU renderer from its milestone 4) 3D slice 1: every shape builder colored, a box textured nearest and one linear, a mask material on a two-sided quad, a parented chain composed as scene3 composes, a checkered ground, under a perspective camera, with a sprite layer under the world (its sky) and one over it (discs) |
| `ortho3` | the same objects under an orthographic camera from another angle |
| `depth3` | reverse-Z's precision under an infinite far plane: two boxes through each other, a box cut by the near plane, faces a few centimeters apart at 50 m and at 2 km, spheres from 100 m to 100 km |
| `tonemap3_none`, `_neutral`, `_filmic` | ramps of linear grey, red, green and blue from 0 to 16 through each tonemap |
| `mips3` | 3D slice 2: a texture with its mip levels (made as the cook makes them) on three strips to the horizon, sampled nearest, linear (level 0 alone) and trilinear with anisotropy; above, a quad its uvs past [0, 1] clamped and one mirrored. |
| `pbr3` | 3D slice 2: glTF's metal/roughness on spheres of one color, metallic by row (plastic at the bottom), roughness by column (smooth at the left), under a hemisphere ambient and a sun, over the gradient sky |
| `lights3` | point lights of seven colors and ranges over a floor of tiles and three boxes; the middle box is reached by five and lit by the four that score best (the dim orange one loses there but lights the tiles near it), and the tiles' seams show the four-a-instance cap |
| `normal3` | a normal map made here (domes) on a floor, a box and a sphere made in code (no tangents: the screen-derivative frame) under a low sun from the left |
| `fog3_linear`, `_exp`, `_exp2` | pillars either side of a road to the horizon in each fog mode, the gradient sky fogged at the horizon |
| `msaa3_1x`, `msaa3_4x` | MSAA: wires turned a little more each from near to far, poles to the horizon and a chain-link fence (a mask material, its holes cut by alpha, so coverage from alpha at 4x) before a lit wall, at one sample and at four. Slice 1's scenes are drawn at one sample, so their pictures stay as slice 1 made them; slice 2's take the default four |
| `sky3_gradient`, `sky3_cube` | the gradient with a sharpened horizon; a cubemap of six faces made here (a hue each, a grid, a white border, a mark at each face's top) seen across a corner, above a metal ball |
| `models3_transform`, `_settings`, `_coords`, `_orientation`, `_alpha`, `_spheres`, `_unlit`, `_normals`, `_mirror`, `_emissive` | 3D slice 2: the sample models (`examples/samples3`) cooked and lit by a hemisphere and a sun, framed by their boxes: TextureTransformTest, TextureSettingsTest, TextureCoordinateTest, OrientationTest (from above and to the side), AlphaBlendModeTest (blended where the backend blends, 3D slice 5; a mask at 0.5 on D3D12 and Metal, whose references are slice 2's), MetalRoughSpheres, UnlitTest, NormalTangentTest (its tangents made by the cook), NormalTangentMirrorTest (its own) and EmissiveStrengthTest. |
| `level3` | 3D slice 3: a cooked level. `examples/samples3`'s Cellar, a glTF scene the level cook made a `.lok` and a `.mok` of (a floor, three walls, a ledge with a ramp onto it, a crate, a pillar): the pieces drawn where the file has them, each a node of its model, as `level3` spawns them, under the level's own two torches and a little ambient. Nothing in it is new to a backend |
| `collide3` | 3D slice 3 (dev and debug builds: it is all `debug3`): the collision shapes of `korvid/math/collide3.h`. A turned box, a sphere, a capsule and a hull of nine points, each outlined as the collider it would have; a capsule cast at each from the left, drawn where it starts and where it stops, with the point it met and the normal there; a ray down onto each with its hit and normal. The casts and the rays are computed by the gallery, so the picture moves if the tests' answers do |
| `blend3` | 3D slice 5: blended surfaces sorted far to near. Three panes of colored glass at angles, overlapping, before an opaque box and ball; a ring of half-transparent spheres round a pillar; at the right, the cases the sort gets wrong: two blended boxes through each other, and a glass case round a candle twice, the case drawn after the candle (its back wall over it, left) and the candle's sort point moved half a meter toward the camera (`SortBias3`, right). Vulkan and the CPU renderer only, as `views3` |
| `billboard3` | 3D slice 5: billboards, built as billboard3 sends them, from a camera looking down. At the left, "F"s cut out (an Opaque sprite material), turned about their up axes and standing on their feet, one on a row leaning right; in the middle, discs facing the camera, alpha over additive, with a blended pane among them; behind, an "F" fixed flat on a wall; at the right, the sheet's middle cell by its uv rect (none of its blue may show), and two "F"s facing the camera under a sun from the left, lit and unlit. Vulkan and the CPU renderer only, as `views3` |
| `particles3` | 3D slice 5: particles through particle3's simulation at a fixed step (a second and a half at 60 fps), so the picture repeats. Smoke rising from behind a blended pane and drifting through it, each puff sorted on its own (`Each`, left) and the column as one item (`Group`, right); additive sparks from two bursts, stretched along their velocity; a flipbook of the sheet's three cells; a lit puff under a sun from the left beside an unlit one, the lit one warmed on its left by an orange point light (milestone 5); high at the back, puffs rising into a wall, cut off where they meet it (left) and soft against it (right, milestone 5). Vulkan and the CPU renderer only, as `views3` |
| `decals3` | 3D slice 5: decals under the studio's light and a linear fog. On the floor a lit red "F" and a brown stain multiplied in; on the wall a lit cell of the sheet and a dark disc multiplied, their boxes turned to project into it; on a staircase a yellow "F" and a stain over the treads, gone from the risers by the angle fade. Blob shadows under a floating sphere (faint), a capsule that takes no decals (the floor's alone) and one that takes them (its lower half darkened too). Far back, under the fog, an "F" faded toward the fog's color and a stain faded to white. Vulkan and the CPU renderer only |
| `views3` | 3D slice 5: four views in one frame. `cubes3`'s objects from the front in the left half and from the side, at a lower exposure, in the right; a box on a mask bit of its own drawn `over_previous` the left half with a wider field of view (a weapon over the world, clipped at the half's edge); and from above, orthographic and brighter, in a corner at a layer over the HUD's discs, where a sphere on the minimap's own bit marks the middle. Vulkan and the CPU renderer only: D3D12 and Metal draw the first view alone until their milestones, and have no reference |

`references/metal/` holds the pictures renderer-metal draws on an M3 Max (macOS 26.7), as
PNGs; `references/vulkan/` those renderer-vulkan draws on Linux (a Radeon 780M, RADV 26.0.8,
GNOME on Wayland; `blends` and `shaders` drawn again Nov 11 for the new background).
Each backend is compared against its own set for its regressions, and the two sets against
each other for parity; the first comparison of the two fixes kvimagetool's tolerance
(`tools/kvimagetool`), which is not loosened after. Against Metal the Vulkan set passes
seven scenes at the defaults (`transform` with 87 pixels off at the glyph's edges); `blends`
and `shaders` failed at 6.6% and 6.4%, every checker cell edge a pixel over in one triangle
of the field's quad. Their background was 900x480 units with the checker repeated 15x8,
7.5 pixels a texel, so every texel edge fell on a pixel's centre, where nearest sampling's
rounding is each GPU's own. A decision for the scene, not the tolerance: the background is
960x512 now, 8 pixels a texel, every edge on a pixel edge. Both sets have the two new
pictures (the other seven are unchanged), and they agree in all nine at the defaults:
`blends`, `shaders` and `sort` within 2 levels, the filtering scenes within 1, `camera` with
4 pixels and `transform` with 87 past the threshold, at the glyph's and the screen
sprites' edges.

## Files

| File | What it is |
| --- | --- |
| `src/main.cc` | the textures, materials and scenes, the window at 960x540 pixels, the screenshots |
| `shaders/gallery_rings.slang` | a sprite shader: rings in the material's colors, cut to a disc |
| `shaders/gallery_post.slang` | a post shader over the layers below 5 |
| `references/metal/`, `references/vulkan/` | the committed pictures, PNG, by backend |
