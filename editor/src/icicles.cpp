#include "icicles.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace giant::editor {

namespace {

constexpr double k_none = -std::numeric_limits<double>::infinity(); // nothing solid under the sky there
constexpr double k_step = Icicles::k_tile / static_cast<double>(Icicles::k_squares);
constexpr double k_over = 60.0;     // metres over the camera the sky is looked down from
constexpr double k_under = 60.0;    // and under it, how far down
constexpr double k_spacing = 0.09;  // metres of edge an icicle
constexpr double k_inside = 0.03;   // metres in from the edge they hang (it is known to a centimetre or two)
constexpr float k_grow_a_second = 0.5f; // of their length, as a tile comes in reach (the weather is slower)
constexpr float k_steps = 32.0f;    // lengths drawn, from none to all: a slot is sent again a step at a time

// 0 to 1, from any whole numbers.
float unit(i64 a, i64 b, u32 salt) {
    u64 h = static_cast<u64>(a) * 0x9E3779B97F4A7C15ull ^ static_cast<u64>(b) * 0xC2B2AE3D27D4EB4Full ^ u64{salt} * 0x165667B19E3779F9ull;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 29;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 32;
    return static_cast<float>(h >> 40) / 16777216.0f;
}

float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

i64 whole(double v) { return static_cast<i64>(std::floor(v)); }

} // namespace

float Icicles::grown(const std::optional<world::Weather>& shown, const world::Ground& ground) {
    if (!shown) return 0.0f;
    const float cold = std::isfinite(shown->temperature) ? 1.0f - smooth(-3.0f, 1.0f, shown->temperature) : 0.0f;
    const float snow = std::isfinite(ground.snow_cover) ? smooth(0.1f, 0.6f, ground.snow_cover) : 0.0f;
    return cold * snow;
}

geometry::TriangleMesh Icicles::shape(u32 which) {
    constexpr u32 k_sides = 7, k_rings = 9;
    geometry::TriangleMesh mesh;
    const float seed = static_cast<float>(which) * 2.1f;
    for (u32 r = 0; r <= k_rings; ++r) {
        const float t = static_cast<float>(r) / static_cast<float>(k_rings); // 0 its top, 1 its tip
        // A foot spread on the edge, then a taper, swollen in rings as drops froze on the way down, a little bent.
        const float taper = std::pow(1.0f - t, 0.8f) * (0.62f + 0.38f * std::exp(-t * 14.0f));
        const float swell = 1.0f + 0.13f * std::sin(t * (19.0f + 3.0f * static_cast<float>(which)) + seed) * (1.0f - t);
        const float radius = r == k_rings ? 0.0f : std::max(taper * swell, 0.05f);
        const float bend_x = 0.35f * std::sin(t * 2.6f + seed) * t, bend_z = 0.3f * std::sin(t * 3.4f + 2.0f * seed) * t;
        for (u32 s = 0; s <= k_sides; ++s) {
            const float a = 2.0f * std::numbers::pi_v<float> * static_cast<float>(s % k_sides) / static_cast<float>(k_sides);
            const float lobe = 1.0f + 0.12f * std::sin(2.0f * a + seed);
            geometry::Vertex v;
            v.position = {bend_x + radius * lobe * std::cos(a), -t, bend_z + radius * lobe * std::sin(a)};
            v.normal = normalize_or_zero(Vec3{std::cos(a), -0.02f, std::sin(a)});
            v.uv = {static_cast<float>(s) / static_cast<float>(k_sides), t};
            mesh.vertices.push_back(v);
        }
    }
    const u32 across = k_sides + 1;
    for (u32 r = 0; r < k_rings; ++r) {
        for (u32 s = 0; s < k_sides; ++s) {
            const u32 a = r * across + s, b = a + 1, c = a + across, d = c + 1;
            mesh.indices.insert(mesh.indices.end(), {a, b, c});
            if (r + 1 < k_rings) mesh.indices.insert(mesh.indices.end(), {b, d, c}); // (none at the tip: no width)
        }
    }
    return mesh;
}

void Icicles::make_shapes(render::Renderer* renderer) {
    if (renderer == nullptr || m_renderer == renderer) return;
    m_renderer = renderer;
    for (u32 k = 0; k < k_shapes; ++k) {
        m_meshes[k].assign(1, renderer->add_mesh(geometry::build_clusters(shape(k))));
    }
    m_material = {};
    m_material.base_color = {0.72f, 0.82f, 0.88f};
    m_material.roughness = 0.12f;
    m_material.translucency = 0.6f; // (the sun behind one lights it up)
    m_material.two_sided = false;
}

std::optional<Icicles::Key> Icicles::next(bool& fresh) {
    const i64 reach = static_cast<i64>(std::ceil(k_reach / k_tile));
    const Key here{whole(m_camera.x / k_tile), whole(m_camera.z / k_tile)};
    std::optional<Key> best, oldest;
    double nearest = 0.0;
    u64 looked = ~u64{0};
    for (i64 dz = -reach; dz <= reach; ++dz) {
        for (i64 dx = -reach; dx <= reach; ++dx) {
            const Key k{here.x + dx, here.z + dz};
            const double x = (static_cast<double>(k.x) + 0.5) * k_tile - m_camera.x, z = (static_cast<double>(k.z) + 0.5) * k_tile - m_camera.z;
            const double d = x * x + z * z;
            if (d > k_reach * k_reach) continue;
            const auto it = m_tiles.find(k);
            if (it == m_tiles.end()) {
                if (!best || d < nearest) {
                    best = k;
                    nearest = d;
                }
            } else if (it->second.looked < looked) {
                looked = it->second.looked;
                oldest = k;
            }
        }
    }
    fresh = best.has_value();
    return best ? best : oldest;
}

// One of the tile's half-metre squares: the edge across it, and what hangs along it.
void Icicles::square(u32 index, const Down& down, const Up& up) {
    const u32 sx = index % k_squares, sz = index / k_squares;
    const u32 across = k_squares + 1;
    const double x0 = static_cast<double>(m_look.tile.x) * k_tile + static_cast<double>(sx) * k_step;
    const double z0 = static_cast<double>(m_look.tile.z) * k_tile + static_cast<double>(sz) * k_step;
    struct Corner {
        double x, z, y;
    };
    const auto corner = [&](u32 cx, u32 cz) {
        return Corner{x0 + static_cast<double>(cx) * k_step, z0 + static_cast<double>(cz) * k_step, m_look.heights[(sz + cz) * across + sx + cx]};
    };
    const std::array<Corner, 4> round{corner(0, 0), corner(1, 0), corner(1, 1), corner(0, 1)};
    std::array<Edge, 4> edges;
    u32 count = 0;
    for (u32 k = 0; k < 4; ++k) {
        Corner a = round[k], b = round[(k + 1) % 4];
        if (a.y == b.y || std::abs(a.y - b.y) < k_drop) continue; // (both none: equal)
        if (a.y < b.y) std::swap(a, b); // (a the high side)
        const Vec3 in = normalize_or_zero(Vec3{static_cast<float>(a.x - b.x), 0.0f, static_cast<float>(a.z - b.z)});
        for (int i = 0; i < 5; ++i) { // to a centimetre and a half
            const double mx = 0.5 * (a.x + b.x), mz = 0.5 * (a.z + b.z);
            ++m_stats.rays;
            const double my = down(mx, mz, m_top, k_over + k_under).value_or(k_none);
            // (By which of the two it is nearer in height: a roof's own slope goes with its side.)
            (b.y == k_none ? my != k_none : my - b.y > a.y - my) ? a = {mx, mz, my} : b = {mx, mz, my};
        }
        if (a.y - b.y < k_drop) continue; // (it was a slope, not an edge)
        edges[count++] = {{a.x, a.y, a.z}, in};
    }
    for (u32 e = 0; e + 1 < count; e += 2) {
        const DVec3 a = edges[e].at, b = edges[e + 1].at;
        const double dx = b.x - a.x, dz = b.z - a.z, long_ = std::sqrt(dx * dx + dz * dz);
        if (long_ < 0.02 || std::abs(b.y - a.y) > k_level * long_ + 0.02) continue;
        // In: square to the stretch, to the side the roof is.
        double ix = -dz / long_, iz = dx / long_;
        const Vec3 in = edges[e].in + edges[e + 1].in;
        if (ix * static_cast<double>(in.x) + iz * static_cast<double>(in.z) < 0.0) ix = -ix, iz = -iz;
        const u32 most = static_cast<u32>(std::ceil(long_ / k_spacing));
        for (u32 k = 0; k < most && m_look.found.size() < k_figure_chunk; ++k) {
            const u32 salt = index * 64 + e * 32 + k;
            const auto chance = [&](u32 which) { return unit(m_look.tile.x, m_look.tile.z, salt * 8 + which); };
            const double t = (static_cast<double>(k) + 0.15 + 0.7 * static_cast<double>(chance(0))) / static_cast<double>(most);
            const DVec3 p{a.x + dx * t, a.y + (b.y - a.y) * t, a.z + dz * t};
            // In runs: water comes down a roof in places (cells of 0.8 m along either way, blended).
            const double rx = p.x / 0.8, rz = p.z / 0.8;
            const i64 cx = whole(rx), cz = whole(rz);
            const float fx = static_cast<float>(rx - static_cast<double>(cx)), fz = static_cast<float>(rz - static_cast<double>(cz));
            const float run = std::lerp(std::lerp(unit(cx, cz, 7), unit(cx + 1, cz, 7), fx), std::lerp(unit(cx, cz + 1, 7), unit(cx + 1, cz + 1, 7), fx), fz);
            if (chance(1) > 0.25f + 1.1f * smooth(0.25f, 0.7f, run)) continue;
            // Its underside, from below.
            const double from = p.y - k_thick - k_air;
            ++m_stats.rays;
            const std::optional<double> under = up({p.x + ix * k_inside, from, p.z + iz * k_inside}, k_thick + k_air + 0.05);
            if (!under || *under - from < k_air || *under > p.y + 0.05) continue;
            Icicle i;
            i.at = {p.x + ix * k_inside, *under + 0.004, p.z + iz * k_inside};
            const float size = chance(2);
            i.length = (0.05f + 0.5f * size * size * size + 0.12f * size) * (0.45f + 0.9f * smooth(0.3f, 0.8f, run));
            // (Never to what is under it, as far as is known.)
            i.length = std::min(i.length, static_cast<float>(*under - from) * 0.8f);
            i.width = 0.006f + 0.042f * i.length * (0.75f + 0.5f * chance(3));
            i.yaw = chance(4) * 2.0f * std::numbers::pi_v<float>;
            i.shape = std::min(static_cast<u32>(chance(5) * static_cast<float>(k_shapes)), k_shapes - 1);
            m_look.found.push_back(i);
        }
    }
}

// The look taken a little further. False: it is done.
bool Icicles::step(const Down& down, const Up& up) {
    constexpr u32 k_corners = (k_squares + 1) * (k_squares + 1);
    if (m_look.at < k_corners) {
        const u32 cx = m_look.at % (k_squares + 1), cz = m_look.at / (k_squares + 1);
        ++m_stats.rays;
        m_look.heights[m_look.at] = down(static_cast<double>(m_look.tile.x) * k_tile + static_cast<double>(cx) * k_step,
                                         static_cast<double>(m_look.tile.z) * k_tile + static_cast<double>(cz) * k_step, m_top, k_over + k_under)
                                        .value_or(k_none);
        ++m_look.at;
        return true;
    }
    const u32 index = m_look.at - k_corners;
    if (index >= k_squares * k_squares) return false;
    square(index, down, up);
    ++m_look.at;
    return true;
}

void Icicles::finish() {
    Tile& tile = m_tiles[m_look.tile];
    tile.looked = ++m_looks;
    if (tile.icicles != m_look.found) {
        tile.icicles = m_look.found;
        draw(m_look.tile, tile);
    }
    m_look.on = false;
}

void Icicles::drop(Tile& tile) {
    if (tile.slot == ~0u) return;
    const usize first = usize{tile.slot} * k_figure_chunk;
    std::fill_n(m_slots.begin() + static_cast<std::ptrdiff_t>(first), k_figure_chunk, FigureDraw{});
    m_versions[tile.slot] = ++m_version;
    m_free.push_back(tile.slot);
    tile.slot = ~0u;
}

// The tile's slots, as it is shown.
void Icicles::draw(const Key& key, Tile& tile) {
    if (tile.icicles.empty() || tile.shown <= 0.0f || m_renderer == nullptr) {
        drop(tile);
        return;
    }
    if (tile.slot == ~0u) {
        if (!m_free.empty()) {
            tile.slot = m_free.back();
            m_free.pop_back();
        } else if (m_versions.size() < k_most_tiles) {
            tile.slot = static_cast<u32>(m_versions.size());
            m_versions.push_back(0);
            m_slots.resize(m_slots.size() + k_figure_chunk);
            m_slot_tiles.emplace_back();
        } else {
            return; // (no room: drawn once another goes)
        }
    }
    m_slot_tiles[tile.slot] = key;
    const usize first = usize{tile.slot} * k_figure_chunk;
    for (usize k = 0; k < k_figure_chunk; ++k) {
        FigureDraw& f = m_slots[first + k];
        f = {};
        if (k >= tile.icicles.size()) continue;
        const Icicle& i = tile.icicles[k];
        // (The small come last and go first.)
        const float grown = std::clamp(tile.shown * 1.4f - 0.4f * (1.0f - std::min(i.length / 0.3f, 1.0f)), 0.0f, 1.0f);
        if (grown <= 0.02f) continue;
        const float wide = i.width * std::sqrt(grown);
        f.at.position = i.at;
        f.at.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, i.yaw);
        f.at.scale = {wide, i.length * grown, wide};
        f.meshes = &m_meshes[i.shape];
        f.material = &m_material;
    }
    m_versions[tile.slot] = ++m_version;
}

// The next few icicles drawn: whether what each hangs from is still there.
void Icicles::check(const Up& up) {
    u32 asked = 0;
    for (usize turn = 0; turn <= m_versions.size() && asked < k_checks && !m_versions.empty(); ++turn) {
        if (m_check_slot >= m_versions.size()) m_check_slot = m_check_at = 0;
        const Key key = m_slot_tiles[m_check_slot];
        const auto it = m_tiles.find(key);
        if (it != m_tiles.end() && it->second.slot == m_check_slot) {
            Tile& tile = it->second;
            bool gone = false;
            while (m_check_at < tile.icicles.size() && asked < k_checks) {
                const DVec3 at = tile.icicles[m_check_at].at;
                ++asked;
                ++m_stats.rays;
                if (up({at.x, at.y - 0.05, at.z}, 0.1)) {
                    ++m_check_at;
                } else {
                    tile.icicles.erase(tile.icicles.begin() + m_check_at);
                    gone = true;
                }
            }
            if (gone) {
                tile.looked = 0; // (looked at again before the others)
                draw(key, tile);
            }
            if (m_check_at < tile.icicles.size()) return;
        }
        ++m_check_slot;
        m_check_at = 0;
    }
}

void Icicles::clear() {
    for (auto& [key, tile] : m_tiles) drop(tile);
    m_tiles.clear();
    m_look = {};
    m_stats = {};
}

void Icicles::update(float amount, const std::optional<world::Weather>& shown, const world::Ground& ground, const DVec3& camera,
                     double seconds, const Down& down, const Up& up) {
    m_stats = {};
    const float want = (std::isfinite(amount) ? std::clamp(amount, 0.0f, 1.0f) : 0.0f) * grown(shown, ground);
    const float target = std::round(want * k_steps) / k_steps;
    if (!std::isfinite(camera.x) || !std::isfinite(camera.y) || !std::isfinite(camera.z) || !down || !up) return;
    m_camera = camera;
    if (target <= 0.0f) {
        // (Melted away; what is known of the edges goes with the last of them.)
        bool any = false;
        for (const auto& [key, tile] : m_tiles) any = any || tile.shown > 0.0f;
        if (!any) {
            if (!m_tiles.empty()) clear();
            m_look.on = false;
            return;
        }
    }
    // Gone past: a tile's width over the reach, so one on the line does not come and go.
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
        const double x = (static_cast<double>(it->first.x) + 0.5) * k_tile - camera.x, z = (static_cast<double>(it->first.z) + 0.5) * k_tile - camera.z;
        if (x * x + z * z > (k_reach + k_tile) * (k_reach + k_tile)) {
            drop(it->second);
            it = m_tiles.erase(it);
        } else {
            ++it;
        }
    }
    u32 budget = k_rays;
    while (target > 0.0f && m_stats.rays < budget) {
        if (!m_look.on) {
            bool fresh = false;
            const std::optional<Key> key = next(fresh);
            if (!key) break;
            if (!fresh) budget = k_rays_again;
            m_stats.waiting = fresh;
            if (m_stats.rays >= budget) break;
            m_look.tile = *key;
            m_look.at = 0;
            m_look.found.clear();
            m_look.on = true;
            m_top = camera.y + k_over;
        }
        if (!m_tiles.contains(m_look.tile)) {
            m_stats.waiting = true;
        } else {
            budget = k_rays_again;
            if (m_stats.rays >= budget) break;
        }
        if (!step(down, up)) finish();
    }
    check(up);
    // Grown and melted a step at a time.
    const float most = seconds > 0.0 && std::isfinite(seconds) ? static_cast<float>(std::min(seconds, 1.0)) * k_grow_a_second : 0.0f;
    for (auto& [key, tile] : m_tiles) {
        if (tile.shown != target) {
            const float before = std::floor(tile.shown * k_steps);
            tile.shown = tile.shown < target ? std::min(tile.shown + most, target) : std::max(tile.shown - most, target);
            if (std::floor(tile.shown * k_steps) != before || tile.shown == target) draw(key, tile);
        }
        m_stats.icicles += static_cast<u32>(tile.shown > 0.0f ? tile.icicles.size() : 0);
    }
    m_stats.tiles = static_cast<u32>(m_tiles.size());
}

const FigureDraws& Icicles::draws(const FigureDraws* with) {
    static const FigureDraws none;
    const FigureDraws& other = with != nullptr ? *with : none;
    if (m_versions.empty()) return other;
    // (The others' first, theirs to the chunk's end: each chunk has its own version.)
    const usize chunks = std::min((other.slots.size() + k_figure_chunk - 1) / k_figure_chunk, other.versions.size());
    m_joined.assign(other.slots.begin(), other.slots.begin() + static_cast<std::ptrdiff_t>(std::min(other.slots.size(), chunks * k_figure_chunk)));
    m_joined.resize(chunks * k_figure_chunk);
    m_joined.insert(m_joined.end(), m_slots.begin(), m_slots.end());
    m_joined_versions.assign(other.versions.begin(), other.versions.begin() + static_cast<std::ptrdiff_t>(chunks));
    // (Numbers of their own, from the top: never one of the others' for a chunk that changes hands.)
    for (const u64 v : m_versions) m_joined_versions.push_back(~u64{0} - v);
    m_draws.slots = m_joined;
    m_draws.versions = m_joined_versions;
    return m_draws;
}

std::vector<Icicles::Icicle> Icicles::all() const {
    std::vector<Icicle> out;
    for (const auto& [key, tile] : m_tiles) out.insert(out.end(), tile.icicles.begin(), tile.icicles.end());
    return out;
}

} // namespace giant::editor
