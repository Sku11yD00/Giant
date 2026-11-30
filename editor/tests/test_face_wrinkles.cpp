#include "../src/face_wrinkles.h"

#include "giant_test.h"

#include <algorithm>
#include <limits>
#include <span>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {

constexpr u32 k_n = FaceWrinkles::k_grid;

// A flat sheet of `across` by `across` quads over the whole of the uvs, a metre wide.
geometry::SkinnedTriangleMesh sheet(u32 across) {
    geometry::SkinnedTriangleMesh out;
    for (u32 y = 0; y <= across; ++y) {
        for (u32 x = 0; x <= across; ++x) {
            geometry::Vertex v;
            v.uv.u = static_cast<float>(x) / static_cast<float>(across);
            v.uv.v = static_cast<float>(y) / static_cast<float>(across);
            v.position = Vec3(v.uv.u, 0.0f, v.uv.v);
            v.normal = Vec3(0.0f, 1.0f, 0.0f);
            out.mesh.vertices.push_back(v);
        }
    }
    for (u32 y = 0; y < across; ++y) {
        for (u32 x = 0; x < across; ++x) {
            const u32 a = y * (across + 1) + x;
            for (const u32 i : {a, a + 1, a + across + 2, a, a + across + 2, a + across + 1}) out.mesh.indices.push_back(i);
        }
    }
    return out;
}

u8 at(const std::vector<u8>& region, float u, float v) {
    const u32 x = std::min(static_cast<u32>(u * static_cast<float>(k_n)), k_n - 1);
    const u32 y = std::min(static_cast<u32>(v * static_cast<float>(k_n)), k_n - 1);
    return region[usize{y} * k_n + x];
}

geometry::MorphTarget target(const char* name, std::vector<geometry::MorphDelta> deltas) {
    geometry::MorphTarget t;
    t.name = name;
    t.deltas = std::move(deltas);
    return t;
}

geometry::MorphDelta moved(u32 vertex, Vec3 by) {
    geometry::MorphDelta d;
    d.vertex = vertex;
    d.position = by;
    return d;
}

} // namespace

GIANT_TEST("face wrinkles: a region is where its shapes squeeze or stretch the part, on the grid over its uvs") {
    geometry::SkinnedTriangleMesh mesh = sheet(8);
    // "pinch" pulls one vertex (a quarter in from the corner) sideways; "slide" moves the
    // whole sheet as one; "far" pulls a vertex of the other part.
    const u32 pinched = 2 * 9 + 2; // uv 0.25, 0.25
    const u32 other = 6 * 9 + 6;   // uv 0.75, 0.75
    mesh.morphs.push_back(target("pinch", {moved(pinched, Vec3(0.05f, 0.0f, 0.0f))}));
    std::vector<geometry::MorphDelta> all;
    for (u32 v = 0; v < mesh.mesh.vertices.size(); ++v) all.push_back(moved(v, Vec3(0.0f, 0.3f, 0.0f)));
    mesh.morphs.push_back(target("slide", std::move(all)));
    mesh.morphs.push_back(target("far", {moved(other, Vec3(0.0f, 0.0f, 0.05f))}));
    // The sheet's lower-v half is part 0, the rest part 1.
    std::vector<u16> parts(mesh.mesh.indices.size() / 3, 0);
    for (usize t = 0; t < parts.size(); ++t) parts[t] = t >= parts.size() / 2 ? 1 : 0;

    const u32 pinch[] = {0};
    const std::vector<u8> region = strain_region(mesh, parts, 0, pinch);
    GIANT_CHECK(region.size() == usize{k_n} * k_n);
    if (region.size() != usize{k_n} * k_n) return;
    // Strong at the pinch, nothing well away from it, and no hard rim between.
    GIANT_CHECK(at(region, 0.25f, 0.25f) > 180 && at(region, 0.75f, 0.2f) == 0 && at(region, 0.25f, 0.9f) == 0);
    GIANT_CHECK(at(region, 0.3f, 0.25f) > 0 && at(region, 0.3f, 0.25f) < 255);
    u8 most = 0;
    for (usize t = 0; t + 1 < region.size(); ++t) {
        if (t % k_n + 1 < k_n) most = std::max(most, static_cast<u8>(region[t] > region[t + 1] ? region[t] - region[t + 1] : region[t + 1] - region[t]));
    }
    GIANT_CHECK(most < 160);

    // A shape that moves the part as one piece strains nothing; nor one that moves only another part's
    // vertices, a target that is not there, or no shapes at all.
    const u32 slide[] = {1};
    const u32 far_shape[] = {2};
    const u32 none_there[] = {9};
    const auto empty = [](const std::vector<u8>& r) { return std::all_of(r.begin(), r.end(), [](u8 v) { return v == 0; }); };
    GIANT_CHECK(empty(strain_region(mesh, parts, 0, slide)) && empty(strain_region(mesh, parts, 0, far_shape)));
    GIANT_CHECK(empty(strain_region(mesh, parts, 0, none_there)) && empty(strain_region(mesh, parts, 0, {})));
    GIANT_CHECK(!empty(strain_region(mesh, parts, 1, far_shape)) && at(strain_region(mesh, parts, 1, far_shape), 0.75f, 0.75f) > 180);
    // Several shapes: where any of them strains.
    const u32 both[] = {0, 1, 2};
    const std::vector<u8> either = strain_region(mesh, parts, 0, both);
    GIANT_CHECK(at(either, 0.25f, 0.25f) > 180);

    // What cannot be read is left out, not followed: parts that do not fit the triangles, an
    // index or a delta past the vertices, uvs that are no numbers.
    GIANT_CHECK(empty(strain_region(mesh, std::span<const u16>(parts).first(3), 0, pinch)));
    geometry::SkinnedTriangleMesh odd = mesh;
    odd.mesh.indices[0] = 5000;
    odd.morphs[0].deltas.push_back(moved(7000, Vec3(1.0f, 0.0f, 0.0f)));
    odd.mesh.vertices[pinched + 1].uv.u = std::numeric_limits<float>::quiet_NaN();
    odd.mesh.vertices[pinched + 9].uv.v = 1e30f;
    const std::vector<u8> kept = strain_region(odd, parts, 0, pinch);
    GIANT_CHECK(kept.size() == usize{k_n} * k_n && !empty(kept));
}

GIANT_TEST("face wrinkles: a pose's grid: each rule by its strongest shape, a set the sum of its rules, written only on change") {
    FaceWrinkles face;
    const usize texels = usize{k_n} * k_n;
    FaceWrinkles::Rule left;
    left.set = 0;
    left.weight = 0.5f;
    left.shapes = {0, 1};
    left.region.assign(texels, 0);
    left.region[0] = 255;
    left.region[1] = 100;
    FaceWrinkles::Rule right = left;
    right.weight = 1.0f;
    right.shapes = {2};
    right.region.assign(texels, 0);
    right.region[1] = 200;
    FaceWrinkles::Rule third = right;
    third.set = 2;
    third.shapes = {3};
    third.region.assign(texels, 0);
    third.region[5] = 255;
    FaceWrinkles::Rule bad_set = third; // (left out: no such set, no region)
    bad_set.set = 3;
    FaceWrinkles::Rule no_region = third;
    no_region.region.clear();
    face.rules = {left, right, third, bad_set, no_region};

    std::vector<float> shown;
    std::vector<u32> grid;
    // At rest: written the first time (all 0), then left alone.
    const std::vector<float> rest(4, 0.0f);
    GIANT_CHECK(wrinkle_grid(face, rest, shown, grid) && grid.size() == texels && shown.size() == face.rules.size());
    GIANT_CHECK(std::all_of(grid.begin(), grid.end(), [](u32 v) { return v == 0; }));
    GIANT_CHECK(!wrinkle_grid(face, rest, shown, grid));

    // The strongest of a rule's shapes counts (1 here, of 0.2 and 1), times the rule's weight.
    std::vector<float> pose = {0.2f, 1.0f, 0.0f, 0.0f};
    GIANT_CHECK(wrinkle_grid(face, pose, shown, grid));
    GIANT_CHECK((grid[0] & 0xFFu) == 128 && (grid[1] & 0xFFu) == 50 && (grid[0] >> 8) == 0 && grid[5] == 0);
    GIANT_CHECK(!wrinkle_grid(face, pose, shown, grid));
    // (A weaker shape of the rule moving changes nothing shown.)
    pose[0] = 0.6f;
    GIANT_CHECK(!wrinkle_grid(face, pose, shown, grid));

    // Two rules of a set add, to 255 at most; another set has its own byte.
    pose = {0.0f, 1.0f, 1.0f, 0.5f};
    GIANT_CHECK(wrinkle_grid(face, pose, shown, grid));
    GIANT_CHECK((grid[1] & 0xFFu) == 250 && (grid[0] & 0xFFu) == 128);
    GIANT_CHECK(((grid[5] >> 16) & 0xFFu) == 128 && (grid[5] & 0xFFFFu) == 0 && (grid[5] >> 24) == 0);
    face.rules[0].weight = 1.0f;
    GIANT_CHECK(wrinkle_grid(face, pose, shown, grid) && (grid[1] & 0xFFu) == 255);
    // A rule's box drawn in round its region changes nothing of the grid.
    const std::vector<u32> whole = grid;
    for (FaceWrinkles::Rule& rule : face.rules) fit_box(rule);
    GIANT_CHECK(face.rules[0].box[0] == 0 && face.rules[0].box[2] == 1 && face.rules[0].box[1] == 0 && face.rules[0].box[3] == 0);
    GIANT_CHECK(face.rules[2].box[0] == 5 && face.rules[2].box[2] == 5 && face.rules[2].box[3] == 0);
    shown.clear();
    GIANT_CHECK(wrinkle_grid(face, pose, shown, grid) && grid == whole);

    // Weights past 0 to 1, missing or no numbers: clamped, 0 and 0.
    pose = {-3.0f, std::numeric_limits<float>::quiet_NaN(), 7.0f};
    GIANT_CHECK(wrinkle_grid(face, pose, shown, grid));
    GIANT_CHECK((grid[0] & 0xFFu) == 0 && (grid[1] & 0xFFu) == 200 && grid[5] == 0);
    GIANT_CHECK(wrinkle_grid(face, {}, shown, grid) && std::all_of(grid.begin(), grid.end(), [](u32 v) { return v == 0; }));
}
