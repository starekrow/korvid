// nav3 (korvid/nav3/nav3.h): a .nok as an asset, Detour's mesh and query over it, and the
// queries a game asks.
#include "korvid/nav3/module.h"
#include "korvid/nav3/nav3.h"
#include "korvid/asset/blob.h"
#include "korvid/asset/scope.h"
#include "korvid/core/cli.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/pool.h"
#include "korvid/core/profile.h"
#include "korvid/debug3/debug3.h"
#include "korvid/detour/detour.h"
#include <string.h>

namespace kv {

namespace {

constexpr int kMaxPolys = 256;  // a path's polygons, and so its corners
constexpr int kNodes    = 2048; // the query's search pool: polygons a search may open

struct Nav3Record {
    Nav3Asset        pub;       // first: what nav3_asset hands out
    PathBuf          path;
    AssetError       error = AssetError::None;
    u32              refs = 0;
    Handle           blob;      // the .nok, held
    u8*              bytes = nullptr; // its bytes, 16-aligned: Detour reads its tile in place, and writes its links there
    usize            size = 0;
    dtNavMesh*       mesh = nullptr;
    dtNavMeshQuery*  query = nullptr;
    u32              seen = 0;  // the blob's generation it was made from, plus one
    bool             told = false;
};

enum class NavDraw : u8 { Off, Mesh, Path };

// The resource a system declares its write on to ask: there is one query object a mesh.
struct Nav3Query { u32 asked = 0; };

struct Nav3State {
    Pool<Nav3Record> navs;
    AssetPathIndex   by_path;
    Allocator*       general = nullptr;
    u16              kind = 0;
    Nav3Query        query;
    NavDraw          draw = NavDraw::Off;
    Array<point3>    last_path; // dev builds, while it is drawn: the last path asked, its start first
};

Nav3State* state(Engine& e) { return engine_module_state_as<Nav3State>(e, "nav3"); }

void* rec_resolve(kv_handle h, void* ctx) { return ((Nav3State*)ctx)->navs.get(Handle{h}); }
const char* rec_path_of(void* ctx, Handle h) { Nav3Record* m = ((Nav3State*)ctx)->navs.get(h); return m ? m->path.c_str() : nullptr; }
const char* rec_name_of(kv_handle h, void* ctx) { return rec_path_of(ctx, Handle{h}); }
kv_handle rec_find_name(const char* name, void* ctx) {
    LocalPath k;
    return ((Nav3State*)ctx)->by_path.find(asset_path_key(name, k), rec_path_of, ctx).bits;
}
int rec_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    Nav3Record* m = ((Nav3State*)ctx)->navs.get(Handle{h});
    if (!m) return format(out, cap, "stale");
    return format(out, cap, "'%s' %s, %u polygons, generation %u", m->path.c_str(),
                  m->pub.state == AssetState::Ready ? "ready" : m->pub.state == AssetState::Failed ? "failed" : "pending", m->pub.header.polygons, m->pub.generation);
}
u32* rec_refs(void* user, Handle h) { Nav3Record* m = ((Nav3State*)user)->navs.get(h); return m ? &m->refs : nullptr; }
AssetState rec_state(void* user, Handle h) { Nav3Record* m = ((Nav3State*)user)->navs.get(h); return m ? m->pub.state : AssetState::Failed; }
const char* rec_path(void* user, Handle h) { Nav3Record* m = ((Nav3State*)user)->navs.get(h); return m ? m->path.c_str() : ""; }

void drop_mesh(Nav3State& s, Nav3Record& m) {
    dtFreeNavMeshQuery(m.query);
    dtFreeNavMesh(m.mesh);
    m.query = nullptr;
    m.mesh = nullptr;
    if (m.bytes) free_in(s.general, m.bytes, m.size + 16);
    m.bytes = nullptr;
}

void rec_retire(Engine& e, void* user, Handle h) {
    Nav3State& s = *(Nav3State*)user;
    Nav3Record* m = s.navs.get(h);
    if (!m) return;
    drop_mesh(s, *m);
    asset_unref(e, m->blob);
    s.by_path.remove(m->path.c_str(), h);
    m->path.free();
    s.navs.destroy(h);
}

void fail(Engine& e, Handle h, Nav3Record& m, AssetError err, const char* why) {
    m.error = err;
    if (m.pub.state != AssetState::Ready) m.pub.state = AssetState::Failed; // a mesh that was made stays as it was
    if (m.told) return;
    m.told = true;
    KV_WARN("nav3", "navmesh '%s': %s%s%s", m.path.c_str(), asset_error_name(err), why ? ": " : "", why ? why : "");
    if (m.pub.state == AssetState::Failed) e.events.emit(AssetFailed{h, err});
}

// The .nok in (or in again): Detour's mesh and a query over it, made from a copy of its bytes.
void advance(Engine& e, Nav3State& s, Handle h, Nav3Record& m) {
    const BlobAsset* b = asset_blob(e, m.blob);
    if (!b || b->state == AssetState::Pending) return;
    if (b->state == AssetState::Failed) { fail(e, h, m, b->error, "the file"); return; }
    u32 seen = b->generation + 1;
    if (seen == m.seen) return;
    m.seen = seen;
    u8* bytes = (u8*)alloc_in(s.general, b->size + 16, 16);
    if (!bytes) { fail(e, h, m, AssetError::Read, "no memory for a copy of its bytes"); return; }
    memcpy(bytes, b->data, b->size);
    NokView v;
    const char* why = nullptr;
    dtNavMesh* mesh = nullptr;
    dtNavMeshQuery* query = nullptr;
    bool ok = nok_read(bytes, b->size, &v, &why);
    if (ok) {
        why = "Detour refuses its tile";
        mesh = dtAllocNavMesh();
        query = dtAllocNavMeshQuery();
        // Flags 0: the bytes stay ours to free.
        ok = mesh && query && dtStatusSucceed(mesh->init(bytes + v.header.tile_offset, (int)v.tile_size, 0)) && dtStatusSucceed(query->init(mesh, kNodes));
    }
    if (!ok) {
        dtFreeNavMeshQuery(query);
        dtFreeNavMesh(mesh);
        free_in(s.general, bytes, b->size + 16);
        fail(e, h, m, AssetError::Parse, why);
        return;
    }
    bool again = m.pub.state == AssetState::Ready;
    drop_mesh(s, m);
    m.bytes = bytes;
    m.size = b->size;
    m.mesh = mesh;
    m.query = query;
    m.pub.header = v.header;
    m.pub.state = AssetState::Ready;
    m.told = false;
    if (again) {
        ++m.pub.generation;
        KV_INFO("nav3", "navmesh '%s' read again (generation %u): %u polygons", m.path.c_str(), m.pub.generation, v.header.polygons);
        e.events.emit(AssetReloaded{h});
    } else {
        KV_INFO("nav3", "navmesh '%s' ready: %u polygons, %u vertices, %u KB", m.path.c_str(), v.header.polygons, v.header.vertices, (u32)(b->size / 1024));
        e.events.emit(AssetReady{h});
    }
}

// Phase Frame, main thread.
void nav3_load_system(TickContext& ctx) {
    KV_ZONE("nav3.load");
    Nav3State& s = ctx.state_as<Nav3State>();
    for (u32 i = 0; i < s.navs.len; ++i)
        if (s.navs.is_alive(i)) advance(*ctx.engine, s, s.navs.handle_at(i), s.navs.items[i]);
}

// The record of a mesh that is ready, for a system that declared it asks.
Nav3Record* asking(TickContext& ctx, Handle nav) {
    Nav3Query* q = ctx.resource<Nav3Query>("nav3.query"); // the declaration is the lock
    Nav3State* s = state(*ctx.engine);
    Nav3Record* m = q && s ? s->navs.get(nav) : nullptr;
    if (!m || m->pub.state != AssetState::Ready || !m->query) return nullptr;
    ++q->asked;
    return m;
}

// The polygon under or nearest a point, and the point on it.
bool poly_at(Nav3Record& m, point3 p, f32 across, f32 updown, dtPolyRef* ref, point3* on) {
    const f32 center[3] = {p.x, p.y, p.z}, half[3] = {across, updown, across};
    dtQueryFilter filter;
    f32 nearest[3] = {p.x, p.y, p.z};
    *ref = 0;
    if (dtStatusFailed(m.query->findNearestPoly(center, half, &filter, ref, nearest)) || !*ref) return false;
    *on = point3{nearest[0], nearest[1], nearest[2]};
    return true;
}

#if KV_DEV
// Phase PostSim: the mesh's polygons' edges, or the last path asked.
void nav3_draw(TickContext& ctx) {
    Nav3State& s = ctx.state_as<Nav3State>();
    if (s.draw == NavDraw::Off) return;
    vec3 lift{0.0f, 0.05f, 0.0f}; // off the floor it lies on
    if (s.draw == NavDraw::Path) {
        Debug3Style st = debug3_style(color_rgba(0.3f, 1.0f, 0.5f), 3.0f, Depth3::OnTop);
        for (u32 i = 0; i + 1 < s.last_path.len; ++i) debug3_line(ctx, s.last_path[i] + lift, s.last_path[i + 1] + lift, st);
        for (u32 i = 1; i < s.last_path.len; ++i) debug3_sphere(ctx, s.last_path[i] + lift, 0.08f, st);
        return;
    }
    Debug3Style st = debug3_style(color_rgba(0.3f, 0.75f, 1.0f, 0.9f), 1.5f);
    for (u32 n = 0; n < s.navs.len; ++n) {
        if (!s.navs.is_alive(n) || !s.navs.items[n].mesh) continue;
        const dtNavMesh* mesh = s.navs.items[n].mesh;
        for (int t = 0; t < mesh->getMaxTiles(); ++t) {
            const dtMeshTile* tile = mesh->getTile(t);
            if (!tile || !tile->header) continue;
            for (int p = 0; p < tile->header->polyCount; ++p) {
                const dtPoly& poly = tile->polys[p];
                for (u32 k = 0; k < poly.vertCount; ++k) {
                    const f32* a = &tile->verts[poly.verts[k] * 3];
                    const f32* b = &tile->verts[poly.verts[(k + 1) % poly.vertCount] * 3];
                    debug3_line(ctx, point3{a[0], a[1], a[2]} + lift, point3{b[0], b[1], b[2]} + lift, st);
                }
            }
        }
    }
}

void nav3_draw_command(CliContext& ctx, Span<const char* const> args) {
    Nav3State* s = state(*ctx.engine);
    if (!s) { ctx.fail("nav3 is not up"); return; }
    const char* what = args.len ? args[0] : "mesh";
    if (!strcmp(what, "mesh")) s->draw = NavDraw::Mesh;
    else if (!strcmp(what, "path")) s->draw = NavDraw::Path;
    else if (!strcmp(what, "off")) s->draw = NavDraw::Off;
    else { ctx.fail("nav3 draw [mesh|path|off]"); return; }
    ctx.print("nav3: drawing %s", what);
}

constinit const CliCommandDesc k_commands[] = {
    {.name = "nav3 draw", .help = "[mesh|path|off]: draw the navmesh's polygons, or the last path asked", .fn = nav3_draw_command},
};
#endif

bool nav3_startup(Engine& e, ModuleInstance& self) {
    Nav3State* s = arena_push<Nav3State>(self.arena);
    if (!s) return false;
    detour_use_engine_memory();
    s->general = &self.general;
    s->last_path.alloc = &self.general;
    s->by_path.init(&self.general);
    kv_handle_kind_desc desc{};
    desc.name = "nav3.mesh"; desc.type_key = type_key<Nav3Record>(); desc.ctx = s;
    desc.resolve = rec_resolve; desc.describe = rec_describe; desc.flags = KV_HANDLE_GENERATIONAL;
    desc.name_of = rec_name_of; desc.find_name = rec_find_name;
    s->kind = handle_kind_register(desc);
    if (!s->kind) return false;
    s->navs.use_kind(s->kind);
    if (!s->navs.init(64, self.general.tag)) return false;
    AssetKindDesc k;
    k.kind = s->kind; k.refs = rec_refs; k.state = rec_state; k.path = rec_path; k.retire = rec_retire; k.user = s;
    if (!asset_kind_register(e, k)) return false;
    self.set_state(s);
    return engine_publish(e, self, ".query", &s->query);
}

void nav3_shutdown(Engine& e, ModuleInstance& self) {
    Nav3State* s = self.state_as<Nav3State>();
    if (!s) return;
    asset_kind_unregister(e, s->kind);
    for (u32 i = 0; i < s->navs.len; ++i) {
        if (!s->navs.is_alive(i)) continue;
        drop_mesh(*s, s->navs.items[i]);
        asset_unref(e, s->navs.items[i].blob);
        s->navs.items[i].path.free();
    }
    kv_handle_kind_unregister(s->kind);
    s->last_path.free();
    s->by_path.free();
    s->navs.free();
}

constinit const ResourceDesc k_resources[] = {{".meshes"}, {".query"}};
constinit const SystemDesc   k_systems[]   = {
    {.name = ".load", .phase = Phase::Frame, .fn = nav3_load_system, .writes = ".meshes", .main_thread = true, .runs = RunWhen::Always},
#if KV_DEV
    {.name = ".draw", .phase = Phase::PostSim, .fn = nav3_draw, .reads = ".query", .appends = "debug3.shapes"},
#endif
};

} // namespace

KV_MODULE_DEFINE(nav3_module) = {
    .name      = "nav3",
    .resources = k_resources,
    .systems   = k_systems,
#if KV_DEV
    .commands  = k_commands,
#endif
    .startup   = nav3_startup,
    .shutdown  = nav3_shutdown,
    .memory    = {.reserve = 16 * 1024},
};

Handle nav3_load(Engine& e, const char* path, Handle scope) {
    Nav3State* s = state(e);
    if (!s || !path) { KV_ERROR("nav3", "cannot load navmesh '%s': nav3 is not up", path ? path : "?"); return Handle{}; }
    LocalPath key_;
    path = asset_path_key(path, key_);
    Handle h = s->by_path.find(path, rec_path_of, s);
    if (h.is_null()) {
        Nav3Record m{};
        m.path.set(path, s->general);
        h = s->navs.create(m);
        if (h.is_null()) { m.path.free(); return h; }
        s->by_path.add(path, h);
        Nav3Record* rec = s->navs.get(h);
        rec->blob = asset_load_blob(e, path, Handle{});
        asset_ref(e, rec->blob);
    }
    return asset_hold(e, scope, h);
}

const Nav3Asset* nav3_asset(Engine& e, Handle nav) {
    Nav3State* s = state(e);
    Nav3Record* m = s ? s->navs.get(nav) : nullptr;
    return m ? &m->pub : nullptr;
}

bool nav3_nearest(TickContext& ctx, Handle nav, point3 p, f32 reach, point3* out) {
    Nav3Record* m = asking(ctx, nav);
    dtPolyRef ref = 0;
    return m && poly_at(*m, p, reach, reach * 2.0f, &ref, out);
}

u32 nav3_path(TickContext& ctx, Handle nav, point3 from, point3 to, Array<point3>& out, bool* reached) {
    if (reached) *reached = false;
    Nav3Record* m = asking(ctx, nav);
    if (!m) return 0;
    dtPolyRef start = 0, end = 0;
    point3 a, b;
    if (!poly_at(*m, from, 2.0f, 4.0f, &start, &a) || !poly_at(*m, to, 2.0f, 4.0f, &end, &b)) return 0;
    dtQueryFilter filter;
    dtPolyRef polys[kMaxPolys];
    int npolys = 0;
    const f32 sa[3] = {a.x, a.y, a.z}, sb[3] = {b.x, b.y, b.z};
    if (dtStatusFailed(m->query->findPath(start, end, sa, sb, &filter, polys, &npolys, kMaxPolys)) || npolys <= 0) return 0;
    // Short of the end (no way, or a way longer than the buffer): to the point of the last
    // polygon reached that is nearest it.
    f32 last[3] = {b.x, b.y, b.z};
    bool whole = polys[npolys - 1] == end;
    if (!whole) m->query->closestPointOnPoly(polys[npolys - 1], sb, last, nullptr);
    f32 corners[kMaxPolys * 3];
    unsigned char flags[kMaxPolys];
    dtPolyRef refs[kMaxPolys];
    int ncorners = 0;
    if (dtStatusFailed(m->query->findStraightPath(sa, last, polys, npolys, corners, flags, refs, &ncorners, kMaxPolys, 0)) || ncorners <= 0) return 0;
    u32 n = 0;
    for (int i = 1; i < ncorners; ++i, ++n) out.push(point3{corners[i * 3], corners[i * 3 + 1], corners[i * 3 + 2]}); // corner 0 is the start
    if (reached) *reached = whole && n > 0;
#if KV_DEV
    if (Nav3State* s = state(*ctx.engine); s && s->draw == NavDraw::Path) {
        s->last_path.clear();
        s->last_path.push(a);
        for (u32 i = out.len - n; i < out.len; ++i) s->last_path.push(out[i]);
    }
#endif
    return n;
}

f32 nav3_ray(TickContext& ctx, Handle nav, point3 from, point3 to, point3* stop) {
    if (stop) *stop = from;
    Nav3Record* m = asking(ctx, nav);
    dtPolyRef start = 0;
    point3 a;
    if (!m || !poly_at(*m, from, 2.0f, 4.0f, &start, &a)) return 0.0f;
    dtQueryFilter filter;
    const f32 sa[3] = {a.x, a.y, a.z}, sb[3] = {to.x, to.y, to.z};
    f32 t = 0.0f, normal[3];
    dtPolyRef polys[kMaxPolys];
    int npolys = 0;
    if (dtStatusFailed(m->query->raycast(start, sa, sb, &filter, &t, normal, polys, &npolys, kMaxPolys))) return 0.0f;
    if (t > 1.0f) t = 1.0f; // FLT_MAX: it got there
    if (stop) *stop = a + (to - a) * t;
    return t;
}

vec3 nav3_follow(Span<const point3> path, u32* next, point3 at, f32 speed, f32 dt, f32 arrive) {
    while (*next < path.len) {
        vec3 to{path[*next].x - at.x, 0.0f, path[*next].z - at.z};
        f32 far = length(to);
        if (far <= arrive) { ++*next; continue; }
        f32 step = speed * dt;
        // The last corner is walked up to, not past.
        if (*next + 1 == path.len && step > far) step = far;
        return to * (step / far);
    }
    return vec3{};
}

} // namespace kv
