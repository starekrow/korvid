// Korvid collision3: the resolve. Every intent, in a fixed order, swept against the static
// world and the bodies as they stand and slid along what it meets; a character's steps,
// slopes and ground; pushes one deep; carriers and what rides them.
//
// Everything here is a cast and a move: a round body is cast along what is left of its
// delta (math's convex3_cast against each thing in the way: exact against triangles,
// boxes and round shapes, GJK against hulls), moved up to a skin's width short of what it
// met, and what is left of the delta turned along that surface. Nothing is pushed apart
// afterwards, so nothing here can leave a body deeper in something than it found it.
#include "collision3_internal.h"
#include "korvid/core/arena.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/map.h"
#include "korvid/core/profile.h"
#include "korvid/core/sort.h"
#include "korvid/scene/parent.h"
#include <string.h>

namespace kv {

namespace {

constexpr u32 kNoBody = 0xFFFFFFFFu;
// How far from a surface a body is left: 1 mm. A cast finds the surface to a tenth of that
// (k_cast3_tolerance); the rest is room for the next tick's cast to start outside it.
constexpr f32 kSkin = 1e-3f;
// A body turns along what it meets at most this many times a move.
constexpr u32 kMaxSlides = 4;

// A body as the resolve sees it: its shape now, in the world, and what it may do.
struct Body {
    Handle  h;
    KTable* table;
    u32     slot;
    convex3 shape;
    aabb3   box;
    point3  pos;        // its Transform3's position
    vec3    moved;      // this tick, by itself and by others
    u32     layer, mask;
    f32     pace;
    u8      kind, flags;
    bool    can_move;   // its ktable has Move3
    bool    round;      // a sphere or a capsule: what a cast can move
    bool    displaced;
    Handle  pushed, pushed_by;
    u32     next, prev; // the grid's list
    u64     cell;
};

// What a cast met.
struct Met {
    f32    t = 1.0f;
    vec3   normal;
    point3 point;
    u32    body = kNoBody;   // which body; kNoBody for the static world, or for nothing
    u32    surface = 0;
    bool   hit = false, world = false;
};

u64 cell_key(i32 cx, i32 cy, i32 cz) { return ((u64)((u32)cx & 0x1FFFFFu) << 42) | ((u64)((u32)cy & 0x1FFFFFu) << 21) | (u64)((u32)cz & 0x1FFFFFu); }

// The bodies in a grid of cubes, filed by the cell of their box's low corner. A body is no
// larger than a cell, so one that touches a region has its low corner within a cell of it.
struct Grid {
    Map<u64, u32> heads;
    f32           cell = 1.0f;

    i32  coord(f32 v) const { return (i32)kv::floor(v / cell); }
    void insert(Array<Body>& bs, u32 i) {
        Body& b = bs[i];
        b.cell = cell_key(coord(b.box.min.x), coord(b.box.min.y), coord(b.box.min.z));
        u32* head = heads.get_or_insert(b.cell, kNoBody);
        b.prev = kNoBody;
        b.next = *head;
        if (*head != kNoBody) bs[*head].prev = i;
        *head = i;
    }
    void remove(Array<Body>& bs, u32 i) {
        Body& b = bs[i];
        if (b.prev != kNoBody) bs[b.prev].next = b.next;
        else if (u32* head = heads.find(b.cell)) *head = b.next;
        if (b.next != kNoBody) bs[b.next].prev = b.prev;
        b.next = b.prev = kNoBody;
    }
    // fn(j) for every body that may touch `region`; all of them when it spans too many
    // cells to be worth walking. The order within the call is the lists', which follows the
    // order of the moves so far: the same on every run.
    template <class F>
    void each(Array<Body>& bs, const aabb3& region, F fn) {
        i32 x0 = coord(region.min.x) - 1, y0 = coord(region.min.y) - 1, z0 = coord(region.min.z) - 1;
        i32 x1 = coord(region.max.x), y1 = coord(region.max.y), z1 = coord(region.max.z);
        if ((i64)(x1 - x0 + 1) * (i64)(y1 - y0 + 1) * (i64)(z1 - z0 + 1) > 512) {
            for (u32 j = 0; j < bs.len; ++j) fn(j);
            return;
        }
        for (i32 cz = z0; cz <= z1; ++cz)
            for (i32 cy = y0; cy <= y1; ++cy)
                for (i32 cx = x0; cx <= x1; ++cx)
                    if (u32* head = heads.find(cell_key(cx, cy, cz)))
                        for (u32 j = *head; j != kNoBody; j = bs[j].next) fn(j);
    }
};

struct Resolve {
    Engine&          e;
    Collision3State& st;
    Array<Body>&     bs;
    Grid&            grid;
    Collision3Stats& stats;
};

// Body i moved along `delta` against the static world and every solid or kinematic body it
// meets but `skip`: the first thing in the way. Of two at one t, the static world, then the
// body that comes first in the resolve's order.
Met cast(Resolve& r, u32 i, vec3 delta, u32 skip) {
    ++r.stats.casts;
    const Body& me = r.bs[i];
    Met best;
    for (u32 w = 0; w < r.st.statics.len; ++w) {
        const Static3World& world = r.st.statics[w];
        if (!collision3_owner_alive(r.e, world.owner)) continue;
        Static3Hit h;
        if (!static3_cast(world.view, collision3_into(world, me.shape), collision3_into(world, delta), me.mask, &h) || (best.hit && h.t >= best.t)) continue;
        Hit3 out = collision3_out_of(world, h);
        best.hit = best.world = true;
        best.t = out.t; best.normal = out.normal; best.point = out.point; best.surface = out.surface;
    }
    vec3 slack{k_cast3_tolerance, k_cast3_tolerance, k_cast3_tolerance};
    aabb3 swept{pmin(me.box.min, me.box.min + delta) - slack, pmax(me.box.max, me.box.max + delta) + slack};
    r.grid.each(r.bs, swept, [&](u32 j) {
        if (j == i || j == skip) return;
        const Body& it = r.bs[j];
        if (!collision3_meets(me.layer, me.mask, it.layer, it.mask) || !aabb3_overlaps(swept, it.box)) return;
        Cast3 c;
        if (!convex3_cast(me.shape, delta, it.shape, &c)) return;
        if (best.hit && (c.t > best.t || (c.t == best.t && (best.world || best.body < j)))) return;
        best = Met{};
        best.hit = true;
        best.t = c.t; best.normal = c.normal; best.point = c.point; best.body = j;
    });
    return best;
}

// Body i moved by d: its shape, its box, its place in the grid.
void shift(Resolve& r, u32 i, vec3 d) {
    if (d == vec3{}) return;
    Body& b = r.bs[i];
    r.grid.remove(r.bs, i);
    b.pos += d;
    b.moved += d;
    b.shape = convex3_moved(b.shape, d);
    b.box = aabb3{b.box.min + d, b.box.max + d};
    r.grid.insert(r.bs, i);
}

// Body i along `delta` up to what a cast of it met: a skin's width short of the surface,
// measured across it. The cast stopped a tolerance short; the rest is backed off along the
// way it came, more at a glancing angle, never past where it started.
void advance(Resolve& r, u32 i, vec3 delta, const Met& m) {
    f32 len = length(delta);
    if (!(len > 0.0f)) return;
    vec3 dir = delta / len;
    f32 across = -dot(dir, m.normal);
    if (across < 0.1f) across = 0.1f;
    f32 go = len * m.t - (kSkin - k_cast3_tolerance) / across;
    if (go > 0.0f) shift(r, i, dir * go);
}

void contact(Resolve& r, const Met& m) {
#if KV_DEV
    if (r.st.draw == Draw3::Contacts && r.st.contacts.len < 4096) r.st.contacts.push(Contact3{m.point, m.normal});
#else
    KV_UNUSED(r);
    KV_UNUSED(m);
#endif
}

bool pushable(const Body& b) { return b.kind == (u8)Body3::Solid && (b.flags & Collider3Pushable) && b.can_move && b.round; }

// Collide and slide: body i along `delta`, turned along each surface it meets, at most
// kMaxSlides times. Two surfaces give the crease between them; a third stops it; and it
// never turns back against what was asked. `wall_cos` (a character's: the cosine of its
// slope limit, or -1) makes a slope steeper than that a wall to anything it would push
// upward. `first`, when given, is the first thing that stopped or turned it.
void slide(Resolve& r, u32 i, vec3 delta, f32 wall_cos, bool may_push, u32 skip, Met* first) {
    vec3 rest = delta;
    vec3 planes[2];
    u32 np = 0;
    u32 pushed = kNoBody;
    for (u32 turn = 0; turn < kMaxSlides; ++turn) {
        f32 len = length(rest);
        if (!(len > 1e-7f)) break;
        Met m = cast(r, i, rest, skip);
        if (!m.hit) { shift(r, i, rest); break; }
        // Sunk to its core in something: which way is out is not known, so it stays.
        if (m.normal == vec3{}) { if (first && !first->hit) *first = m; break; }
        // A pushable solid in the way, for a pusher: up to it, then it goes at its pace as far
        // as the mover would go into it, against everything but the mover, pushing nothing;
        // then the mover again with what it has left. Once a move.
        if (may_push && m.body != kNoBody && pushed == kNoBody && (r.bs[i].flags & Collider3Pusher) && pushable(r.bs[m.body])) {
            pushed = m.body;
            advance(r, i, rest, m);
            rest = rest * (1.0f - m.t);
            f32 into = -dot(rest, m.normal);
            if (into > 0.0f) {
                point3 before = r.bs[pushed].pos;
                slide(r, pushed, m.normal * (-into * r.bs[pushed].pace), -1.0f, false, i, nullptr);
                if (r.bs[pushed].pos != before) {
                    r.bs[pushed].displaced = true;
                    r.bs[pushed].pushed_by = r.bs[i].h;
                    r.bs[i].pushed = r.bs[pushed].h;
                    ++r.stats.pushes;
                }
            }
            continue;
        }
        ++r.stats.slides;
        advance(r, i, rest, m);
        rest = rest * (1.0f - m.t);
        vec3 n = m.normal;
        if (wall_cos >= 0.0f && n.y > 0.0f && n.y < wall_cos && (rest - n * dot(rest, n)).y > 0.0f) {
            // Too steep to stand on, and it would lift the body: a wall, for this.
            vec3 flat = normalize(vec3{n.x, 0.0f, n.z});
            if (flat != vec3{}) n = flat;
        }
        m.normal = n; // what it was turned along is what is reported
        if (first && !first->hit) *first = m;
        contact(r, m);
        vec3 next = rest - n * dot(rest, n);
        bool known = false, stop = false;
        for (u32 k = 0; k < np; ++k) known = known || dot(planes[k], n) > 0.9999f;
        if (!known && np == 2) break; // a third surface
        for (u32 k = 0; k < np && !stop; ++k) {
            if (dot(next, planes[k]) >= -1e-6f * len) continue;
            // Along this one it would go back into that one: the crease between them.
            vec3 crease = normalize(cross(planes[k], n));
            next = crease * dot(rest, crease);
            for (u32 q = 0; q < np; ++q) stop = stop || dot(next, planes[q]) < -1e-6f * len;
        }
        if (stop || dot(next, delta) <= 0.0f) break;
        if (!known) planes[np++] = n;
        rest = next;
    }
}

// What is straight under a point, within `reach`: the static world and the bodies body i
// meets, by a ray. The nearest; the static world at a tie.
Met ray_down(Resolve& r, u32 i, point3 from, f32 reach) {
    const Body& me = r.bs[i];
    ray3 ray{from, vec3{0.0f, -1.0f, 0.0f}};
    Met best;
    best.t = reach;
    for (u32 w = 0; w < r.st.statics.len; ++w) {
        const Static3World& world = r.st.statics[w];
        if (!collision3_owner_alive(r.e, world.owner)) continue;
        ray3 local = ray;
        if (world.placed) {
            local.origin = as_point(rotate(conjugate(world.rotation), ray.origin - world.position));
            local.dir = collision3_into(world, ray.dir);
        }
        Static3Hit h;
        if (!static3_ray(world.view, local, best.t, me.mask, &h) || (best.hit && h.t >= best.t)) continue;
        Hit3 out = collision3_out_of(world, h);
        best.hit = best.world = true;
        best.t = out.t; best.normal = out.normal; best.point = out.point; best.surface = out.surface;
    }
    aabb3 region{from - vec3{0.0f, reach, 0.0f}, from};
    r.grid.each(r.bs, region, [&](u32 j) {
        if (j == i) return;
        const Body& it = r.bs[j];
        if (!collision3_meets(me.layer, me.mask, it.layer, it.mask)) return;
        f32 t = 0.0f;
        vec3 n;
        if (!ray3_convex(ray, best.t, it.shape, &t, &n)) return;
        if (best.hit && (t > best.t || (t == best.t && (best.world || best.body < j)))) return;
        best = Met{};
        best.hit = true;
        best.t = t; best.normal = n; best.point = ray3_at(ray, t); best.body = j;
    });
    return best;
}

// Whether what a character came down on is ground it can stand on. Its normal says so when
// it is a face. On an edge (a step's lip, under the round of the capsule's foot) the normal
// is the edge's, tilted however far the foot is off it, and says nothing of the step: then
// the surface just past the edge is asked, by a ray down a centimeter in from it, and
// `floor` takes that surface's normal.
//
// An edge higher than `lip` is no step: a round foot would otherwise perch on the lip of a
// step too high for it and roll over.
bool standable(Resolve& r, u32 i, Met* floor, f32 wall_cos, f32 lip) {
    if (floor->normal.y >= wall_cos) return true;
    if (floor->normal.y <= 0.0f || floor->point.y > lip) return false;
    vec3 out = normalize(vec3{floor->normal.x, 0.0f, floor->normal.z});
    Met under = ray_down(r, i, floor->point - out * 0.01f + vec3{0.0f, 0.05f, 0.0f}, 0.1f);
    if (!under.hit || under.normal.y < wall_cos) return false;
    floor->normal = under.normal;
    return true;
}

// Where the body is, for a move that may be taken back.
struct Place { point3 pos; vec3 moved; };
Place place_of(const Body& b) { return Place{b.pos, b.moved}; }
void put_back(Resolve& r, u32 i, const Place& p) {
    shift(r, i, p.pos - r.bs[i].pos);
    r.bs[i].pos = p.pos; // exactly: the way there and back rounds
    r.bs[i].moved = p.moved;
}

struct Ground { Met met; bool on = false; };

// A character's move (Character3): a step up, the horizontal intent slid, and down again,
// kept if it ends on ground it can stand on; else the plain slide. Then what is under it.
void move_character(Resolve& r, u32 i, vec3 delta, const Character3& ch, Ground* ground, Met* first) {
    f32 wall_cos = cos(ch.slope_limit);
    bool was_grounded = ch.grounded != 0, rising = delta.y > 0.0f;
    vec3 across{delta.x, 0.0f, delta.z};
    if (was_grounded && !rising && ch.step_height > 0.0f && length_sq(across) > 0.0f) {
        Place start = place_of(r.bs[i]);
        f32 start_foot = r.bs[i].box.min.y;
        vec3 up{0.0f, ch.step_height, 0.0f};
        Met ceiling = cast(r, i, up, kNoBody);
        if (!ceiling.hit) shift(r, i, up);
        else if (ceiling.normal != vec3{}) advance(r, i, up, ceiling);
        f32 rose = r.bs[i].pos.y - start.pos.y;
        // Level, while it is raised: anything that would lift it further is a wall here, so
        // the round of its foot cannot roll it over a lip the step did not clear.
        Met wall;
        slide(r, i, across, 2.0f, false, kNoBody, &wall);
        f32 fall = -delta.y > ch.snap ? -delta.y : ch.snap;
        vec3 down{0.0f, -(rose + fall), 0.0f};
        Met floor = cast(r, i, down, kNoBody);
        // Stopped at something it could push: the plain move does the pushing.
        bool push = wall.hit && wall.body != kNoBody && (r.bs[i].flags & Collider3Pusher) && pushable(r.bs[wall.body]);
        if (floor.hit && !push && standable(r, i, &floor, wall_cos, start_foot + ch.step_height + kSkin)) {
            advance(r, i, down, floor);
            *first = wall;
            ground->met = floor;
            ground->on = true;
            return;
        }
        put_back(r, i, start);
    }
    slide(r, i, delta, wall_cos, true, kNoBody, first);
    if (rising) return; // a jump leaves the ground, whatever is near under it
    // What it stands on: anything within two skins; and the ground it was on, within the
    // snap, which it follows down.
    f32 reach = was_grounded && ch.snap > 2.0f * kSkin ? ch.snap : 2.0f * kSkin;
    vec3 down{0.0f, -reach, 0.0f};
    Met floor = cast(r, i, down, kNoBody);
    if (!floor.hit) return;
    Met landed = floor; // the cast's own normal is what the move backs off along
    if (!standable(r, i, &floor, wall_cos, KV_INF)) return; // on a lip it is on already, it stands
    if (was_grounded) advance(r, i, down, landed);
    ground->met = floor;
    ground->on = true;
}

int compare_ktables(const void* x, const void* y) { return strcmp((*(KTable* const*)x)->name, (*(KTable* const*)y)->name); }

bool round_shape(u8 shape) { return shape == (u8)Collider3Shape::Sphere || shape == (u8)Collider3Shape::Capsule; }

} // namespace

// Phase Sim, after every writer of a Move3, a Transform3 or a Collider3 of a body: every
// intent in order, then the columns.
void collision3_resolve(TickContext& ctx) {
    KV_ZONE("collision3.resolve");
    Collision3State& st = ctx.state_as<Collision3State>();
    Engine& e = *ctx.engine;
    st.contacts.clear();
    MemScope scope;
    // The ktables with bodies, by name, so the order of the moves is the same whatever
    // order the ktables registered in.
    Array<KTable*> tables = array_in<KTable*>(mem_scratch());
    for (KTableRows k : ctx.view<const Transform3, const Collider3>()) tables.push(k.ktable);
    if (tables.len > 1) kv::sort(tables.data, tables.len, sizeof(KTable*), compare_ktables);

    struct Mover { u32 body; vec3 intent; const Character3* character; };
    Array<Body> bs = array_in<Body>(mem_scratch());
    Array<Mover> movers = array_in<Mover>(mem_scratch());
    f32 largest = 0.5f;
    for (KTable* t : tables) {
        KTableRows k{&ctx, t};
        Span<const Transform3> xf = k.col<const Transform3>();
        Span<const Collider3> co = k.col<const Collider3>();
        bool can_move = t->has(ComponentType<Move3>::id);
        Span<const Move3> mv = can_move ? k.col<const Move3>() : Span<const Move3>();
        Span<Character3> chars = can_move && t->has(ComponentType<Character3>::id) ? k.col<Character3>() : Span<Character3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i) || co[i].body == (u8)Body3::Sensor) continue;
            Body b{};
            b.h = k.handle_at(i); b.table = t; b.slot = i;
            b.shape = collider3_shape(co[i], xf[i]);
            b.box = convex3_bounds(b.shape);
            b.pos = xf[i].position;
            b.layer = co[i].layer; b.mask = co[i].mask; b.pace = co[i].pace;
            b.kind = co[i].body; b.flags = co[i].flags; b.can_move = can_move;
            b.round = round_shape(co[i].shape);
            b.next = b.prev = kNoBody;
            if (b.kind == (u8)Body3::Kinematic && !b.round) {
                // Only round bodies move: a kinematic box stands as a solid, and says so once.
                if (!st.warned_kinematic) KV_ERROR("collision3", "ktable '%s': a kinematic box does not move (only a sphere or a capsule does); it stands as a solid", t->name);
                st.warned_kinematic = true;
                b.kind = (u8)Body3::Solid;
            }
            if ((b.flags & Collider3Pushable) && b.kind == (u8)Body3::Solid && !b.round && !st.warned_pushable) {
                KV_ERROR("collision3", "ktable '%s': a pushable box is not pushed (only a sphere or a capsule is)", t->name);
                st.warned_pushable = true;
            }
            vec3 size = b.box.max - b.box.min;
            if (size.x > largest) largest = size.x;
            if (size.y > largest) largest = size.y;
            if (size.z > largest) largest = size.z;
            if (can_move && b.kind == (u8)Body3::Kinematic) movers.push(Mover{bs.len, mv[i].delta, chars.len ? &chars[i] : nullptr});
            bs.push(b);
        }
    }
    Grid grid;
    grid.heads.init(mem_scratch());
    grid.cell = largest;
    for (u32 i = 0; i < bs.len; ++i) grid.insert(bs, i);

    Collision3Stats stats = st.stats; // the broadphase's counts stay as the last one left them
    stats.bodies = bs.len;
    stats.moves = stats.casts = stats.slides = stats.pushes = 0;
    Resolve r{e, st, bs, grid, stats};

    // What each mover met first and stands on, by its place in `movers`.
    Array<Met> firsts = array_in<Met>(mem_scratch());
    Array<Ground> grounds = array_in<Ground>(mem_scratch());
    Array<vec3> asked = array_in<vec3>(mem_scratch());
    firsts.resize_fill(movers.len, Met{});
    grounds.resize_fill(movers.len, Ground{});
    asked.resize_fill(movers.len, vec3{});
    auto move = [&](u32 m) {
        const Mover& mo = movers[m];
        asked[m] = mo.intent;
        if (mo.character) { move_character(r, mo.body, mo.intent, *mo.character, &grounds[m], &firsts[m]); ++stats.moves; return; }
        if (mo.intent == vec3{}) return;
        ++stats.moves;
        slide(r, mo.body, mo.intent, -1.0f, true, kNoBody, &firsts[m]);
    };

    // Carriers first: those that move by intent now, and all of them by where they are
    // against where the last tick left them, which is also how a solid its game moved by its
    // Transform3 carries. Then what stands on one (a character: its ground of last tick)
    // is moved by the carrier's move before its own. One deep.
    struct Carried { Handle h; vec3 delta; };
    Array<Carried> carriers = array_in<Carried>(mem_scratch());
    for (u32 m = 0; m < movers.len; ++m)
        if (bs[movers[m].body].flags & Collider3Carrier) move(m);
    for (u32 i = 0; i < bs.len; ++i) {
        if (!(bs[i].flags & Collider3Carrier)) continue;
        const Transform3* was = bs[i].table->prev<Transform3>(bs[i].h);
        vec3 d = was ? bs[i].pos - was->position : bs[i].moved;
        if (d != vec3{}) carriers.push(Carried{bs[i].h, d});
    }
    for (u32 m = 0; m < movers.len; ++m) {
        Mover& mo = movers[m];
        if (bs[mo.body].flags & Collider3Carrier) continue;
        vec3 carried{};
        if (mo.character && mo.character->grounded && !mo.character->ground.is_null())
            for (const Carried& c : carriers)
                if (c.h == mo.character->ground) { carried = c.delta; break; }
        if (carried != vec3{}) {
            // The carrier's move first, as a move of its own, so that going up with a lift is
            // not a jump and the character's own move starts from where the lift put it.
            slide(r, mo.body, carried, -1.0f, false, kNoBody, nullptr);
            bs[mo.body].displaced = true;
        }
        move(m);
        asked[m] += carried;
    }

    // Back into the columns: positions, a child's Local3 by the same delta, the results, and
    // each character's ground.
    for (u32 m = 0; m < movers.len; ++m) {
        if (!movers[m].character) continue;
        Character3& ch = *(Character3*)movers[m].character;
        const Ground& g = grounds[m];
        ch.grounded = g.on;
        ch.ground_normal = g.on ? g.met.normal : vec3{};
        ch.ground = g.on && g.met.body != kNoBody ? bs[g.met.body].h : Handle{};
        ch.ground_surface = g.on ? g.met.surface : 0;
        ch.ground_world = g.on && g.met.world;
    }
    u32 bi = 0, mi = 0;
    for (KTable* t : tables) {
        if (!t->has(ComponentType<Move3>::id)) { while (bi < bs.len && bs[bi].table == t) ++bi; continue; }
        KTableRows k{&ctx, t};
        Span<Transform3> xf = k.col<Transform3>();
        bool child = t->has(ComponentType<Local3>::id) && t->has(ComponentType<Parent>::id);
        Span<Local3> loc = child ? k.col<Local3>() : Span<Local3>();
        Span<MoveResult3> res = t->has(ComponentType<MoveResult3>::id) ? k.col<MoveResult3>() : Span<MoveResult3>();
        for (u32 i = 0; i < res.len; ++i)
            if (k.alive(i)) res[i] = MoveResult3{};
        for (; bi < bs.len && bs[bi].table == t; ++bi) {
            const Body& b = bs[bi];
            if (b.moved != vec3{}) {
                xf[b.slot].position = b.pos;
                if (child) loc[b.slot].position = loc[b.slot].position + b.moved;
            }
            // The movers are in the bodies' order, so this body's is the next one, if it has one.
            const Met* first = nullptr;
            vec3 want{};
            if (mi < movers.len && movers[mi].body == bi) { first = &firsts[mi]; want = asked[mi]; ++mi; }
            if (!res.len) continue;
            MoveResult3& out = res[b.slot];
            out.asked = want;
            out.moved = b.moved;
            out.pushed = b.pushed;
            out.pushed_by = b.pushed_by;
            out.displaced = b.displaced;
            if (first && first->hit) {
                out.hit = 1;
                out.world = first->world;
                out.normal = first->normal;
                out.surface = first->surface;
                out.blocker = first->body != kNoBody ? bs[first->body].h : Handle{};
            }
        }
    }
    st.stats = stats;
}

// Phase PostSim: an intent lasts one tick.
void collision3_clear(TickContext& ctx) {
    for (KTableRows k : ctx.view<Move3>()) {
        Span<Move3> mv = k.col<Move3>();
        for (u32 i = 0; i < mv.len; ++i) mv[i] = Move3{};
    }
}

} // namespace kv
