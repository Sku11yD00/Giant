#include "fish_schools.h"

#include "scene_render.h"

#include "giant/core/math.h"
#include "giant/geometry/clusters.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::editor {

namespace {

constexpr float k_pi = 3.14159265f;

u64 mixed(u64 v) {
    v ^= v >> 30;
    v *= 0xbf58476d1ce4e5b9ull;
    v ^= v >> 27;
    v *= 0x94d049bb133111ebull;
    return v ^ (v >> 31);
}
// 0 to 1, the `n`th of what a school's or a fish's key gives.
float chance(u64 key, u64 n) { return static_cast<float>(mixed(key + n * 0x9e3779b97f4a7c15ull) >> 40) / 16777216.0f; }

Vec3 unit(const Vec3& v, const Vec3& otherwise) {
    const Vec3 n = normalize_or_zero(v);
    return dot(n, n) > 0.5f ? n : otherwise;
}

float turned_to(float from, float to, float most) {
    const float apart = std::remainder(to - from, 2.0f * k_pi);
    return std::remainder(from + std::clamp(apart, -most, most), 2.0f * k_pi);
}

} // namespace

geometry::TriangleMesh FishSchools::fish_mesh(usize pose) {
    geometry::TriangleMesh mesh;
    constexpr u32 k_rings = 9, k_sides = 8;
    const float beat = 2.0f * k_pi * static_cast<float>(pose % k_poses) / static_cast<float>(k_poses);
    // How far aside its body lies `s` of the way from nose to tail: a wave that runs back down it, wider to the tail.
    const auto aside = [beat](float s) { return (0.015f + 0.085f * s * s) * std::sin(beat - 1.6f * k_pi * s); };
    constexpr std::array<float, k_rings> k_at{0.0f, 0.06f, 0.16f, 0.3f, 0.45f, 0.6f, 0.72f, 0.82f, 0.86f};
    constexpr std::array<float, k_rings> k_high{0.006f, 0.05f, 0.092f, 0.12f, 0.115f, 0.085f, 0.05f, 0.028f, 0.026f};
    const auto put = [&mesh](Vec3 position, Vec3 normal) {
        geometry::Vertex v;
        v.position = position;
        v.normal = unit(normal, {0.0f, 1.0f, 0.0f});
        v.tangent = std::fabs(v.normal.z) < 0.9f ? unit(cross({0.0f, 0.0f, 1.0f}, v.normal), {1.0f, 0.0f, 0.0f}) : Vec3{1.0f, 0.0f, 0.0f};
        mesh.vertices.push_back(v);
        return static_cast<u32>(mesh.vertices.size() - 1);
    };
    for (u32 r = 0; r < k_rings; ++r) {
        const float s = k_at[r], high = k_high[r], wide = high * (s < 0.7f ? 0.5f : 0.3f);
        const float sharpen = r + 1 < k_rings && r > 0 ? (k_high[r - 1] - k_high[r + 1]) / (k_at[r + 1] - k_at[r - 1]) : (r == 0 ? 2.0f : 0.0f);
        const float lean = (aside(s + 0.02f) - aside(s - 0.02f)) / 0.04f; // (its middle's slope back along it)
        for (u32 k = 0; k < k_sides; ++k) {
            const float a = 2.0f * k_pi * static_cast<float>(k) / static_cast<float>(k_sides);
            const float x = std::sin(a), y = std::cos(a);
            put({aside(s) + wide * x, high * y, 0.5f - s}, {x / 0.5f, y, (r == 0 ? 2.0f : -sharpen) + 2.0f * x * lean});
        }
    }
    for (u32 r = 0; r + 1 < k_rings; ++r) {
        for (u32 k = 0; k < k_sides; ++k) {
            const u32 a = r * k_sides + k, b = r * k_sides + (k + 1) % k_sides, c = a + k_sides, d = b + k_sides;
            mesh.indices.insert(mesh.indices.end(), {a, b, c, b, d, c});
        }
    }
    const u32 nose = put({aside(0.0f), 0.0f, 0.505f}, {0.0f, 0.0f, 1.0f});
    for (u32 k = 0; k < k_sides; ++k) mesh.indices.insert(mesh.indices.end(), {nose, (k + 1) % k_sides, k});
    // Fins: thin sheets, each side its own.
    const auto fin = [&](const std::array<Vec3, 4>& at) {
        const Vec3 n = unit(cross(at[1] - at[0], at[2] - at[0]), {1.0f, 0.0f, 0.0f});
        for (const float side : {1.0f, -1.0f}) {
            const u32 first = put(at[0] + n * (0.002f * side), n * side);
            for (usize k = 1; k < 4; ++k) put(at[k] + n * (0.002f * side), n * side);
            if (side > 0.0f) {
                mesh.indices.insert(mesh.indices.end(), {first, first + 1, first + 2, first, first + 2, first + 3});
            } else {
                mesh.indices.insert(mesh.indices.end(), {first, first + 2, first + 1, first, first + 3, first + 2});
            }
        }
    };
    const auto on = [&](float s, float y) { return Vec3{aside(s), y, 0.5f - s}; };
    fin({on(0.84f, 0.02f), on(1.0f, 0.10f), on(0.94f, 0.0f), on(0.84f, 0.0f)});     // the tail's upper lobe
    fin({on(0.84f, 0.0f), on(0.94f, 0.0f), on(1.0f, -0.10f), on(0.84f, -0.02f)});   // and lower
    fin({on(0.34f, 0.11f), on(0.42f, 0.18f), on(0.56f, 0.13f), on(0.58f, 0.085f)}); // its back's
    fin({on(0.58f, -0.08f), on(0.64f, -0.13f), on(0.70f, -0.09f), on(0.70f, -0.05f)});
    return mesh;
}

void FishSchools::make_meshes(render::Renderer& renderer) {
    m_made = true;
    for (usize pose = 0; pose < k_poses; ++pose) {
        geometry::Growing growing;
        growing.on = false; // (they never sway)
        m_meshes[pose] = renderer.add_mesh(geometry::build_clusters(fish_mesh(pose), {}, growing));
        m_made = m_made && m_meshes[pose] != render::k_no_mesh;
    }
}

void FishSchools::clear() {
    m_schools.clear();
    m_fish.clear();
    m_was.clear();
}

std::optional<FishSchools::Place> FishSchools::water_for(std::span<const world::Water> water, const Ground& ground, double x, double z, float least) {
    const std::optional<world::WaterHere> here = world::water_at(water, x, z);
    if (!here || here->water == nullptr) return std::nullopt;
    Place place;
    place.level = static_cast<double>(here->level);
    const std::optional<double> bed = ground ? ground(x, z) : std::nullopt;
    place.bed = bed ? *bed : place.level - 3.0;
    if (!(place.level - place.bed >= static_cast<double>(least))) return std::nullopt;
    place.flow_x = std::isfinite(here->flow_x) ? here->flow_x : 0.0f;
    place.flow_z = std::isfinite(here->flow_z) ? here->flow_z : 0.0f;
    place.fish = std::isfinite(here->water->fish) ? std::clamp(here->water->fish, 0.0f, 1.0f) : 0.0f;
    // (No fish holds its own in water this fast.)
    if (std::hypot(place.flow_x, place.flow_z) > 2.0f) return std::nullopt;
    return place;
}

void FishSchools::look_for_schools(std::span<const world::Water> water, const Ground& ground, const DVec3& eye) {
    constexpr i64 k_wide = 2 * static_cast<i64>(k_reach / k_square) + 3;
    const i64 middle_x = static_cast<i64>(std::floor(eye.x / k_square)), middle_z = static_cast<i64>(std::floor(eye.z / k_square));
    for (int n = 0; n < 4; ++n) {
        m_square = (m_square + 1) % static_cast<u32>(k_wide * k_wide);
        const i64 sx = middle_x + static_cast<i64>(m_square) % k_wide - k_wide / 2, sz = middle_z + static_cast<i64>(m_square) / k_wide - k_wide / 2;
        const u64 key = mixed(static_cast<u64>(sx) * 0x1f123bb5ull ^ mixed(static_cast<u64>(sz)));
        const double x = (static_cast<double>(sx) + 0.2 + 0.6 * static_cast<double>(chance(key, 1))) * k_square;
        const double z = (static_cast<double>(sz) + 0.2 + 0.6 * static_cast<double>(chance(key, 2))) * k_square;
        const auto known = std::find_if(m_schools.begin(), m_schools.end(), [key](const School& s) { return s.key == key; });
        const std::optional<Place> place = water_for(water, ground, x, z, k_least_depth + 0.15f);
        const bool lives = place && chance(key, 3) < place->fish;
        if (known != m_schools.end()) {
            known->leaving = known->leaving || !lives; // (drained, dug up or told to have none)
            continue;
        }
        if (!lives || m_schools.size() >= k_most_schools) continue;
        if (std::hypot(x - eye.x, z - eye.z) > k_reach) continue;
        const usize count = 4 + static_cast<usize>(chance(key, 4) * 9.0f);
        if (m_fish.size() + count > k_most_fish) continue;
        School& school = m_schools.emplace_back();
        school.key = key;
        school.square_x = sx;
        school.square_z = sz;
        school.home_x = x;
        school.home_z = z;
        const float size = 0.09f + 0.17f * chance(key, 5) * chance(key, 6) + (place->level - place->bed > 1.5 ? 0.06f : 0.0f);
        const bool silver = chance(key, 7) < 0.4f;
        for (usize i = 0; i < count; ++i) {
            const u64 own = mixed(key + i + 1);
            Fish& f = m_fish.emplace_back();
            f.school = static_cast<u32>(m_schools.size() - 1);
            f.size = size * (0.8f + 0.4f * chance(own, 1));
            const float a = 2.0f * k_pi * chance(own, 2), r = size * 1.6f * std::sqrt(static_cast<float>(count) * chance(own, 3));
            f.slot_x = r * std::sin(a);
            f.slot_z = 1.4f * r * std::cos(a);
            f.slot_y = chance(own, 4);
            f.beat = chance(own, 5);
            f.silver = silver;
            f.level = place->level;
            f.bed = place->bed;
            f.flow_x = place->flow_x;
            f.flow_z = place->flow_z;
            f.yaw = 2.0f * k_pi * chance(own, 6) - k_pi;
            f.at = {x + static_cast<double>(f.slot_x), place->level - 0.5 * (place->level - place->bed), z + static_cast<double>(f.slot_z)};
        }
    }
}

void FishSchools::update(std::span<const world::Water> water, const Ground& ground, const DVec3& eye,
                         std::span<const world::WakeSource> movers, double seconds) {
    if (!std::isfinite(eye.x) || !std::isfinite(eye.z)) return;
    ++m_frame;
    look_for_schools(water, ground, eye);
    const float dt = std::isfinite(seconds) ? static_cast<float>(std::clamp(seconds, 0.0, 0.1)) : 0.0f;
    // Those far off or without water go, their fish with them.
    for (usize s = m_schools.size(); s-- > 0;) {
        School& school = m_schools[s];
        const bool far = std::hypot(school.home_x - eye.x, school.home_z - eye.z) > k_reach + 15.0;
        bool gone = far;
        if (school.leaving && !far) {
            gone = std::none_of(m_fish.begin(), m_fish.end(), [s](const Fish& f) { return f.school == s && f.grown > 0.0f; });
        }
        if (!gone) continue;
        std::erase_if(m_fish, [s](const Fish& f) { return f.school == s; });
        for (Fish& f : m_fish) f.school -= f.school > s ? 1u : 0u;
        m_schools.erase(m_schools.begin() + static_cast<std::ptrdiff_t>(s));
    }
    if (!(dt > 0.0f)) {
        for (Fish& f : m_fish) f.grown = m_schools[f.school].leaving ? 0.0f : 1.0f;
        return;
    }
    // What moves in the water near them scares them: what lies still does not.
    m_scares.clear();
    for (const world::WakeSource& m : movers) {
        if (!std::isfinite(m.x) || !std::isfinite(m.z)) continue;
        const double from_x = m.x - eye.x, from_z = m.z - eye.z;
        const float half = std::max(m.half_along, m.half_across);
        if (!(half >= 0.0f) || std::hypot(from_x, from_z) > k_reach + 20.0 + static_cast<double>(half)) continue;
        const auto [was, fresh] = m_was.try_emplace(m.key, std::array<double, 2>{m.x, m.z});
        const float speed = fresh ? 1.0f : static_cast<float>(std::hypot(m.x - was->second[0], m.z - was->second[1])) / dt;
        was->second = {m.x, m.z};
        if (speed > 0.25f) m_scares.push_back({static_cast<float>(from_x), static_cast<float>(from_z), half + k_fear, speed});
    }
    if (m_was.size() > 1024) m_was.clear(); // (things long gone)
    for (School& school : m_schools) school.seconds += static_cast<double>(dt);
    for (usize i = 0; i < m_fish.size(); ++i) {
        Fish& f = m_fish[i];
        const School& school = m_schools[f.school];
        const float own = chance(school.key, 100 + i);
        if ((i + m_frame) % 8 == 0) {
            // Where it is, and the water a little way ahead.
            if (const auto here = water_for(water, ground, f.at.x, f.at.z, 0.2f)) {
                f.level = here->level;
                f.bed = here->bed;
                f.flow_x = here->flow_x;
                f.flow_z = here->flow_z;
                const double ahead = 0.4 + 0.5 * static_cast<double>(std::hypot(f.vx, f.vz));
                f.turned_back = !water_for(water, ground, f.at.x + ahead * std::sin(static_cast<double>(f.yaw)),
                                           f.at.z + ahead * std::cos(static_cast<double>(f.yaw)), k_least_depth);
            } else {
                f.grown = std::min(f.grown, 0.5f); // (on dry land: gone, and back at home)
                f.level = std::numeric_limits<double>::quiet_NaN();
            }
        }
        const bool stranded = !std::isfinite(f.level);
        f.grown = std::clamp(f.grown + (school.leaving || stranded ? -2.0f : 1.0f) * dt, 0.0f, 1.0f);
        if (stranded) {
            if (f.grown > 0.0f || school.leaving) continue;
            const auto home = water_for(water, ground, school.home_x, school.home_z, 0.2f);
            if (!home) continue;
            f.at = {school.home_x, home->level - 0.5 * (home->level - home->bed), school.home_z};
            f.level = home->level;
            f.bed = home->bed;
            f.vx = f.vz = 0.0f;
        }
        // Where its place in the school is now: the school goes slowly about its home.
        const double t = school.seconds * 0.05 + static_cast<double>(chance(school.key, 8)) * 100.0;
        const double wander_x = 4.0 * std::sin(t * 1.3) + 1.5 * std::sin(t * 3.1 + 1.0), wander_z = 4.0 * std::cos(t) + 1.5 * std::sin(t * 2.7);
        const double to_x = school.home_x + (f.turned_back ? 0.0 : wander_x + static_cast<double>(f.slot_x)) - f.at.x;
        const double to_z = school.home_z + (f.turned_back ? 0.0 : wander_z + static_cast<double>(f.slot_z)) - f.at.z;
        const double away = std::max(std::hypot(to_x, to_z), 1.0e-6);
        float speed = std::min(static_cast<float>(away) * 0.5f, 0.35f + 0.25f * own);
        float want_x = static_cast<float>(to_x / away) * speed, want_z = static_cast<float>(to_z / away) * speed;
        // What frightens it.
        for (const auto& scare : m_scares) {
            const float off_x = static_cast<float>(f.at.x - eye.x) - scare[0], off_z = static_cast<float>(f.at.z - eye.z) - scare[1];
            const float off = std::hypot(off_x, off_z);
            if (off > scare[2]) continue;
            f.afraid = 0.5f + 0.5f * own;
            const float burst = 1.6f + own;
            want_x = burst * (off > 1.0e-3f ? off_x / off : 1.0f);
            want_z = burst * (off > 1.0e-3f ? off_z / off : 0.0f);
        }
        if (f.afraid > 0.0f) {
            f.afraid -= dt;
            if (std::hypot(want_x, want_z) < 1.0f) { // (nothing near any more: it runs on the way it went)
                want_x = f.vx;
                want_z = f.vz;
            }
            if (f.turned_back) { // (toward the shore: along it, back to the deep)
                want_x = 1.2f * static_cast<float>(to_x / away);
                want_z = 1.2f * static_cast<float>(to_z / away);
            }
        }
        const float quick = 1.0f - std::exp(-dt * (f.afraid > 0.0f ? 9.0f : 1.8f));
        f.vx += (want_x - f.vx) * quick;
        f.vz += (want_z - f.vz) * quick;
        f.at.x += static_cast<double>(f.vx) * static_cast<double>(dt);
        f.at.z += static_cast<double>(f.vz) * static_cast<double>(dt);
        // Its nose the way it swims through the water: held still in a current, upstream.
        const float swim_x = f.vx - f.flow_x, swim_z = f.vz - f.flow_z, swims = std::hypot(swim_x, swim_z);
        if (swims > 0.03f) f.yaw = turned_to(f.yaw, std::atan2(swim_x, swim_z), dt * (f.afraid > 0.0f ? 14.0f : 3.0f));
        f.beat += dt * std::min(0.8f + 1.1f * swims / std::max(f.size * 4.0f, 0.2f), 7.0f);
        f.beat -= std::floor(f.beat);
        // How deep it swims: in the middle of the water, not far under the surface where that is deep, never in the bed.
        const double depth = f.level - f.bed;
        const double under = std::clamp(depth * (0.35 + 0.3 * static_cast<double>(f.slot_y)), 0.15, std::min(1.4, std::max(depth - 0.1, 0.15)));
        const double rise = (f.level - under - f.at.y) * (1.0 - std::exp(-1.5 * static_cast<double>(dt)));
        f.at.y += rise;
        f.pitch += (std::clamp(static_cast<float>(rise) / std::max(dt * std::max(swims, 0.2f), 1.0e-4f), -0.5f, 0.5f) - f.pitch) * (1.0f - std::exp(-4.0f * dt));
    }
}

void FishSchools::add_to(SceneFrame& frame) {
    take_from(frame);
    if (!m_made || m_fish.empty()) return;
    m_own_instances = m_fish.size();
    const u32 first = static_cast<u32>(frame.instances.size()), look = static_cast<u32>(frame.materials.size());
    // (An olive back; a silver one.)
    for (const bool silver : {false, true}) {
        render::Material m;
        m.base_color = silver ? Vec3{0.30f, 0.33f, 0.33f} : Vec3{0.075f, 0.08f, 0.045f};
        m.roughness = silver ? 0.3f : 0.45f;
        m.casts_shadow = false;
        frame.materials.push_back(m);
    }
    for (const Fish& f : m_fish) {
        render::Instance i;
        i.position = f.at;
        i.rotation = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, f.yaw) * quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -f.pitch));
        const float size = std::max(f.size * f.grown, 0.001f);
        i.scale = {size, size, size};
        i.mesh = f.grown > 0.0f ? m_meshes[std::min(static_cast<usize>(f.beat * static_cast<float>(k_poses)), k_poses - 1)] : render::k_no_mesh;
        i.material = look + (f.silver ? 1u : 0u);
        i.moves = true;
        frame.instances.push_back(i);
    }
    // (Its versions apart from the scene's own, which count up from 1.)
    render::CellRange cell;
    cell.first = first;
    cell.count = static_cast<u32>(m_fish.size());
    cell.version = (u64{1} << 62) + ++m_version;
    frame.cells.push_back(cell);
    m_added_instances = frame.instances.size();
    m_added_materials = frame.materials.size();
    m_added_cells = frame.cells.size();
}

void FishSchools::take_from(SceneFrame& frame) {
    if (m_added_cells == 0) return;
    // (Lists made anew meanwhile have none of them.)
    if (frame.instances.size() == m_added_instances && frame.materials.size() == m_added_materials && frame.cells.size() == m_added_cells) {
        frame.instances.resize(m_added_instances - m_own_instances);
        frame.materials.resize(m_added_materials - 2);
        frame.cells.pop_back();
    }
    m_added_instances = m_added_materials = m_added_cells = 0;
}

} // namespace giant::editor
