// Models (model_mesh.h): made from triangles, their edits keeping them closed and facing out, their triangles.
#include "../src/model_mesh.h"

#include "giant/geometry/mesh.h"

#include "giant_test.h"

#include <cmath>
#include <map>

using namespace giant;
using namespace giant::editor;
using world::Model;

namespace {

Model box_model() { return model_from_mesh("box", geometry::make_cube(), {0.5f, 0.5f, 0.5f}); }

// Every edge shared by exactly two faces, once each way: a closed surface with its faces all turned alike.
bool closed(const Model& m) {
    std::map<std::pair<u32, u32>, int> seen;
    for (const world::ModelFace& f : m.faces) {
        for (usize i = 0; i < f.corners.size(); ++i) {
            const auto key = std::make_pair(f.corners[i], f.corners[(i + 1) % f.corners.size()]);
            if (++seen[key] > 1) return false;
        }
    }
    for (const auto& [edge, n] : seen) {
        if (!seen.contains({edge.second, edge.first})) return false;
    }
    return true;
}

// The volume it holds (positive: faces turned out).
double volume(const Model& m) {
    const geometry::ImportResult r = model_import(m);
    double v = 0.0;
    for (usize i = 0; i + 2 < r.mesh.indices.size(); i += 3) {
        const Vec3 a = r.mesh.vertices[r.mesh.indices[i]].position, b = r.mesh.vertices[r.mesh.indices[i + 1]].position,
                   c = r.mesh.vertices[r.mesh.indices[i + 2]].position;
        v += static_cast<double>(dot(a, cross(b, c))) / 6.0;
    }
    return v;
}

// The face whose normal points most along `dir`.
u32 face_toward(const Model& m, const Vec3& dir) {
    u32 best = 0;
    float most = -2.0f;
    for (u32 f = 0; f < m.faces.size(); ++f) {
        const float d = dot(normalize_or_zero(face_normal(m, m.faces[f])), dir);
        if (d > most) {
            most = d;
            best = f;
        }
    }
    return best;
}

} // namespace

GIANT_TEST("models: a box's triangles become six quads on eight points, closed, a cubic metre") {
    const Model m = box_model();
    GIANT_CHECK(m.points.size() == 8);
    GIANT_CHECK(m.faces.size() == 6);
    for (const world::ModelFace& f : m.faces) GIANT_CHECK(f.corners.size() == 4);
    GIANT_CHECK(closed(m));
    GIANT_CHECK_NEAR(volume(m), 1.0, 1e-5);
    GIANT_CHECK(world::model_problem(m).empty());
    GIANT_CHECK(model_edges(m).size() == 12);
    const geometry::ImportResult r = model_import(m);
    GIANT_CHECK(r.mesh.indices.size() == 36);
    GIANT_CHECK(r.materials.size() == 1 && r.materials[0].name == model_part_name(0));
    GIANT_CHECK(r.triangle_materials.size() == 12);
}

GIANT_TEST("models: a name with its version, changed by any edit") {
    Model m = box_model();
    const std::string before = model_path(m);
    GIANT_CHECK(before.starts_with("@model/box/"));
    GIANT_CHECK(model_name_of_path(before) == std::optional<std::string>("box"));
    GIANT_CHECK(!model_name_of_path("@model/box").has_value());
    GIANT_CHECK(model_path(m) == before);
    GIANT_CHECK(move_points(m, std::vector<u32>{0}, {0.1f, 0, 0}).empty());
    GIANT_CHECK(model_path(m) != before);
}

GIANT_TEST("models: extrude pulls a face out with walls round it, in and out") {
    Model m = box_model();
    const u32 top = face_toward(m, {0, 1, 0});
    std::vector<u32> picked;
    GIANT_CHECK(extrude_faces(m, std::vector<u32>{top}, 1.0f, &picked).empty());
    GIANT_CHECK(m.faces.size() == 10 && m.points.size() == 12);
    GIANT_CHECK(closed(m));
    GIANT_CHECK_NEAR(volume(m), 2.0, 1e-4);
    GIANT_CHECK(picked.size() == 1 && face_centre(m, m.faces[picked[0]]).y > 1.4f);
    // Two neighbouring faces as one region: one wall between none of them.
    Model two = box_model();
    const std::vector<u32> both{face_toward(two, {0, 1, 0}), face_toward(two, {1, 0, 0})};
    GIANT_CHECK(extrude_faces(two, both, 0.5f).empty());
    GIANT_CHECK(closed(two));
    GIANT_CHECK(two.faces.size() == 6 + 6);
    // Pushed in.
    Model in = box_model();
    GIANT_CHECK(extrude_faces(in, std::vector<u32>{face_toward(in, {0, 1, 0})}, -0.25f).empty());
    GIANT_CHECK(closed(in));
    GIANT_CHECK_NEAR(volume(in), 0.75, 1e-4);
    GIANT_CHECK(!extrude_faces(in, std::vector<u32>{99}, 1.0f).empty());
}

GIANT_TEST("models: inset and bevel keep the box closed; too deep an inset is refused") {
    Model m = box_model();
    const u32 top = face_toward(m, {0, 1, 0});
    GIANT_CHECK(inset_faces(m, std::vector<u32>{top}, 0.1f).empty());
    GIANT_CHECK(m.faces.size() == 10);
    GIANT_CHECK(closed(m));
    GIANT_CHECK_NEAR(volume(m), 1.0, 1e-4);
    GIANT_CHECK_NEAR(face_area(m, m.faces[top]), 0.64f, 1e-4f);
    Model deep = box_model();
    const Model was = deep;
    GIANT_CHECK(!inset_faces(deep, std::vector<u32>{face_toward(deep, {0, 1, 0})}, 0.6f).empty());
    GIANT_CHECK(deep == was);
    Model bevel = box_model();
    GIANT_CHECK(bevel_faces(bevel, std::vector<u32>{face_toward(bevel, {0, 1, 0})}, 0.1f).empty());
    GIANT_CHECK(closed(bevel));
    GIANT_CHECK(volume(bevel) > 1.0 && volume(bevel) < 1.1);
}

GIANT_TEST("models: a loop cut goes round the ring of quads, at the fraction asked, and evenly for several") {
    Model m = box_model();
    const std::vector<ModelEdge> edges = model_edges(m);
    // A vertical edge: the cut runs round the four sides.
    ModelEdge up{};
    for (const ModelEdge& e : edges) {
        const Vec3 d = m.points[e[1]] - m.points[e[0]];
        if (std::fabs(d.y) > 0.5f) up = e;
    }
    GIANT_CHECK(edge_ring(m, up).size() == 4);
    const float from_y = m.points[up[0]].y;
    GIANT_CHECK(loop_cut(m, up, 0.25f).empty());
    GIANT_CHECK(m.faces.size() == 10 && m.points.size() == 12);
    GIANT_CHECK(closed(m));
    GIANT_CHECK_NEAR(volume(m), 1.0, 1e-4);
    // Every new point a quarter of the way from the first point's end.
    usize at_quarter = 0;
    for (const Vec3& p : m.points) {
        if (std::fabs(p.y - (from_y + (from_y < 0.0f ? 0.25f : -0.25f))) < 1e-4f) ++at_quarter;
    }
    GIANT_CHECK(at_quarter == 4);
    Model three = box_model();
    GIANT_CHECK(loop_cut(three, up, 0.5f, 3).empty());
    GIANT_CHECK(three.faces.size() == 6 + 12);
    GIANT_CHECK(closed(three));
    // A top edge: round the top, a side, the bottom and the other side.
    Model across = box_model();
    ModelEdge flat{};
    for (const ModelEdge& e : model_edges(across)) {
        const Vec3 a = across.points[e[0]], b = across.points[e[1]];
        if (a.y > 0.0f && b.y > 0.0f) flat = e;
    }
    GIANT_CHECK(loop_cut(across, flat, 0.5f).empty());
    GIANT_CHECK(closed(across));
    GIANT_CHECK(across.faces.size() == 10);
    GIANT_CHECK(!loop_cut(across, {0, 0}, 0.5f).empty());
}

GIANT_TEST("models: a cut across a loop stops at a face that is no quad, which takes the new corner") {
    Model m = box_model();
    const u32 top = face_toward(m, {0, 1, 0});
    // The top cut corner to corner: two triangles, so a ring through the top ends there.
    const std::vector<u32> c = m.faces[top].corners;
    GIANT_CHECK(cut_face(m, top, c[0], c[2]).empty());
    GIANT_CHECK(m.faces.size() == 7);
    GIANT_CHECK(closed(m));
    GIANT_CHECK(!cut_face(m, top, c[0], c[1]).empty());
    ModelEdge side_top{};
    for (const ModelEdge& e : model_edges(m)) {
        const Vec3 a = m.points[e[0]], b = m.points[e[1]];
        if (a.y > 0.0f && b.y > 0.0f && std::fabs(a.x - b.x) > 0.5f && std::fabs(a.z - b.z) < 1e-4f) side_top = e;
    }
    GIANT_CHECK(loop_cut(m, side_top, 0.5f).empty());
    GIANT_CHECK(closed(m));
}

GIANT_TEST("models: the knife cuts a face between two points on its edges, its neighbours keep the points") {
    Model m = box_model();
    const u32 top = face_toward(m, {0, 1, 0});
    const std::vector<u32> c = m.faces[top].corners;
    GIANT_CHECK(knife_face(m, top, {c[0], c[1]}, 0.5f, {c[2], c[3]}, 0.5f).empty());
    GIANT_CHECK(m.faces.size() == 7 && m.points.size() == 10);
    GIANT_CHECK(closed(m));
    GIANT_CHECK_NEAR(volume(m), 1.0, 1e-4);
}

GIANT_TEST("models: delete, flip, weld, bridge, duplicate and mirror") {
    Model m = box_model();
    GIANT_CHECK(delete_faces(m, std::vector<u32>{face_toward(m, {0, 1, 0})}).empty());
    GIANT_CHECK(m.faces.size() == 5 && !closed(m));

    Model f = box_model();
    GIANT_CHECK(flip_faces(f, std::vector<u32>{0, 1, 2, 3, 4, 5}).empty());
    GIANT_CHECK(closed(f));
    GIANT_CHECK_NEAR(volume(f), -1.0, 1e-4);

    // Welding the top's four corners: a pyramid.
    Model w = box_model();
    GIANT_CHECK(weld_points(w, w.faces[face_toward(w, {0, 1, 0})].corners).empty());
    GIANT_CHECK(w.points.size() == 5 && w.faces.size() == 5);
    GIANT_CHECK(closed(w));
    GIANT_CHECK_NEAR(volume(w), 1.0 / 3.0, 1e-4);

    // Two boxes apart in one model, bridged by their facing sides: one closed shape.
    Model b = box_model();
    std::vector<u32> copy;
    GIANT_CHECK(duplicate_faces(b, std::vector<u32>{0, 1, 2, 3, 4, 5}, {3.0f, 0, 0}, &copy).empty());
    GIANT_CHECK(b.faces.size() == 12 && copy.size() == 6);
    u32 right_of_first = 0, left_of_second = 0;
    for (u32 i = 0; i < b.faces.size(); ++i) {
        const Vec3 n = normalize_or_zero(face_normal(b, b.faces[i]));
        const Vec3 c = face_centre(b, b.faces[i]);
        if (n.x > 0.9f && c.x < 1.0f) right_of_first = i;
        if (n.x < -0.9f && c.x > 2.0f) left_of_second = i;
    }
    GIANT_CHECK(bridge_faces(b, right_of_first, left_of_second).empty());
    GIANT_CHECK(closed(b));
    GIANT_CHECK_NEAR(volume(b), 2.0 + 2.0, 1e-3);

    // A box from x 0 to 1, mirrored across x: one box twice as wide (the faces on the plane gone).
    Model half = box_model();
    GIANT_CHECK(move_points(half, std::vector<u32>{0, 1, 2, 3, 4, 5, 6, 7}, {0.5f, 0, 0}).empty());
    GIANT_CHECK(mirror_model(half, 0).empty());
    GIANT_CHECK(closed(half));
    GIANT_CHECK(half.faces.size() == 10 && half.points.size() == 12);
    GIANT_CHECK_NEAR(volume(half), 2.0, 1e-4);
}

GIANT_TEST("models: a colour on picked faces, parts a colour, and all one colour again") {
    Model m = box_model();
    const u32 top = face_toward(m, {0, 1, 0});
    GIANT_CHECK(colour_faces(m, std::vector<u32>{top}, {0.8f, 0.1f, 0.1f}).empty());
    GIANT_CHECK(m.colours.size() == 2 && m.faces[top].colour == 1);
    const geometry::ImportResult r = model_import(m);
    GIANT_CHECK(r.materials.size() == 2);
    usize red = 0;
    for (const u16 t : r.triangle_materials) {
        if (r.materials[t].base_color.x > 0.7f) ++red;
    }
    GIANT_CHECK(red == 2);
    // Coloured back to grey: the red is let go.
    GIANT_CHECK(colour_faces(m, std::vector<u32>{top}, {0.5f, 0.5f, 0.5f}).empty());
    GIANT_CHECK(m.colours.size() == 1);
    // At most 32 colours; a face's own colour makes room for its next.
    Model many = box_model();
    GIANT_CHECK(loop_cut(many, model_edges(many)[0], 0.5f, 40).empty());
    for (u32 f = 0; f < 31; ++f) GIANT_CHECK(colour_faces(many, std::vector<u32>{f}, {0.0f, static_cast<float>(f) / 40.0f, 1.0f}).empty());
    GIANT_CHECK(many.colours.size() == 32);
    GIANT_CHECK(!colour_faces(many, std::vector<u32>{40}, {1.0f, 1.0f, 0.0f}).empty());
    GIANT_CHECK(colour_faces(many, std::vector<u32>{30}, {1.0f, 1.0f, 0.0f}).empty());
    colour_all(many, {0.2f, 0.2f, 0.2f});
    GIANT_CHECK(many.colours.size() == 1 && world::model_problem(many).empty());
}

GIANT_TEST("models: a concave face is cut into triangles inside it, and picked where it is") {
    Model m;
    m.name = "l";
    // An L on the ground, facing up (counter-clockwise seen from above: x then -z).
    m.points = {{0, 0, 0}, {2, 0, 0}, {2, 0, -1}, {1, 0, -1}, {1, 0, -2}, {0, 0, -2}};
    m.faces = {{{0, 1, 2, 3, 4, 5}, 0}};
    GIANT_CHECK(world::model_problem(m).empty());
    GIANT_CHECK(face_normal(m, m.faces[0]).y > 0.0f);
    const geometry::ImportResult r = model_import(m);
    GIANT_CHECK(r.mesh.indices.size() == 4 * 3);
    float area = 0.0f;
    for (usize i = 0; i + 2 < r.mesh.indices.size(); i += 3) {
        const Vec3 a = r.mesh.vertices[r.mesh.indices[i]].position, b = r.mesh.vertices[r.mesh.indices[i + 1]].position,
                   c = r.mesh.vertices[r.mesh.indices[i + 2]].position;
        const Vec3 n = cross(b - a, c - a);
        GIANT_CHECK(n.y > 0.0f); // (all facing up: none folded over)
        area += length(n) * 0.5f;
    }
    GIANT_CHECK_NEAR(area, 3.0f, 1e-4f);
    // Picked from above inside the L, not in its notch.
    GIANT_CHECK(pick_face(m, {0.5f, 5.0f, -0.5f}, {0, -1, 0}).has_value());
    GIANT_CHECK(!pick_face(m, {1.5f, 5.0f, -1.5f}, {0, -1, 0}).has_value());
}

GIANT_TEST("models: edge loops run through corners where four quads meet") {
    Model m = box_model();
    GIANT_CHECK(loop_cut(m, model_edges(m)[0], 0.5f, 3).empty());
    // The new cut edges round the box: a loop of four through four-quad corners.
    ModelEdge cut{};
    const std::vector<ModelEdge> edges = model_edges(m);
    for (const ModelEdge& e : edges) {
        if (e[0] >= 8 && e[1] >= 8) {
            cut = e;
            break;
        }
    }
    GIANT_CHECK(edge_loop(m, cut).size() == 4);
}

GIANT_TEST("models: edits from the reviews: no crack, no bad edge, no lost faces, no faces turned in") {
    // A loop cut whose ring meets the same face that is no quad from both ends puts the new points in both its sides.
    {
        const Model box = box_model();
        Model m = box;
        const u32 left = face_toward(m, {-1.0f, 0.0f, 0.0f}), top = face_toward(m, {0.0f, 1.0f, 0.0f});
        u32 a = 0, b = 0;
        const auto& lc = m.faces[left].corners;
        const auto& tc = m.faces[top].corners;
        for (usize i = 0; i < lc.size(); ++i) {
            for (usize j = 0; j < tc.size(); ++j) {
                if (tc[j] == lc[(i + 1) % lc.size()] && tc[(j + 1) % tc.size()] == lc[i]) {
                    a = lc[i];
                    b = lc[(i + 1) % lc.size()];
                }
            }
        }
        const u32 p = static_cast<u32>(m.points.size());
        m.points.push_back((m.points[a] + m.points[b]) * 0.5f);
        for (const u32 f : {left, top}) {
            auto& c = m.faces[f].corners;
            for (usize i = 0; i < c.size(); ++i) {
                const u32 x = c[i], y = c[(i + 1) % c.size()];
                if ((x == a && y == b) || (x == b && y == a)) {
                    c.insert(c.begin() + static_cast<std::ptrdiff_t>(i + 1), p);
                    break;
                }
            }
        }
        GIANT_CHECK(closed(m));
        const u32 front = face_toward(m, {0.0f, 0.0f, 1.0f}), right = face_toward(m, {1.0f, 0.0f, 0.0f});
        ModelEdge shared{};
        const auto& fc = m.faces[front].corners;
        const auto& rc = m.faces[right].corners;
        for (usize i = 0; i < fc.size(); ++i) {
            for (usize j = 0; j < rc.size(); ++j) {
                if (rc[j] == fc[(i + 1) % fc.size()] && rc[(j + 1) % rc.size()] == fc[i]) shared = {fc[i], fc[(i + 1) % fc.size()]};
            }
        }
        GIANT_CHECK(loop_cut(m, shared, 0.5f).empty());
        GIANT_CHECK(closed(m));
        GIANT_CHECK_NEAR(volume(m), 1.0, 1e-4);
    }
    // The knife on an edge the model does not have: refused, nothing read past the points.
    {
        Model m = box_model();
        GIANT_CHECK(!knife_face(m, 0, {999999u, 0u}, 0.5f, {0u, 1u}, 0.5f).empty());
        GIANT_CHECK(m.faces.size() == 6 && closed(m));
    }
    // Mirror drops only faces that met their mirror on its plane: a two-sided card away from it stays.
    {
        Model m;
        m.name = "card";
        m.points = {{1.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {2.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 0.0f}};
        world::ModelFace f;
        f.corners = {0, 1, 2, 3};
        m.faces.push_back(f);
        f.corners = {3, 2, 1, 0};
        m.faces.push_back(f);
        GIANT_CHECK(mirror_model(m, 0).empty());
        GIANT_CHECK(m.faces.size() == 4);
    }
    // A size below 0 on one axis mirrors the points: the faces turn round with them and still face out.
    {
        Model m = box_model();
        std::vector<u32> all(m.points.size());
        for (u32 i = 0; i < all.size(); ++i) all[i] = i;
        GIANT_CHECK(transform_points(m, all, {}, Quat{}, {-1.0f, 1.0f, 1.0f}, {}).empty());
        GIANT_CHECK(closed(m));
        GIANT_CHECK_NEAR(volume(m), 1.0, 1e-4);
        GIANT_CHECK(!transform_points(m, all, {}, Quat{}, {0.0f, 1.0f, 1.0f}, {}).empty());
    }
}
