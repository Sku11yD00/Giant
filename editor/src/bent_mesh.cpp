#include "bent_mesh.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace giant::editor {

namespace {

constexpr usize k_most_laid_triangles = 2'000'000;
constexpr usize k_most_bent_triangles = 2'000'000;
constexpr i32 k_most_tenths = 100'000'000; // 10 km

// A whole number written the one way: no "+5", no "007", no "-0".
bool read_whole(const char*& at, const char* end, i32& out) {
    if (at == end || *at == '+') return false;
    const char* const digits = *at == '-' ? at + 1 : at;
    if (digits == end || *digits < '0' || *digits > '9') return false;
    if (*digits == '0' && (digits != at || (digits + 1 != end && digits[1] >= '0' && digits[1] <= '9'))) return false;
    const auto [next, failed] = std::from_chars(at, end, out);
    if (failed != std::errc{}) return false;
    at = next;
    return true;
}
bool read_mark(const char*& at, const char* end, char mark) {
    if (at == end || *at != mark) return false;
    ++at;
    return true;
}
float& axis(Vec3& v, u8 i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }
float axis(const Vec3& v, u8 i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }

// A number from 0 to 1, the same for the same tile of every section.
float chance(i32 a, i32 b, u32 which) {
    u32 h = static_cast<u32>(a) * 0x9E3779B1u ^ static_cast<u32>(b) * 0x85EBCA77u ^ which * 0xC2B2AE3Du;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return static_cast<float>(h >> 8) / 16777216.0f;
}

struct Place {
    double x0, x1, z0, z1; // on the slope, metres from its origin point
};
Place place_of(const LaidTiles& t, i32 i, i32 k) {
    const double cover = t.cover * 1e-4, exposure = t.exposure * 1e-4;
    const double x = (static_cast<double>(i) - ((k & 1) != 0 ? 0.5 : 0.0)) * cover;
    const double z = static_cast<double>(k) * exposure;
    return {x, x + cover, std::max(z - t.lap * 1e-4, t.least_z * 1e-4), z + exposure};
}
double line(i32 at, i32 slope, double z) { return at * 1e-4 + slope * 1e-5 * z; }
// How much of the tile's width is left at `z`.
double left_of(const LaidTiles& t, const Place& p, double z, double& from) {
    from = p.x0;
    double to = p.x1;
    if (t.cut) {
        const double a = line(t.left, t.left_slope, z), b = std::max(a, line(t.right, t.right_slope, z));
        from = std::clamp(p.x0, a, b);
        to = std::clamp(p.x1, a, b);
    }
    return to - from;
}
bool any_left(const LaidTiles& t, const Place& p) {
    double from = 0.0;
    // (Under half a centimetre is none: the cover over a cut edge hides it.)
    return p.z1 - p.z0 > 1e-3 && std::max(left_of(t, p, p.z0, from), left_of(t, p, p.z1, from)) > 0.005;
}

} // namespace

bool laid_tiles_ok(const LaidTiles& t) {
    const auto within = [](i32 v, i32 lo, i32 hi) { return v >= lo && v <= hi; };
    return within(t.cover, 50, 1'000'000) && within(t.exposure, 50, 1'000'000) && within(t.lap, 0, t.exposure) && within(t.across, 1, k_most_tiles_across) &&
           within(t.rows, 1, k_most_tiles_across) && within(t.first, -1'000'000, 1'000'000) && within(t.top, 0, 1'000'000) &&
           within(t.from_x, -k_most_tenths, k_most_tenths) && within(t.from_z, -k_most_tenths, k_most_tenths) && within(t.least_z, -k_most_tenths, k_most_tenths) &&
           (!t.cut || (within(t.left, -k_most_tenths, k_most_tenths) && within(t.right, -k_most_tenths, k_most_tenths) &&
                       within(t.left_slope, -2'000'000, 2'000'000) && within(t.right_slope, -2'000'000, 2'000'000)));
}

std::string laid_suffix(const LaidTiles& t) {
    std::string out(k_laid_marker);
    const i32 parts[] = {t.cover, t.exposure, t.lap, t.first, t.across, t.top, t.rows, t.from_x, t.from_z, t.least_z};
    for (usize i = 0; i < std::size(parts); ++i) out += (i > 0 ? "," : "") + std::to_string(parts[i]);
    if (t.cut) {
        out += ";";
        const i32 sides[] = {t.left, t.left_slope, t.right, t.right_slope};
        for (usize i = 0; i < std::size(sides); ++i) out += (i > 0 ? "," : "") + std::to_string(sides[i]);
    }
    return out;
}

std::optional<LaidTiles> laid_from(std::string_view text) {
    const char* at = text.data();
    const char* const end = at + text.size();
    LaidTiles t;
    i32* const parts[] = {&t.cover, &t.exposure, &t.lap, &t.first, &t.across, &t.top, &t.rows, &t.from_x, &t.from_z, &t.least_z};
    for (usize i = 0; i < std::size(parts); ++i) {
        if ((i > 0 && !read_mark(at, end, ',')) || !read_whole(at, end, *parts[i])) return std::nullopt;
    }
    if (at != end) {
        if (!read_mark(at, end, ';')) return std::nullopt;
        t.cut = true;
        i32* const sides[] = {&t.left, &t.left_slope, &t.right, &t.right_slope};
        for (usize i = 0; i < std::size(sides); ++i) {
            if ((i > 0 && !read_mark(at, end, ',')) || !read_whole(at, end, *sides[i])) return std::nullopt;
        }
        if (at != end) return std::nullopt;
    }
    if (!laid_tiles_ok(t)) return std::nullopt;
    return t;
}

usize laid_count(const LaidTiles& t) {
    usize n = 0;
    for (i32 k = t.top; k < t.top + t.rows; ++k) {
        for (i32 i = t.first; i < t.first + t.across; ++i) n += any_left(t, place_of(t, i, k)) ? usize{1} : usize{0};
    }
    return n;
}

float laid_height(const LaidTiles& t, float thick) {
    // (A tile's tail lies on the next one's head, which is itself a little up its own slope.)
    const float length = static_cast<float>(t.exposure + t.lap);
    return thick * (2.1f + static_cast<float>(t.lap) / length) + 0.001f;
}

void laid_box(const LaidTiles& t, float thick, Vec3& lo, Vec3& hi) {
    lo = Vec3{std::numeric_limits<float>::max(), 0.0f, std::numeric_limits<float>::max()};
    hi = Vec3{std::numeric_limits<float>::lowest(), laid_height(t, thick), std::numeric_limits<float>::lowest()};
    for (i32 k = t.top; k < t.top + t.rows; ++k) {
        for (i32 i = t.first; i < t.first + t.across; ++i) {
            const Place p = place_of(t, i, k);
            if (!any_left(t, p)) continue;
            for (const double z : {p.z0, p.z1}) {
                double from = 0.0;
                const double wide = left_of(t, p, z, from);
                lo.x = std::min(lo.x, static_cast<float>(from - t.from_x * 1e-4));
                hi.x = std::max(hi.x, static_cast<float>(from + wide - t.from_x * 1e-4));
                lo.z = std::min(lo.z, static_cast<float>(z - t.from_z * 1e-4));
                hi.z = std::max(hi.z, static_cast<float>(z - t.from_z * 1e-4));
            }
        }
    }
    if (lo.x > hi.x) lo = hi = Vec3{};
}

bool lay_tiles(geometry::TriangleMesh& tile, std::vector<u16>& materials, const LaidTiles& t, bool own_thickness) {
    if (!laid_tiles_ok(t) || tile.vertices.empty() || tile.indices.size() < 3) return false;
    Vec3 lo = tile.vertices.front().position, hi = lo;
    for (const geometry::Vertex& v : tile.vertices) {
        lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y), std::min(lo.z, v.position.z)};
        hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y), std::max(hi.z, v.position.z)};
    }
    const double sx = static_cast<double>(hi.x - lo.x), sy = static_cast<double>(hi.y - lo.y), sz = static_cast<double>(hi.z - lo.z);
    const usize count = laid_count(t);
    if (sx < 1e-6 || sz < 1e-6 || count == 0 || count * (tile.indices.size() / 3) > k_most_laid_triangles) return false;
    const double length = (t.exposure + t.lap) * 1e-4, cover = t.cover * 1e-4;
    const double up_by = own_thickness ? 1.0 : cover / sx; // (a file's tile in its own proportions)
    const double thick = sy * up_by;
    const double lift = thick * (1.0 + static_cast<double>(t.lap) * 1e-4 / length) + 0.001; // its tail's, over the slope
    geometry::TriangleMesh out;
    std::vector<u16> out_materials;
    out.vertices.reserve(count * tile.vertices.size());
    out.indices.reserve(count * tile.indices.size());
    if (!materials.empty()) out_materials.reserve(count * materials.size());
    for (i32 k = t.top; k < t.top + t.rows; ++k) {
        for (i32 i = t.first; i < t.first + t.across; ++i) {
            const Place p = place_of(t, i, k);
            if (!any_left(t, p)) continue;
            const auto base = static_cast<u32>(out.vertices.size());
            // No two lie quite alike: a few millimetres up or down the slope, a hair apart.
            const double slip = (static_cast<double>(chance(i, k, 1)) - 0.5) * 0.02 * length;
            const double raised = static_cast<double>(chance(i, k, 2)) * 0.1 * thick;
            const double tip = (static_cast<double>(chance(i, k, 3)) - 0.5) * 0.12 * thick; // one side higher
            const double deep = p.z1 - p.z0;
            const double climb = lift / length;
            for (const geometry::Vertex& had : tile.vertices) {
                geometry::Vertex v = had;
                const double along = (static_cast<double>(had.position.x - lo.x)) / sx, down = (static_cast<double>(had.position.z - lo.z)) / sz;
                const double z = p.z0 + deep * down;
                double from = 0.0;
                const double wide = left_of(t, p, z, from);
                // (A hair's gap to the next, its edges seen; none at a cut side.)
                const double gap = std::min(0.0015, wide * 0.1);
                const double x = from + gap + (wide - 2.0 * gap) * along;
                const double y = static_cast<double>(had.position.y - lo.y) * up_by + (z - (static_cast<double>(k) * t.exposure - t.lap) * 1e-4) * climb + raised + tip * (along - 0.5) * 2.0;
                v.position = {static_cast<float>(x - t.from_x * 1e-4), static_cast<float>(y), static_cast<float>(z + (k > 0 ? slip : 0.0) - t.from_z * 1e-4)};
                // Its normal by how it was scaled, then tipped with the tile.
                const double wx = std::max(wide, 1e-4) / sx, wz = deep / sz;
                Vec3 n = normalize_or_zero(Vec3{static_cast<float>(static_cast<double>(had.normal.x) / wx), static_cast<float>(static_cast<double>(had.normal.y) / up_by),
                                                static_cast<float>(static_cast<double>(had.normal.z) / wz)});
                n = normalize_or_zero(Vec3{n.x, n.y, n.z - static_cast<float>(climb) * n.y});
                if (length_squared(n) > 0.25f) v.normal = n;
                Vec3 g = normalize_or_zero(Vec3{static_cast<float>(static_cast<double>(had.tangent.x) * wx), static_cast<float>(static_cast<double>(had.tangent.y) * up_by),
                                                static_cast<float>(static_cast<double>(had.tangent.z) * wz)});
                g = normalize_or_zero(g - v.normal * dot(g, v.normal));
                if (length_squared(g) > 0.25f) v.tangent = g;
                out.vertices.push_back(v);
            }
            for (const u32 index : tile.indices) out.indices.push_back(base + index);
            out_materials.insert(out_materials.end(), materials.begin(), materials.end());
        }
    }
    tile = std::move(out);
    materials = std::move(out_materials);
    return true;
}

bool bend_ok(const Bend& b) {
    if (b.first > 2 || b.second > 2 || b.first == b.second) return false;
    for (usize i = 0; i < 2; ++i) {
        if (b.cells[i] < 1 || b.cells[i] > k_most_bend_cells || b.to[i] <= b.from[i] || b.from[i] < -1'000'000'000 || b.to[i] > 1'000'000'000) return false;
    }
    for (const i32 w : b.way) {
        if (w < -1'000'000'000 || w > 1'000'000'000) return false;
    }
    if (b.heights.size() != static_cast<usize>(b.cells[0] + 1) * static_cast<usize>(b.cells[1] + 1) || b.heights.size() > static_cast<usize>(k_most_bend_heights)) return false;
    return std::all_of(b.heights.begin(), b.heights.end(), [](i32 h) { return h >= -1'000'000 && h <= 1'000'000; });
}

std::string bend_suffix(const Bend& b) {
    static constexpr char names[] = {'x', 'y', 'z'};
    std::string out(k_bend_marker);
    out += names[b.first];
    out += names[b.second];
    for (const i32 v : {b.from[0], b.to[0], b.from[1], b.to[1], b.way[0], b.way[1], b.way[2], b.cells[0], b.cells[1]}) out += "," + std::to_string(v);
    for (usize i = 0; i < b.heights.size(); ++i) out += (i == 0 ? ":" : ",") + std::to_string(b.heights[i]);
    return out;
}

std::optional<Bend> bend_from(std::string_view text) {
    if (text.size() < 3) return std::nullopt;
    Bend b;
    for (usize i = 0; i < 2; ++i) {
        if (text[i] < 'x' || text[i] > 'z') return std::nullopt;
        (i == 0 ? b.first : b.second) = static_cast<u8>(text[i] - 'x');
    }
    const char* at = text.data() + 2;
    const char* const end = text.data() + text.size();
    for (i32* const part : {&b.from[0], &b.to[0], &b.from[1], &b.to[1], &b.way[0], &b.way[1], &b.way[2], &b.cells[0], &b.cells[1]}) {
        if (!read_mark(at, end, ',') || !read_whole(at, end, *part)) return std::nullopt;
    }
    while (at != end) {
        i32 h = 0;
        if (!read_mark(at, end, b.heights.empty() ? ':' : ',') || !read_whole(at, end, h)) return std::nullopt;
        b.heights.push_back(h);
        if (b.heights.size() > static_cast<usize>(k_most_bend_heights)) return std::nullopt;
    }
    if (!bend_ok(b)) return std::nullopt;
    return b;
}

namespace {

struct Over {
    usize cell[2];
    float in[2]; // 0 to 1 across the cell
    bool past[2]; // off the grid: as at its edge
};
Over over(const Bend& b, const Vec3& p) {
    Over o{};
    for (usize i = 0; i < 2; ++i) {
        const float from = static_cast<float>(b.from[i]) * 1e-5f, to = static_cast<float>(b.to[i]) * 1e-5f;
        const float cells = static_cast<float>(b.cells[i]);
        const float at = (axis(p, i == 0 ? b.first : b.second) - from) / (to - from) * cells;
        o.past[i] = !(at >= -1e-3f && at <= cells + 1e-3f);
        const float held = std::isfinite(at) ? std::clamp(at, 0.0f, cells) : 0.0f;
        o.cell[i] = std::min(static_cast<usize>(held), static_cast<usize>(b.cells[i] - 1));
        o.in[i] = held - static_cast<float>(o.cell[i]);
    }
    return o;
}
float height(const Bend& b, i32 i, i32 k) {
    i = std::clamp(i, 0, b.cells[0]);
    k = std::clamp(k, 0, b.cells[1]);
    return static_cast<float>(b.heights[static_cast<usize>(k) * static_cast<usize>(b.cells[0] + 1) + static_cast<usize>(i)]) * 1e-3f;
}

// How the heights run there, a metre along each axis: between the grid's points' own (each by its two neighbours), so the
// light runs smoothly over the cells' edges.
void run_at(const Bend& b, const Vec3& p, float (&run)[2]) {
    const Over o = over(b, p);
    for (usize way = 0; way < 2; ++way) {
        const float size = static_cast<float>(b.to[way] - b.from[way]) * 1e-5f / static_cast<float>(b.cells[way]);
        const auto at = [&](i32 i, i32 k) {
            const i32 n = way == 0 ? i : k;
            const bool first = n <= 0, last = n >= b.cells[way];
            const i32 di = way == 0 ? 1 : 0, dk = way == 0 ? 0 : 1;
            const float a = first ? height(b, i, k) : height(b, i - di, k - dk), c = last ? height(b, i, k) : height(b, i + di, k + dk);
            return (c - a) / (size * (first || last ? 1.0f : 2.0f));
        };
        const auto i = static_cast<i32>(o.cell[0]), k = static_cast<i32>(o.cell[1]);
        const float low = at(i, k) + (at(i + 1, k) - at(i, k)) * o.in[0];
        const float high = at(i, k + 1) + (at(i + 1, k + 1) - at(i, k + 1)) * o.in[0];
        run[way] = o.past[way] ? 0.0f : low + (high - low) * o.in[1];
    }
}

} // namespace

float bend_at(const Bend& b, const Vec3& p) {
    const Over o = over(b, p);
    const auto i = static_cast<i32>(o.cell[0]), k = static_cast<i32>(o.cell[1]);
    const float low = height(b, i, k) + (height(b, i + 1, k) - height(b, i, k)) * o.in[0];
    const float high = height(b, i, k + 1) + (height(b, i + 1, k + 1) - height(b, i, k + 1)) * o.in[0];
    return low + (high - low) * o.in[1];
}

bool bend_mesh(geometry::TriangleMesh& mesh, std::vector<u16>& materials, const Bend& b) {
    if (!bend_ok(b)) return false;
    // Parted: an edge longer than a cell either way is halved, by both its triangles alike (by its ends' places, which a
    // seam's two edges share), until none is.
    const float cell[2] = {static_cast<float>(b.to[0] - b.from[0]) * 1e-5f / static_cast<float>(b.cells[0]), static_cast<float>(b.to[1] - b.from[1]) * 1e-5f / static_cast<float>(b.cells[1])};
    const auto long_edge = [&](u32 x, u32 y) {
        const Vec3 &p = mesh.vertices[x].position, &q = mesh.vertices[y].position;
        return std::abs(axis(p, b.first) - axis(q, b.first)) > cell[0] * 1.01f || std::abs(axis(p, b.second) - axis(q, b.second)) > cell[1] * 1.01f;
    };
    const bool numbered = !materials.empty();
    for (int pass = 0; pass < 12; ++pass) {
        std::unordered_map<u64, u32> halves;
        const auto half = [&](u32 x, u32 y) {
            const u64 key = (static_cast<u64>(std::min(x, y)) << 32) | std::max(x, y);
            const auto [found, made] = halves.try_emplace(key, static_cast<u32>(mesh.vertices.size()));
            if (made) {
                const geometry::Vertex &p = mesh.vertices[x], &q = mesh.vertices[y];
                geometry::Vertex m = p;
                m.position = (p.position + q.position) * 0.5f;
                m.normal = normalize_or_zero(p.normal + q.normal);
                if (length_squared(m.normal) < 0.25f) m.normal = p.normal;
                m.tangent = normalize_or_zero(p.tangent + q.tangent);
                if (length_squared(m.tangent) < 0.25f) m.tangent = p.tangent;
                m.uv = {(p.uv.u + q.uv.u) * 0.5f, (p.uv.v + q.uv.v) * 0.5f};
                mesh.vertices.push_back(m);
            }
            return found->second;
        };
        std::vector<u32> next;
        std::vector<u16> next_materials;
        next.reserve(mesh.indices.size());
        bool any = false;
        for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
            const u32 v[3] = {mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
            if (v[0] >= mesh.vertices.size() || v[1] >= mesh.vertices.size() || v[2] >= mesh.vertices.size()) return false;
            const usize before = next.size();
            const auto add = [&](u32 x, u32 y, u32 z) { next.insert(next.end(), {x, y, z}); };
            const bool cut[3] = {long_edge(v[0], v[1]), long_edge(v[1], v[2]), long_edge(v[2], v[0])};
            const int n = static_cast<int>(cut[0]) + static_cast<int>(cut[1]) + static_cast<int>(cut[2]);
            if (n == 0) {
                add(v[0], v[1], v[2]);
            } else {
                any = true;
                // (Turned so that the cut edge, or the one not cut of two, comes first.)
                usize r = 0;
                if (n == 1) r = cut[0] ? 0 : cut[1] ? 1 : 2;
                if (n == 2) r = !cut[0] ? 0 : !cut[1] ? 1 : 2;
                const u32 p = v[r], q = v[(r + 1) % 3], s = v[(r + 2) % 3];
                if (n == 1) {
                    const u32 m = half(p, q);
                    add(p, m, s);
                    add(m, q, s);
                } else if (n == 2) {
                    const u32 m = half(q, s), o = half(s, p);
                    add(p, q, m);
                    add(p, m, o);
                    add(o, m, s);
                } else {
                    const u32 a = half(p, q), c = half(q, s), d = half(s, p);
                    add(p, a, d);
                    add(a, q, c);
                    add(d, c, s);
                    add(a, c, d);
                }
            }
            if (numbered) next_materials.insert(next_materials.end(), (next.size() - before) / 3, materials[std::min(t / 3, materials.size() - 1)]);
        }
        if (next.size() / 3 > k_most_bent_triangles) return false;
        mesh.indices = std::move(next);
        if (numbered) materials = std::move(next_materials);
        if (!any) break;
    }
    const Vec3 way{static_cast<float>(b.way[0]) * 1e-5f, static_cast<float>(b.way[1]) * 1e-5f, static_cast<float>(b.way[2]) * 1e-5f};
    for (geometry::Vertex& v : mesh.vertices) {
        float run[2];
        run_at(b, v.position, run);
        Vec3 slope{};
        axis(slope, b.first) += run[0];
        axis(slope, b.second) += run[1];
        v.position = v.position + way * bend_at(b, v.position);
        // (The move's own change of a small step: a normal by its inverse turned over, what lies in the face by itself.)
        const float across = 1.0f + dot(way, slope);
        if (std::abs(across) > 1e-3f) {
            const Vec3 n = normalize_or_zero(v.normal - slope * (dot(way, v.normal) / across));
            if (length_squared(n) > 0.25f) v.normal = n;
        }
        Vec3 g = v.tangent + way * dot(slope, v.tangent);
        g = normalize_or_zero(g - v.normal * dot(g, v.normal));
        if (length_squared(g) > 0.25f) v.tangent = g;
    }
    return true;
}

std::optional<BentName> bent_name(std::string_view path) {
    BentName out;
    std::string_view rest = path;
    if (const usize at = rest.rfind(k_bend_marker); at != std::string_view::npos) {
        out.bend = bend_from(rest.substr(at + k_bend_marker.size()));
        if (!out.bend) return std::nullopt;
        rest = rest.substr(0, at);
    }
    if (const usize at = rest.rfind(k_laid_marker); at != std::string_view::npos) {
        out.laid = laid_from(rest.substr(at + k_laid_marker.size()));
        if (!out.laid) return std::nullopt;
        rest = rest.substr(0, at);
    }
    if ((!out.bend && !out.laid) || rest.empty() || rest.find(k_bend_marker) != std::string_view::npos || rest.find(k_laid_marker) != std::string_view::npos) return std::nullopt;
    out.mesh = std::string(rest);
    return out;
}

} // namespace giant::editor
