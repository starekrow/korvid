# viewer3

The model viewer (3D slice 2): a model made elsewhere, shown lit, live as its source is saved;
and an effect (3D slice 5), played as it is saved in Effekseer.

## Synopsis

```
viewer3 FILE.blend | FILE.gltf | FILE.glb [--no-watch] [--shot OUT.ppm] [--clip NAME [--clip-time SECONDS]] [frameloop's options]
viewer3 FILE.mok [--shot OUT.ppm]
viewer3 FILE.efkefc | FILE.eok [--shot OUT.ppm [--clip-time SECONDS]]
viewer3 --asset PATH.mok
viewer3 KIT.glb --tileset [--cell METERS]
```

Build it with `cd tools/viewer3 && kormake dev`; it runs from `build/<target>/bin/`, beside
goldberg. A `.blend` needs Blender: `BLENDER` names it, else `blender` on `PATH`.

## Description

**A source** (`.blend`, `.gltf`, `.glb`) is cooked by goldberg: the viewer starts
`goldberg watch --root view=<the source's folder>` into a work tree of its own
(`build/<target>/viewer3/<a hash of the path>/`), mounts the root's output at `/assets/view`,
and loads `view/<name>.mok` once the cook has written it. Four times a second it looks at the
`.mok` and its textures through the I/O queue, and when the cook writes any of them again it
reloads it, `model3` builds the model again, and the viewer spawns it again. Saving the
`.blend` in Blender puts the new model on screen in well under a second on Linux (0.63 s
from the save's end to the model built again, orbit's brazier). Everything in the source's
folder is cooked, by the folder's `.berg` rules if it has any. `--no-watch` uses a watch
already running into the same work tree. The watch's summary lines are the panel's status;
it is stopped when the viewer ends.

**A `.mok`** is read where it is (its folder mounted at `/assets/view`), and reloaded when it
changes, by whatever wrote it. **`--asset`** shows a model in the viewer's own tree.

**An effect** (3D slice 5): an `.efkefc` is cooked by the watch as a model's source is (goldberg's
`efk` converter, which says in the status what it left out), an `.eok` read where it is. It plays
at the origin on near black with the sky off and no tonemap, as Effekseer's editor shows one,
again each time it plays out; R starts it over, Space stops and starts its emitting. Saved in
Effekseer, it plays again here, so an effect is tuned for the engine with both side by side;
the grid and axes match the editor's. `--shot` takes a picture `--clip-time` seconds after it
began (0.5 without it), in effect time; the window must stay uncovered, or no frame is drawn
and no picture written.

**The view**: an orbit camera framed on the model's bounds (drag to turn, the wheel to come
nearer, F to frame again, not over the panel), and camera3's free camera (F8) and debug views
(F7). F12 writes `viewer3-N.ppm` in the working folder.

**The panel** (Krome, `assets/ui/viewer.kim`): the model's statistics (nodes, meshes,
primitives, colliders, vertices, triangles, materials, textures and their memory, from the `.mok`), the
debug view, the tonemap and exposure, MSAA, a ground grid and the axes (a line a meter on y = 0
out to ten meters, x red, y green, z blue a meter long, as Effekseer's editor shows them, for
checking against reference shots; on by default), the model's colliders drawn over it (what the
cook found by convention, `*_col` nodes and `collider` properties: hulls yellow, boxes
orange, spheres and capsules green, a mesh collider's triangles blue), the light (a sky-and-ground ambient, a sun with
its strength and turn, up to four point lights on a ring about the model, turning if asked,
their intensity scaled by the model's size), exponential fog scaled by its size, the gradient
sky; the node tree; each material's mode, factors and maps.

**Clips and the skeleton** (3D slice 4): a model with clips plays its first when shown, and
again when it is built again; the panel says which, where it is and whether a fade runs. N
plays the next at once, C fades to the next over 0.3 s, B goes back to the bind pose, Space
pauses, and paused, the left and right arrows step back and on 1/30 s. The panel's Skeleton
draws a line from each joint to its parent joint and a cross at each, over the model, posed
as the tick has it (the drawn mesh is a part of a tick on). `--clip NAME` shows that clip first,
and `--clip-time SECONDS` holds it paused at that time: with `--shot`, a picture of one
moment of one clip (`--renderer cpu` for the CPU renderer's).

**`--shot OUT.ppm`** renders the model under the panel's first settings, once it is built and
the panel settled, and exits: for the notes and a gate.

**`--tileset`** (3D slice 3) writes a kit's Tiled tileset beside it and exits: `<stem>.png`,
a picture of each piece from above (map x to the right, map y down, as Tiled has them), 64
pixels a tile and 16 tiles a row, and `<stem>.tsj`, a tile a piece with its `model` (the
kit's file) and `node` (the piece's name), which is what the level cook reads. A piece is a
top-level node with something to draw; `--cell` is a tile's size in meters (2). It draws on
the CPU renderer at a pixel a pixel in a window of its own size, so the same kit gives the
same bytes anywhere. Commit both beside the kit, and make them again when a piece is added.

## Not yet

- **Point lights to drag**: they sit on a ring and turn; a gizmo to drag them waits for one.
- **Overdraw as a debug view**: it needs a pass of its own (additive, no depth test), where
  the debug views replace the shading in the passes there are.
- **The light's other choices** (a cubemap sky, the fog's other modes, the sun's color) are
  View3's but not on the panel.
- **Two viewers on one source** share a work tree and would fight over it.
- **A tuner for effects**: the panel shows an effect's counts, not its emitters' fields; editing
  an `.eok` here, as Effekseer's editor edits its file, may come.

## See also

`docs/PRDs/3D-Slice-2-PRD.md` ("The model viewer"), `modules/model3/README.md`,
`tools/goldberg/README.md`, `tools/blend-export.sh` (a `.blend` exported as goldberg exports it,
for content committed as `.glb`).
