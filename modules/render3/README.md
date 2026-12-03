# render3

The 3D render interface: meshes, unlit materials, instances written by delta, the view and
the world target, drawn by each backend's 3D half between the sprite layers
(`docs/PRDs/3D-Slice-1-PRD.md`). Like `render` it knows nothing of ktables: `mesh3` turns
components into deltas, `camera3` makes the view.

For now it is the seam alone: linking the module puts each backend's 3D pass into the
program, and leaving it out keeps every byte of it out. The interface arrives in 3D slice 1's
milestone 2.

## How it works

The render core's frame (`korvid/render/core/frame.inl`) calls one hook per backend,
`rc_hook3`, at the points the 3D path works in: whether a 3D view draws and at which layer,
its rows among the uploads, its compute after the sprite sort, its own pass before the
sprites', and the composite before the world layer's buckets. The hook is null unless this
module's startup ran: it calls each bound backend's `r3_install`, defined in that backend's
`src/render3.cc` (`.mm` on Metal). Those sources compile alone, outside the backend's unity
file (the toolchains' `alone` profile), and nothing in the backend calls them, so a program
that does not link `render3` makes no reference to them and the linker leaves them out.
`docs/design/render3-seam.md` has the choice and its measurements.

## Using it

Add `"render3"` to a module's `deps`; the generated module list puts it after the backends,
and its startup installs the 3D pass.

## Quick reference

Header `korvid/render3/module.h`:

| name | kind | what |
|---|---|---|
| `render3_module` | record | the module; its startup installs the bound backends' 3D passes |
| `render3_backends()` | function | how many backends have theirs installed |

What the module registers with the engine: nothing but its startup.

## Behaviour worth knowing

- **A 2D program is unchanged.** With the hook null the frame records exactly what it did,
  and no 3D object is linked; `nm` on a 2D program finds no `r3_` symbol.
- **The hook is per backend, not per renderer.** Every renderer of a backend in the
  process has the 3D pass once the module is up.

## Not in this module

The `Mesh3` component and its extract (`mesh3`), the camera (`camera3`), debug drawing
(`debug3`), and anything that reads ktables.

## Seen in

`render3`'s tests, for now.

## See also

`modules/render/README.md`; `docs/design/renderer.md`, "The core and the backends";
`docs/design/render3-seam.md`.
