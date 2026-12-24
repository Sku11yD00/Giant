#include "giant/geometry/breakable.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <string_view>

using namespace giant;
using namespace giant::geometry;

namespace {


std::span<const u8> bytes(std::string_view text) {
    return {reinterpret_cast<const u8*>(text.data()), text.size()};
}

const BreakablePiece* find(const BreakableFile& f, std::string_view name) {
    for (const BreakablePiece& p : f.pieces) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

bool has_problem(const BreakableFile& f, std::string_view object) {
    return std::any_of(f.problems.begin(), f.problems.end(), [object](const std::string& p) { return p.starts_with(object); });
}

} // namespace

GIANT_TEST("breakable: a pre-cut file's levels, whole, extras and hulls are read as the guide says") {
    const BreakableFile f = read_breakable_gltf_memory(bytes(testing::k_breakable_house));
    GIANT_CHECK(f.ok());
    GIANT_CHECK(f.root == "House");
    // The whole first, then each piece before its children.
    GIANT_CHECK(f.pieces.size() == 6);
    GIANT_CHECK(f.pieces[0].whole && f.pieces[0].name == "House_whole" && f.pieces[0].hull.empty());
    for (usize i = 0; i < f.pieces.size(); ++i) {
        if (f.pieces[i].parent != k_breakable_no_parent) GIANT_CHECK(f.pieces[i].parent < i);
    }
    const BreakablePiece* left = find(f, "L1_left");
    const BreakablePiece* right = find(f, "L1_right");
    const BreakablePiece* a = find(f, "L2_right_a");
    const BreakablePiece* b = find(f, "L2_right_b");
    GIANT_CHECK(left != nullptr && right != nullptr && a != nullptr && b != nullptr);
    if (left == nullptr || right == nullptr || a == nullptr || b == nullptr) return;
    GIANT_CHECK(left->level == 1 && right->level == 1 && a->level == 2 && b->level == 2);
    GIANT_CHECK(left->parent == k_breakable_no_parent && f.pieces[a->parent].name == "L1_right");
    // Relative to the root (moved 10 m in x): the file's own offsets.
    GIANT_CHECK_NEAR(left->position.x, -0.5f, 1e-5f);
    GIANT_CHECK_NEAR(left->position.y, 0.5f, 1e-5f);
    // A child under a turned parent: its place through the parent's turn, its scale its own.
    GIANT_CHECK_NEAR(a->position.x, 0.5f, 1e-4f);
    GIANT_CHECK_NEAR(a->position.y, 0.75f, 1e-4f);
    GIANT_CHECK_NEAR(a->scale.y, 0.5f, 1e-4f);
    GIANT_CHECK_NEAR(std::fabs(a->rotation.y), 0.7071068f, 1e-4f);
    // Extras: its own, else its parent's material; the root's reaches the L1 pieces without one.
    GIANT_CHECK(left->material == "concrete" && left->support && left->strength == 2500.0f);
    GIANT_CHECK(right->material == "brick" && right->anchor && !right->support);
    GIANT_CHECK(a->material == "brick" && b->material == "glass");
    GIANT_CHECK(right->inside_faces && !left->inside_faces);
    GIANT_CHECK(left->triangles == 12);
    // Hulls: a cube's 8 corners; the _col's (90%) for L1_right.
    GIANT_CHECK(left->hull.size() == 8);
    GIANT_CHECK(right->hull.size() == 8);
    float far = 0.0f;
    for (const Vec3& v : right->hull) far = std::max(far, std::fabs(v.x));
    GIANT_CHECK_NEAR(far, 0.45f, 1e-5f);
    // The mistakes are said by name, and left out.
    GIANT_CHECK(has_problem(f, "Wall: not named"));
    GIANT_CHECK(has_problem(f, "L3_lost: an L3_ piece under the root"));
    GIANT_CHECK(has_problem(f, "L1_tiny: smaller than 5 cm"));
    GIANT_CHECK(has_problem(f, "L1_tiny: giant_material \"jelly\""));
    GIANT_CHECK(find(f, "Wall") == nullptr && find(f, "L3_lost") == nullptr);
    // (A material no one knows is taken as not said: the root's.)
    GIANT_CHECK(find(f, "L1_tiny") != nullptr && find(f, "L1_tiny")->material == "brick");
}

GIANT_TEST("breakable: names that cannot address a piece, and flat pieces, are said") {
    std::string text(testing::k_breakable_house);
    const auto rename = [&text](std::string_view from, std::string_view to) {
        const usize at = text.find(std::string("\"name\":\"") + std::string(from) + "\"");
        if (at != std::string::npos) text.replace(at + 8, from.size(), to);
    };
    // The stray "Wall" renamed L1_left: both left out (the kept one could not be imported by name),
    // and L1_right named with a slash.
    rename("Wall", "L1_left");
    rename("L1_right", "L1_ri/ght");
    const BreakableFile f = read_breakable_gltf_memory(bytes(text));
    GIANT_CHECK(f.ok());
    GIANT_CHECK(find(f, "L1_left") == nullptr && has_problem(f, "L1_left: another object in the file has this name"));
    GIANT_CHECK(find(f, "L1_ri/ght") == nullptr && find(f, "L2_right_a") == nullptr && has_problem(f, "L1_ri/ght: its name has"));
    // A pane with no depth: no hull, said.
    std::string pane(testing::k_breakable_house);
    pane.replace(pane.find("\"scale\":[0.01,0.01,0.01]"), 24, "\"scale\":[1,1,0.0001]");
    const BreakableFile g = read_breakable_gltf_memory(bytes(pane));
    GIANT_CHECK(find(g, "L1_tiny") != nullptr && find(g, "L1_tiny")->hull.empty() && has_problem(g, "L1_tiny: flat"));
}

GIANT_TEST("breakable: a file without a breakable root is said, and one object can be imported alone") {
    const std::string plain = std::string(testing::k_breakable_house).replace(std::string(testing::k_breakable_house).find("\"giant_breakable\":1,"), 20, "");
    const BreakableFile f = read_breakable_gltf_memory(bytes(plain));
    GIANT_CHECK(!f.ok() && f.error.find("giant_breakable") != std::string::npos);
    // One piece alone, in its own frame (not moved by the root's 10 m or its own offset).
    const ImportResult piece = import_gltf_node_memory(bytes(testing::k_breakable_house), "L2_right_a");
    GIANT_CHECK(piece.ok());
    GIANT_CHECK(piece.mesh.indices.size() == 36);
    float lo = 1e9f, hi = -1e9f;
    for (const Vertex& v : piece.mesh.vertices) {
        lo = std::min(lo, v.position.x);
        hi = std::max(hi, v.position.x);
    }
    GIANT_CHECK_NEAR(lo, -0.5f, 1e-5f);
    GIANT_CHECK_NEAR(hi, 0.5f, 1e-5f);
    GIANT_CHECK(piece.materials.size() == 1 && piece.materials[0].name == "Inside_Concrete");
    GIANT_CHECK(!import_gltf_node_memory(bytes(testing::k_breakable_house), "No_such").ok());
}

GIANT_TEST("breakable: hull points keep a shape's corners, at most as many as asked") {
    std::vector<Vec3> sphere;
    for (int i = 0; i < 2000; ++i) {
        const float y = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / 2000.0f;
        const float r = std::sqrt(1.0f - y * y);
        const float a = 2.4f * static_cast<float>(i);
        sphere.push_back({r * std::cos(a), y, r * std::sin(a)});
    }
    const std::vector<Vec3> kept = hull_points(sphere, 64);
    GIANT_CHECK(kept.size() > 40 && kept.size() <= 64);
    // Spread over the sphere: no direction is far from a kept point.
    float worst = 1.0f;
    for (const Vec3& d : sphere) {
        float best = -1.0f;
        for (const Vec3& k : kept) best = std::max(best, dot(d, k));
        worst = std::min(worst, best);
    }
    GIANT_CHECK(worst > 0.8f);
    // A cube's corners among its many face points: all 8, nothing else needed.
    std::vector<Vec3> cube;
    for (int i = 0; i <= 10; ++i) {
        for (int j = 0; j <= 10; ++j) {
            const float u = -0.5f + 0.1f * static_cast<float>(i), v = -0.5f + 0.1f * static_cast<float>(j);
            for (const float s : {-0.5f, 0.5f}) {
                cube.push_back({s, u, v});
                cube.push_back({u, s, v});
                cube.push_back({u, v, s});
            }
        }
    }
    const std::vector<Vec3> corners = hull_points(cube, 64);
    usize found = 0;
    for (const Vec3& c : corners) {
        if (std::fabs(std::fabs(c.x) - 0.5f) < 1e-5f && std::fabs(std::fabs(c.y) - 0.5f) < 1e-5f && std::fabs(std::fabs(c.z) - 0.5f) < 1e-5f) ++found;
    }
    GIANT_CHECK(found == 8);
    GIANT_CHECK(hull_points({}, 64).empty());
}
