#include "giant/geometry/assembly.h"

#include "tree_growth.h"

#include "giant/core/assert.h"
#include "giant/geometry/clusters.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <numeric>
#include <sstream>
#include <unordered_map>

namespace giant::geometry {

namespace {

bool mirrors(const Vec3& s) { return s.x * s.y * s.z < 0.0f; }

Vec3 safe_inverse(const Vec3& s) {
    const auto inv = [](float v) { return std::fabs(v) > 1e-12f ? 1.0f / v : 0.0f; };
    return {inv(s.x), inv(s.y), inv(s.z)};
}

Vec3 times(const Vec3& a, const Vec3& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }

} // namespace

Vertex place_vertex(const Vertex& v, const AssemblyPlacement& at) {
    Vertex out = v;
    out.position = rotate(at.rotation, times(v.position, at.scale)) + at.position;
    const Vec3 n = normalize_or_zero(rotate(at.rotation, times(v.normal, safe_inverse(at.scale))));
    out.normal = n == Vec3{} ? v.normal : n;
    const Vec3 t = normalize_or_zero(rotate(at.rotation, times(v.tangent, at.scale)));
    out.tangent = t == Vec3{} ? v.tangent : t;
    if (mirrors(at.scale)) out.bitangent_sign = -v.bitangent_sign;
    return out;
}

void place_part(const TriangleMesh& part, const AssemblyPlacement& at, TriangleMesh& out) {
    const u32 base = static_cast<u32>(out.vertices.size());
    out.vertices.reserve(out.vertices.size() + part.vertices.size());
    for (const Vertex& v : part.vertices) out.vertices.push_back(place_vertex(v, at));
    const bool flip = mirrors(at.scale);
    out.indices.reserve(out.indices.size() + part.indices.size());
    for (usize i = 0; i + 2 < part.indices.size(); i += 3) {
        out.indices.push_back(base + part.indices[i]);
        out.indices.push_back(base + part.indices[i + (flip ? 2 : 1)]);
        out.indices.push_back(base + part.indices[i + (flip ? 1 : 2)]);
    }
}

namespace {

// --- Leaves merged two by two (as build_piece_clusters' coarser levels) ---
struct Leaf {
    std::vector<Vertex> corners; // its own copy (leaf_triangles * 3 corners, unindexed)
    Vec3 center{};
    float area = 0.0f;
    float moved = 0.0f; // how far the original leaves' middles moved, at most, getting here
    float error = 0.0f; // build_piece_clusters' error for it
};

float leaf_area(const std::vector<Vertex>& c) {
    float a = 0.0f;
    for (usize i = 0; i + 2 < c.size(); i += 3) {
        a += 0.5f * length(cross(c[i + 1].position - c[i].position, c[i + 2].position - c[i].position));
    }
    return a;
}

Vec3 leaf_center(const std::vector<Vertex>& c) {
    Vec3 s{};
    for (const Vertex& v : c) s = s + v.position;
    return c.empty() ? s : s / static_cast<float>(c.size());
}

// Spreads the bits of a 10-bit value three apart (a Morton code's).
u32 spread(u32 v) {
    v &= 0x3FFu;
    v = (v | (v << 16)) & 0x030000FFu;
    v = (v | (v << 8)) & 0x0300F00Fu;
    v = (v | (v << 4)) & 0x030C30C3u;
    v = (v | (v << 2)) & 0x09249249u;
    return v;
}

TriangleMesh merge_leaves(const TriangleMesh& part, float error_limit, u32 leaf_triangles) {
    const usize per = 3 * static_cast<usize>(leaf_triangles);
    const usize count = part.indices.size() / per;
    std::vector<Leaf> leaves(count);
    Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    for (usize l = 0; l < count; ++l) {
        for (usize k = 0; k < per; ++k) leaves[l].corners.push_back(part.vertices[part.indices[l * per + k]]);
        leaves[l].center = leaf_center(leaves[l].corners);
        leaves[l].area = leaf_area(leaves[l].corners);
        lo = {std::min(lo.x, leaves[l].center.x), std::min(lo.y, leaves[l].center.y), std::min(lo.z, leaves[l].center.z)};
        hi = {std::max(hi.x, leaves[l].center.x), std::max(hi.y, leaves[l].center.y), std::max(hi.z, leaves[l].center.z)};
    }
    const Vec3 extent = hi - lo;
    const float span = std::max({extent.x, extent.y, extent.z, 1e-6f});
    while (leaves.size() > 1) {
        // Nearest together: neighbours along a Morton curve, paired in order.
        std::vector<std::pair<u32, u32>> keyed(leaves.size());
        for (usize l = 0; l < leaves.size(); ++l) {
            const Vec3 q = (leaves[l].center - lo) / span * 1023.0f;
            const auto c = [](float v) { return static_cast<u32>(std::clamp(v, 0.0f, 1023.0f)); };
            keyed[l] = {spread(c(q.x)) | (spread(c(q.y)) << 1) | (spread(c(q.z)) << 2), static_cast<u32>(l)};
        }
        std::sort(keyed.begin(), keyed.end());
        std::vector<Leaf> next;
        next.reserve(leaves.size());
        usize merged = 0;
        for (usize i = 0; i < keyed.size(); i += 2) {
            if (i + 1 == keyed.size()) {
                next.push_back(std::move(leaves[keyed[i].second]));
                continue;
            }
            Leaf& a = leaves[keyed[i].second];
            Leaf& b = leaves[keyed[i + 1].second];
            const Leaf& big = a.area >= b.area ? a : b;
            const float total = a.area + b.area;
            const Vec3 middle = total > 0.0f ? (a.center * a.area + b.center * b.area) / total : (a.center + b.center) * 0.5f;
            const float grow = big.area > 0.0f ? std::sqrt(k_piece_area_kept * total / big.area) : 1.0f;
            float reach = 0.0f;
            for (const Vertex& v : big.corners) reach = std::max(reach, length(v.position - big.center));
            // (build_piece_clusters' measure: a merged leaf's size and how far its originals moved.)
            const float moved = std::max(a.moved + length(middle - a.center), b.moved + length(middle - b.center));
            const float error = std::max({a.error, b.error, far_piece_error(reach * grow, moved)});
            if (error > error_limit) { // this pair would show: both kept
                next.push_back(std::move(a));
                next.push_back(std::move(b));
                continue;
            }
            Leaf m;
            m.area = big.area * grow * grow;
            m.center = middle;
            m.moved = moved;
            m.error = error;
            for (const Vertex& v : big.corners) {
                Vertex w = v;
                w.position = middle + (v.position - big.center) * grow;
                m.corners.push_back(w);
            }
            next.push_back(std::move(m));
            ++merged;
        }
        leaves = std::move(next);
        if (merged * 50 < leaves.size()) break; // (under 2% merged: done)
    }
    TriangleMesh out;
    for (const Leaf& l : leaves) {
        for (const Vertex& v : l.corners) {
            out.indices.push_back(static_cast<u32>(out.vertices.size()));
            out.vertices.push_back(v);
        }
    }
    return out;
}

} // namespace

u32 leaf_pieces(TriangleMesh& part, u32 most) {
    const usize triangles = part.indices.size() / 3;
    if (triangles < 2 || part.indices.size() % 3 != 0 || most == 0) return 0;
    for (const u32 i : part.indices) {
        if (i >= part.vertices.size()) return 0;
    }
    // Corners in one place are one corner (a leaf's own seams of normal or uv do not part it).
    struct Place {
        i64 x, y, z;
        bool operator==(const Place&) const = default;
    };
    struct PlaceHash {
        usize operator()(const Place& p) const {
            return static_cast<usize>(static_cast<u64>(p.x) * 73856093ull ^ static_cast<u64>(p.y) * 19349663ull ^
                                      static_cast<u64>(p.z) * 83492791ull);
        }
    };
    std::unordered_map<Place, u32, PlaceHash> first;
    std::vector<u32> group(part.vertices.size());
    for (u32 v = 0; v < part.vertices.size(); ++v) {
        const Vec3& p = part.vertices[v].position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return 0;
        const Place at{std::llround(static_cast<double>(p.x) * 1e4), std::llround(static_cast<double>(p.y) * 1e4),
                       std::llround(static_cast<double>(p.z) * 1e4)};
        group[v] = first.try_emplace(at, v).first->second;
    }
    const auto find = [&](u32 v) {
        while (group[v] != v) v = group[v] = group[group[v]];
        return v;
    };
    for (usize t = 0; t < triangles; ++t) {
        const u32 a = find(part.indices[3 * t]);
        group[find(part.indices[3 * t + 1])] = a;
        group[find(part.indices[3 * t + 2])] = a;
    }
    struct Island {
        std::vector<u32> triangles;
        Vec3 sum{};
        Vec3 center{};
    };
    std::unordered_map<u32, u32> island_of;
    std::vector<Island> islands;
    for (usize t = 0; t < triangles; ++t) {
        const u32 root = find(part.indices[3 * t]);
        const auto [it, added] = island_of.try_emplace(root, static_cast<u32>(islands.size()));
        if (added) islands.emplace_back();
        Island& island = islands[it->second];
        island.triangles.push_back(static_cast<u32>(t));
        for (usize k = 0; k < 3; ++k) island.sum = island.sum + part.vertices[part.indices[3 * t + k]].position;
    }
    if (islands.size() < 2) return 0;
    // A blade's count: the one that holds most of the part's triangles (two leaves grown into each
    // other, or one touching its twig, are then a blade of another count and the part is refused
    // below, not taken for the measure of all).
    std::unordered_map<usize, usize> held; // by an island's count, the triangles in islands of it
    for (Island& island : islands) {
        island.center = island.sum / static_cast<float>(3 * island.triangles.size());
        held[island.triangles.size()] += island.triangles.size();
    }
    usize largest = 0, most_held = 0;
    for (const auto& [count, sum] : held) {
        if (sum > most_held || (sum == most_held && count > largest)) {
            most_held = sum;
            largest = count;
        }
    }
    // The blades and the bits that go with them.
    std::vector<u32> blades, bits;
    for (u32 i = 0; i < islands.size(); ++i) (2 * islands[i].triangles.size() > largest ? blades : bits).push_back(i);
    if (blades.size() < 2) return 0;
    std::vector<std::vector<u32>> pieces(blades.size());
    for (usize b = 0; b < blades.size(); ++b) pieces[b] = islands[blades[b]].triangles;
    if (blades.size() * bits.size() > 50'000'000ull) return 0; // (not a twig of leaves: too many to pair here)
    usize loose = 0;
    for (const u32 bit : bits) loose += islands[bit].triangles.size();
    const usize share = (loose + blades.size() - 1) / blades.size(); // a blade's bits, in triangles, at most
    for (const u32 bit : bits) {
        usize nearest = blades.size();
        float best = std::numeric_limits<float>::max();
        for (usize b = 0; b < blades.size(); ++b) {
            if (pieces[b].size() + islands[bit].triangles.size() > islands[blades[b]].triangles.size() + share) continue;
            const float d = length_squared(islands[blades[b]].center - islands[bit].center);
            if (d < best) {
                best = d;
                nearest = b;
            }
        }
        if (nearest == blades.size()) return 0;
        pieces[nearest].insert(pieces[nearest].end(), islands[bit].triangles.begin(), islands[bit].triangles.end());
    }
    const usize per = pieces.front().size();
    if (per > most) return 0;
    for (const std::vector<u32>& piece : pieces) {
        if (piece.size() != per) return 0;
    }
    std::vector<u32> indices;
    indices.reserve(part.indices.size());
    for (const std::vector<u32>& piece : pieces) {
        for (const u32 t : piece) indices.insert(indices.end(), part.indices.begin() + 3 * t, part.indices.begin() + 3 * t + 3);
    }
    part.indices = std::move(indices);
    return static_cast<u32>(per);
}

TriangleMesh simplify_part(const TriangleMesh& part, float error, u32 leaf_triangles, std::span<const u8> locked) {
    if (part.indices.size() < 3 || part.vertices.empty()) return part;
    if (!(error > 0.0f) || !std::isfinite(error)) return part;
    if (leaf_triangles > 0 && part.indices.size() % (3 * static_cast<usize>(leaf_triangles)) == 0) {
        return merge_leaves(part, error, leaf_triangles);
    }
    // Corners alike welded (a split normal or uv seam stays a seam: meshoptimizer keeps attributes'
    // seams by the remap's duplicates).
    const usize n = part.indices.size();
    std::vector<u32> remap(part.vertices.size());
    const usize unique = meshopt_generateVertexRemap(remap.data(), part.indices.data(), n, part.vertices.data(),
                                                     part.vertices.size(), sizeof(Vertex));
    std::vector<Vertex> vertices(unique);
    meshopt_remapVertexBuffer(vertices.data(), part.vertices.data(), part.vertices.size(), sizeof(Vertex), remap.data());
    std::vector<u32> indices(n);
    meshopt_remapIndexBuffer(indices.data(), part.indices.data(), n, remap.data());
    std::vector<u32> kept(n);
    float got = 0.0f;
    // (Locked vertices by their welded places: locked if any corner there is.)
    std::vector<unsigned char> stay;
    if (locked.size() == part.vertices.size()) {
        stay.assign(unique, 0);
        for (usize v = 0; v < locked.size(); ++v) {
            if (locked[v] != 0 && remap[v] < unique) stay[remap[v]] = 1; // (a vertex no triangle uses has no place)
        }
    }
    usize count = meshopt_simplifyWithAttributes(kept.data(), indices.data(), n, &vertices[0].position.x, unique, sizeof(Vertex),
                                                 nullptr, 0, nullptr, 0, stay.empty() ? nullptr : stay.data(), 0, error,
                                                 meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPrune, &got);
    // A part of many loose pieces (needles, small twigs) collapses little as a surface: sloppily
    // then, if that stays within the error.
    if (count * 5 > n * 3 && n >= 3 * 64 && stay.empty()) {
        const float scale = meshopt_simplifyScale(&vertices[0].position.x, unique, sizeof(Vertex));
        if (scale > 0.0f) {
            std::vector<u32> sloppy(n);
            float sloppy_error = 0.0f;
            const usize c = meshopt_simplifySloppy(sloppy.data(), indices.data(), n, &vertices[0].position.x, unique,
                                                   sizeof(Vertex), nullptr, 0, error / scale, &sloppy_error);
            if (c >= 3 && c < count && sloppy_error * scale <= error) {
                kept = std::move(sloppy);
                count = c;
            }
        }
    }
    if (count < 3) return part; // nothing left: the part is smaller than the error, kept whole (rare)
    kept.resize(count);
    TriangleMesh out;
    std::vector<u32> fresh(unique);
    out.vertices.resize(meshopt_optimizeVertexFetchRemap(fresh.data(), kept.data(), count, unique));
    meshopt_remapVertexBuffer(out.vertices.data(), vertices.data(), unique, sizeof(Vertex), fresh.data());
    out.indices.resize(count);
    meshopt_remapIndexBuffer(out.indices.data(), kept.data(), count, fresh.data());
    return out;
}

TriangleMesh assembly_far_mesh(const Assembly& assembly, std::vector<u32>* triangles_kept, const PartSimplifier& simplify) {
    std::vector<TriangleMesh> simple;
    simple.reserve(assembly.parts.size());
    // Each part simplified in its own space, so within the error over its largest placement's
    // scale (a part placed at 100x, or a centimetre part at 0.01, stays within it placed).
    std::vector<float> biggest(assembly.parts.size(), 0.0f);
    for (const AssemblyPlacement& at : assembly.placements) {
        if (at.part >= biggest.size()) continue;
        biggest[at.part] = std::max({biggest[at.part], std::fabs(at.scale.x), std::fabs(at.scale.y), std::fabs(at.scale.z)});
    }
    for (usize p = 0; p < assembly.parts.size(); ++p) {
        const u32 leaf = p < assembly.leaf_triangles.size() ? assembly.leaf_triangles[p] : 0u;
        const float error = biggest[p] > 0.0f ? assembly.far_error / biggest[p] : 0.0f; // (unplaced: kept, unused)
        const std::span<const u8> locked = p < assembly.locked.size() ? std::span<const u8>(assembly.locked[p]) : std::span<const u8>{};
        simple.push_back(biggest[p] <= 0.0f ? TriangleMesh{}
                         : simplify ? simplify(assembly.parts[p], error, leaf, locked)
                                    : simplify_part(assembly.parts[p], error, leaf, locked));
    }
    if (triangles_kept != nullptr) {
        triangles_kept->clear();
        for (const TriangleMesh& m : simple) triangles_kept->push_back(static_cast<u32>(m.indices.size() / 3));
    }
    usize vertices = 0, indices = 0;
    for (const AssemblyPlacement& at : assembly.placements) {
        if (at.part >= simple.size()) continue;
        vertices += simple[at.part].vertices.size();
        indices += simple[at.part].indices.size();
    }
    TriangleMesh out;
    out.vertices.reserve(vertices);
    out.indices.reserve(indices);
    for (const AssemblyPlacement& at : assembly.placements) {
        if (at.part < simple.size()) place_part(simple[at.part], at, out);
    }
    return out;
}

AssemblyBounds assembly_bounds(const Assembly& assembly) {
    // Each part's sphere (meshoptimizer's), moved by each placement; then a sphere round those.
    std::vector<meshopt_Bounds> parts(assembly.parts.size());
    for (usize p = 0; p < assembly.parts.size(); ++p) {
        const TriangleMesh& m = assembly.parts[p];
        parts[p] = m.vertices.empty() ? meshopt_Bounds{}
                                      : meshopt_computeSphereBounds(&m.vertices[0].position.x, m.vertices.size(),
                                                                    sizeof(Vertex), nullptr, 0);
    }
    std::vector<float> spheres; // x y z r
    spheres.reserve(assembly.placements.size() * 4);
    for (const AssemblyPlacement& at : assembly.placements) {
        if (at.part >= parts.size() || assembly.parts[at.part].vertices.empty()) continue;
        const meshopt_Bounds& b = parts[at.part];
        const Vec3 c = rotate(at.rotation, times({b.center[0], b.center[1], b.center[2]}, at.scale)) + at.position;
        const float s = std::max({std::fabs(at.scale.x), std::fabs(at.scale.y), std::fabs(at.scale.z)});
        spheres.insert(spheres.end(), {c.x, c.y, c.z, b.radius * s});
    }
    if (spheres.empty()) return {};
    const meshopt_Bounds all = meshopt_computeSphereBounds(spheres.data(), spheres.size() / 4, sizeof(float) * 4,
                                                           spheres.data() + 3, sizeof(float) * 4);
    return {{all.center[0], all.center[1], all.center[2]}, all.radius};
}

// --- The file ---
namespace {

std::vector<std::string_view> words_of(std::string_view line) {
    std::vector<std::string_view> out;
    usize i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        if (i >= line.size() || line[i] == '#') break; // (a comment, outside quotes, ends the line)
        if (line[i] == '"') { // a quoted word: names and paths with spaces
            const usize end = line.find('"', i + 1);
            const bool apart = end != std::string_view::npos &&
                               (end + 1 == line.size() || line[end + 1] == ' ' || line[end + 1] == '\t' || line[end + 1] == '\r');
            if (!apart) {
                out.push_back(line.substr(i)); // (refused: unclosed, or run on into more text)
                break;
            }
            out.push_back(line.substr(i, end - i + 1));
            i = end + 1;
            continue;
        }
        const usize start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '\r' && line[i] != '#') ++i;
        out.push_back(line.substr(start, i - start));
    }
    return out;
}

bool unquote(std::string_view w, std::string& out) {
    if (w.size() >= 2 && w.front() == '"' && w.back() == '"') {
        out.assign(w.substr(1, w.size() - 2));
        return true;
    }
    if (!w.empty() && w.front() == '"') return false;
    out.assign(w);
    return true;
}

bool number(std::string_view w, float& out) {
    const auto r = std::from_chars(w.data(), w.data() + w.size(), out);
    return r.ec == std::errc{} && r.ptr == w.data() + w.size() && std::isfinite(out);
}

// (Quotes and line breaks can't be written in a word: the file has no escapes, so they become '_'.)
std::string quoted(std::string s) {
    for (char& c : s) {
        if (c == '"' || c == '\n' || c == '\r') c = '_';
    }
    const bool plain = !s.empty() && s.find_first_of(" \t#") == std::string::npos;
    return plain ? s : "\"" + s + "\"";
}

std::string number_text(float v) {
    char buffer[32];
    const auto r = std::to_chars(buffer, buffer + sizeof(buffer), v); // shortest that reads back the same
    return std::string(buffer, r.ptr);
}

} // namespace

AssemblyFileResult parse_assembly_file(std::string_view text) {
    AssemblyFileResult r;
    std::unordered_map<std::string, u32> names;
    bool header = false;
    usize line_number = 0;
    const auto fail = [&](const std::string& what) {
        r.file = {};
        r.error = "line " + std::to_string(line_number) + ": " + what;
        return r;
    };
    usize at = 0;
    while (at <= text.size()) {
        const usize end = std::min(text.find('\n', at), text.size());
        std::string_view line = text.substr(at, end - at);
        at = end + 1;
        ++line_number;
        const std::vector<std::string_view> w = words_of(line);
        if (w.empty()) {
            if (end == text.size()) break;
            continue;
        }
        if (!header) {
            if (w.size() != 2 || w[0] != "assembly") return fail("the file must start with \"assembly 1\"");
            if (w[1] != "1") return fail("version " + std::string(w[1]) + " is not known (this engine reads 1)");
            header = true;
        } else if (w[0] == "far_error") {
            if (w.size() != 2 || !number(w[1], r.file.far_error) || !(r.file.far_error > 0.0f)) {
                return fail("far_error takes one number of metres over 0");
            }
        } else if (w[0] == "part") {
            if (w.size() < 3 || w.size() > 4) return fail("part takes a name, a mesh file and an optional material");
            AssemblyFilePart p;
            if (!unquote(w[1], p.name) || !unquote(w[2], p.mesh) || (w.size() == 4 && !unquote(w[3], p.material))) {
                return fail("an unclosed quote");
            }
            if (p.name.empty() || p.mesh.empty()) return fail("a part needs a name and a mesh file");
            if (names.contains(p.name)) return fail("part \"" + p.name + "\" is named twice");
            if (r.file.parts.size() >= k_max_assembly_parts) {
                return fail("more than " + std::to_string(k_max_assembly_parts) + " parts");
            }
            names.emplace(p.name, static_cast<u32>(r.file.parts.size()));
            r.file.parts.push_back(std::move(p));
        } else if (w[0] == "place") {
            if (w.size() != 12) return fail("place takes a part name and 10 numbers (x y z, qx qy qz qw, sx sy sz)");
            std::string name;
            if (!unquote(w[1], name)) return fail("an unclosed quote");
            const auto found = names.find(name);
            if (found == names.end()) return fail("place names part \"" + name + "\", which no part line before it names");
            float v[10];
            for (usize i = 0; i < 10; ++i) {
                if (!number(w[2 + i], v[i])) return fail("\"" + std::string(w[2 + i]) + "\" is not a number");
            }
            if (r.file.placements.size() >= k_max_assembly_placements) {
                return fail("more than " + std::to_string(k_max_assembly_placements) + " placements");
            }
            AssemblyPlacement p;
            p.part = found->second;
            p.position = {v[0], v[1], v[2]};
            const Quat q{v[3], v[4], v[5], v[6]};
            if (!(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w > 1e-12f)) return fail("a rotation of length 0");
            const float len2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
            p.rotation = std::fabs(len2 - 1.0f) > 1e-5f ? normalize(q) : q; // (as written: read back the same)
            p.scale = {v[7], v[8], v[9]};
            if (p.scale.x == 0.0f || p.scale.y == 0.0f || p.scale.z == 0.0f) return fail("a scale of 0");
            r.file.placements.push_back(p);
        } else {
            return fail("\"" + std::string(w[0]) + "\" is not a line this file takes (part, place, far_error)");
        }
        if (end == text.size()) break;
    }
    if (!header) {
        line_number = 1;
        return fail("the file must start with \"assembly 1\"");
    }
    return r;
}

std::string write_assembly_file(const AssemblyFile& file) {
    std::ostringstream out;
    out << "assembly 1\n";
    if (file.far_error != k_default_far_error) out << "far_error " << number_text(file.far_error) << "\n";
    for (const AssemblyFilePart& p : file.parts) {
        out << "part " << quoted(p.name) << " " << quoted(p.mesh);
        if (!p.material.empty()) out << " " << quoted(p.material);
        out << "\n";
    }
    for (const AssemblyPlacement& at : file.placements) {
        if (at.part >= file.parts.size()) continue;
        out << "place " << quoted(file.parts[at.part].name);
        for (const float v : {at.position.x, at.position.y, at.position.z, at.rotation.x, at.rotation.y, at.rotation.z,
                              at.rotation.w, at.scale.x, at.scale.y, at.scale.z}) {
            out << " " << number_text(v);
        }
        out << "\n";
    }
    return out.str();
}

std::vector<std::string> assembly_materials(const AssemblyFile& file) {
    std::vector<std::string> out;
    for (const AssemblyFilePart& p : file.parts) {
        if (std::find(out.begin(), out.end(), p.material) == out.end()) out.push_back(p.material);
    }
    return out;
}

// --- A tree made as an assembly ---
namespace {

using namespace detail;

// The rotation that turns +Z onto the unit `d`, rolled `roll` radians about it.
Quat facing_along(const Vec3& d, float roll) {
    const Vec3 z{0.0f, 0.0f, 1.0f};
    const float c = std::clamp(dot(z, d), -1.0f, 1.0f);
    Quat q;
    if (c < -0.9999f) {
        q = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_pi);
    } else {
        q = quat_from_axis_angle(cross(z, d), std::acos(c));
    }
    return normalize(quat_from_axis_angle(d, roll) * q);
}

// A branch with its twigs and leaves, grown along +Z from the origin, `length` long: wood and leaves.
void make_branchlet(Random& random, TreeKind kind, float length, TreeMeshes& out) {
    std::vector<Limb> limbs;
    limbs.reserve(64);
    const bool conifer = kind == TreeKind::conifer;
    const Growth growth = conifer ? Growth{-0.05f, 0.08f} : Growth{0.15f, 0.25f};
    limbs.push_back(grow(random, {}, {0.0f, 0.0f, 1.0f}, length, 0.035f, 0.006f, length / 6.0f, growth, 2));
    const u32 count = conifer ? random.count(8, 11) : random.count(7, 10);
    for (u32 i = 0; i < count; ++i) {
        const float t = 0.2f + 0.8f * (static_cast<float>(i) + random.range(0.1f, 0.9f)) / static_cast<float>(count);
        Vec3 at;
        float r = 0.0f;
        Vec3 d;
        limbs[0].at(t, at, r, d);
        // Conifer shoots to both sides, flat; broadleaf twigs round the branch.
        const Vec3 side = conifer ? (i % 2 == 0 ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{-1.0f, 0.0f, 0.0f})
                                  : turn(perpendicular(d), d, random.range(0.0f, 2.0f * k_pi));
        const float a = degrees_to_radians(random.range(35.0f, 65.0f));
        const Vec3 dir = normalize_or_zero(d * std::cos(a) + side * std::sin(a));
        const float len = length * 0.45f * (1.0f - 0.5f * t) * random.range(0.8f, 1.2f);
        limbs.push_back(grow(random, at, dir, len, std::max(0.6f * r, 0.004f), 0.003f, std::max(0.1f, len / 5.0f), growth, 3));
    }
    for (const Limb& limb : limbs) add_tube(limb, out.wood);
    std::vector<const Limb*> carriers;
    for (const Limb& limb : limbs) carriers.push_back(&limb);
    if (conifer) {
        add_leaves(random, carriers, 0.05f, 2, 1400, {0.09f, 0.035f, true, true}, 0.05f, out);
        out.leaf_triangles = 2;
    } else {
        add_leaves(random, carriers, 0.1f, 3, 700, {0.16f, 0.09f, false}, 0.6f, out);
    }
}

} // namespace

AssemblyTree make_assembly_tree(TreeKind kind, u32 seed) {
    // (Its own stream: not make_tree's tree of the same seed.)
    Random random((static_cast<u64>(kind) << 32) ^ seed ^ 0xA55E3B1Du);
    AssemblyTree out;
    const bool conifer = kind == TreeKind::conifer;
    const float height = (conifer ? 16.0f : 12.0f) * random.range(0.85f, 1.15f);
    out.height = height;
    const float trunk_r = (conifer ? 0.018f : 0.022f) * height;
    out.trunk_radius = trunk_r;
    // The trunk and (broadleaf) its limbs: one part, placed once.
    std::vector<Limb> limbs;
    if (conifer) {
        limbs.push_back(grow(random, {0.0f, -0.3f, 0.0f}, k_up, height + 0.3f, trunk_r, 0.01f, 0.5f, {0.05f, 0.01f}, 0));
    } else {
        const float lean_towards = random.range(0.0f, 2.0f * k_pi);
        const float lean_by = random.range(0.0f, 0.08f);
        const Vec3 lean = normalize_or_zero(k_up + turn({1.0f, 0.0f, 0.0f}, k_up, lean_towards) * lean_by);
        limbs.push_back(grow(random, {0.0f, -0.3f, 0.0f}, lean, 0.85f * height, trunk_r, 0.12f * trunk_r, 0.5f, {0.02f, 0.03f}, 0));
        const u32 limb_count = random.count(10, 13);
        float spin = random.range(0.0f, 2.0f * k_pi);
        for (u32 i = 0; i < limb_count; ++i) {
            const float t = 0.32f + 0.58f * (static_cast<float>(i) + random.range(0.0f, 0.8f)) / static_cast<float>(limb_count);
            Vec3 at;
            float r = 0.0f;
            Vec3 d;
            limbs[0].at(t, at, r, d);
            spin += 2.399963f + random.range(-0.3f, 0.3f);
            const Vec3 out_dir = turn(perpendicular(d), d, spin);
            const float rise = degrees_to_radians(random.range(30.0f, 55.0f));
            const Vec3 dir = normalize_or_zero(d * std::cos(rise) + out_dir * std::sin(rise) * 1.4f);
            const float len = height * (0.5f - 0.28f * (t - 0.32f) / 0.58f) * random.range(0.85f, 1.15f);
            limbs.push_back(grow(random, at, dir, len, 0.6f * r, 0.08f * r, 0.4f, {0.12f, 0.12f}, 1));
        }
    }
    TriangleMesh trunk;
    for (const Limb& limb : limbs) add_tube(limb, trunk);
    generate_tangents(trunk);
    // Three branchlets, each placed many times.
    constexpr u32 k_variants = 3;
    constexpr float k_branchlet = 2.5f; // metres, as grown
    out.wood.parts.push_back(std::move(trunk));
    out.wood.leaf_triangles.push_back(0);
    out.wood.placements.push_back({0, {}, {}, {1.0f, 1.0f, 1.0f}});
    u32 leaf_triangles = 4;
    for (u32 v = 0; v < k_variants; ++v) {
        TreeMeshes b;
        make_branchlet(random, kind, k_branchlet, b);
        leaf_triangles = b.leaf_triangles;
        generate_tangents(b.wood);
        generate_tangents(b.leaves);
        out.wood.parts.push_back(std::move(b.wood));
        out.wood.leaf_triangles.push_back(0);
        out.leaves.parts.push_back(std::move(b.leaves));
    }
    out.leaves.leaf_triangles.assign(k_variants, leaf_triangles);
    // Where branchlets go: along each limb (broadleaf) or in whorls up the trunk (conifer).
    const auto place = [&](const Vec3& at, const Vec3& dir, float length) {
        if (out.leaves.placements.size() >= k_max_assembly_placements) return;
        const u32 v = random.count(0, k_variants - 1);
        const float s = std::clamp(length / k_branchlet, 0.35f, 1.6f);
        const AssemblyPlacement p{v, at, facing_along(dir, random.range(-0.5f, 0.5f)), {s, s, s}};
        out.leaves.placements.push_back(p);
        AssemblyPlacement w = p;
        w.part = 1 + v;
        out.wood.placements.push_back(w);
    };
    if (conifer) {
        const float crown_base = 0.25f * height;
        float h = crown_base;
        float spin = random.range(0.0f, 2.0f * k_pi);
        while (h < height - 0.4f) {
            const float t = (h - crown_base) / (height - crown_base); // 0 low, 1 top
            const u32 whorl = random.count(4, 6);
            for (u32 i = 0; i < whorl; ++i) {
                const float a = spin + 2.0f * k_pi * (static_cast<float>(i) + random.range(-0.2f, 0.2f)) / static_cast<float>(whorl);
                const Vec3 out_dir{std::cos(a), 0.0f, std::sin(a)};
                const float droop = degrees_to_radians(random.range(-25.0f, -5.0f) * (1.0f - t) + 10.0f * t);
                const Vec3 dir = normalize_or_zero(out_dir * std::cos(droop) + k_up * std::sin(droop));
                const float len = (0.42f * height * (1.0f - t) + 0.4f) * random.range(0.85f, 1.15f);
                const float r = std::max(trunk_r * (1.0f - h / height), 0.01f);
                place({out_dir.x * r, h, out_dir.z * r}, dir, len);
            }
            spin += 0.7f;
            h += random.range(0.35f, 0.55f);
        }
    } else {
        for (usize l = 1; l < limbs.size(); ++l) {
            const Limb& limb = limbs[l];
            const u32 count = random.count(6, 9);
            for (u32 i = 0; i < count; ++i) {
                const float t = 0.25f + 0.75f * (static_cast<float>(i) + random.range(0.1f, 0.9f)) / static_cast<float>(count);
                Vec3 at;
                float r = 0.0f;
                Vec3 d;
                limb.at(t, at, r, d);
                const Vec3 out_dir = turn(perpendicular(d), d, random.range(0.0f, 2.0f * k_pi));
                const float a = degrees_to_radians(random.range(30.0f, 60.0f));
                const Vec3 dir = normalize_or_zero(d * std::cos(a) + out_dir * std::sin(a) + k_up * 0.3f);
                place(at + out_dir * r * 0.8f, dir, limb.length * 0.5f * (1.0f - 0.45f * t) * random.range(0.8f, 1.2f));
            }
        }
        // The leader's top.
        Vec3 at;
        float r = 0.0f;
        Vec3 d;
        for (u32 i = 0; i < 4; ++i) {
            limbs[0].at(0.85f + 0.04f * static_cast<float>(i), at, r, d);
            const Vec3 dir = normalize_or_zero(d + turn(perpendicular(d), d, 1.7f * static_cast<float>(i)) * 0.8f);
            place(at, dir, 0.25f * height);
        }
    }
    return out;
}

} // namespace giant::geometry
