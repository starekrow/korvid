#!/usr/bin/env python3
# Makes warren's first map, hall.tmj, as Tiled would save it (3D slice 3): open it in Tiled
# and it is a map like any other, and from then on Tiled is how it is changed. Kept so the
# map can be made again from nothing when the kit's pieces change order.
#   python3 make_maps.py
#
# A hall ten cells by eight (a cell is 2 m), walled round, with a doorway in its north wall,
# two pillars, two crates, and in its north-east corner a dais 1 m up, reached by stairs and
# by a ramp.
# The tiles are the kit's pieces by name (../kit/kit.tsj, from viewer3 --tileset); a wall
# piece has its wall on its north edge, and Tiled's rotations put it on the others.
import json, os

here = os.path.dirname(os.path.abspath(__file__))
kit = json.load(open(os.path.join(here, "..", "kit", "kit.tsj")))
TILE = kit["tilewidth"]
gid = {}
for t in kit["tiles"]:
    props = {p["name"]: p["value"] for p in t["properties"]}
    gid[props["node"]] = t["id"] + 1

H, V, D = 0x80000000, 0x40000000, 0x20000000
CW90, CW180, CW270 = H | D, H | V, V | D  # quarter turns clockwise, as Tiled's rotate does

W, HT = 10, 8
ground = [[gid["floor"]] * W for _ in range(HT)]
for x in range(1, W - 1):
    ground[0][x] = gid["wall"]
    ground[HT - 1][x] = gid["wall"] | CW180
for z in range(1, HT - 1):
    ground[z][0] = gid["wall"] | CW270
    ground[z][W - 1] = gid["wall"] | CW90
ground[0][0] = gid["corner"]
ground[0][W - 1] = gid["corner"] | CW90
ground[HT - 1][W - 1] = gid["corner"] | CW180
ground[HT - 1][0] = gid["corner"] | CW270
ground[0][4] = gid["door"]
for z in (1, 2):
    for x in (6, 7, 8):
        ground[z][x] = gid["dais"]
ground[3][7] = gid["stairs"]
ground[3][8] = gid["ramp"]
ground[3][2] = gid["pillar"]
ground[5][4] = gid["pillar"]

upper = [[0] * W for _ in range(HT)]
upper[1][6] = gid["pillar"]  # on the dais: its own floor is the dais's top


def tile_layer(i, name, cells, props=None):
    layer = {"id": i, "name": name, "type": "tilelayer", "x": 0, "y": 0, "width": W, "height": HT, "opacity": 1, "visible": True,
             "data": [g for row in cells for g in row]}
    if props:
        layer["properties"] = props
    return layer


def at(cx, cz):
    """The middle of a cell, in Tiled's pixels."""
    return (cx + 0.5) * TILE, (cz + 0.5) * TILE


objects = []


def obj(name, cls, x, y, w=0, h=0, props=None):
    o = {"id": len(objects) + 1, "name": name, "type": cls, "x": x, "y": y, "width": w, "height": h, "rotation": 0, "visible": True}
    if not w and not h:
        o["point"] = True
    if props:
        o["properties"] = props
    objects.append(o)


def torch(cx, cz):
    x, y = at(cx, cz)
    obj("", "light", x, y, props=[
        {"name": "candela", "type": "float", "value": 60},
        {"name": "color", "type": "color", "value": "#ffffb070"},
        {"name": "range", "type": "float", "value": 9},
        {"name": "y", "type": "float", "value": 2.0}])


obj("start", "spawn", *at(2, 5))
obj("exit", "trigger", 4 * TILE, 1 * TILE, TILE, TILE, props=[
    {"name": "height", "type": "float", "value": 2.2},
    {"name": "to", "type": "string", "value": "hall"}])
# Two crates the game makes solid and lets the player pick: boxes of class "prop".
obj("crate_a", "prop", 3.25 * TILE, 6.25 * TILE, TILE * 0.5, TILE * 0.5, props=[{"name": "height", "type": "float", "value": 1.0}])
obj("crate_b", "prop", 5.2 * TILE, 1.3 * TILE, TILE * 0.4, TILE * 0.4, props=[{"name": "height", "type": "float", "value": 0.8}])
torch(1, 1)
torch(4, 3)
torch(8, 5)
torch(7, 1.5)
torch(2, 6)

doc = {
    "type": "map", "version": "1.10", "tiledversion": "1.10.2", "orientation": "orthogonal", "renderorder": "right-down",
    "infinite": False, "compressionlevel": -1,
    "width": W, "height": HT, "tilewidth": TILE, "tileheight": TILE,
    "nextlayerid": 4, "nextobjectid": len(objects) + 1,
    "properties": [{"name": "cell", "type": "float", "value": 2}],
    "tilesets": [{"firstgid": 1, "source": "../kit/kit.tsj"}],
    "layers": [
        tile_layer(1, "ground", ground),
        tile_layer(2, "upper", upper, [{"name": "y", "type": "float", "value": 1}]),
        {"id": 3, "name": "things", "type": "objectgroup", "draworder": "topdown", "x": 0, "y": 0, "opacity": 1, "visible": True, "objects": objects},
    ],
}
with open(os.path.join(here, "hall.tmj"), "w", newline="\n") as f:
    json.dump(doc, f, indent=1)
    f.write("\n")
