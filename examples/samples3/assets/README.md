# glTF sample models

From Khronos's [glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets) at
commit `e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea`, the ones about materials (3D slice 2,
`docs/PRDs/3D-Slice-2-PRD.md`): what the model cook is tested on and the viewer and the
gallery draw. Each directory keeps its model's `LICENSE.md` and `metadata.json` as Khronos
publishes them; every model here is CC0-1.0 or CC-BY-4.0.

| Model | License |
| --- | --- |
| AlphaBlendModeTest, EmissiveStrengthTest, MetalRoughSpheres, NormalTangentMirrorTest, OrientationTest, TextureSettingsTest, UnlitTest | CC-BY-4.0 |
| NormalTangentTest, TextureCoordinateTest, TextureTransformTest | CC0-1.0 |
| SciFiHelmet (not kept here: `./fetch-scifihelmet.sh`, 29 MB, pinned by hash) | CC0-1.0 |

Left out: DamagedHelmet (part of it is CC-BY-NC-4.0, not for a repository under Apache 2.0)
and BoxTextured (its texture is a trademark its license excludes).

`Cellar` is not Khronos's: a small level saved whole as a glTF scene, made by its script
(`Cellar/make_cellar.py`; Apache 2.0, as the repository is), for 3D slice 3
(`docs/PRDs/3D-Slice-3-PRD.md`). A rule types it `level3.scene`, so goldberg's level cook
makes `Cellar.lok` beside `Cellar.mok`; the gallery's `level3` scene draws it, and
`cooked.sha256` holds both to Linux's bytes.

`Rig` is not Khronos's either: a skinned column on three joints with two clips, made by its
script (`Rig/make_rig.py`; Apache 2.0) for 3D slice 4 (`docs/PRDs/3D-Slice-4-PRD.md`). The
gallery's `skin3` scene draws it at three poses, and `cooked.sha256` holds its `.mok`.
