#include "blockout.h"

#include "giant/ai/json.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>

namespace giant::editor {

namespace {

constexpr std::array<const char*, k_block_shape_count> k_shape_names = {"box", "ramp", "stairs", "cylinder", "doorway", "window", "arch", "room"};
constexpr std::array<const char*, k_block_faces> k_face_names = {"+x", "-x", "+y", "-y", "+z", "-z"};

constexpr float k_least_mm = 10.0f;      // k_least_block
constexpr float k_most_mm = 10000000.0f; // k_most_block
constexpr float k_jamb = 0.02f;          // metres of wall kept beside and over an opening at least
constexpr u32 k_default_sides = 16;
constexpr u32 k_arch_segments = 16;      // round an arch's half circle
constexpr float k_default_wall = 0.2f;

u32 mm(float metres) { return static_cast<u32>(std::clamp(std::round(std::fabs(metres) * 1000.0f), 0.0f, k_most_mm)); }
float metres(u32 millimetres) { return static_cast<float>(millimetres) * 0.001f; }

bool has_opening(BlockShape s) { return s == BlockShape::doorway || s == BlockShape::window || s == BlockShape::arch || s == BlockShape::room; }

// Reads a whole number at `at` (no sign, no leading zero but "0" itself); moves `at` past it.
std::optional<u32> read_number(const char*& at, const char* end) {
    if (at == end || *at < '0' || *at > '9') return std::nullopt;
    u32 value = 0;
    const auto [next, failed] = std::from_chars(at, end, value);
    if (failed != std::errc{}) return std::nullopt;
    at = next;
    return value;
}

} // namespace

const char* to_string(BlockShape shape) { return k_shape_names[static_cast<usize>(shape)]; }

std::optional<BlockShape> block_shape_from_string(std::string_view name) {
    for (usize i = 0; i < k_shape_names.size(); ++i) {
        if (name == k_shape_names[i]) return static_cast<BlockShape>(i);
    }
    return std::nullopt;
}

const char* to_string(BlockFace face) { return k_face_names[static_cast<usize>(face)]; }

std::optional<BlockFace> block_face_from_string(std::string_view name) {
    for (usize i = 0; i < k_face_names.size(); ++i) {
        if (name == k_face_names[i]) return static_cast<BlockFace>(i);
    }
    return std::nullopt;
}

std::string block_path(const Block& b) {
    const auto side = [](float m) { return std::to_string(std::clamp(mm(m), static_cast<u32>(k_least_mm), static_cast<u32>(k_most_mm))); };
    std::string path = std::string(k_block_prefix) + to_string(b.shape) + "/" + side(b.size.x) + "x" + side(b.size.y) + "x" + side(b.size.z);
    if (b.shape == BlockShape::stairs && b.steps != 0) path += "/n" + std::to_string(std::min(b.steps, k_most_steps));
    if (b.shape == BlockShape::cylinder && b.sides != 0) path += "/s" + std::to_string(std::clamp(b.sides, 3u, k_most_sides));
    if (has_opening(b.shape) && (mm(b.opening_width) != 0 || mm(b.opening_height) != 0)) {
        path += "/o" + std::to_string(mm(b.opening_width)) + "x" + std::to_string(mm(b.opening_height));
    }
    if (b.shape == BlockShape::window && mm(b.sill) != 0) path += "/l" + std::to_string(mm(b.sill));
    if (b.shape == BlockShape::room) {
        if (mm(b.wall) != 0) path += "/t" + std::to_string(mm(b.wall));
        if (b.ceiling) path += "/c";
        if (b.door) path += "/d";
    }
    return path;
}

std::optional<Block> block_from_path(std::string_view path) {
    if (!path.starts_with(k_block_prefix)) return std::nullopt;
    std::string_view rest = path.substr(k_block_prefix.size());
    const usize slash = rest.find('/');
    if (slash == std::string_view::npos) return std::nullopt;
    const std::optional<BlockShape> shape = block_shape_from_string(rest.substr(0, slash));
    if (!shape) return std::nullopt;
    Block b;
    b.shape = *shape;
    const char* at = rest.data() + slash + 1;
    const char* const end = rest.data() + rest.size();
    std::array<u32, 3> size{};
    for (usize i = 0; i < 3; ++i) {
        if (i > 0 && (at == end || *at++ != 'x')) return std::nullopt;
        const std::optional<u32> v = read_number(at, end);
        if (!v || static_cast<float>(*v) < k_least_mm || static_cast<float>(*v) > k_most_mm) return std::nullopt;
        size[i] = *v;
    }
    b.size = {metres(size[0]), metres(size[1]), metres(size[2])};
    while (at != end) {
        if (*at++ != '/' || at == end) return std::nullopt;
        const char key = *at++;
        switch (key) {
        case 'n': {
            const std::optional<u32> v = read_number(at, end);
            if (!v || *v == 0 || *v > k_most_steps) return std::nullopt;
            b.steps = *v;
            break;
        }
        case 's': {
            const std::optional<u32> v = read_number(at, end);
            if (!v || *v < 3 || *v > k_most_sides) return std::nullopt;
            b.sides = *v;
            break;
        }
        case 'o': {
            const std::optional<u32> w = read_number(at, end);
            if (!w || at == end || *at++ != 'x') return std::nullopt;
            const std::optional<u32> h = read_number(at, end);
            if (!h) return std::nullopt;
            b.opening_width = metres(*w);
            b.opening_height = metres(*h);
            break;
        }
        case 'l': {
            const std::optional<u32> v = read_number(at, end);
            if (!v) return std::nullopt;
            b.sill = metres(*v);
            break;
        }
        case 't': {
            const std::optional<u32> v = read_number(at, end);
            if (!v) return std::nullopt;
            b.wall = metres(*v);
            break;
        }
        case 'c': b.ceiling = true; break;
        case 'd': b.door = true; break;
        default: return std::nullopt;
        }
    }
    // One name a block: only as block_path writes it (no parts out of order, twice, or of another shape).
    if (block_path(b) != path) return std::nullopt;
    return b;
}

Block resolved(const Block& block) {
    Block b = block;
    const float w = b.size.x, h = b.size.y;
    if (b.shape == BlockShape::stairs && b.steps == 0) {
        b.steps = static_cast<u32>(std::clamp(std::round(h / k_step_height), 1.0f, static_cast<float>(k_most_steps)));
    }
    if (b.shape == BlockShape::cylinder && b.sides == 0) b.sides = k_default_sides;
    if (b.shape == BlockShape::room && b.wall <= 0.0f) b.wall = std::min({k_default_wall, b.size.x * 0.25f, b.size.z * 0.25f, h * 0.25f});
    if (!has_opening(b.shape) || (b.shape == BlockShape::room && !b.door)) return b;
    // Defaults that fit the wall (a person's size where there is room for one).
    const float floor = b.shape == BlockShape::room ? b.wall : 0.0f;
    const float roof = b.shape == BlockShape::room && b.ceiling ? b.wall : 0.0f;
    const float span = b.shape == BlockShape::room ? w - 2.0f * b.wall : w;
    const float room_up = h - floor - roof;
    if (b.shape == BlockShape::window && b.sill <= 0.0f) b.sill = std::min(0.9f, room_up * 0.35f);
    const float up = room_up - (b.shape == BlockShape::window ? b.sill : 0.0f);
    if (b.opening_width <= 0.0f) b.opening_width = std::min(b.shape == BlockShape::arch ? 1.2f : 1.0f, span * 0.6f);
    if (b.opening_height <= 0.0f) {
        const float want = b.shape == BlockShape::window ? 1.2f : b.shape == BlockShape::arch ? 2.6f : 2.1f;
        b.opening_height = std::min(want, up * 0.8f);
        if (b.shape == BlockShape::arch) b.opening_height = std::max(b.opening_height, std::min(b.opening_width * 0.5f, up - k_jamb));
    }
    return b;
}

PlayerCan reach_of(float rise, const PlayerReach& reach) {
    if (!(rise > reach.step + 1e-4f)) return PlayerCan::walk;
    return rise > reach.jump + 1e-4f ? PlayerCan::climb : PlayerCan::jump;
}

ReachSaid reach_text(const Block& block, const PlayerReach& reach) {
    const Block r = resolved(block);
    char text[96];
    const auto said = [&](PlayerCan can, const char* what) {
        static const char* const k_ways[] = {"walk", "jump", "climb"};
        std::snprintf(text, sizeof text, what, k_ways[static_cast<usize>(can)]);
        return ReachSaid{can, text};
    };
    switch (r.shape) {
    case BlockShape::room: return {};
    case BlockShape::stairs: {
        const float rise = r.size.y / static_cast<float>(std::max<u32>(r.steps, 1));
        const PlayerCan can = reach_of(rise, reach);
        if (can == PlayerCan::walk) return {can, "walk up"};
        std::snprintf(text, sizeof text, "%s each step (%.0f cm; walks %.0f cm)", can == PlayerCan::jump ? "jump" : "climb", rise * 100.0f,
                      reach.step * 100.0f);
        return {can, text};
    }
    case BlockShape::ramp: {
        const float degrees = std::atan2(r.size.y, std::max(r.size.x, 1e-4f)) * 57.29578f;
        if (degrees <= reach.slope_degrees + 1e-3f) return {PlayerCan::walk, "walk up"};
        const PlayerCan can = reach_of(r.size.y, reach);
        if (can == PlayerCan::walk) return {can, "walk up"}; // (low enough to step onto)
        std::snprintf(text, sizeof text, "too steep to walk (%.0f deg): %s up", degrees, can == PlayerCan::jump ? "jump" : "climb");
        return {can, text};
    }
    case BlockShape::doorway:
    case BlockShape::arch:
        if (r.opening_height + 1e-4f >= reach.height) return {PlayerCan::walk, "walk through"};
        return {PlayerCan::climb, "too low to walk through"};
    case BlockShape::window: return said(reach_of(r.sill, reach), "%s through");
    case BlockShape::box:
    case BlockShape::cylinder: break;
    }
    return said(reach_of(r.size.y, reach), "%s up");
}

std::string block_problem(const Block& block) {
    for (const float s : {block.size.x, block.size.y, block.size.z}) {
        if (!(s >= k_least_block - 0.0005f && s <= k_most_block)) return "each side 0.01 to 10,000 m";
    }
    if (block.steps > k_most_steps) return "stairs have 1 to 256 steps";
    if (block.sides != 0 && (block.sides < 3 || block.sides > k_most_sides)) return "a cylinder has 3 to 128 sides";
    const Block b = resolved(block);
    if (b.shape == BlockShape::room) {
        if (2.0f * b.wall >= b.size.x - k_jamb || 2.0f * b.wall >= b.size.z - k_jamb) return "the room's walls are thicker than it is wide";
        if (b.wall * (b.ceiling ? 2.0f : 1.0f) >= b.size.y - k_jamb) return "the room's floor and ceiling leave no room";
        if (!b.door) return {};
    }
    if (!has_opening(b.shape)) return {};
    const float floor = b.shape == BlockShape::room ? b.wall : 0.0f;
    const float roof = b.shape == BlockShape::room && b.ceiling ? b.wall : 0.0f;
    const float span = b.shape == BlockShape::room ? b.size.x - 2.0f * b.wall : b.size.x;
    if (!(b.opening_width > 0.0f) || b.opening_width > span - 2.0f * k_jamb) return "the opening is wider than its wall leaves room for";
    const float sill = b.shape == BlockShape::window ? b.sill : 0.0f;
    if (!(b.opening_height > 0.0f) || floor + sill + b.opening_height > b.size.y - roof - k_jamb) return "the opening is taller than its wall leaves room for";
    if (b.shape == BlockShape::arch && b.opening_height < b.opening_width * 0.5f) return "an arch's opening must be at least half as tall as it is wide (its round top)";
    return {};
}

namespace {

// Triangles as they are built: each face's uvs are metres from the block's low corner, laid by the axis the
// face looks along most (so a grid cell is a metre on every face).
class Builder {
public:
    Builder(const Vec3& lo, const Vec3& hi) : m_lo(lo), m_hi(hi) {}

    // A flat polygon (convex, its corners in order either way round): wound so its front looks along `out`.
    void face(std::initializer_list<Vec3> corners, const Vec3& out) { polygon(std::vector<Vec3>(corners), out); }
    // (Not convex is fine too where its first corner sees all of it.)
    void polygon(std::vector<Vec3> p, const Vec3& out) {
        if (p.size() < 3) return;
        Vec3 n{};
        for (usize i = 1; i + 1 < p.size(); ++i) n = n + cross(p[i] - p[0], p[i + 1] - p[0]);
        if (length(n) < 1e-10f) return; // (no area)
        if (dot(n, out) < 0.0f) std::reverse(p.begin() + 1, p.end()); // (the first stays first)
        n = normalize_or_zero(dot(n, out) < 0.0f ? n * -1.0f : n);
        const u32 base = static_cast<u32>(m_mesh.vertices.size());
        for (const Vec3& q : p) m_mesh.vertices.push_back({q, n, uv(q, n)});
        for (u32 i = 1; i + 1 < p.size(); ++i) {
            for (const u32 k : {0u, i, i + 1}) m_mesh.indices.push_back(base + k);
        }
    }

    void box(const Vec3& lo, const Vec3& hi) {
        if (!(hi.x - lo.x > 1e-6f && hi.y - lo.y > 1e-6f && hi.z - lo.z > 1e-6f)) return;
        face({{hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {hi.x, lo.y, hi.z}}, {1, 0, 0});
        face({{lo.x, lo.y, lo.z}, {lo.x, hi.y, lo.z}, {lo.x, hi.y, hi.z}, {lo.x, lo.y, hi.z}}, {-1, 0, 0});
        face({{lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}}, {0, 1, 0});
        face({{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z}}, {0, -1, 0});
        face({{lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}}, {0, 0, 1});
        face({{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {lo.x, hi.y, lo.z}}, {0, 0, -1});
    }

    // One closed skin round the cells of a grid that are solid: a quad for each side of a solid cell with nothing
    // beyond it. Cells share their cut lines, so every quad's sides and corners are its neighbours' too: nothing
    // hidden inside, and a loop cut runs on from face to face.
    template <typename Solid>
    void cells(const std::vector<float>& xs, const std::vector<float>& ys, const std::vector<float>& zs, Solid solid) {
        const std::array<i32, 3> n{static_cast<i32>(xs.size()) - 1, static_cast<i32>(ys.size()) - 1, static_cast<i32>(zs.size()) - 1};
        const auto full = [&](i32 i, i32 j, i32 k) { return i >= 0 && j >= 0 && k >= 0 && i < n[0] && j < n[1] && k < n[2] && solid(i, j, k); };
        for (i32 k = 0; k < n[2]; ++k) {
            for (i32 j = 0; j < n[1]; ++j) {
                for (i32 i = 0; i < n[0]; ++i) {
                    if (!full(i, j, k)) continue;
                    const Vec3 a{xs[static_cast<usize>(i)], ys[static_cast<usize>(j)], zs[static_cast<usize>(k)]};
                    const Vec3 b{xs[static_cast<usize>(i) + 1], ys[static_cast<usize>(j) + 1], zs[static_cast<usize>(k) + 1]};
                    for (const float side : {-1.0f, 1.0f}) {
                        const i32 d = side > 0.0f ? 1 : -1;
                        const float x = side > 0.0f ? b.x : a.x, y = side > 0.0f ? b.y : a.y, z = side > 0.0f ? b.z : a.z;
                        if (!full(i + d, j, k)) face({{x, a.y, a.z}, {x, b.y, a.z}, {x, b.y, b.z}, {x, a.y, b.z}}, {side, 0, 0});
                        if (!full(i, j + d, k)) face({{a.x, y, a.z}, {b.x, y, a.z}, {b.x, y, b.z}, {a.x, y, b.z}}, {0, side, 0});
                        if (!full(i, j, k + d)) face({{a.x, a.y, z}, {b.x, a.y, z}, {b.x, b.y, z}, {a.x, b.y, z}}, {0, 0, side});
                    }
                }
            }
        }
    }

    // A wall (the box lo..hi, its face along x and y) with an opening through it along z, x from ox0 to ox1, as
    // high as `top` in the middle and round above: a half circle.
    void arch(const Vec3& lo, const Vec3& hi, float ox0, float ox1, float top) {
        const float r = (ox1 - ox0) * 0.5f;
        const float cx = (ox0 + ox1) * 0.5f;
        const float cy = top - r; // where the round begins: the piers are cut there, so its corners are theirs too
        const bool straight = cy > lo.y + 1e-4f;
        const float foot = straight ? cy : lo.y;
        for (const bool left : {true, false}) {
            const float x0 = left ? lo.x : ox1, x1 = left ? ox0 : hi.x;
            const float in = left ? 1.0f : -1.0f; // toward the opening
            const float inner = left ? x1 : x0, outer = left ? x0 : x1;
            for (const bool low : {true, false}) {
                if (low && !straight) continue;
                const float y0 = low ? lo.y : foot, y1 = low ? foot : hi.y;
                face({{x0, y0, lo.z}, {x1, y0, lo.z}, {x1, y1, lo.z}, {x0, y1, lo.z}}, {0, 0, -1});
                face({{x0, y0, hi.z}, {x1, y0, hi.z}, {x1, y1, hi.z}, {x0, y1, hi.z}}, {0, 0, 1});
                face({{outer, y0, lo.z}, {outer, y1, lo.z}, {outer, y1, hi.z}, {outer, y0, hi.z}}, {-in, 0, 0});
                if (low) face({{inner, y0, lo.z}, {inner, y1, lo.z}, {inner, y1, hi.z}, {inner, y0, hi.z}}, {in, 0, 0});
            }
            face({{x0, lo.y, lo.z}, {x1, lo.y, lo.z}, {x1, lo.y, hi.z}, {x0, lo.y, hi.z}}, {0, -1, 0});
            face({{x0, hi.y, lo.z}, {x1, hi.y, lo.z}, {x1, hi.y, hi.z}, {x0, hi.y, hi.z}}, {0, 1, 0});
        }
        const auto round = [&](u32 k) {
            const float a = k_pi * static_cast<float>(k) / static_cast<float>(k_arch_segments);
            // (From the left side to the right; the ends exactly at the opening's sides.)
            if (k == 0 || k == k_arch_segments) return Vec3{k == 0 ? ox0 : ox1, foot, 0.0f};
            return Vec3{cx - r * std::cos(a), cy + r * std::sin(a), 0.0f};
        };
        // Over it a strip of the wall for each piece of the round.
        for (u32 k = 0; k < k_arch_segments; ++k) {
            const Vec3 a = round(k), b = round(k + 1);
            for (const float z : {lo.z, hi.z}) {
                face({{a.x, a.y, z}, {b.x, b.y, z}, {b.x, hi.y, z}, {a.x, hi.y, z}}, {0.0f, 0.0f, z == lo.z ? -1.0f : 1.0f});
            }
            face({{a.x, hi.y, lo.z}, {b.x, hi.y, lo.z}, {b.x, hi.y, hi.z}, {a.x, hi.y, hi.z}}, {0, 1, 0});
            const Vec3 in{cx - (a.x + b.x) * 0.5f, cy - (a.y + b.y) * 0.5f, 0.0f}; // toward the round's middle
            face({{a.x, a.y, lo.z}, {b.x, b.y, lo.z}, {b.x, b.y, hi.z}, {a.x, a.y, hi.z}}, in);
        }
    }

    // A cylinder on the footprint's ellipse, its sides smooth.
    void cylinder(const Vec3& size, u32 sides) {
        const float rx = size.x * 0.5f, rz = size.z * 0.5f, h = size.y;
        std::vector<Vec3> ring(sides + 1);
        std::vector<float> along(sides + 1, 0.0f); // metres round it, for the side's uvs
        for (u32 i = 0; i <= sides; ++i) {
            const float a = 2.0f * k_pi * static_cast<float>(i % sides) / static_cast<float>(sides);
            ring[i] = {rx * std::cos(a), 0.0f, rz * std::sin(a)};
            if (i > 0) along[i] = along[i - 1] + length(ring[i] - ring[i - 1]);
        }
        const u32 base = static_cast<u32>(m_mesh.vertices.size());
        for (u32 i = 0; i <= sides; ++i) {
            const Vec3 n = normalize_or_zero(Vec3{ring[i].x / (rx * rx), 0.0f, ring[i].z / (rz * rz)});
            m_mesh.vertices.push_back({ring[i], n, {along[i], 0.0f}});
            m_mesh.vertices.push_back({{ring[i].x, h, ring[i].z}, n, {along[i], -h}});
        }
        for (u32 i = 0; i < sides; ++i) {
            const u32 a = base + 2 * i, b = a + 2;
            // (Round the ring from +x toward +z: outside, a, a's top, b's top winds counter-clockwise.)
            for (const u32 k : {a, a + 1, b + 1, a, b + 1, b}) m_mesh.indices.push_back(k);
        }
        for (const float y : {0.0f, h}) {
            const Vec3 n{0.0f, y > 0.0f ? 1.0f : -1.0f, 0.0f};
            const u32 middle = static_cast<u32>(m_mesh.vertices.size());
            m_mesh.vertices.push_back({{0.0f, y, 0.0f}, n, uv({0.0f, y, 0.0f}, n)});
            for (u32 i = 0; i < sides; ++i) {
                const Vec3 p{ring[i].x, y, ring[i].z};
                m_mesh.vertices.push_back({p, n, uv(p, n)});
            }
            for (u32 i = 0; i < sides; ++i) {
                const u32 a = middle + 1 + i, b = middle + 1 + (i + 1) % sides;
                if (y > 0.0f) {
                    for (const u32 k : {middle, b, a}) m_mesh.indices.push_back(k);
                } else {
                    for (const u32 k : {middle, a, b}) m_mesh.indices.push_back(k);
                }
            }
        }
    }

    geometry::TriangleMesh take() {
        geometry::generate_tangents(m_mesh);
        return std::move(m_mesh);
    }

private:
    geometry::TexCoord uv(const Vec3& p, const Vec3& n) const {
        const Vec3 a{std::fabs(n.x), std::fabs(n.y), std::fabs(n.z)};
        const Vec3 d = p - m_lo;
        // (v runs down the picture: up the face is -v, so lines count from the block's bottom.)
        if (a.y >= a.x && a.y >= a.z) return {d.x, d.z};
        if (a.x >= a.z) return {d.z, -d.y};
        return {d.x, -d.y};
    }

    Vec3 m_lo, m_hi;
    geometry::TriangleMesh m_mesh;
};

} // namespace

geometry::ImportResult block_import(const Block& block) {
    const Block b = resolved(block);
    const Vec3 lo = block_lo(b), hi = block_hi(b);
    const float w = b.size.x, h = b.size.y;
    Builder out(lo, hi);
    switch (b.shape) {
    case BlockShape::box: out.box(lo, hi); break;
    case BlockShape::ramp: {
        // Rising toward +x: nothing at its low end, its full height at its high end.
        for (const float z : {lo.z, hi.z}) out.face({{lo.x, 0.0f, z}, {hi.x, 0.0f, z}, {hi.x, h, z}}, {0.0f, 0.0f, z == lo.z ? -1.0f : 1.0f});
        out.face({{lo.x, 0.0f, lo.z}, {hi.x, 0.0f, lo.z}, {hi.x, 0.0f, hi.z}, {lo.x, 0.0f, hi.z}}, {0, -1, 0});
        out.face({{hi.x, 0.0f, lo.z}, {hi.x, h, lo.z}, {hi.x, h, hi.z}, {hi.x, 0.0f, hi.z}}, {1, 0, 0});
        out.face({{lo.x, 0.0f, lo.z}, {hi.x, h, lo.z}, {hi.x, h, hi.z}, {lo.x, 0.0f, hi.z}}, {-h, w, 0.0f});
        break;
    }
    case BlockShape::stairs: {
        // (Each line worked out once: what two faces share is the same number in both.)
        const auto part = [&b](float whole, u32 i) { return i == b.steps ? whole : whole * static_cast<float>(i) / static_cast<float>(b.steps); };
        const auto at_x = [&](u32 i) { return i == b.steps ? hi.x : lo.x + part(w, i); };
        for (u32 i = 0; i < b.steps; ++i) {
            const float x0 = at_x(i), x1 = at_x(i + 1), y0 = part(h, i), y1 = part(h, i + 1);
            out.face({{x0, y1, lo.z}, {x1, y1, lo.z}, {x1, y1, hi.z}, {x0, y1, hi.z}}, {0, 1, 0});   // its tread
            out.face({{x0, y0, lo.z}, {x0, y1, lo.z}, {x0, y1, hi.z}, {x0, y0, hi.z}}, {-1, 0, 0});  // its riser
        }
        // Each side one face: from the back's foot, which sees all of it, along the bottom and up the steps.
        for (const float z : {lo.z, hi.z}) {
            std::vector<Vec3> side{{hi.x, 0.0f, z}, {lo.x, 0.0f, z}};
            for (u32 i = 0; i < b.steps; ++i) {
                side.push_back({at_x(i), part(h, i + 1), z});
                side.push_back({at_x(i + 1), part(h, i + 1), z});
            }
            out.polygon(std::move(side), {0.0f, 0.0f, z == lo.z ? -1.0f : 1.0f});
        }
        out.face({{hi.x, 0.0f, lo.z}, {hi.x, h, lo.z}, {hi.x, h, hi.z}, {hi.x, 0.0f, hi.z}}, {1, 0, 0});
        out.face({{lo.x, 0.0f, lo.z}, {hi.x, 0.0f, lo.z}, {hi.x, 0.0f, hi.z}, {lo.x, 0.0f, hi.z}}, {0, -1, 0});
        break;
    }
    case BlockShape::cylinder: out.cylinder(b.size, b.sides); break;
    case BlockShape::doorway:
    case BlockShape::window: {
        const float ow = b.opening_width * 0.5f;
        const bool window = b.shape == BlockShape::window && b.sill > 1e-4f;
        std::vector<float> ys{lo.y};
        if (window) ys.push_back(b.sill);
        ys.push_back((window ? b.sill : 0.0f) + b.opening_height);
        ys.push_back(hi.y);
        out.cells({lo.x, -ow, ow, hi.x}, ys, {lo.z, hi.z}, [&](i32 i, i32 j, i32) { return i != 1 || j != (window ? 1 : 0); });
        break;
    }
    case BlockShape::arch: out.arch(lo, hi, -b.opening_width * 0.5f, b.opening_width * 0.5f, b.opening_height); break;
    case BlockShape::room: {
        const float t = b.wall;
        const float top = b.ceiling ? h - t : h;
        std::vector<float> xs{lo.x, lo.x + t}, ys{lo.y, t};
        if (b.door) {
            xs.insert(xs.end(), {-b.opening_width * 0.5f, b.opening_width * 0.5f});
            ys.push_back(t + b.opening_height);
        }
        xs.insert(xs.end(), {hi.x - t, hi.x});
        ys.push_back(top);
        if (b.ceiling) ys.push_back(h);
        const i32 last_x = static_cast<i32>(xs.size()) - 2, last_y = static_cast<i32>(ys.size()) - 2;
        out.cells(xs, ys, {lo.z, lo.z + t, hi.z - t, hi.z}, [&](i32 i, i32 j, i32 k) {
            if (j == 0 || (b.ceiling && j == last_y)) return true;     // floor and ceiling
            if (b.door && k == 0 && i == 2 && j == 1) return false;    // the doorway, in the front wall
            return i == 0 || i == last_x || k != 1;                    // the walls
        });
        break;
    }
    }
    geometry::ImportResult r;
    r.mesh = out.take();
    r.has_uvs = true;
    r.triangle_materials.assign(r.mesh.indices.size() / 3, 0);
    r.materials.emplace_back();
    r.materials.back().name = "Blockout";
    r.materials.back().triangles = r.triangle_materials.size();
    return r;
}

BlockPlace push_face(const Block& block, const world::Transform& at, BlockFace face, float by) {
    BlockPlace out{block, at};
    const usize axis = face_axis(face);
    const float sign = face_sign(face);
    float& side = axis == 0 ? out.block.size.x : axis == 1 ? out.block.size.y : out.block.size.z;
    const float before = side;
    side = std::clamp(before + by, k_least_block, k_most_block);
    const float grown = side - before;
    // The origin is the footprint's middle at the bottom: along x and z it moves half what the side grew, toward
    // the face pushed; up y it stays for the top and moves down for the bottom.
    Vec3 shift{};
    const float along = axis == 1 ? (sign > 0.0f ? 0.0f : -grown) : grown * 0.5f * sign;
    (axis == 0 ? shift.x : axis == 1 ? shift.y : shift.z) = along;
    const Vec3 world_shift = rotate(at.rotation, shift);
    out.transform.position = at.position + DVec3{world_shift.x, world_shift.y, world_shift.z};
    return out;
}

world::Material block_material(const Vec3& colour) {
    world::Material m;
    m.base_color = colour;
    m.roughness = 0.9f;
    m.maps.base_color = std::string(k_block_grid_image);
    return m;
}

void block_grid_image(texture::Image& out) {
    constexpr u32 side = 256; // a metre
    out.width = side;
    out.height = side;
    out.rgba.assign(static_cast<usize>(side) * side * 4, 255);
    // How dark a texel is: the metre's edge a firm line, the half a lighter one, the quarters faint.
    const auto shade = [](u32 t) -> u8 {
        const u32 m = t % side;
        if (m < 2 || m >= side - 2) return 92;
        if (m == side / 2 || m == side / 2 - 1) return 150;
        if (m == side / 4 || m == 3 * side / 4) return 178;
        return 214;
    };
    for (u32 y = 0; y < side; ++y) {
        for (u32 x = 0; x < side; ++x) {
            const u8 v = std::min(shade(x), shade(y));
            u8* p = &out.rgba[(static_cast<usize>(y) * side + x) * 4];
            p[0] = p[1] = p[2] = v;
        }
    }
}

namespace {

u32 crc32(const u8* data, usize size, u32 crc = 0) {
    static const std::array<u32, 256> table = [] {
        std::array<u32, 256> t{};
        for (u32 n = 0; n < 256; ++n) {
            u32 c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (usize i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

void put_be(std::vector<u8>& out, u32 v) {
    for (int i = 3; i >= 0; --i) out.push_back(static_cast<u8>(v >> (8 * i)));
}

void put_le(std::vector<u8>& out, u32 v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(v >> (8 * i)));
}

void png_chunk(std::vector<u8>& out, const char* type, const std::vector<u8>& data) {
    put_be(out, static_cast<u32>(data.size()));
    const usize start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put_be(out, crc32(out.data() + start, out.size() - start));
}

} // namespace

std::vector<u8> encode_png(const texture::Image& image) {
    std::vector<u8> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<u8> header;
    put_be(header, image.width);
    put_be(header, image.height);
    header.insert(header.end(), {8, 6, 0, 0, 0}); // 8 bits, RGBA, deflate, no filter choice, not interlaced
    png_chunk(out, "IHDR", header);
    // Rows, each after a 0 (no filter), in stored deflate blocks (at most 65,535 bytes each) in a zlib stream.
    std::vector<u8> raw;
    const usize row = static_cast<usize>(image.width) * 4;
    raw.reserve((row + 1) * image.height);
    for (u32 y = 0; y < image.height; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), image.rgba.begin() + static_cast<std::ptrdiff_t>(y * row), image.rgba.begin() + static_cast<std::ptrdiff_t>((y + 1) * row));
    }
    std::vector<u8> z = {0x78, 0x01};
    usize at = 0;
    do {
        const usize n = std::min<usize>(raw.size() - at, 65535);
        const bool last = at + n == raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<u8>(n & 0xFF));
        z.push_back(static_cast<u8>(n >> 8));
        z.push_back(static_cast<u8>(~n & 0xFF));
        z.push_back(static_cast<u8>((~n >> 8) & 0xFF));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(at), raw.begin() + static_cast<std::ptrdiff_t>(at + n));
        at += n;
    } while (at < raw.size());
    u32 a = 1, b = 0;
    for (const u8 c : raw) {
        a = (a + c) % 65521u;
        b = (b + a) % 65521u;
    }
    put_be(z, (b << 16) | a);
    png_chunk(out, "IDAT", z);
    png_chunk(out, "IEND", {});
    return out;
}

ExportFiles blockout_files(std::span<const ExportThing> things, const DVec3& origin, std::string_view source) {
    using ai::Json;
    std::vector<u8> bin;
    const auto align = [&bin] {
        while (bin.size() % 4 != 0) bin.push_back(0);
    };
    Json views = Json::array(), accessors = Json::array(), meshes = Json::array(), nodes = Json::array(), materials = Json::array();
    const auto view = [&](const void* data, usize bytes, int target) {
        align();
        const usize at = bin.size();
        bin.resize(at + bytes);
        if (bytes > 0) std::memcpy(bin.data() + at, data, bytes);
        Json v = {{"buffer", 0}, {"byteOffset", at}, {"byteLength", bytes}};
        if (target != 0) v["target"] = target;
        views.push_back(std::move(v));
        return views.size() - 1;
    };
    // One material a colour (and whether it wears the grid), shared by every thing of it.
    std::map<std::tuple<u32, u32, u32, bool>, usize> by_colour;
    bool any_grid = false;
    const auto material = [&](const ExportThing& t, const Vec3& colour) {
        const auto key = std::make_tuple(mm(colour.x), mm(colour.y), mm(colour.z), t.grid);
        if (const auto it = by_colour.find(key); it != by_colour.end()) return it->second;
        Json pbr = {{"baseColorFactor", {colour.x, colour.y, colour.z, 1.0}}, {"metallicFactor", 0.0}, {"roughnessFactor", 0.9}};
        if (t.grid) {
            pbr["baseColorTexture"] = {{"index", 0}};
            any_grid = true;
        }
        char name[64];
        std::snprintf(name, sizeof name, "Blockout_%02X%02X%02X", static_cast<unsigned>(std::clamp(colour.x, 0.0f, 1.0f) * 255.0f + 0.5f),
                      static_cast<unsigned>(std::clamp(colour.y, 0.0f, 1.0f) * 255.0f + 0.5f),
                      static_cast<unsigned>(std::clamp(colour.z, 0.0f, 1.0f) * 255.0f + 0.5f));
        materials.push_back({{"name", std::string(name) + (t.grid ? "" : "_plain")}, {"pbrMetallicRoughness", std::move(pbr)}});
        by_colour.emplace(key, materials.size() - 1);
        return materials.size() - 1;
    };
    Json things_json = Json::array();
    Json scene_nodes = Json::array();
    for (const ExportThing& t : things) {
        const geometry::TriangleMesh& m = t.mesh;
        if (m.vertices.empty() || m.indices.empty()) continue;
        std::vector<float> positions, normals, uvs;
        positions.reserve(m.vertices.size() * 3);
        normals.reserve(m.vertices.size() * 3);
        uvs.reserve(m.vertices.size() * 2);
        Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
        for (const geometry::Vertex& v : m.vertices) {
            positions.insert(positions.end(), {v.position.x, v.position.y, v.position.z});
            normals.insert(normals.end(), {v.normal.x, v.normal.y, v.normal.z});
            uvs.insert(uvs.end(), {v.uv.u, v.uv.v});
            lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y), std::min(lo.z, v.position.z)};
            hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y), std::max(hi.z, v.position.z)};
        }
        const usize count = m.vertices.size();
        const usize p = view(positions.data(), positions.size() * sizeof(float), 34962);
        const usize n = view(normals.data(), normals.size() * sizeof(float), 34962);
        const usize u = view(uvs.data(), uvs.size() * sizeof(float), 34962);
        const usize first = accessors.size();
        accessors.push_back({{"bufferView", p}, {"componentType", 5126}, {"count", count}, {"type", "VEC3"}, {"min", {lo.x, lo.y, lo.z}}, {"max", {hi.x, hi.y, hi.z}}});
        accessors.push_back({{"bufferView", n}, {"componentType", 5126}, {"count", count}, {"type", "VEC3"}});
        accessors.push_back({{"bufferView", u}, {"componentType", 5126}, {"count", count}, {"type", "VEC2"}});
        // One primitive a colour (a model's faces of each colour; else the thing's one colour), sharing the vertices.
        const bool by_face = !t.colours.empty() && t.triangle_colours.size() * 3 == m.indices.size();
        std::vector<std::vector<u32>> groups(by_face ? t.colours.size() : 1);
        for (usize tri = 0; tri * 3 + 2 < m.indices.size(); ++tri) {
            const usize g = by_face ? std::min<usize>(t.triangle_colours[tri], groups.size() - 1) : 0;
            groups[g].insert(groups[g].end(), {m.indices[tri * 3], m.indices[tri * 3 + 1], m.indices[tri * 3 + 2]});
        }
        Json primitives = Json::array();
        for (usize g = 0; g < groups.size(); ++g) {
            if (groups[g].empty()) continue;
            const usize i = view(groups[g].data(), groups[g].size() * sizeof(u32), 34963);
            accessors.push_back({{"bufferView", i}, {"componentType", 5125}, {"count", groups[g].size()}, {"type", "SCALAR"}});
            primitives.push_back({{"attributes", {{"POSITION", first}, {"NORMAL", first + 1}, {"TEXCOORD_0", first + 2}}},
                                  {"indices", accessors.size() - 1},
                                  {"material", material(t, by_face ? t.colours[g] : t.colour)}});
        }
        meshes.push_back({{"name", t.name}, {"primitives", std::move(primitives)}});
        Json extras = {{"giant_id", t.id}};
        if (!t.block.empty()) extras["giant_block"] = t.block;
        if (!t.model.empty()) extras["giant_model"] = t.model;
        nodes.push_back({{"name", t.name},
                         {"mesh", meshes.size() - 1},
                         {"translation", {t.position.x, t.position.y, t.position.z}},
                         {"rotation", {t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w}},
                         {"extras", std::move(extras)}});
        scene_nodes.push_back(nodes.size() - 1);
        Json about = {{"id", t.id}, {"name", t.name}};
        if (!t.block.empty()) about["block"] = t.block;
        if (!t.model.empty()) about["model"] = t.model;
        things_json.push_back(std::move(about));
    }
    const Json origin_json = Json::array({origin.x, origin.y, origin.z});
    Json gltf = {{"asset", {{"version", "2.0"}, {"generator", "Giant editor: export_blockout"}}},
                 {"scene", 0},
                 {"scenes", Json::array({{{"name", "Blockout"}, {"nodes", std::move(scene_nodes)},
                                          {"extras", {{"giant_origin", origin_json}, {"giant_units", "metres"}, {"giant_up", "y"}}}}})},
                 {"nodes", std::move(nodes)},
                 {"meshes", std::move(meshes)},
                 {"materials", std::move(materials)},
                 {"accessors", std::move(accessors)}};
    if (any_grid) {
        texture::Image grid;
        block_grid_image(grid);
        const std::vector<u8> png = encode_png(grid);
        const usize v = view(png.data(), png.size(), 0);
        gltf["images"] = Json::array({{{"name", "blockout_grid"}, {"bufferView", v}, {"mimeType", "image/png"}}});
        gltf["samplers"] = Json::array({{{"magFilter", 9729}, {"minFilter", 9987}, {"wrapS", 10497}, {"wrapT", 10497}}});
        gltf["textures"] = Json::array({{{"sampler", 0}, {"source", 0}}});
    }
    align();
    gltf["bufferViews"] = std::move(views);
    gltf["buffers"] = Json::array({{{"byteLength", bin.size()}}});
    if (gltf["meshes"].empty()) {
        // (Nothing to draw: a valid file still, with nothing in it.)
        gltf.erase("meshes");
        gltf.erase("materials");
        gltf.erase("accessors");
        gltf.erase("bufferViews");
        gltf.erase("buffers");
        gltf.erase("nodes");
        bin.clear();
    }
    std::string json = gltf.dump();
    while (json.size() % 4 != 0) json += ' ';
    ExportFiles files;
    std::vector<u8>& out = files.glb;
    put_le(out, 0x46546C67); // "glTF"
    put_le(out, 2);
    put_le(out, static_cast<u32>(12 + 8 + json.size() + (bin.empty() ? 0 : 8 + bin.size())));
    put_le(out, static_cast<u32>(json.size()));
    put_le(out, 0x4E4F534A); // JSON
    out.insert(out.end(), json.begin(), json.end());
    if (!bin.empty()) {
        put_le(out, static_cast<u32>(bin.size()));
        put_le(out, 0x004E4942); // BIN
        out.insert(out.end(), bin.begin(), bin.end());
    }
    files.giant_json = Json{{"giant_blockout", 1},
                            {"units", "metres"},
                            {"up", "y"},
                            {"origin", origin_json},
                            {"source", std::string(source)},
                            {"things", std::move(things_json)}}
                           .dump(2);
    return files;
}

DVec3 export_origin(std::span<const std::pair<DVec3, DVec3>> boxes) {
    if (boxes.empty()) return {};
    DVec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    for (const auto& [a, b] : boxes) {
        lo = {std::min(lo.x, a.x), std::min(lo.y, a.y), std::min(lo.z, a.z)};
        hi = {std::max(hi.x, b.x), std::max(hi.y, b.y), std::max(hi.z, b.z)};
    }
    return {std::round((lo.x + hi.x) * 0.5), std::floor(lo.y + 1e-6), std::round((lo.z + hi.z) * 0.5)};
}

} // namespace giant::editor
