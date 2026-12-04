#!/usr/bin/env python3
# Makes warren's two Tiled maps, hall.tmj and deep.tmj, as Tiled would save them (3D slice
# 3): open one in Tiled and it is a map like any other, and from then on Tiled is how it is
# changed. Kept so the maps can be made again from nothing when the kit's pieces change
# order. The third map, crypt.glb, is a scene saved from Blender (make_crypt.py).
#   python3 make_maps.py
#
# The hall: ten cells by eight (a cell is 2 m), walled round, with a doorway in its north
# wall, two pillars, two crates, and in its north-east corner a dais 1 m up, reached by
# stairs and by a ramp. Its doorway leads to the deep.
#
# The deep: eight cells by ten, with a doorway in its south wall back to the hall and one in
# its west wall to the crypt. Along its north wall a gallery 2 m up, reached by two flights
# of stairs, and by a lift (an entity of class "lift": the game moves it) in a shaft beside
# it; in its south-east corner a room of crates.
#
# The tiles are the kit's pieces by name (../kit/kit.tsj, from viewer3 --tileset); a wall
# piece has its wall on its north edge, and Tiled's rotations put it on the others. A
# trigger (class "trigger") is a door to another map: `to` names the level, `entry` the
# spawn point there.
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


def walled(w, ht):
    """A floor w cells by ht, walled round."""
    g = [[gid["floor"]] * w for _ in range(ht)]
    for x in range(1, w - 1):
        g[0][x] = gid["wall"]
        g[ht - 1][x] = gid["wall"] | CW180
    for z in range(1, ht - 1):
        g[z][0] = gid["wall"] | CW270
        g[z][w - 1] = gid["wall"] | CW90
    g[0][0] = gid["corner"]
    g[0][w - 1] = gid["corner"] | CW90
    g[ht - 1][w - 1] = gid["corner"] | CW180
    g[ht - 1][0] = gid["corner"] | CW270
    return g


def tile_layer(i, name, cells, props=None):
    layer = {"id": i, "name": name, "type": "tilelayer", "x": 0, "y": 0, "width": len(cells[0]), "height": len(cells), "opacity": 1, "visible": True,
             "data": [g for row in cells for g in row]}
    if props:
        layer["properties"] = props
    return layer


def object_layer(i, name, objects, props=None):
    layer = {"id": i, "name": name, "type": "objectgroup", "draworder": "topdown", "x": 0, "y": 0, "opacity": 1, "visible": True, "objects": objects}
    if props:
        layer["properties"] = props
    return layer


def at(cx, cz):
    """The middle of a cell, in Tiled's pixels."""
    return (cx + 0.5) * TILE, (cz + 0.5) * TILE


class Objects:
    """A map's objects, numbered as Tiled numbers them: across all its object layers."""

    def __init__(self):
        self.count = 0

    def obj(self, into, name, cls, x, y, w=0, h=0, props=None):
        self.count += 1
        o = {"id": self.count, "name": name, "type": cls, "x": x, "y": y, "width": w, "height": h, "rotation": 0, "visible": True}
        if not w and not h:
            o["point"] = True
        if props:
            o["properties"] = props
        into.append(o)

    def torch(self, into, cx, cz, y=2.0):
        self.obj(into, "", "light", *at(cx, cz), props=[
            {"name": "candela", "type": "float", "value": 60},
            {"name": "color", "type": "color", "value": "#ffffb070"},
            {"name": "range", "type": "float", "value": 9},
            {"name": "y", "type": "float", "value": y}])

    def door(self, into, name, cx, cz, to, entry):
        """A trigger filling the cell (cx, cz): walked into, it is the way to `to`."""
        self.obj(into, name, "trigger", cx * TILE, cz * TILE, TILE, TILE, props=[
            {"name": "entry", "type": "string", "value": entry},
            {"name": "height", "type": "float", "value": 2.2},
            {"name": "to", "type": "string", "value": to}])

    def crate(self, into, name, cx, cz, side, height):
        """A crate of class "prop": a box the game makes solid and lets the player pick."""
        self.obj(into, name, "prop", cx * TILE, cz * TILE, TILE * side, TILE * side, props=[{"name": "height", "type": "float", "value": height}])


def write(name, w, ht, layers, next_layer, next_object):
    doc = {
        "type": "map", "version": "1.10", "tiledversion": "1.10.2", "orientation": "orthogonal", "renderorder": "right-down",
        "infinite": False, "compressionlevel": -1,
        "width": w, "height": ht, "tilewidth": TILE, "tileheight": TILE,
        "nextlayerid": next_layer, "nextobjectid": next_object,
        "properties": [{"name": "cell", "type": "float", "value": 2}],
        "tilesets": [{"firstgid": 1, "source": "../kit/kit.tsj"}],
        "layers": layers,
    }
    with open(os.path.join(here, name), "w", newline="\n") as f:
        json.dump(doc, f, indent=1)
        f.write("\n")


# ---- the hall ------------------------------------------------------------------------------
W, HT = 10, 8
ground = walled(W, HT)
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

o, things = Objects(), []
o.obj(things, "start", "spawn", *at(2, 5))
o.door(things, "to_deep", 4, 1, "deep", "from_hall")
o.crate(things, "crate_a", 3.25, 6.25, 0.5, 1.0)
o.crate(things, "crate_b", 5.2, 1.3, 0.4, 0.8)
o.torch(things, 1, 1)
o.torch(things, 4, 3)
o.torch(things, 8, 5)
o.torch(things, 7, 1.5)
o.torch(things, 2, 6)
o.obj(things, "from_deep", "spawn", *at(4, 2))  # back from the deep, just inside the doorway

write("hall.tmj", W, HT, [
    tile_layer(1, "ground", ground),
    tile_layer(2, "upper", upper, [{"name": "y", "type": "float", "value": 1}]),
    object_layer(3, "things", things),
], 4, o.count + 1)

# ---- the deep ------------------------------------------------------------------------------
W, HT = 8, 10
ground = walled(W, HT)
ground[HT - 1][3] = gid["door"] | CW180  # south, to the hall
ground[7][0] = gid["door"] | CW270       # west, to the crypt
upper = [[0] * W for _ in range(HT)]
# The gallery: rows 1 and 2, cells 1 to 4, a dais on a dais, its top 2 m up.
for z in (1, 2):
    for x in (1, 2, 3, 4):
        ground[z][x] = gid["dais"]
        upper[z][x] = gid["dais"]
# Two flights up to it from the south: stairs to a landing 1 m up, and stairs on the landing.
ground[4][2] = gid["stairs"]
ground[3][2] = gid["dais"]
upper[3][2] = gid["stairs"]
# The lift's shaft, beside the gallery: no floor; the lift is the floor.
ground[3][4] = 0
ground[5][6] = gid["pillar"]

o, things, gallery = Objects(), [], []
o.obj(things, "from_hall", "spawn", *at(3, 7))
o.door(things, "to_hall", 3, 8, "hall", "from_deep")
o.obj(things, "from_crypt", "spawn", *at(2, 7))
o.door(things, "to_crypt", 1, 7, "crypt", "from_deep")
# The lift: a block that fills its shaft, `height` tall when it is up (its top the
# gallery's), and sunk that far when it is down (its top the floor's).
o.obj(things, "lift", "lift", 4 * TILE, 3 * TILE, TILE, TILE, props=[
    {"name": "height", "type": "float", "value": 2.0},
    {"name": "rest", "type": "float", "value": 3.0},
    {"name": "travel", "type": "float", "value": 2.0}])
o.crate(things, "crate_d", 5.2, 6.3, 0.5, 1.0)
o.crate(things, "crate_e", 6.3, 7.3, 0.45, 0.9)
o.crate(things, "crate_f", 4.6, 8.2, 0.4, 0.7)
o.torch(things, 1, 5)
o.torch(things, 6, 3)
o.torch(things, 5, 8)
o.torch(gallery, 1.5, 1.5, 1.5)
o.crate(gallery, "crate_c", 3.3, 1.3, 0.4, 0.8)

write("deep.tmj", W, HT, [
    tile_layer(1, "ground", ground),
    tile_layer(2, "upper", upper, [{"name": "y", "type": "float", "value": 1}]),
    object_layer(3, "things", things),
    object_layer(4, "gallery", gallery, [{"name": "y", "type": "float", "value": 2}]),
], 5, o.count + 1)
