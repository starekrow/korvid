// Korvid collision3: debug drawing (dev and debug builds), by the command `collision3 draw`.
#include "collision3_internal.h"
#include "korvid/core/cli.h"
#include "korvid/core/engine.h"
#include "korvid/debug3/debug3.h"
#include <string.h>

namespace kv {

#if KV_DEV

namespace {

struct DrawStatic {
    TickContext*        ctx;
    const Static3World* world;
    u32                 lines;
};

// A static shape near a moving body, in the world: triangles grey, hulls sand.
bool draw_item(void* user, const Static3Item& item) {
    DrawStatic& d = *(DrawStatic*)user;
    if (d.lines > 20000) return false;
    convex3 shape = item.shape;
    if (d.world->placed) shape = convex3_placed(shape, d.world->position, d.world->rotation);
    bool hull = (item.item & kStatic3Hull) != 0;
    debug3_convex(*d.ctx, shape, debug3_style(hull ? color_rgba(0.9f, 0.8f, 0.4f) : color_rgba(0.6f, 0.65f, 0.7f), 1.0f));
    d.lines += hull ? 12 : 3;
    return true;
}

} // namespace

// Phase PostSim: what the command chose. Bodies by kind (sensors blue, solids orange,
// kinematic bodies green); the static world's shapes within 6 m of a kinematic body; or the
// points this tick's resolve met and the normals there.
void collision3_draw(TickContext& ctx) {
    Collision3State& st = ctx.state_as<Collision3State>();
    if (st.draw == Draw3::Off) return;
    if (st.draw == Draw3::Contacts) {
        Debug3Style s = debug3_style(color_rgba(1.0f, 0.3f, 0.9f), 2.0f, Depth3::OnTop);
        for (const Contact3& c : st.contacts) {
            debug3_sphere(ctx, c.point, 0.03f, s);
            debug3_arrow(ctx, c.point, c.point + c.normal * 0.4f, s);
        }
        return;
    }
    for (KTableRows k : ctx.view<const Transform3, const Collider3>()) {
        Span<const Transform3> t = k.col<const Transform3>();
        Span<const Collider3> c = k.col<const Collider3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i)) continue;
            convex3 shape = collider3_shape(c[i], t[i]);
            if (st.draw == Draw3::Bodies) {
                color tint = c[i].body == (u8)Body3::Sensor ? color_rgba(0.35f, 0.6f, 1.0f) : c[i].body == (u8)Body3::Solid ? color_rgba(1.0f, 0.6f, 0.2f) : color_rgba(0.3f, 1.0f, 0.5f);
                debug3_convex(ctx, shape, debug3_style(tint, 1.5f));
            } else if (c[i].body == (u8)Body3::Kinematic) {
                aabb3 box = convex3_bounds(shape);
                vec3 reach{6.0f, 6.0f, 6.0f};
                box = aabb3{box.min - reach, box.max + reach};
                for (const Static3World& w : st.statics) {
                    if (!collision3_owner_alive(*ctx.engine, w.owner)) continue;
                    // The box in the block's space: the box around the turned box.
                    aabb3 local = w.placed ? convex3_bounds(collision3_into(w, convex3_of(box))) : box;
                    DrawStatic d{&ctx, &w, 0};
                    static3_each(w.view, local, 0xFFFFFFFFu, draw_item, &d);
                }
            }
        }
    }
}

void collision3_draw_command(CliContext& ctx, Span<const char* const> args) {
    Collision3State* st = engine_module_state_as<Collision3State>(*ctx.engine, "collision3");
    if (!st) { ctx.fail("collision3 is not up"); return; }
    const char* what = args.len ? args[0] : "bodies";
    if (!strcmp(what, "bodies")) st->draw = Draw3::Bodies;
    else if (!strcmp(what, "static")) st->draw = Draw3::Static;
    else if (!strcmp(what, "contacts")) st->draw = Draw3::Contacts;
    else if (!strcmp(what, "off")) st->draw = Draw3::Off;
    else { ctx.fail("collision3 draw [bodies|static|contacts|off]"); return; }
    ctx.print("collision3: drawing %s", what);
}

#endif

} // namespace kv
