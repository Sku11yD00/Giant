#include "glow_lights.h"

#include "cells.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace giant::render {

namespace {

constexpr float k_pi = 3.14159265f;
constexpr float k_off_face = 0.05f; // metres a panel's light is laid off its face
constexpr float k_thin = 0.35f;     // a box this much thinner than its middle side is a panel
constexpr float k_one_side = 0.6f;  // of a mesh's area, its normals' sum: a sheet of one side

float peak(const Vec3& c) { return std::max({c.x, c.y, c.z}); }
bool finite(const Vec3& v) { return std::isfinite(v.x + v.y + v.z); }
DVec3 to_d(const Vec3& v) { return {v.x, v.y, v.z}; }

// The light a square metre sends straight out, by its material (its map's average).
Vec3 glow_of(const Material& m) {
    if (!m.glow_light || (m.emissive_mapped && m.emissive_texture == k_no_texture)) return {};
    const Vec3 a = m.emissive_texture != k_no_texture ? m.emissive_average : Vec3{1.0f, 1.0f, 1.0f};
    const Vec3 c{std::max(m.emissive.x * a.x, 0.0f), std::max(m.emissive.y * a.y, 0.0f), std::max(m.emissive.z * a.z, 0.0f)};
    return finite(c) ? c : Vec3{};
}

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}
u64 bits(double v) {
    u64 b;
    std::memcpy(&b, &v, 8);
    return b;
}

float reach_of(float intensity) {
    return std::clamp(std::sqrt(intensity / (k_pi * k_glow_least)), 0.5f, k_glow_range_most);
}

} // namespace

GlowShape glow_shape(const geometry::ClusterMesh& mesh) {
    GlowShape s;
    bool any = false;
    for (const geometry::Cluster& c : mesh.clusters) {
        if (c.refined >= 0) continue; // (the original triangles alone)
        for (u32 t = 0; t < c.triangle_count; ++t) {
            Vec3 v[3];
            for (u32 k = 0; k < 3; ++k) {
                const auto& p = mesh.vertices[mesh.indices[c.first_index + t * 3 + k]].position;
                v[k] = {p.x, p.y, p.z};
                s.lo = any ? Vec3{std::min(s.lo.x, v[k].x), std::min(s.lo.y, v[k].y), std::min(s.lo.z, v[k].z)} : v[k];
                s.hi = any ? Vec3{std::max(s.hi.x, v[k].x), std::max(s.hi.y, v[k].y), std::max(s.hi.z, v[k].z)} : v[k];
                any = true;
            }
            const Vec3 n = cross(v[1] - v[0], v[2] - v[0]) * 0.5f;
            const float a = length(n);
            if (std::isfinite(a)) {
                s.area += a;
                s.facing = s.facing + n;
            }
        }
    }
    return s;
}

bool GlowLights::body_of(const Instance& in, const GlowShape& shape, bool two_sided, Body& out) {
    const Vec3 scale{std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)};
    const Vec3 size = shape.hi - shape.lo;
    const Vec3 real{size.x * scale.x, size.y * scale.y, size.z * scale.z};
    const float box = size.x * size.y + size.y * size.z + size.z * size.x;
    const float real_box = real.x * real.y + real.y * real.z + real.z * real.x;
    if (!(box > 0.0f) || !(real_box > 0.0f) || !(shape.area > 0.0f) || !std::isfinite(real_box)) return false;
    const Vec3 mid = (shape.lo + shape.hi) * 0.5f;
    out.middle = in.position + to_d(rotate(in.rotation, Vec3{mid.x * in.scale.x, mid.y * in.scale.y, mid.z * in.scale.z}));
    if (!std::isfinite(out.middle.x + out.middle.y + out.middle.z)) return false;
    out.axis[0] = rotate(in.rotation, Vec3{1.0f, 0.0f, 0.0f});
    out.axis[1] = rotate(in.rotation, Vec3{0.0f, 1.0f, 0.0f});
    out.axis[2] = rotate(in.rotation, Vec3{0.0f, 0.0f, 1.0f});
    out.half[0] = real.x * 0.5f;
    out.half[1] = real.y * 0.5f;
    out.half[2] = real.z * 0.5f;
    out.area = shape.area * (real_box / box);
    out.facing = {};
    const float across = length(shape.facing);
    if (!two_sided && across > k_one_side * shape.area) {
        const auto turned = [](float n, float s) { return s < 0.0f ? -n : n; }; // (mirrored: its faces turn with it)
        const Vec3 f{turned(shape.facing.x, in.scale.x), turned(shape.facing.y, in.scale.y), turned(shape.facing.z, in.scale.z)};
        out.facing = rotate(in.rotation, f * (1.0f / across));
    }
    return true;
}

const GlowShape* GlowLights::shape_of(MeshId mesh, const MeshLookup& meshes) {
    // (Meshes come and go all the time, terrain's tiles: one measured is measured again only when its id
    // is another's now. Its triangles are read once: 20 ms for a million.)
    Known& k = m_shapes[mesh];
    if (k.checked != m_meshes_version) {
        const std::shared_ptr<const geometry::ClusterMesh> now = meshes(mesh);
        if (now == nullptr) {
            k = {};
        } else if (k.of.lock() != now) {
            k.shape = glow_shape(*now);
            k.of = now;
            ++m_measured;
        }
        k.checked = m_meshes_version;
    }
    return k.shape.area > 0.0f ? &k.shape : nullptr;
}

void GlowLights::look(Seen& s, u32 at, const Body& body, std::span<const Instance> instances, std::span<const Material> materials,
                      std::span<const LocalLight> lamps, const MeshLookup& meshes, const Near& touching) {
    s.looked = m_frame;
    s.blocked = 0;
    s.lamp = false;
    for (const LocalLight& l : lamps) {
        const DVec3 d = l.position - body.middle;
        const Vec3 to{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)};
        bool in = l.intensity > 0.0f;
        for (u32 k = 0; k < 3 && in; ++k) in = std::fabs(dot(to, body.axis[k])) <= body.half[k] + 0.1f;
        if (in) {
            s.lamp = true;
            return;
        }
    }
    DVec3 around{};
    for (u32 k = 0; k < 3; ++k) {
        const float h = body.half[k] + 2.0f * k_off_face;
        around = around + DVec3{std::fabs(body.axis[k].x) * h, std::fabs(body.axis[k].y) * h, std::fabs(body.axis[k].z) * h};
    }
    m_near.clear();
    touching(body.middle - around, body.middle + around, m_near);
    for (const u32 i : m_near) {
        if (i == at || i >= instances.size() || instances[i].ground || instances[i].mesh == k_no_mesh) continue;
        if (instances[i].material < m_glows.size() && m_glows[instances[i].material] != 0) continue; // (it glows too)
        if (instances[i].material < materials.size() && materials[instances[i].material].glass) continue; // (a sign's cover: light comes through)
        const GlowShape* shape = shape_of(instances[i].mesh, meshes);
        Body other;
        if (shape == nullptr || !body_of(instances[i], *shape, true, other)) continue;
        u32 sides = 0;
        for (u32 side = 0; side < 6; ++side) {
            const u32 k = side / 2;
            // From the middle of the side to where its light is laid: does it meet the other's box? (The way
            // there, not its end alone: a wall may be thinner than that is far.)
            const Vec3 way = body.axis[k] * (side & 1u ? 1.0f : -1.0f);
            const DVec3 d = body.middle + to_d(way * body.half[k]) - other.middle;
            const Vec3 to{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)};
            float in_at = 0.0f, out_at = k_off_face;
            for (u32 j = 0; j < 3 && in_at <= out_at; ++j) {
                const float p = dot(to, other.axis[j]), v = dot(way, other.axis[j]), h = other.half[j] + 0.01f;
                if (std::fabs(v) < 1e-5f) {
                    if (std::fabs(p) > h) out_at = -1.0f;
                    continue;
                }
                const float a = (-h - p) / v, b = (h - p) / v;
                in_at = std::max(in_at, std::min(a, b));
                out_at = std::min(out_at, std::max(a, b));
            }
            sides |= in_at <= out_at ? 1u << side : 0u;
        }
        // (Both of two opposite sides: a room or a frame of one mesh all round it, not a wall it is on.)
        for (u32 k = 0; k < 3; ++k) {
            const u32 both = 3u << (2 * k);
            if ((sides & both) == both) sides &= ~both;
        }
        s.blocked |= sides;
    }
}

void GlowLights::changed(const DVec3& at, float reach) {
    const double r = std::min<double>(reach, k_glow_change_most);
    m_changes.push_back({{at.x - r, at.y - r, at.z - r}, {at.x + r, at.y + r, at.z + r}});
}

void GlowLights::put(const LocalLight& light, float area, const DVec3& camera) {
    const double distance = length(light.position - camera);
    double cell = 1.0;
    while (cell * 32.0 < distance && cell < 64.0) cell *= 2.0;
    const float size = light.kind == LightKind::rect ? std::max(light.width, light.height) : 2.0f * light.source_radius;
    Merged one;
    one.light = light;
    const float weight = light.intensity * peak(light.color);
    one.weight = weight;
    one.place = light.position * double(weight);
    one.area = area;
    one.sent = light.color * light.intensity;
    one.source = light.source_radius;
    one.count = 1;
    if (static_cast<double>(size) > cell * 0.5) {
        m_merged.push_back(one); // (big for its distance: on its own)
        return;
    }
    u64 way = 0;
    if (light.kind == LightKind::rect) {
        const Vec3 d = light.direction;
        const Vec3 a{std::fabs(d.x), std::fabs(d.y), std::fabs(d.z)};
        way = a.x >= a.y && a.x >= a.z ? (d.x > 0.0f ? 1u : 2u) : a.y >= a.z ? (d.y > 0.0f ? 3u : 4u) : (d.z > 0.0f ? 5u : 6u);
    }
    u64 key = mix(way + 1u, bits(cell));
    key = mix(key, static_cast<u64>(static_cast<i64>(std::floor(light.position.x / cell))));
    key = mix(key, static_cast<u64>(static_cast<i64>(std::floor(light.position.y / cell))));
    key = mix(key, static_cast<u64>(static_cast<i64>(std::floor(light.position.z / cell))));
    const auto [it, added] = m_cells.try_emplace(key, static_cast<u32>(m_merged.size()));
    if (added) {
        m_merged.push_back(one);
        return;
    }
    Merged& into = m_merged[it->second];
    const double both = into.weight + one.weight;
    into.light.direction = into.light.direction * static_cast<float>(into.weight / both) + light.direction * static_cast<float>(one.weight / both);
    into.place = into.place + one.place;
    into.weight = both;
    into.area += area;
    into.sent = into.sent + one.sent;
    into.source = std::max(into.source, one.source);
    ++into.count;
}

void GlowLights::forget() {
    m_glowing.clear();
    m_glows.clear();
    m_seen_cells.clear();
    m_shapes.clear();
    m_meshes_version = ~u64{0};
    m_seen.clear();
    m_picks.clear();
    m_lights.clear();
    m_changes.clear();
}

void GlowLights::find(std::span<const Instance> instances, std::span<const CellRange> cells, std::span<const Material> materials,
                      std::span<const LocalLight> lamps, u64 meshes_version, const MeshLookup& meshes, const Near& touching,
                      const DVec3& camera) {
    m_lights.clear();
    m_changes.clear();
    m_picks.clear();
    m_cells.clear();
    m_merged.clear();
    if (++m_frame == 0) m_frame = 1;
    // Which materials glow; one that began to or stopped: every instance looked through again.
    bool other = m_glows.size() > materials.size();
    m_glows.resize(materials.size(), 0);
    bool any = false;
    for (usize i = 0; i < materials.size(); ++i) {
        const u8 glows = peak(glow_of(materials[i])) > 0.0f ? 1 : 0;
        other = other || glows != m_glows[i];
        m_glows[i] = glows;
        any = any || glows != 0;
    }
    // (No mesh: a cell's spare room.)
    const auto glows = [&](const Instance& in) { return in.mesh != k_no_mesh && in.material < m_glows.size() && m_glows[in.material] != 0; };
    const bool some = changed_cells(cells, instances.size(), m_seen_cells, m_changed_cells);
    if (!any) {
        m_glowing.clear();
    } else if (!some || other) {
        m_glowing.clear();
        for (u32 i = 0; i < instances.size(); ++i) {
            if (glows(instances[i])) m_glowing.push_back(i);
        }
    } else {
        for (const CellRange& c : m_changed_cells) {
            const u32 end = c.first + c.count;
            const auto from = std::lower_bound(m_glowing.begin(), m_glowing.end(), c.first);
            const auto to = std::lower_bound(from, m_glowing.end(), end);
            std::vector<u32> now;
            for (u32 i = c.first; i < end; ++i) {
                if (glows(instances[i])) now.push_back(i);
            }
            if (static_cast<usize>(to - from) == now.size()) {
                std::copy(now.begin(), now.end(), from);
            } else {
                m_glowing.insert(m_glowing.erase(from, to), now.begin(), now.end());
            }
        }
    }
    if (m_meshes_version != meshes_version) {
        m_meshes_version = meshes_version; // (an id may be another mesh now: shape_of)
        if (m_shapes.size() > 4096) m_shapes.clear();
    }
    for (const u32 i : m_glowing) {
        const Instance& in = instances[i];
        const GlowShape* shape = in.mesh != k_no_mesh ? shape_of(in.mesh, meshes) : nullptr;
        if (shape == nullptr) continue;
        const float scale = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
        const DVec3 d = in.position - camera;
        const double score = double(peak(glow_of(materials[in.material]))) * shape->area * scale * scale / std::max(dot(d, d), 1.0);
        if (!(score > 0.0) || !std::isfinite(score)) continue;
        u64 key = mix(1u, in.mesh);
        if (in.moves) {
            key = mix(key, i);
        } else {
            // (Pieces of a kit may share a place and be turned about it: each its own.)
            key = mix(mix(mix(key, bits(in.position.x)), bits(in.position.y)), bits(in.position.z));
            const Quat& q = in.rotation;
            for (const float v : {q.x, q.y, q.z, q.w, in.scale.x, in.scale.y, in.scale.z}) key = mix(key, bits(double(v)));
            key = mix(key, in.material);
        }
        m_picks.push_back({i, score, key});
    }
    double cut = 0.0; // what the brightest left out sends to the eye (0: none are)
    if (m_picks.size() > k_max_glows) {
        // (One lit by already stays until another is half again as bright: walking past thousands does not
        // change which they are at each step, and each change has bricks lit again.)
        for (Pick& p : m_picks) {
            const auto it = m_seen.find(p.key);
            if (it != m_seen.end() && it->second.power > 0.0f) p.score *= 1.5;
        }
    }
    const auto brighter = [](const Pick& a, const Pick& b) { return a.score != b.score ? a.score > b.score : a.at < b.at; };
    if (m_picks.size() > k_max_glows) {
        std::nth_element(m_picks.begin(), m_picks.begin() + k_max_glows, m_picks.end(), brighter);
        cut = m_picks[k_max_glows].score;
        m_picks.resize(k_max_glows);
    }
    std::sort(m_picks.begin(), m_picks.end(), brighter);
    u32 looks = k_glow_looks;
    for (const Pick& p : m_picks) {
        const Instance& in = instances[p.at];
        const Material& m = materials[in.material];
        const Vec3 light = glow_of(m);
        Body body;
        if (!body_of(in, *shape_of(in.mesh, meshes), m.two_sided, body)) continue;
        Seen& s = m_seen[p.key];
        s.frame = m_frame;
        s.faint = p.score < 4.0 * cut;
        if (looks > 0 && (s.looked == 0 || m_frame - s.looked > k_glow_look_again + p.at % 16u)) {
            const u32 was = s.blocked;
            const bool lamp_was = s.lamp, first = s.looked == 0;
            look(s, p.at, body, instances, materials, lamps, meshes, touching);
            --looks;
            if (!first && (was != s.blocked || lamp_was != s.lamp)) changed(body.middle, s.reach);
        }
        if (s.looked == 0 || s.lamp) continue;
        const float bright = peak(light);
        LocalLight l;
        l.glow = true;
        l.color = light * (1.0f / bright);
        // Its sides by length: a the longest, c the shortest.
        u32 a = 0, b = 1, c = 2;
        if (body.half[a] < body.half[b]) std::swap(a, b);
        if (body.half[b] < body.half[c]) std::swap(b, c);
        if (body.half[a] < body.half[b]) std::swap(a, b);
        const float full = 2.0f * 4.0f * (body.half[0] * body.half[1] + body.half[1] * body.half[2] + body.half[2] * body.half[0]);
        const auto parts = [](float length, float patch) {
            return std::clamp(static_cast<u32>(std::ceil(length / patch)), 1u, k_glow_most_patches);
        };
        float most = 0.0f; // the brightest of its lights
        // A side of its box as panels, `share` of it glowing.
        const auto panel = [&](u32 k, float sign, float share) {
            const u32 u = (k + 1) % 3, v = (k + 2) % 3;
            const float w = 2.0f * body.half[u], h = 2.0f * body.half[v];
            const float patch = std::max(1.5f, 0.25f * std::max(w, h));
            const u32 nu = parts(w, patch), nv = parts(h, patch);
            l.kind = LightKind::rect;
            l.direction = body.axis[k] * sign;
            l.right = body.axis[u];
            l.width = std::max(w / static_cast<float>(nu), 0.01f);
            l.height = std::max(h / static_cast<float>(nv), 0.01f);
            const float area = w / static_cast<float>(nu) * (h / static_cast<float>(nv)) * share;
            l.intensity = bright * area;
            l.range = reach_of(l.intensity);
            most = std::max(most, l.intensity);
            for (u32 i = 0; i < nu; ++i) {
                for (u32 j = 0; j < nv; ++j) {
                    const float x = ((static_cast<float>(i) + 0.5f) / static_cast<float>(nu) * 2.0f - 1.0f) * body.half[u];
                    const float y = ((static_cast<float>(j) + 0.5f) / static_cast<float>(nv) * 2.0f - 1.0f) * body.half[v];
                    l.position = body.middle + to_d(body.axis[k] * (sign * (body.half[k] + k_off_face)) + body.axis[u] * x + body.axis[v] * y);
                    put(l, area, camera);
                }
            }
        };
        const auto open = [&](u32 k, float sign) { return (s.blocked >> (2 * k + (sign > 0.0f ? 1u : 0u)) & 1u) == 0u; };
        const float face = 4.0f * body.half[a] * body.half[b]; // its broad side
        if (body.half[c] < k_thin * body.half[b]) {
            if (dot(body.facing, body.facing) > 0.0f) {
                const float sign = dot(body.facing, body.axis[c]) >= 0.0f ? 1.0f : -1.0f;
                panel(c, sign, std::min(body.area / face, 1.0f));
            } else {
                const float share = std::min(body.area / (2.0f * face), 1.0f);
                for (const float sign : {-1.0f, 1.0f}) {
                    if (open(c, sign)) panel(c, sign, share);
                }
            }
        } else if (2.0f * body.half[b] > k_glow_body) {
            const float share = std::min(body.area / full, 1.0f);
            for (u32 k = 0; k < 3; ++k) {
                for (const float sign : {-1.0f, 1.0f}) {
                    if (open(k, sign)) panel(k, sign, share);
                }
            }
        } else if (s.blocked != 0) {
            // Small, on a wall: half of it, away from that.
            Vec3 away{};
            for (u32 k = 0; k < 3; ++k) {
                if (!open(k, -1.0f)) away = away + body.axis[k];
                if (!open(k, 1.0f)) away = away - body.axis[k];
            }
            const float len = length(away);
            away = len > 1e-3f ? away * (1.0f / len) : Vec3{0.0f, 1.0f, 0.0f};
            l.kind = LightKind::rect;
            l.direction = away;
            l.right = body.axis[a];
            const u32 n = parts(2.0f * body.half[a], std::max(1.0f, 4.0f * body.half[b]));
            const float area = body.area * 0.5f / static_cast<float>(n);
            l.width = l.height = std::max(std::sqrt(area), 0.01f);
            l.intensity = bright * area;
            l.range = reach_of(l.intensity);
            most = l.intensity;
            float out = k_off_face;
            for (u32 k = 0; k < 3; ++k) out += k != a ? std::fabs(dot(away, body.axis[k])) * body.half[k] : 0.0f;
            for (u32 i = 0; i < n; ++i) {
                const float x = ((static_cast<float>(i) + 0.5f) / static_cast<float>(n) * 2.0f - 1.0f) * body.half[a];
                l.position = body.middle + to_d(away * out + body.axis[a] * x);
                put(l, area, camera);
            }
        } else {
            // A body sends, averaged over the ways it is seen from, what a quarter of its surface does.
            l.kind = LightKind::point;
            const u32 n = parts(2.0f * body.half[a], std::max(1.0f, 4.0f * body.half[b]));
            const float area = body.area / static_cast<float>(n);
            l.intensity = bright * area * 0.25f;
            l.source_radius = std::sqrt(area / (4.0f * k_pi));
            l.range = std::max(reach_of(l.intensity), 2.0f * l.source_radius);
            most = l.intensity;
            for (u32 i = 0; i < n; ++i) {
                const float x = ((static_cast<float>(i) + 0.5f) / static_cast<float>(n) * 2.0f - 1.0f) * body.half[a];
                l.position = body.middle + to_d(body.axis[a] * x);
                put(l, area, camera);
            }
        }
        const float reach = std::max({body.half[0], body.half[1], body.half[2]}) + reach_of(most);
        const float power = bright * body.area;
        const DVec3 moved = body.middle - s.position;
        if (std::fabs(power - s.power) > 0.12f * std::max(power, s.power) || dot(moved, moved) > 0.04) {
            // (One that came in from those left out, or is about to go: the round comes by for it.)
            if (s.power > 0.0f || !s.faint) {
                if (s.power > 0.0f && dot(moved, moved) > 0.04) changed(s.position, s.reach);
                changed(body.middle, std::max(reach, s.reach));
            }
            s.position = body.middle;
            s.power = power;
        }
        s.reach = reach;
    }
    // Those gone (or outshone).
    for (auto it = m_seen.begin(); it != m_seen.end();) {
        if (it->second.frame != m_frame) {
            if (it->second.power > 0.0f && !it->second.faint) changed(it->second.position, it->second.reach);
            it = m_seen.erase(it);
        } else {
            ++it;
        }
    }
    for (Merged& g : m_merged) {
        LocalLight& l = g.light;
        if (g.count > 1) {
            const float bright = peak(g.sent);
            if (!(bright > 0.0f) || !(g.weight > 0.0)) continue;
            l.position = g.place * (1.0 / g.weight);
            l.intensity = bright;
            l.color = g.sent * (1.0f / bright);
            l.range = reach_of(bright);
            l.source_radius = g.source;
            if (l.kind == LightKind::rect) l.width = l.height = std::max(std::sqrt(g.area), 0.01f);
        }
        m_lights.push_back(l);
    }
    if (m_lights.size() > k_max_glow_lights) {
        const auto at_eye = [&](const LocalLight& l) {
            const DVec3 d = l.position - camera;
            return double(l.intensity) * double(peak(l.color)) / std::max(dot(d, d), 1.0);
        };
        std::nth_element(m_lights.begin(), m_lights.begin() + k_max_glow_lights, m_lights.end(),
                         [&](const LocalLight& x, const LocalLight& y) { return at_eye(x) > at_eye(y); });
        m_lights.resize(k_max_glow_lights);
    }
}

} // namespace giant::render
