// The 3D math: values, identities, and one hash of a long chain of compositions, which
// must be the same on every platform (the constant was taken on Linux).
#include "korvid/math/math3.h"
#include "korvid/core/format.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

void test_vec3(TestCtx& c) {
    c.begin("vec3");
    vec3 a{1, 2, 3}, b{4, 5, 6};
    KV_CHECK(c, a + b == (vec3{5, 7, 9}));
    KV_CHECK(c, dot(a, b) == 32.0f);
    KV_CHECK(c, cross(vec3_x(), vec3_y()) == vec3_z()); // right-handed
    KV_CHECK(c, cross(vec3_y(), vec3_z()) == vec3_x());
    KV_CHECK(c, nearly(length(normalize(b)), 1.0f));
    KV_CHECK(c, normalize(vec3{}) == vec3{});
    point3 p{1, 1, 1};
    KV_CHECK(c, p + a == (point3{2, 3, 4}));
    KV_CHECK(c, (point3{2, 3, 4}) - p == a);
    KV_CHECK(c, nearly(distance(point3{}, point3{2, 3, 6}), 7.0f));
    KV_CHECK(c, lerp(a, b, 0.5f) == (vec3{2.5f, 3.5f, 4.5f}));
}

void test_mat(TestCtx& c) {
    c.begin("mat3, mat4");
    mat3 r = quat_to_mat3(quat_axis_angle(vec3{1, 2, 3}, 0.7f));
    mat3 s = r * mat3_scale(vec3{2, 3, 0.5f});
    KV_CHECK(c, nearly(s * inverse(s), mat3{}));
    KV_CHECK(c, nearly(transpose(r) * r, mat3{}));
    KV_CHECK(c, nearly(determinant(r), 1.0f));
    KV_CHECK(c, inverse(mat3_scale(vec3{1, 0, 1})) == mat3{});

    Placement3 pl = placement3_at(point3{3, -2, 5}, quat_from_euler(euler3{0.3f, -0.4f, 1.1f}), vec3{2, 0.5f, 3});
    mat4 m = mat4_trs(pl);
    KV_CHECK(c, nearly(m * inverse(m), mat4{}));
    KV_CHECK(c, nearly(inverse(m) * m, mat4{}));
    KV_CHECK(c, nearly(determinant(m), 3.0f, 1e-4f));
    mat4 proj = mat4_perspective(1.0f, 1.5f, 0.1f, 100.0f);
    KV_CHECK(c, nearly(proj * inverse(proj), mat4{}, 1e-4f));
    KV_CHECK(c, nearly(transpose(transpose(m)), m));
    KV_CHECK(c, inverse(mat4{vec4{}, vec4{}, vec4{}, vec4{}}) == mat4{});
    KV_CHECK(c, nearly(transform_point(m, point3{1, 0, 0}), affine3_trs(pl) * point3{1, 0, 0}));
}

void test_quat(TestCtx& c) {
    c.begin("quat");
    quat q = quat_axis_angle(vec3_y(), KV_PI * 0.5f);
    KV_CHECK(c, nearly(rotate(q, vec3_x()), -vec3_z()));     // a quarter turn about +y takes +x to -z
    KV_CHECK(c, nearly(rotate(conjugate(q), rotate(q, vec3{1, 2, 3})), vec3{1, 2, 3}));
    KV_CHECK(c, nearly(q * conjugate(q), quat{}));
    quat r = quat_axis_angle(vec3_x(), 0.3f);
    KV_CHECK(c, nearly(rotate(q * r, vec3{1, 2, 3}), rotate(q, rotate(r, vec3{1, 2, 3})))); // r first
    KV_CHECK(c, nearly(quat_to_mat3(q * r), quat_to_mat3(q) * quat_to_mat3(r)));
    KV_CHECK(c, normalize(quat{0, 0, 0, 0}) == quat{});
    KV_CHECK(c, quat_axis_angle(vec3{}, 1.0f) == quat{});

    // To and from a matrix, through each branch of Shepperd's method.
    const quat qs[] = {quat_axis_angle(vec3{1, 2, 3}, 0.5f), quat_axis_angle(vec3_x(), 3.0f), quat_axis_angle(vec3_y(), 3.0f),
                       quat_axis_angle(vec3_z(), 3.0f), quat_axis_angle(vec3{1, -1, 0.2f}, -2.5f)};
    for (quat x : qs) KV_CHECK(c, nearly(quat_from_mat3(quat_to_mat3(x)), x));

    // Euler: positive pitch looks up, positive yaw turns left (counter-clockwise from
    // above), and the angles come back.
    vec3 fwd{0, 0, -1};
    KV_CHECK(c, rotate(quat_from_euler(euler3{0, 0.5f, 0}), fwd).y > 0.0f);
    KV_CHECK(c, rotate(quat_from_euler(euler3{0.5f, 0, 0}), fwd).x < 0.0f);
    euler3 e{0.7f, -0.3f, 0.2f};
    euler3 back = quat_to_euler(quat_from_euler(e));
    KV_CHECK(c, nearly(back.yaw, e.yaw) && nearly(back.pitch, e.pitch) && nearly(back.roll, e.roll));
    KV_CHECK(c, nearly(quat_from_euler(euler3{0.9f, 0, 0}), quat_axis_angle(vec3_y(), 0.9f)));

    // slerp: the ends, the midpoint, constant rate; nlerp the same ends; the shorter way.
    quat a = quat_axis_angle(vec3_z(), 0.2f), b = quat_axis_angle(vec3_z(), 1.4f);
    KV_CHECK(c, nearly(quat_slerp(a, b, 0.0f), a) && nearly(quat_slerp(a, b, 1.0f), b));
    KV_CHECK(c, nearly(quat_slerp(a, b, 0.5f), quat_axis_angle(vec3_z(), 0.8f)));
    KV_CHECK(c, nearly(quat_slerp(a, b, 0.25f), quat_axis_angle(vec3_z(), 0.5f)));
    KV_CHECK(c, nearly(quat_nlerp(a, b, 0.0f), a) && nearly(quat_nlerp(a, b, 1.0f), b));
    KV_CHECK(c, nearly(quat_nlerp(a, b, 0.5f), quat_axis_angle(vec3_z(), 0.8f))); // symmetric, so exact at the middle
    KV_CHECK(c, nearly(quat_slerp(a, -b, 0.5f), quat_axis_angle(vec3_z(), 0.8f)));

    // Look rotation: -z turns toward forward, +y stays up.
    quat l = quat_look_rotation(vec3{1, 0, 0});
    KV_CHECK(c, nearly(rotate(l, -vec3_z()), vec3_x()));
    KV_CHECK(c, nearly(rotate(l, vec3_y()), vec3_y()));
    quat down = quat_look_rotation(vec3{0, -1, 0}); // along up: picks another up
    KV_CHECK(c, nearly(rotate(down, -vec3_z()), -vec3_y()));
    KV_CHECK(c, quat_look_rotation(vec3{}) == quat{});
}

void test_projections(TestCtx& c) {
    c.begin("projections");
    auto ndc = [](const mat4& m, point3 p) {
        vec4 v = m * vec4_of(p);
        return vec3{v.x / v.w, v.y / v.w, v.z / v.w};
    };
    // Perspective, finite: the near corners at depth 1, the far ones at 0, y down in clip.
    f32 fov = 1.2f, aspect = 1.6f, n = 0.5f, f = 50.0f;
    mat4 p = mat4_perspective(fov, aspect, n, f);
    f32 hy = tan(fov * 0.5f);
    const f32 depths[] = {n, f};
    for (f32 d : depths) {
        f32 y = hy * d, x = y * aspect;
        f32 want = d == n ? 1.0f : 0.0f;
        KV_CHECK(c, nearly(ndc(p, point3{-x, y, -d}), vec3{-1, -1, want}, 1e-4f)); // top-left of the view: clip (-1, -1)
        KV_CHECK(c, nearly(ndc(p, point3{x, -y, -d}), vec3{1, 1, want}, 1e-4f));
    }
    // Infinite: near at 1, depth falls as near / distance, toward 0.
    mat4 pi = mat4_perspective(fov, aspect, n);
    KV_CHECK(c, nearly(ndc(pi, point3{0, 0, -n}).z, 1.0f));
    KV_CHECK(c, nearly(ndc(pi, point3{0, 0, -100 * n}).z, 0.01f));
    KV_CHECK(c, ndc(pi, point3{0, 0, -1e30f}).z >= 0.0f);
    // Orthographic: the box's corners on the clip cube's.
    mat4 o = mat4_ortho(10.0f, 2.0f, 1.0f, 21.0f);
    KV_CHECK(c, nearly(ndc(o, point3{-10, 5, -1}), vec3{-1, -1, 1}));
    KV_CHECK(c, nearly(ndc(o, point3{10, -5, -21}), vec3{1, 1, 0}));
    // Look-at: the target lands straight ahead, the eye at the origin.
    point3 eye{3, 4, 5}, target{-1, 0, 2};
    mat4 v = mat4_look_at(eye, target);
    KV_CHECK(c, nearly(transform_point(v, eye), point3{}, 1e-5f));
    point3 t = transform_point(v, target);
    KV_CHECK(c, nearly(t.x, 0.0f, 1e-5f) && nearly(t.y, 0.0f, 1e-5f) && nearly(t.z, -distance(eye, target), 1e-5f));
    KV_CHECK(c, transform_vec(v, vec3_y()).y > 0.0f); // up stays up
    // The view is the inverse of the camera's placement facing the target.
    Placement3 cam = placement3_at(eye, quat_look_rotation(target - eye));
    KV_CHECK(c, nearly(v, inverse(mat4_trs(cam)), 1e-5f));
}

void test_placements(TestCtx& c) {
    c.begin("Placement3");
    Placement3 a = placement3_at(point3{1, 2, 3}, quat_axis_angle(vec3_y(), 0.4f), vec3{2, 2, 2});
    Placement3 local = placement3_at(point3{1, 0, 0}, quat_axis_angle(vec3_x(), 0.3f), vec3{0.5f, 1, 1});
    // Compose matches the matrices for a uniform parent scale.
    Placement3 w = placement3_compose(a, local);
    KV_CHECK(c, nearly(mat4_trs(w), mat4_trs(a) * mat4_trs(local), 1e-5f));
    // Decompose takes a TRS apart again, mirrored or not.
    Placement3 d = placement3_decompose(mat4_trs(w));
    KV_CHECK(c, nearly(d, w, 1e-5f));
    Placement3 mir = placement3_at(point3{0, 1, 0}, quat_axis_angle(vec3{1, 1, 0}, 1.0f), vec3{-2, 3, 4});
    KV_CHECK(c, nearly(mat4_trs(placement3_decompose(mat4_trs(mir))), mat4_trs(mir), 1e-5f));
    // Lerp: the ends exactly, position and scale linear.
    Placement3 b = placement3_at(point3{3, 2, 1}, quat_axis_angle(vec3_y(), 1.0f), vec3{4, 4, 4});
    KV_CHECK(c, lerp(a, b, 0.0f) == a);
    KV_CHECK(c, nearly(lerp(a, b, 1.0f), b));
    KV_CHECK(c, nearly(lerp(a, b, 0.5f).position, point3{2, 2, 2}) && nearly(lerp(a, b, 0.5f).scale, vec3{3, 3, 3}));
    KV_CHECK(c, nearly(lerp(a, b, 0.5f).rotation, quat_axis_angle(vec3_y(), 0.7f)));
    // affine3: compose and invert.
    affine3 m = affine3_trs(w);
    KV_CHECK(c, nearly(m * inverse(m), affine3{}));
    KV_CHECK(c, nearly(mat4_of(m), mat4_trs(w)));
    KV_CHECK(c, nearly(affine3_of(mat4_of(m)), m));
    // Placement2 lives here now, and still lerps per field.
    Placement2 p2{point2{0, 0}, 0.0f, vec2{1, 1}}, q2{point2{2, 4}, 1.0f, vec2{3, 3}};
    KV_CHECK(c, lerp(p2, q2, 0.5f) == (Placement2{point2{1, 2}, 0.5f, vec2{2, 2}}));
}

void test_shapes(TestCtx& c) {
    c.begin("shapes3");
    plane3 ground = plane3_from_point(vec3_y(), point3{0, 1, 0});
    KV_CHECK(c, nearly(plane3_distance(ground, point3{5, 4, -2}), 3.0f));
    f32 t = -1.0f;
    KV_CHECK(c, ray3_plane(ray3{point3{0, 5, 0}, vec3{0, -2, 0}}, ground, &t) && nearly(t, 2.0f));
    KV_CHECK(c, !ray3_plane(ray3{point3{0, 5, 0}, vec3{0, 1, 0}}, ground, &t));   // behind
    KV_CHECK(c, !ray3_plane(ray3{point3{0, 5, 0}, vec3{1, 0, 0}}, ground, &t));   // parallel

    aabb3 box{point3{-1, -1, -1}, point3{1, 1, 1}};
    KV_CHECK(c, ray3_aabb(ray3{point3{-5, 0, 0}, vec3{1, 0, 0}}, box, &t) && nearly(t, 4.0f));
    KV_CHECK(c, ray3_aabb(ray3{point3{0, 0, 0}, vec3{0, 0, 1}}, box, &t) && t == 0.0f); // inside
    KV_CHECK(c, !ray3_aabb(ray3{point3{-5, 2, 0}, vec3{1, 0, 0}}, box, &t));
    KV_CHECK(c, !ray3_aabb(ray3{point3{5, 0, 0}, vec3{1, 0, 0}}, box, &t));          // behind
    KV_CHECK(c, ray3_aabb(ray3{point3{-5, -5, 0}, vec3{1, 1, 0}}, box, &t) && nearly(t, 4.0f));

    aabb3 g = aabb3_grow(aabb3_grow(aabb3_empty(), point3{1, 2, 3}), point3{-1, 0, 5});
    KV_CHECK(c, g.min == (point3{-1, 0, 3}) && g.max == (point3{1, 2, 5}));
    KV_CHECK(c, !aabb3_valid(aabb3_empty()) && aabb3_valid(g));
    aabb3 r = aabb3_transform(affine3_trs(placement3_at(point3{10, 0, 0}, quat_axis_angle(vec3_z(), KV_PI * 0.25f))), box);
    f32 h = sqrt(2.0f);
    KV_CHECK(c, nearly(r.min, point3{10 - h, -h, -1}) && nearly(r.max, point3{10 + h, h, 1}));
    sphere3 s = sphere3_transform(affine3_trs(placement3_at(point3{0, 1, 0}, quat{}, vec3{1, 3, 2})), sphere3{point3{1, 0, 0}, 2});
    KV_CHECK(c, nearly(s.center, point3{1, 1, 0}) && nearly(s.radius, 6.0f));
    KV_CHECK(c, nearly(sphere3_of(box).radius, sqrt(3.0f)));

    // A camera at the origin looking down -z: in front is in, behind and to the sides are
    // out, a sphere straddling a plane is in, and the infinite far plane culls nothing.
    mat4 vp = mat4_perspective(KV_PI * 0.5f, 1.0f, 0.1f);
    frustum3 f = frustum3_of(vp);
    KV_CHECK(c, frustum3_sphere(f, sphere3{point3{0, 0, -10}, 1}));
    KV_CHECK(c, !frustum3_sphere(f, sphere3{point3{0, 0, 10}, 1}));
    KV_CHECK(c, !frustum3_sphere(f, sphere3{point3{-30, 0, -10}, 1}));
    KV_CHECK(c, frustum3_sphere(f, sphere3{point3{-10.5f, 0, -10}, 1}));
    KV_CHECK(c, frustum3_sphere(f, sphere3{point3{0, 0, -1e20f}, 1}));
    KV_CHECK(c, frustum3_aabb(f, aabb3{point3{-1, -1, -11}, point3{1, 1, -9}}));
    KV_CHECK(c, !frustum3_aabb(f, aabb3{point3{-1, 30, -11}, point3{1, 32, -9}}));
    // With a view: the camera moved and turned, the same sphere relative to it.
    mat4 view = mat4_look_at(point3{5, 0, 0}, point3{5, 0, -1});
    frustum3 fv = frustum3_of(mat4_perspective(KV_PI * 0.5f, 1.0f, 0.1f, 100.0f) * view);
    KV_CHECK(c, frustum3_sphere(fv, sphere3{point3{5, 0, -10}, 1}));
    KV_CHECK(c, !frustum3_sphere(fv, sphere3{point3{5, 0, -200}, 1}));   // past the far plane
    KV_CHECK(c, !frustum3_sphere(fv, sphere3{point3{5, 0, -0.01f}, 0.05f})); // before the near
}

// A long chain of compositions, as a 3D hierarchy is composed tick after tick, hashed by
// its bits. The transcendentals are kv's and nothing fuses, so every platform gets this.
void test_chain_hash(TestCtx& c) {
    c.begin("chain hash");
    u64 h = 0xcbf29ce484222325ull;
    auto mix = [&h](f32 v) {
        u32 b = __builtin_bit_cast(u32, v);
        for (i32 i = 0; i < 4; i++) { h ^= (b >> (8 * i)) & 0xff; h *= 0x100000001b3ull; }
    };
    Placement3 p = placement3_at(point3{0.5f, -1.0f, 2.0f}, quat_from_euler(euler3{0.1f, 0.2f, 0.3f}), vec3{1, 1, 1});
    for (u32 i = 0; i < 4096; ++i) {
        f32 a = (f32)i * 0.0137f;
        Placement3 local = placement3_at(point3{sin(a), cos(a * 1.3f), 0.25f}, quat_from_euler(euler3{a, a * 0.5f, -a * 0.25f}),
                                         vec3{1.0f + 0.001f * sin(a), 1.0f, 1.0f - 0.001f * cos(a)});
        p = placement3_compose(p, local);
        p = lerp(p, placement3_at(point3{}, quat_slerp(p.rotation, quat_look_rotation(vec3{1, 1, -1}), 0.25f), p.scale), 0.125f);
        mat4 m = mat4_perspective(1.0f, 1.5f, 0.1f) * inverse(mat4_trs(p));
        vec4 v = m * vec4{1, 2, -3, 1};
        mix(p.position.x); mix(p.position.y); mix(p.position.z);
        mix(p.rotation.x); mix(p.rotation.y); mix(p.rotation.z); mix(p.rotation.w);
        mix(p.scale.x); mix(p.scale.z);
        mix(v.x); mix(v.y); mix(v.z); mix(v.w);
    }
    KV_CHECK(c, isfinite(p.position.x) && isfinite(p.rotation.w) && isfinite(p.scale.x) && nearly(dot(p.rotation, p.rotation), 1.0f));
    const u64 want = 0x475d3f35a175e183ull;
    if (h != want) print_err("math: the 3D chain hashes to 0x%016llxull, not 0x%016llxull\n", (unsigned long long)h, (unsigned long long)want);
    KV_CHECK(c, h == want);
}

} // namespace

void test_space3(kv::TestCtx& c) {
    test_vec3(c);
    test_mat(c);
    test_quat(c);
    test_projections(c);
    test_placements(c);
    test_shapes(c);
    test_chain_hash(c);
}
