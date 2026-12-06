// Clips sampled, blended and composed (korvid/anim3/anim3.h): plain functions over a Model3,
// on the engine's math, in a fixed order, so the same clips at the same times give the same
// bits on every platform and thread count.
#include "korvid/anim3/anim3.h"
#include "korvid/model3/model3.h"
#include "korvid/core/arena.h"

namespace kv {

namespace {

// The key at or before `t` (the last whose time is not past it), by halving; 0 before the
// first.
u32 key_at(const f32* times, u32 n, f32 t) {
    u32 lo = 0, hi = n;
    while (hi - lo > 1) {
        u32 mid = lo + (hi - lo) / 2;
        if (times[mid] <= t) lo = mid;
        else hi = mid;
    }
    return lo;
}

// Rotation by nlerp, the short way; the cook puts a track's keys in one hemisphere already,
// but a blend of two clips may not be.
quat nlerp_short(quat a, quat b, f32 w) {
    if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0.0f) b = -b;
    return quat_nlerp(a, b, w);
}

} // namespace

void anim3_play(Animator3& a, u32 clip, f32 fade, bool loop, f32 rate) {
    if (fade > 0.0f && a.clip != kAnim3None && a.clip != clip) {
        a.from = a.clip;
        a.from_time = a.time;
        a.from_rate = a.rate;
        a.from_loop = a.loop;
        a.fade = fade;
        a.fade_at = 0.0f;
    } else {
        a.from = kAnim3None;
        a.fade = a.fade_at = 0.0f;
    }
    a.clip = clip;
    a.time = 0.0f;
    a.rate = rate;
    a.loop = loop ? 1 : 0;
    a.finished = 0;
}

Pose3 pose3_of(const Model3& m, Span<const Name> nodes) {
    Pose3 p;
    for (u32 i = 0; i < nodes.len && i < kPose3Slots; ++i) {
        u32 n = model3_node_find(m, nodes[i]);
        p.node[i] = n < 0xFFFF ? (u16)n : (u16)0xFFFF;
        p.count = (u8)(i + 1);
    }
    return p;
}

void anim3_rest(const Model3& m, Placement3* locals) {
    for (u32 i = 0; i < m.nodes.len; ++i) locals[i] = m.nodes[i].local;
}

void anim3_bind(const Model3& m, const Model3& clips, u32* bind) {
    for (u32 i = 0; i < clips.tracks.len; ++i) bind[i] = model3_node_find(m, clips.tracks[i].node_name);
}

u32 anim3_bound_count(const u32* bind, u32 tracks) {
    u32 n = 0;
    for (u32 i = 0; i < tracks; ++i) n += bind[i] != kAnim3None;
    return n;
}

void anim3_sample(const Model3& m, u32 clip, f32 time, Placement3* locals) { anim3_sample_bound(m, m, nullptr, clip, time, locals); }

void anim3_sample_bound(const Model3& m, const Model3& clips, const u32* bind, u32 clip, f32 time, Placement3* locals) {
    if (clip >= clips.clips.len) return;
    const Model3Clip& c = clips.clips[clip];
    for (u32 k = 0; k < c.track_count; ++k) {
        const Model3Track& t = clips.tracks[c.first_track + k];
        u32 node = bind ? bind[c.first_track + k] : t.node;
        if (node >= m.nodes.len || !t.key_count) continue;
        const f32* times = clips.key_times.data + t.first_key;
        const f32* values = clips.key_values.data + t.first_value;
        u32 width = t.channel == Model3Channel::Rotation ? 4 : 3;
        u32 i = key_at(times, t.key_count, time);
        u32 j = i + 1 < t.key_count ? i + 1 : i;
        f32 w = 0.0f;
        if (!t.step && j != i && times[j] > times[i] && time > times[i]) {
            w = (time - times[i]) / (times[j] - times[i]);
            w = w > 1.0f ? 1.0f : w;
        }
        const f32* a = values + i * width;
        const f32* b = values + j * width;
        Placement3& l = locals[node];
        switch (t.channel) {
            case Model3Channel::Translation: l.position = lerp(point3{a[0], a[1], a[2]}, point3{b[0], b[1], b[2]}, w); break;
            case Model3Channel::Scale: l.scale = lerp(vec3{a[0], a[1], a[2]}, vec3{b[0], b[1], b[2]}, w); break;
            case Model3Channel::Rotation: l.rotation = quat_nlerp(quat{a[0], a[1], a[2], a[3]}, quat{b[0], b[1], b[2], b[3]}, w); break;
        }
    }
}

void anim3_blend(const Placement3* a, const Placement3* b, f32 w, u32 n, Placement3* out) {
    for (u32 i = 0; i < n; ++i) {
        out[i].position = lerp(a[i].position, b[i].position, w);
        out[i].scale = lerp(a[i].scale, b[i].scale, w);
        out[i].rotation = nlerp_short(a[i].rotation, b[i].rotation, w);
    }
}

void anim3_locals(const Model3& m, const Animator3& a, Placement3* locals, Placement3* scratch, const Model3* clips, const u32* bind) {
    const Model3& from = clips ? *clips : m;
    if (!clips) bind = nullptr;
    anim3_rest(m, locals);
    anim3_sample_bound(m, from, bind, a.clip, a.time, locals);
    if (a.from == kAnim3None || !(a.fade > 0.0f) || a.fade_at >= a.fade) return;
    anim3_rest(m, scratch);
    anim3_sample_bound(m, from, bind, a.from, a.from_time, scratch);
    anim3_blend(scratch, locals, a.fade_at / a.fade, m.nodes.len, locals);
}

Placement3 anim3_model_space(const Model3& m, const Placement3* locals, u32 node) {
    if (node >= m.nodes.len) return Placement3{};
    // The chain from the node up, then composed from the top down. Depth is bounded by the
    // node count (the reader refuses a cycle).
    u32 chain[256];
    u32 n = 0;
    for (u32 at = node; at < m.nodes.len && n < 256; at = m.nodes[at].parent) chain[n++] = at;
    Placement3 p = locals[chain[n - 1]];
    for (u32 k = n - 1; k-- > 0;) p = placement3_compose(p, locals[chain[k]]);
    return p;
}

void anim3_model_spaces(const Model3& m, const Placement3* locals, Placement3* out) {
    MemScope scope;
    u8* done = arena_push_n<u8>(*scope.arena, m.nodes.len);
    if (!done) { // no memory to share the work: node by node, the same bits
        for (u32 i = 0; i < m.nodes.len; ++i) out[i] = anim3_model_space(m, locals, i);
        return;
    }
    for (u32 i = 0; i < m.nodes.len; ++i) done[i] = 0;
    u32 chain[256];
    for (u32 i = 0; i < m.nodes.len; ++i) {
        if (done[i]) continue;
        // Up to a node placed already, or the root; then down, each placed from its parent's,
        // in the order anim3_model_space composes: the same bits.
        u32 n = 0;
        u32 at = i;
        for (; at < m.nodes.len && !done[at] && n < 256; at = m.nodes[at].parent) chain[n++] = at;
        Placement3 p = at < m.nodes.len ? out[at] : locals[chain[--n]];
        if (at >= m.nodes.len) { out[chain[n]] = p; done[chain[n]] = 1; }
        while (n-- > 0) {
            p = placement3_compose(p, locals[chain[n]]);
            out[chain[n]] = p;
            done[chain[n]] = 1;
        }
    }
}

u32 anim3_palette(const Model3& m, const Placement3* locals, u32 node, affine3* out) {
    if (node >= m.nodes.len || m.nodes[node].skin >= m.skins.len) return 0;
    const Model3Skin& sk = m.skins[m.nodes[node].skin];
    MemScope scope;
    Placement3* placed = arena_push_n<Placement3>(*scope.arena, m.nodes.len);
    if (placed) anim3_model_spaces(m, locals, placed);
    for (u32 j = 0; j < sk.joint_count; ++j) {
        u32 jn = m.skin_joints[sk.first_joint + j];
        // No memory for every node's: each joint's own chain, the same bits.
        Placement3 at = placed ? placed[jn] : anim3_model_space(m, locals, jn);
        out[j] = affine3_trs(at) * m.inverse_binds[sk.first_joint + j];
    }
    return sk.joint_count;
}

f32 anim3_advance_time(f32 time, f32 dt, f32 duration, bool loop, bool* ended) {
    *ended = false;
    f32 t = time + dt;
    if (!(duration > 0.0f)) { *ended = !loop; return 0.0f; }
    if (t < duration) return t < 0.0f ? 0.0f : t;
    if (!loop) { *ended = true; return duration; }
    return t - duration * floor(t / duration);
}

} // namespace kv
