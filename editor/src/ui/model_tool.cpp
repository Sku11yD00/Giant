// The blockout tool's modeling mode (Tab on a block, cube or model; Shift+Tab on any mesh):
// Unreal's modeling tools and Blender's edit mode in the viewport. Points, edges or faces (1, 2, 3) are picked with a click (Shift adds or takes away, Alt
// picks an edge's whole loop, a drag on empty space picks everything inside a box); handles move, turn or size
// what is picked (W, E, R); edits are dragged out and seen before they are made (extrude, inset, bevel, loop cut,
// knife). Every edit is the edit_model command, so it is undone as one step and the AI can do the same.
#include "viewport_tools.h"

#include "look.h"

#include "../blockout.h"
#include "../grid_snap.h"
#include "../terrain_brush_tool.h"

#include "giant/core/log.h"

#include <ImGuizmo.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <unordered_map>

namespace giant::editor {

namespace {

constexpr u64 k_model_groups = 0x6c00000000000000ull;
constexpr ImU32 k_wire = IM_COL32(20, 22, 28, 200);
constexpr ImU32 k_picked = IM_COL32(255, 160, 40, 255);
constexpr ImU32 k_hover = IM_COL32(255, 235, 140, 230);
constexpr ImU32 k_preview = IM_COL32(110, 220, 140, 240);

const world::Model* model_named(const world::Scene& scene, std::string_view name) {
    for (const world::Model& m : scene.models) {
        if (m.name == name) return &m;
    }
    return nullptr;
}

const world::Model* model_of_entity(const world::Scene& scene, const world::Entity& e) {
    if (e.shape != world::Shape::mesh) return nullptr;
    const std::optional<std::string> name = model_name_of_path(e.mesh);
    return name ? model_named(scene, *name) : nullptr;
}

// The model's space and the world's, and the screen.
struct Space {
    const EditorCamera& camera;
    world::Transform at;
    float width, height;
    // (Edits bake the entity's size into the points, but a size set in between, say in Details, still counts here.)
    Vec3 unsize(const Vec3& v) const {
        const auto safe = [](float k) { return std::fabs(k) > 1e-6f ? k : 1e-6f; };
        return {v.x / safe(at.scale.x), v.y / safe(at.scale.y), v.z / safe(at.scale.z)};
    }
    DVec3 world(const Vec3& p) const {
        const Vec3 r = rotate(at.rotation, Vec3{p.x * at.scale.x, p.y * at.scale.y, p.z * at.scale.z});
        return at.position + DVec3{r.x, r.y, r.z};
    }
    Vec3 local(const DVec3& p) const {
        const DVec3 d = p - at.position;
        return unsize(rotate(conjugate(at.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)}));
    }
    Vec3 local_dir(const Vec3& d) const { return unsize(rotate(conjugate(at.rotation), d)); }
    std::optional<ImVec2> screen(const Vec3& p) const {
        const std::optional<WindowPoint> w = project_to_window(camera, world(p), width, height);
        return w ? std::optional<ImVec2>(ImVec2(w->x, w->y)) : std::nullopt;
    }
    // The ray under a point of the window, in the model's space.
    std::pair<Vec3, Vec3> ray(const ImVec2& mouse) const {
        const Vec3 dir = camera_ray(camera, mouse.x, mouse.y, width, height);
        return {local(camera.position), local_dir(dir)};
    }
    // Whether a face is turned toward the camera.
    bool facing(const world::Model& m, const world::ModelFace& f) const {
        const Vec3 eye = local(camera.position);
        return dot(face_normal(m, f), eye - m.points[f.corners[0]]) > 0.0f;
    }
};

float segment_distance(const ImVec2& p, const ImVec2& a, const ImVec2& b, float* along = nullptr) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float len2 = dx * dx + dy * dy;
    float t = len2 > 0.0f ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    if (along != nullptr) *along = t;
    const float cx = a.x + dx * t - p.x, cy = a.y + dy * t - p.y;
    return std::sqrt(cx * cx + cy * cy);
}

// Points and edges on a face turned toward the camera (the rest are behind the model).
// Kept between frames (ViewportTools::ModelLook): the model's edges, and which of them and of its points are seen;
// made again only when the model or the eye (in the model's space) changes, so a still view costs no rebuilding.
struct Seen {
    const std::vector<u8>& point;
    const std::vector<ModelEdge>& edges;
    const std::vector<u8>& edge;  // by edges' numbers
};
u64 edge_key(u32 a, u32 b) { return (static_cast<u64>(std::min(a, b)) << 32) | std::max(a, b); }

std::optional<u32> hover_point(const Space& s, const world::Model& m, const Seen& seen, const ImVec2& mouse, float reach) {
    std::optional<u32> best;
    float nearest = reach;
    for (u32 p = 0; p < m.points.size(); ++p) {
        if (seen.point[p] == 0) continue;
        const auto at = s.screen(m.points[p]);
        if (!at) continue;
        const float d = std::hypot(at->x - mouse.x, at->y - mouse.y);
        if (d < nearest) {
            nearest = d;
            best = p;
        }
    }
    return best;
}

struct EdgeHit {
    ModelEdge edge{};
    float along = 0.0f; // from edge[0]
};
std::optional<EdgeHit> hover_edge(const Space& s, const world::Model& m, const Seen& seen, const ImVec2& mouse, float reach) {
    std::optional<EdgeHit> best;
    float nearest = reach;
    for (usize i = 0; i < seen.edges.size(); ++i) {
        if (seen.edge[i] == 0) continue;
        const ModelEdge& e = seen.edges[i];
        const auto a = s.screen(m.points[e[0]]), b = s.screen(m.points[e[1]]);
        if (!a || !b) continue;
        float along = 0.0f;
        const float d = segment_distance(mouse, *a, *b, &along);
        if (d < nearest) {
            nearest = d;
            best = EdgeHit{e, along};
        }
    }
    return best;
}

std::optional<u32> hover_face(const Space& s, const world::Model& m, const ImVec2& mouse) {
    const auto [from, dir] = s.ray(mouse);
    const std::optional<ModelHit> hit = pick_face(m, from, dir);
    return hit ? std::optional<u32>(hit->face) : std::nullopt;
}

void draw_face(ImDrawList* draw, const Space& s, const world::Model& m, const world::ModelFace& f, ImU32 fill, ImU32 line, float thick) {
    std::vector<ImVec2> pts;
    for (const u32 c : f.corners) {
        const auto p = s.screen(m.points[c]);
        if (!p) return;
        pts.push_back(*p);
    }
    if (fill != 0) {
        // (Fan from its first corner: good for the convex faces a blockout has; a concave one still shows its outline.)
        for (usize i = 1; i + 1 < pts.size(); ++i) draw->AddTriangleFilled(pts[0], pts[i], pts[i + 1], fill);
    }
    if (line != 0) draw->AddPolyline(pts.data(), static_cast<int>(pts.size()), line, ImDrawFlags_Closed, thick);
}

void draw_edges(ImDrawList* draw, const Space& s, const world::Model& m, std::span<const ModelEdge> edges, const std::vector<u8>* seen,
                ImU32 colour, float thick) {
    for (usize i = 0; i < edges.size(); ++i) {
        if (seen != nullptr && (*seen)[i] == 0) continue;
        const ModelEdge& e = edges[i];
        const auto a = s.screen(m.points[e[0]]), b = s.screen(m.points[e[1]]);
        if (a && b) draw->AddLine(*a, *b, colour, thick);
    }
}

// The middle of what is picked (the model's space).
Vec3 middle(const world::Model& m, std::span<const u32> points) {
    Vec3 c{};
    for (const u32 p : points) c = c + m.points[p];
    return points.empty() ? c : c * (1.0f / static_cast<float>(points.size()));
}

Vec3 tool_colour(const ViewportTool& tool) {
    for (const BlockColour& c : k_block_colours) {
        std::string name = c.name;
        for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (name == tool.blockout_colour) return c.colour;
    }
    return k_block_colours[0].colour;
}

} // namespace

bool ViewportTools::model_op(const char* op, ai::Json args) {
    args["id"] = m_model_entity;
    args["op"] = op;
    const ai::CommandResult r = m_commands.execute("edit_model", args, {});
    if (!r.ok) {
        m_model_note = r.error;
        log_warning("editor", std::string("edit_model ") + op + ": " + r.error);
        return false;
    }
    m_model_note.clear();
    // What the edit leaves picked (an extrude's caps); points and edges are renumbered by most edits: let go.
    m_model_points.clear();
    m_model_edges.clear();
    m_model_faces.clear();
    if (r.value.contains("picked")) {
        for (const ai::Json& f : r.value["picked"]) m_model_faces.push_back(f.get<u32>());
    }
    if (const world::Entity* e = m_state.scene.find(m_model_entity)) m_model_seen = e->mesh;
    return true;
}

void ViewportTools::enter_model(bool on) {
    m_model_do = ModelDo::nothing;
    m_model_faces.clear();
    m_model_points.clear();
    m_model_edges.clear();
    m_model_note.clear();
    if (!on) {
        m_model_mode = false;
        return;
    }
    const world::Entity* e = m_state.scene.find(m_state.selected);
    if (e == nullptr) return;
    const ai::CommandResult r = m_commands.execute("make_model", {{"id", e->id}}, {});
    if (!r.ok) {
        m_model_note = r.error;
        log_warning("editor", "make_model: " + r.error);
        return;
    }
    m_model_mode = true;
    m_model_entity = e->id;
    if (const world::Entity* now = m_state.scene.find(e->id)) m_model_seen = now->mesh;
}

void ViewportTools::model_keys() {
    const ImGuiIO& io = ImGui::GetIO();
    if (viewport_key(ImGuiKey_Tab) || viewport_key(ImGuiKey_Q)) {
        enter_model(false);
        return;
    }
    if (viewport_key(ImGuiKey_1)) m_model_pick = ModelPick::points;
    if (viewport_key(ImGuiKey_2)) m_model_pick = ModelPick::edges;
    if (viewport_key(ImGuiKey_3)) m_model_pick = ModelPick::faces;
    if (viewport_key(ImGuiKey_W)) m_model_handle = 0;
    if (viewport_key(ImGuiKey_E)) m_model_handle = 1;
    if (viewport_key(ImGuiKey_R)) m_model_handle = 2;
    const world::Entity* e = m_state.scene.find(m_model_entity);
    const world::Model* m = e != nullptr ? model_of_entity(m_state.scene, *e) : nullptr;
    if (m == nullptr) return;
    if (viewport_key(ImGuiKey_A)) {
        // All of the kind picked by (again: none).
        const bool any = !m_model_faces.empty() || !m_model_points.empty() || !m_model_edges.empty();
        m_model_faces.clear();
        m_model_points.clear();
        m_model_edges.clear();
        if (!any) {
            if (m_model_pick == ModelPick::faces) for (u32 f = 0; f < m->faces.size(); ++f) m_model_faces.push_back(f);
            if (m_model_pick == ModelPick::points) for (u32 p = 0; p < m->points.size(); ++p) m_model_points.push_back(p);
            if (m_model_pick == ModelPick::edges) m_model_edges = model_edges(*m);
        }
    }
    const bool faces = !m_model_faces.empty();
    if (viewport_key(ImGuiMod_Ctrl | ImGuiKey_E) && faces) {
        m_model_do = ModelDo::extrude;
        m_model_by = 0.0f;
        m_model_along_from = std::nan("");
    }
    if (viewport_key(ImGuiKey_I) && faces) {
        m_model_do = ModelDo::inset;
        m_model_mouse_from = io.MousePos.x;
        m_model_by = 0.0f;
    }
    if (viewport_key(ImGuiMod_Ctrl | ImGuiKey_B) && faces) {
        m_model_do = ModelDo::bevel;
        m_model_mouse_from = io.MousePos.x;
        m_model_by = 0.0f;
    }
    if (viewport_key(ImGuiMod_Ctrl | ImGuiKey_R)) {
        m_model_do = m_model_do == ModelDo::loop_cut ? ModelDo::nothing : ModelDo::loop_cut;
        m_model_cuts = 1;
    }
    if (viewport_key(ImGuiKey_K)) {
        m_model_do = m_model_do == ModelDo::knife ? ModelDo::nothing : ModelDo::knife;
        m_model_has_a = false;
    }
    if (m_model_do == ModelDo::loop_cut) {
        if (viewport_key(ImGuiKey_Equal) || viewport_key(ImGuiKey_KeypadAdd)) m_model_cuts = std::min(m_model_cuts + 1, 64u);
        if (viewport_key(ImGuiKey_Minus) || viewport_key(ImGuiKey_KeypadSubtract)) m_model_cuts = std::max(m_model_cuts - 1, 1u);
    }
    if (viewport_key(ImGuiMod_Shift | ImGuiKey_B) && m_model_faces.size() == 2) model_op("bridge", {{"faces", m_model_faces}});
    if ((viewport_key(ImGuiKey_Delete) || viewport_key(ImGuiKey_X)) && faces) model_op("delete", {{"faces", m_model_faces}});
    if (viewport_key(ImGuiMod_Shift | ImGuiKey_F) && faces) model_op("flip", {{"faces", m_model_faces}});
    if (viewport_key(ImGuiMod_Shift | ImGuiKey_D) && faces) model_op("duplicate", {{"faces", m_model_faces}, {"offset", {0.0, 0.0, 0.0}}});
    if (viewport_key(ImGuiKey_P) && faces) {
        const Vec3 c = tool_colour(m_state.tool);
        model_op("colour", {{"faces", m_model_faces}, {"colour", {c.x, c.y, c.z}}});
    }
    if (viewport_key(ImGuiKey_M)) {
        const std::vector<u32> points = points_of(*m, m_model_faces, m_model_edges, m_model_points);
        if (points.size() >= 2) model_op("weld", {{"points", points}});
    }
    if (viewport_key(ImGuiKey_J) && m_model_points.size() == 2) {
        // Cut the face both points are corners of.
        for (u32 f = 0; f < m->faces.size(); ++f) {
            const auto& c = m->faces[f].corners;
            if (std::find(c.begin(), c.end(), m_model_points[0]) != c.end() && std::find(c.begin(), c.end(), m_model_points[1]) != c.end()) {
                model_op("cut", {{"face", f}, {"a", m_model_points[0]}, {"b", m_model_points[1]}});
                break;
            }
        }
    }
    if (viewport_key(ImGuiKey_F)) run("focus_entity", {{"id", m_model_entity}});
}

void ViewportTools::draw_model(bool in_view) {
    // The panel first: its edits change the model, and all below reads the model as it is after them.
    model_panel();
    const world::Entity* e = m_state.scene.find(m_model_entity);
    const world::Model* m = e != nullptr ? model_of_entity(m_state.scene, *e) : nullptr;
    if (m == nullptr) {
        enter_model(false);
        return;
    }
    // Changed by something else (undo, a command): what was picked may name other things now.
    // (Not while the handles are held: ImGuizmo must see the drag through to its end; it is then not made.)
    if (e->mesh != m_model_seen && m_model_do != ModelDo::handles) {
        m_model_faces.clear();
        m_model_points.clear();
        m_model_edges.clear();
        m_model_do = m_model_do == ModelDo::loop_cut || m_model_do == ModelDo::knife ? m_model_do : ModelDo::nothing;
        m_model_seen = e->mesh;
    }
    const auto drop_bad = [&] {
        std::erase_if(m_model_faces, [&](u32 f) { return f >= m->faces.size(); });
        std::erase_if(m_model_points, [&](u32 p) { return p >= m->points.size(); });
        std::erase_if(m_model_edges, [&](const ModelEdge& x) { return x[0] >= m->points.size() || x[1] >= m->points.size(); });
    };
    drop_bad();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const float width = io.DisplaySize.x, height = io.DisplaySize.y;
    if (width <= 0.0f || height <= 0.0f) return;
    const Space space{m_state.camera, e->transform, width, height};
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const float ui = ImGui::GetFontSize() / 13.0f;
    const bool flying = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    ModelLook& look = m_model_look;
    if (look.mesh != e->mesh) {
        look.mesh = e->mesh;
        look.edges = model_edges(*m);
        look.has_eye = false;
        look.preview_key.clear();
    }
    if (const Vec3 eye = space.local(m_state.camera.position); !look.has_eye || eye.x != look.eye.x || eye.y != look.eye.y || eye.z != look.eye.z) {
        look.eye = eye;
        look.has_eye = true;
        look.point_seen.assign(m->points.size(), 0);
        std::unordered_map<u64, u32> number;
        number.reserve(look.edges.size());
        for (u32 i = 0; i < look.edges.size(); ++i) number.emplace(edge_key(look.edges[i][0], look.edges[i][1]), i);
        look.edge_seen.assign(look.edges.size(), 0);
        for (const world::ModelFace& f : m->faces) {
            if (!space.facing(*m, f)) continue;
            for (usize i = 0; i < f.corners.size(); ++i) {
                look.point_seen[f.corners[i]] = 1;
                if (const auto it = number.find(edge_key(f.corners[i], f.corners[(i + 1) % f.corners.size()])); it != number.end()) look.edge_seen[it->second] = 1;
            }
        }
    }
    const Seen seen{look.point_seen, look.edges, look.edge_seen};
    // An edit seen before it is made: done again only when what it is made from changes.
    const auto preview = [&](const std::string& key, const auto& edit) -> const std::string& {
        if (look.preview_key != key) {
            look.preview_key = key;
            look.preview = *m;
            look.preview_why = edit(look.preview);
            look.preview_edges = look.preview_why.empty() ? model_edges(look.preview) : std::vector<ModelEdge>{};
        }
        return look.preview_why;
    };
    const auto key_of = [](std::initializer_list<double> values) {
        std::string k;
        for (const double v : values) {
            char t[32];
            std::snprintf(t, sizeof t, "%a,", v);
            k += t;
        }
        return k;
    };
    const double step = grid_step(m_state.tool.snap_position);
    const bool free = io.KeyCtrl;

    // The whole wire, then what is picked over it.
    draw_edges(draw, space, *m, look.edges, &look.edge_seen, k_wire, 1.0f * ui);
    for (const u32 f : m_model_faces) draw_face(draw, space, *m, m->faces[f], IM_COL32(255, 160, 40, 70), k_picked, 2.0f * ui);
    for (const ModelEdge& x : m_model_edges) {
        const auto a = space.screen(m->points[x[0]]), b = space.screen(m->points[x[1]]);
        if (a && b) draw->AddLine(*a, *b, k_picked, 3.0f * ui);
    }
    if (m_model_pick == ModelPick::points) {
        for (u32 p = 0; p < m->points.size(); ++p) {
            if (seen.point[p] == 0) continue;
            if (const auto at = space.screen(m->points[p])) draw->AddCircleFilled(*at, 2.5f * ui, k_wire);
        }
    }
    for (const u32 p : m_model_points) {
        if (const auto at = space.screen(m->points[p])) draw->AddCircleFilled(*at, 4.5f * ui, k_picked);
    }
    const auto label = [&](const std::string& text, ImU32 colour) {
        const ImVec2 p(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f);
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        draw->AddRectFilled(ImVec2(p.x - 4 * ui, p.y - 2 * ui), ImVec2(p.x + size.x + 4 * ui, p.y + size.y + 2 * ui), IM_COL32(20, 20, 24, 210), 4 * ui);
        draw->AddText(p, colour, text.c_str());
    };
    const auto metres = [](float v) {
        char t[32];
        std::snprintf(t, sizeof t, "%.2f m", static_cast<double>(v));
        return std::string(t);
    };
    const bool clicked = in_view && !flying && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool cancel = in_view && (ImGui::IsKeyPressed(ImGuiKey_Escape) || (flying && ImGui::IsMouseClicked(ImGuiMouseButton_Right)));
    const bool enter = in_view && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter));

    switch (m_model_do) {
    case ModelDo::extrude:
    case ModelDo::inset:
    case ModelDo::bevel: {
        if (cancel) {
            m_model_do = ModelDo::nothing;
            break;
        }
        // How far: an extrude along the faces' normal under the pointer; an inset or bevel by the pointer across.
        Vec3 n{};
        for (const u32 f : m_model_faces) n = n + face_normal(*m, m->faces[f]);
        n = normalize_or_zero(n);
        const std::vector<u32> pts = points_of(*m, m_model_faces, {}, {});
        const Vec3 c = middle(*m, pts);
        const DVec3 cw = space.world(c);
        const DVec3 rel = cw - m_state.camera.position;
        const double distance = std::max(std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z), 0.5);
        const double per_point = 2.0 * std::tan(static_cast<double>(m_state.camera.vertical_fov_degrees) * 0.5 * 3.14159265358979 / 180.0) * distance / height;
        if (m_model_do == ModelDo::extrude) {
            const Vec3 nw = rotate(e->transform.rotation, n);
            const Vec3 dir = camera_ray(m_state.camera, mouse.x, mouse.y, width, height);
            // Closest point of the pointer's ray to the line through the middle along the normal.
            const DVec3 w = cw - m_state.camera.position;
            const double b = static_cast<double>(dot(nw, dir));
            const double denom = 1.0 - b * b;
            if (denom > 1e-6) {
                const double dw = nw.x * w.x + nw.y * w.y + nw.z * w.z, ew = dir.x * w.x + dir.y * w.y + dir.z * w.z;
                const double along = (b * ew - dw) / denom;
                if (std::isnan(m_model_along_from)) m_model_along_from = along;
                m_model_by = static_cast<float>(free ? along - m_model_along_from : std::round((along - m_model_along_from) / step) * step);
            }
        } else {
            if (std::isnan(m_model_mouse_from) && in_view) m_model_mouse_from = mouse.x;
            const double by = std::isnan(m_model_mouse_from) ? 0.0 : (mouse.x - m_model_mouse_from) * per_point;
            m_model_by = static_cast<float>(std::max(free ? by : std::round(by / (step * 0.25)) * step * 0.25, 0.0));
        }
        std::string why;
        const char* name = m_model_do == ModelDo::extrude ? "Extrude" : m_model_do == ModelDo::inset ? "Inset" : "Bevel";
        if (m_model_by != 0.0f) {
            std::string key = key_of({static_cast<double>(m_model_do), m_model_by});
            for (const u32 f : m_model_faces) key += std::to_string(f) + ",";
            why = preview(key, [&](world::Model& p) {
                return m_model_do == ModelDo::extrude ? extrude_faces(p, m_model_faces, m_model_by)
                       : m_model_do == ModelDo::inset ? inset_faces(p, m_model_faces, m_model_by)
                                                      : bevel_faces(p, m_model_faces, m_model_by);
            });
            if (why.empty()) draw_edges(draw, space, look.preview, look.preview_edges, nullptr, k_preview, 2.0f * ui);
        }
        label(std::string(name) + " " + metres(m_model_by) + (why.empty() ? "   click to make, Esc to drop" : "   " + why), why.empty() ? k_preview : k_hover);
        if ((clicked || enter) && m_model_by != 0.0f && why.empty()) {
            const char* op = m_model_do == ModelDo::extrude ? "extrude" : m_model_do == ModelDo::inset ? "inset" : "bevel";
            model_op(op, {{"faces", m_model_faces}, {"by", m_model_by}});
            m_model_do = ModelDo::nothing;
        } else if (clicked) {
            m_model_do = ModelDo::nothing;
        }
        return;
    }
    case ModelDo::loop_cut: {
        if (cancel) {
            m_model_do = ModelDo::nothing;
            break;
        }
        const std::optional<EdgeHit> hit = in_view ? hover_edge(space, *m, seen, mouse, 14.0f * ui) : std::nullopt;
        std::string text = "Loop cut: point at an edge";
        if (hit) {
            const float at = std::clamp(m_model_cuts == 1 ? (free ? hit->along : std::round(hit->along * 8.0f) / 8.0f) : 0.5f, 0.02f, 0.98f);
            const std::string why = preview(key_of({10.0, static_cast<double>(hit->edge[0]), static_cast<double>(hit->edge[1]), at, static_cast<double>(m_model_cuts)}),
                                            [&](world::Model& p) { return loop_cut(p, hit->edge, at, m_model_cuts); });
            if (why.empty()) {
                // The new edges only.
                const usize had = m->points.size();
                for (const ModelEdge& x : look.preview_edges) {
                    if (x[0] < had || x[1] < had) continue;
                    const auto a = space.screen(look.preview.points[x[0]]), b = space.screen(look.preview.points[x[1]]);
                    if (a && b) draw->AddLine(*a, *b, k_preview, 2.5f * ui);
                }
            }
            char t[128];
            std::snprintf(t, sizeof t, "Loop cut: %u cut%s%s   + and - for more, click to cut", m_model_cuts, m_model_cuts == 1 ? "" : "s",
                          m_model_cuts == 1 ? (" at " + std::to_string(static_cast<int>(at * 100.0f + 0.5f)) + "%").c_str() : "");
            text = why.empty() ? t : why;
            if (clicked && why.empty()) {
                model_op("loop_cut", {{"edges", {{hit->edge[0], hit->edge[1]}}}, {"at", at}, {"cuts", m_model_cuts}});
            }
        }
        label(text + "   Esc to stop", k_preview);
        return;
    }
    case ModelDo::knife: {
        if (cancel) {
            m_model_do = ModelDo::nothing;
            m_model_has_a = false;
            break;
        }
        const std::optional<EdgeHit> hit = in_view ? hover_edge(space, *m, seen, mouse, 14.0f * ui) : std::nullopt;
        const auto point_at = [&](const ModelEdge& x, float t) { return m->points[x[0]] + (m->points[x[1]] - m->points[x[0]]) * t; };
        const auto snap_t = [&](float t) { return free ? t : std::round(t * 8.0f) / 8.0f; };
        if (hit) {
            if (const auto p = space.screen(point_at(hit->edge, snap_t(hit->along)))) draw->AddCircleFilled(*p, 5.0f * ui, k_preview);
        }
        if (m_model_has_a) {
            const auto a = space.screen(point_at(m_model_knife_a, m_model_knife_at_a));
            const auto b = hit ? space.screen(point_at(hit->edge, snap_t(hit->along))) : std::nullopt;
            if (a) draw->AddCircleFilled(*a, 5.0f * ui, k_picked);
            if (a) draw->AddLine(*a, b ? *b : mouse, k_preview, 2.0f * ui);
        }
        label(m_model_has_a ? "Knife: click a point on another edge of the same face" : "Knife: click a point on an edge", k_preview);
        if (clicked && hit) {
            const float t = snap_t(hit->along);
            if (!m_model_has_a) {
                m_model_knife_a = hit->edge;
                m_model_knife_at_a = t;
                m_model_has_a = true;
            } else {
                // The face with both edges.
                const auto has = [](const world::ModelFace& f, const ModelEdge& x) {
                    for (usize i = 0; i < f.corners.size(); ++i) {
                        const u32 a = f.corners[i], b = f.corners[(i + 1) % f.corners.size()];
                        if ((a == x[0] && b == x[1]) || (a == x[1] && b == x[0])) return true;
                    }
                    return false;
                };
                for (u32 f = 0; f < m->faces.size(); ++f) {
                    if (has(m->faces[f], m_model_knife_a) && has(m->faces[f], hit->edge) && edge_key(m_model_knife_a[0], m_model_knife_a[1]) != edge_key(hit->edge[0], hit->edge[1])) {
                        model_op("knife", {{"face", f},
                                           {"edge_a", {m_model_knife_a[0], m_model_knife_a[1]}},
                                           {"at_a", m_model_knife_at_a},
                                           {"edge_b", {hit->edge[0], hit->edge[1]}},
                                           {"at_b", t}});
                        break;
                    }
                }
                m_model_has_a = false;
            }
        }
        return;
    }
    case ModelDo::box: {
        const ImVec2 a = m_model_box_from;
        draw->AddRect(ImVec2(std::min(a.x, mouse.x), std::min(a.y, mouse.y)), ImVec2(std::max(a.x, mouse.x), std::max(a.y, mouse.y)), k_picked, 0.0f, 0, 1.5f * ui);
        draw->AddRectFilled(ImVec2(std::min(a.x, mouse.x), std::min(a.y, mouse.y)), ImVec2(std::max(a.x, mouse.x), std::max(a.y, mouse.y)), IM_COL32(255, 160, 40, 30));
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            const float x0 = std::min(a.x, mouse.x), x1 = std::max(a.x, mouse.x), y0 = std::min(a.y, mouse.y), y1 = std::max(a.y, mouse.y);
            const auto inside = [&](const Vec3& p) {
                const auto s = space.screen(p);
                return s && s->x >= x0 && s->x <= x1 && s->y >= y0 && s->y <= y1;
            };
            if (!io.KeyShift) {
                m_model_faces.clear();
                m_model_points.clear();
                m_model_edges.clear();
            }
            if (m_model_pick == ModelPick::points) {
                for (u32 p = 0; p < m->points.size(); ++p) {
                    if (seen.point[p] != 0 && inside(m->points[p]) && std::find(m_model_points.begin(), m_model_points.end(), p) == m_model_points.end()) m_model_points.push_back(p);
                }
            } else if (m_model_pick == ModelPick::edges) {
                for (usize i = 0; i < look.edges.size(); ++i) {
                    const ModelEdge& x = look.edges[i];
                    if (look.edge_seen[i] != 0 && inside(m->points[x[0]]) && inside(m->points[x[1]]) &&
                        std::find(m_model_edges.begin(), m_model_edges.end(), x) == m_model_edges.end()) {
                        m_model_edges.push_back(x);
                    }
                }
            } else {
                for (u32 f = 0; f < m->faces.size(); ++f) {
                    if (!space.facing(*m, m->faces[f]) || !inside(face_centre(*m, m->faces[f]))) continue;
                    if (std::find(m_model_faces.begin(), m_model_faces.end(), f) == m_model_faces.end()) m_model_faces.push_back(f);
                }
            }
            m_model_do = ModelDo::nothing;
        }
        return;
    }
    case ModelDo::handles:
    case ModelDo::nothing: break;
    }

    // Handles on what is picked: move, turn or size it (seen as a wire until let go, then one edit).
    const std::vector<u32> picked = points_of(*m, m_model_faces, m_model_edges, m_model_points);
    bool on_handles = false;
    if (!picked.empty() || m_model_do == ModelDo::handles) {
        ImGuizmo::SetDrawlist(draw);
        ImGuizmo::SetOrthographic(false);
        ImGuizmo::SetRect(0.0f, 0.0f, width, height);
        ImGuizmo::Enable(ImGuizmo::IsUsing() || (over_viewport() && !flying));
        const Mat4 view = handle_view(m_state.camera);
        const Mat4 projection = handle_projection(m_state.camera, width / height);
        const Vec3 c = picked.empty() ? Vec3{} : middle(*m, picked);
        world::Transform start;
        start.position = space.world(c);
        start.rotation = e->transform.rotation;
        const bool using_before = m_model_do == ModelDo::handles;
        if (!using_before) m_model_handle_now = handle_matrix(start, m_state.camera.position);
        const ImGuizmo::OPERATION operation = m_model_handle == 0 ? ImGuizmo::TRANSLATE : m_model_handle == 1 ? ImGuizmo::ROTATE : ImGuizmo::SCALE;
        const bool snapping = m_state.tool.snap != io.KeyCtrl;
        const float snap_step = m_model_handle == 0 ? static_cast<float>(step) : m_model_handle == 1 ? m_state.tool.snap_rotation : m_state.tool.snap_scale;
        const float snap[3] = {snap_step, snap_step, snap_step};
        ImGuizmo::Manipulate(view.m, projection.m, operation, ImGuizmo::LOCAL, m_model_handle_now.m, nullptr, snapping ? snap : nullptr);
        const bool using_now = ImGuizmo::IsUsing();
        on_handles = using_now || ImGuizmo::IsOver();
        if (using_now && !using_before) {
            m_model_do = ModelDo::handles;
            m_model_handle_from = handle_matrix(start, m_state.camera.position);
        }
        if (m_model_do == ModelDo::handles) {
            const world::Transform from = transform_from_handle(m_model_handle_from, m_state.camera.position);
            const world::Transform to = transform_from_handle(m_model_handle_now, m_state.camera.position);
            // In the model's space: the move, the turn (about the middle) and the size (its own axes).
            const Vec3 offset = space.local(to.position) - space.local(from.position);
            const Quat turn = normalize(conjugate(e->transform.rotation) * to.rotation * conjugate(from.rotation) * e->transform.rotation);
            const Vec3 scale{to.scale.x / std::max(from.scale.x, 1e-6f), to.scale.y / std::max(from.scale.y, 1e-6f), to.scale.z / std::max(from.scale.z, 1e-6f)};
            (void)preview(key_of({20.0, offset.x, offset.y, offset.z, turn.x, turn.y, turn.z, turn.w, scale.x, scale.y, scale.z}) + std::to_string(picked.size()),
                          [&](world::Model& p) { return transform_points(p, picked, c, turn, scale, offset); });
            draw_edges(draw, space, look.preview, look.preview_edges, nullptr, k_preview, 2.0f * ui);
            if (m_model_handle == 0) label("Move " + metres(length(offset)), k_preview);
            if (!using_now) {
                m_model_do = ModelDo::nothing;
                const EulerDegrees r = euler_from_quat(turn);
                const bool moved = length(offset) > 1e-6f || std::fabs(r.pitch) + std::fabs(r.yaw) + std::fabs(r.roll) > 1e-4f ||
                                   std::fabs(scale.x - 1.0f) + std::fabs(scale.y - 1.0f) + std::fabs(scale.z - 1.0f) > 1e-6f;
                // (Undone or changed while held: what was picked names other things now, so the drag is not made.)
                if (moved && !picked.empty() && e->mesh == m_model_seen) {
                    const std::vector<u32> keep_faces = m_model_faces;
                    const std::vector<u32> keep_points = m_model_points;
                    const std::vector<ModelEdge> keep_edges = m_model_edges;
                    if (model_op("transform", {{"points", picked},
                                               {"centre", {c.x, c.y, c.z}},
                                               {"rotation", {{"pitch", r.pitch}, {"yaw", r.yaw}, {"roll", r.roll}}},
                                               {"scale", {scale.x, scale.y, scale.z}},
                                               {"offset", {offset.x, offset.y, offset.z}}})) {
                        // (A move keeps every number: what was picked stays picked.)
                        m_model_faces = keep_faces;
                        m_model_points = keep_points;
                        m_model_edges = keep_edges;
                    }
                }
            }
            return;
        }
    }

    // Hover and pick.
    if (!in_view || flying) return;
    std::optional<u32> point, face;
    std::optional<EdgeHit> edge;
    if (m_model_pick == ModelPick::points) point = hover_point(space, *m, seen, mouse, 12.0f * ui);
    if (m_model_pick == ModelPick::edges) edge = hover_edge(space, *m, seen, mouse, 10.0f * ui);
    if (m_model_pick == ModelPick::faces) face = hover_face(space, *m, mouse);
    if (!on_handles) {
        if (point) {
            if (const auto at = space.screen(m->points[*point])) draw->AddCircle(*at, 6.0f * ui, k_hover, 0, 2.0f * ui);
        }
        if (edge) {
            const auto a = space.screen(m->points[edge->edge[0]]), b = space.screen(m->points[edge->edge[1]]);
            if (a && b) draw->AddLine(*a, *b, k_hover, 3.0f * ui);
            if (a && b) label(metres(length(m->points[edge->edge[1]] - m->points[edge->edge[0]])), k_hover);
        }
        if (face) draw_face(draw, space, *m, m->faces[*face], IM_COL32(255, 235, 140, 45), k_hover, 1.5f * ui);
    }
    if (!clicked || on_handles) return;
    const bool add = io.KeyShift;
    const auto toggle = [add](auto& list, const auto& item) {
        const auto it = std::find(list.begin(), list.end(), item);
        if (!add) {
            list.clear();
            list.push_back(item);
        } else if (it != list.end()) {
            list.erase(it);
        } else {
            list.push_back(item);
        }
    };
    if (!add) {
        m_model_faces.clear();
        m_model_points.clear();
        m_model_edges.clear();
    }
    if (point) toggle(m_model_points, *point);
    else if (edge) {
        if (io.KeyAlt) {
            for (const ModelEdge& x : edge_loop(*m, edge->edge)) {
                if (std::find(m_model_edges.begin(), m_model_edges.end(), x) == m_model_edges.end()) m_model_edges.push_back(x);
            }
        } else {
            toggle(m_model_edges, edge->edge);
        }
    } else if (face && io.MouseClickedLastCount[ImGuiMouseButton_Left] >= 2) {
        // A double-click: every face in its plane and of its colour (a wall a loop cut or a doorway split in many).
        const world::ModelFace& at = m->faces[*face];
        const Vec3 n = normalize_or_zero(face_normal(*m, at));
        const Vec3 c = face_centre(*m, at);
        for (u32 i = 0; i < m->faces.size(); ++i) {
            const world::ModelFace& other = m->faces[i];
            if (other.colour != at.colour || dot(normalize_or_zero(face_normal(*m, other)), n) < 0.9999f) continue;
            if (std::fabs(dot(face_centre(*m, other) - c, n)) > 1e-3f) continue;
            if (std::find(m_model_faces.begin(), m_model_faces.end(), i) == m_model_faces.end()) m_model_faces.push_back(i);
        }
    } else if (face) {
        toggle(m_model_faces, *face);
    } else {
        // Nothing under it: a box drag picks what is inside.
        m_model_do = ModelDo::box;
        m_model_box_from = mouse;
    }
}

void ViewportTools::model_panel() {
    const world::Entity* e = m_state.scene.find(m_model_entity);
    const world::Model* m = e != nullptr ? model_of_entity(m_state.scene, *e) : nullptr;
    if (m == nullptr) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + ImGui::GetFrameHeight() * 3.0f), ImGuiCond_Once, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.92f);
    if (!ImGui::Begin("Modeling##model_tool", nullptr,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing)) {
        ImGui::End();
        return;
    }
    const bool faces = !m_model_faces.empty();
    const auto tool_button = [&](const char* label, const char* about, const char* keys, bool enabled, bool active = false) {
        ImGui::BeginDisabled(!enabled);
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        const bool pressed = ImGui::Button(label);
        if (active) ImGui::PopStyleColor();
        ImGui::EndDisabled();
        item_help(label, about, keys);
        return pressed && enabled;
    };
    ImGui::Text("%s", e->name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%zu faces, %zu points", m->faces.size(), m->points.size());
    // Pick by.
    if (tool_button("Points", "Pick points (corners).", "1", true, m_model_pick == ModelPick::points)) m_model_pick = ModelPick::points;
    ImGui::SameLine();
    if (tool_button("Edges", "Pick edges (Alt-click: a whole loop).", "2", true, m_model_pick == ModelPick::edges)) m_model_pick = ModelPick::edges;
    ImGui::SameLine();
    if (tool_button("Faces", "Pick faces.", "3", true, m_model_pick == ModelPick::faces)) m_model_pick = ModelPick::faces;
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    if (tool_button("Move", "Handles move what is picked, on the grid.", "W", true, m_model_handle == 0)) m_model_handle = 0;
    ImGui::SameLine();
    if (tool_button("Turn", "Handles turn what is picked about its middle.", "E", true, m_model_handle == 1)) m_model_handle = 1;
    ImGui::SameLine();
    if (tool_button("Size", "Handles size what is picked about its middle.", "R", true, m_model_handle == 2)) m_model_handle = 2;
    // Edits.
    if (tool_button("Extrude", "Pulls the picked faces out (or pushes them in), with walls round them: move the pointer, click.", "Ctrl+E", faces,
                    m_model_do == ModelDo::extrude)) {
        m_model_do = ModelDo::extrude;
        m_model_by = 0.0f;
        m_model_along_from = std::nan("");
    }
    ImGui::SameLine();
    if (tool_button("Inset", "A smaller face inside each picked face: move the pointer right, click.", "I", faces, m_model_do == ModelDo::inset)) {
        m_model_do = ModelDo::inset;
        m_model_mouse_from = std::nanf("");  // (taken where the pointer first is in the viewport, not at this button)
        m_model_by = 0.0f;
    }
    ImGui::SameLine();
    if (tool_button("Bevel", "Chamfers the picked faces' edges: move the pointer right, click.", "Ctrl+B", faces, m_model_do == ModelDo::bevel)) {
        m_model_do = ModelDo::bevel;
        m_model_mouse_from = std::nanf("");
        m_model_by = 0.0f;
    }
    ImGui::SameLine();
    if (tool_button("Loop cut", "Point at an edge: a cut round the ring of faces across it; + and - for more cuts; click.", "Ctrl+R", true,
                    m_model_do == ModelDo::loop_cut)) {
        m_model_do = m_model_do == ModelDo::loop_cut ? ModelDo::nothing : ModelDo::loop_cut;
        m_model_cuts = 1;
    }
    ImGui::SameLine();
    if (tool_button("Knife", "Click a point on one edge of a face, then on another: the face is cut between them.", "K", true, m_model_do == ModelDo::knife)) {
        m_model_do = m_model_do == ModelDo::knife ? ModelDo::nothing : ModelDo::knife;
        m_model_has_a = false;
    }
    ImGui::SameLine();
    if (tool_button("Cut", "Cuts the face two picked points are corners of, between them.", "J", m_model_points.size() == 2)) {
        for (u32 f = 0; f < m->faces.size(); ++f) {
            const auto& c = m->faces[f].corners;
            if (std::find(c.begin(), c.end(), m_model_points[0]) != c.end() && std::find(c.begin(), c.end(), m_model_points[1]) != c.end()) {
                model_op("cut", {{"face", f}, {"a", m_model_points[0]}, {"b", m_model_points[1]}});
                break;
            }
        }
    }
    const std::vector<u32> picked = points_of(*m, m_model_faces, m_model_edges, m_model_points);
    if (tool_button("Weld", "Joins the picked points (or those of the picked edges and faces) into one at their middle.", "M", picked.size() >= 2)) {
        model_op("weld", {{"points", picked}});
    }
    ImGui::SameLine();
    if (tool_button("Bridge", "Two picked faces with as many corners: both taken out and joined by a tube.", "Shift+B", m_model_faces.size() == 2)) {
        model_op("bridge", {{"faces", m_model_faces}});
    }
    ImGui::SameLine();
    if (tool_button("Duplicate", "A copy of the picked faces, picked, to move with the handles.", "Shift+D", faces)) {
        model_op("duplicate", {{"faces", m_model_faces}, {"offset", {0.0, 0.0, 0.0}}});
    }
    ImGui::SameLine();
    if (tool_button("Flip", "Turns the picked faces to face the other way.", "Shift+F", faces)) model_op("flip", {{"faces", m_model_faces}});
    ImGui::SameLine();
    if (tool_button("Delete", "Takes the picked faces out.", "Delete", faces)) model_op("delete", {{"faces", m_model_faces}});
    ImGui::SameLine();
    if (ImGui::Button("Mirror")) ImGui::OpenPopup("mirror_model");
    item_help("Mirror", "The whole model mirrored across its own middle plane (x, y or z) and joined there.");
    if (ImGui::BeginPopup("mirror_model")) {
        for (const char* axis : {"x", "y", "z"}) {
            if (ImGui::Selectable(axis)) model_op("mirror", {{"axis", axis}});
        }
        ImGui::EndPopup();
    }
    // Colour: a face's own (new shapes are one colour; cut faces to colour parts of them).
    ImGui::TextUnformatted("Picked faces");
    item_help("Picked faces", "Click a swatch, or pick any colour, to colour the picked faces (P: the toolbar's colour). Loop cuts and the "
                        "knife make smaller faces to colour.");
    for (usize i = 0; i < k_block_colours.size(); ++i) {
        const BlockColour& c = k_block_colours[i];
        ImGui::SameLine();
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(!faces);
        if (ImGui::ColorButton(c.name, ImVec4(std::pow(c.colour.x, 1.0f / 2.2f), std::pow(c.colour.y, 1.0f / 2.2f), std::pow(c.colour.z, 1.0f / 2.2f), 1.0f),
                               ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFontSize() * 1.2f, ImGui::GetFontSize() * 1.2f))) {
            model_op("colour", {{"faces", m_model_faces}, {"colour", {c.colour.x, c.colour.y, c.colour.z}}});
        }
        ImGui::EndDisabled();
        item_help(c.name);
        ImGui::PopID();
    }
    ImGui::SameLine();
    {
        // Any colour: the first picked face's, changed (sRGB in the picker, linear kept), made when the picker lets go.
        // (Shown again whenever the face, the shape or the colour itself changes: after "Whole shape" or an undo too.)
        float* picked_colour = m_model_any_colour;
        std::string key;
        if (faces) {
            const Vec3 now = m->colours[m->faces[m_model_faces.front()].colour];
            char t[96];
            std::snprintf(t, sizeof t, "%llu/%u/%a/%a/%a", static_cast<unsigned long long>(m_model_entity), m_model_faces.front(), now.x, now.y, now.z);
            key = t;
        }
        std::string& shown_for = m_model_any_colour_for;
        if (key != shown_for && faces) {
            const Vec3 c = m->colours[m->faces[m_model_faces.front()].colour];
            picked_colour[0] = std::pow(c.x, 1.0f / 2.2f);
            picked_colour[1] = std::pow(c.y, 1.0f / 2.2f);
            picked_colour[2] = std::pow(c.z, 1.0f / 2.2f);
            shown_for = key;
        }
        ImGui::BeginDisabled(!faces);
        ImGui::ColorEdit3("##any_colour", picked_colour, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
        if (ImGui::IsItemDeactivatedAfterEdit() && faces) {
            const Vec3 linear{std::pow(picked_colour[0], 2.2f), std::pow(picked_colour[1], 2.2f), std::pow(picked_colour[2], 2.2f)};
            model_op("colour", {{"faces", m_model_faces}, {"colour", {linear.x, linear.y, linear.z}}});
        }
        ImGui::EndDisabled();
        item_help("Any colour", "Pick any colour for the picked faces.");
    }
    // The whole shape at once.
    ImGui::TextUnformatted("Whole shape");
    item_help("Whole shape", "Gives every face this colour (new shapes are grey box until you choose).");
    for (usize i = 0; i < k_block_colours.size(); ++i) {
        const BlockColour& c = k_block_colours[i];
        ImGui::SameLine();
        ImGui::PushID(static_cast<int>(100 + i));
        if (ImGui::ColorButton(c.name, ImVec4(std::pow(c.colour.x, 1.0f / 2.2f), std::pow(c.colour.y, 1.0f / 2.2f), std::pow(c.colour.z, 1.0f / 2.2f), 1.0f),
                               ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFontSize() * 1.2f, ImGui::GetFontSize() * 1.2f))) {
            const std::vector<u32> keep = m_model_faces;
            if (model_op("colour_all", {{"colour", {c.colour.x, c.colour.y, c.colour.z}}})) m_model_faces = keep;
        }
        item_help(c.name);
        ImGui::PopID();
    }
    if (!m_model_note.empty()) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", m_model_note.c_str());
    ImGui::TextDisabled("Tab: done   A: all   Shift-click: add   double-click: the whole flat side   drag on empty space: box");
    ImGui::End();
}

} // namespace giant::editor
