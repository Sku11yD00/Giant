// Where two cut pieces meet (hull_contact): the patch they share, by the faces they have.
#include "../src/hull_contact.h"

#include "giant_test.h"

#include <array>
#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::sim;

namespace {

// What stands on an outline in x and y, `thick` deep in z.
std::vector<Vec3> plate(const std::vector<std::array<float, 2>>& outline, float thick) {
    std::vector<Vec3> out;
    for (const auto& p : outline) {
        out.push_back({p[0], p[1], -thick * 0.5f});
        out.push_back({p[0], p[1], thick * 0.5f});
    }
    return out;
}
bool about(float a, float b, float by) { return std::fabs(a - b) <= by; }

} // namespace

GIANT_TEST("hull contact: two halves of a wall cut aslant meet over the whole cut, not by a sliver") {
    // (4 m wide, 3 m tall, 0.2 m thick, cut from (0, 1) to (4, 2).)
    const HullFaces low = hull_faces(plate({{0, 0}, {4, 0}, {4, 2}, {0, 1}}, 0.2f));
    const HullFaces high = hull_faces(plate({{0, 1}, {4, 2}, {4, 3}, {0, 3}}, 0.2f));
    GIANT_CHECK(low.normals.size() == 6 && low.edges.size() == 12);
    const HullContact c = hull_contact(low, high, 0.02f);
    const float cut = std::sqrt(17.0f);
    GIANT_CHECK(about(c.apart, 0.0f, 1e-3f));
    GIANT_CHECK(c.axis == 1);
    GIANT_CHECK(about(c.area, cut * 0.2f, 0.01f));
    GIANT_CHECK(about(c.wide[0], 0.2f, 0.01f)); // z, then x: along the cut
    GIANT_CHECK(about(c.wide[1], cut, 0.05f));
    GIANT_CHECK(about(c.at.x, 2.0f, 0.02f) && about(c.at.y, 1.5f, 0.02f) && about(c.at.z, 0.0f, 0.01f));
    // The same seen from the other.
    const HullContact d = hull_contact(high, low, 0.02f);
    GIANT_CHECK(d.axis == 1 && about(d.area, c.area, 1e-3f) && length(d.at - c.at) < 0.01f);
}

GIANT_TEST("hull contact: bounds that overlap are not pieces that meet; an edge is no joint; nor is a gap") {
    const HullFaces left = hull_faces(plate({{0, 0}, {2, 0}, {0, 2}}, 0.2f));
    const HullFaces past = hull_faces(plate({{2, 1}, {2, 2}, {1, 2}}, 0.2f)); // 0.7 m past the slant
    const HullContact c = hull_contact(left, past, 0.02f);
    GIANT_CHECK(c.apart > 0.5f && c.area == 0.0f);
    // Corner to corner.
    const HullFaces a = hull_faces(plate({{0, 0}, {1, 0}, {1, 1}, {0, 1}}, 0.2f));
    const HullFaces b = hull_faces(plate({{1, 1}, {2, 1}, {2, 2}, {1, 2}}, 0.2f));
    GIANT_CHECK(hull_contact(a, b, 0.02f).area < 1e-3f);
    // Half a side shared, a little in each other, a little apart.
    for (const float by : {-0.01f, 0.0f, 0.01f}) {
        const HullFaces half = hull_faces(plate({{1 + by, 0.5f}, {2, 0.5f}, {2, 1.5f}, {1 + by, 1.5f}}, 0.2f));
        const HullContact h = hull_contact(a, half, 0.02f);
        GIANT_CHECK(h.axis == 0 && about(h.apart, by, 1e-3f));
        GIANT_CHECK(about(h.wide[0], 0.5f, 0.01f) && about(h.wide[1], 0.2f, 0.01f));
        GIANT_CHECK(about(h.at.y, 0.75f, 0.01f));
    }
    const HullFaces off = hull_faces(plate({{1.05f, 0}, {2, 0}, {2, 1}, {1.05f, 1}}, 0.2f));
    GIANT_CHECK(about(hull_contact(a, off, 0.02f).apart, 0.05f, 1e-3f));
}

GIANT_TEST("hull contact: thin panes, flat hulls and too few points") {
    // Two shards of a 4 mm pane, and one lying on the other.
    const HullFaces a = hull_faces(plate({{0, 0}, {0.3f, 0}, {0.3f, 0.4f}, {0, 0.4f}}, 0.004f));
    const HullFaces b = hull_faces(plate({{0.3f, 0}, {0.6f, 0}, {0.6f, 0.4f}, {0.3f, 0.4f}}, 0.004f));
    const HullContact side = hull_contact(a, b, 0.02f);
    GIANT_CHECK(side.axis == 0 && about(side.area, 0.4f * 0.004f, 2e-4f));
    HullFaces on = a;
    for (Vec3& c : on.corners) c.z += 0.004f;
    const HullContact lies = hull_contact(a, on, 0.02f);
    GIANT_CHECK(lies.axis == 2 && about(lies.area, 0.12f, 1e-3f));
    // A bevel across a thin board: they lie on it all the same.
    for (const float lean : {0.0f, 0.5f, 1.2f}) {
        const float off = 0.00625f * lean;
        const HullFaces low = hull_faces(std::vector<Vec3>{{0, 0, -0.00625f}, {1, 0, -0.00625f}, {0, 0, 0.00625f}, {1, 0, 0.00625f}, {0, 1 - off, -0.00625f}, {1, 1 - off, -0.00625f}, {0, 1 + off, 0.00625f}, {1, 1 + off, 0.00625f}});
        const HullFaces top = hull_faces(std::vector<Vec3>{{0, 2, -0.00625f}, {1, 2, -0.00625f}, {0, 2, 0.00625f}, {1, 2, 0.00625f}, {0, 1 - off, -0.00625f}, {1, 1 - off, -0.00625f}, {0, 1 + off, 0.00625f}, {1, 1 + off, 0.00625f}});
        const float cut = 0.0125f * std::sqrt(1.0f + lean * lean);
        GIANT_CHECK(about(hull_contact(low, top, 0.02f).area, cut, 0.3f * cut));
    }
    const HullFaces none = hull_faces(std::vector<Vec3>{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}});
    GIANT_CHECK(none.normals.empty());
    GIANT_CHECK(hull_contact(a, none, 0.02f).area == 0.0f);
    GIANT_CHECK(hull_contact(HullFaces{}, HullFaces{}, 0.02f).area == 0.0f);
    (void)hull_faces(std::vector<Vec3>{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}}); // flat: whatever it says, it ends
}
