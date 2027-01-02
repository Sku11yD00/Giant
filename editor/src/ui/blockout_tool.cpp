// The blockout tool in the viewport (ViewportTools::draw_blockout), its toolbar options and the Block card.
//
// A drag on any surface draws a block's footprint on the grid; letting go, the mouse pulls its height; a click
// puts it down (add_block). A click without a drag picks, as with the other tools. The picked block shows a
// square on each face it turns toward the camera: dragging one pushes or pulls that face on the grid while the
// face across stays put (set_block push); with Shift held a new box is pulled out of the face instead. While
// anything is drawn its size is written beside it, in metres, and a person's height stands beside it.
#include "viewport_tools.h"

#include "look.h"

#include "../blockout.h"
#include "../details_cards.h"
#include "../grid_snap.h"
#include "../model_mesh.h"
#include "../play_state.h"
#include "../terrain_brush_tool.h"
#include "../viewport_pick.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <type_traits>

namespace giant::editor {

namespace {

// A slider or drag whose value is made only when it is let go: every size is a mesh of its own, so making one each
// frame of a drag would build and upload a mesh a frame. The value dragged to is shown meanwhile (kept in ImGui's
// storage, so it needs no state of its own).
template <typename T, typename Draw>
bool held_edit(const char* label, T& value, const Draw& draw) {
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID held = ImGui::GetID(label);
    const ImGuiID kept = held ^ 0x9e3779b9u;
    if (storage->GetBool(held)) {
        if constexpr (std::is_same_v<T, float>) value = storage->GetFloat(kept, value);
        else value = storage->GetInt(kept, value);
    }
    draw(value);
    const bool active = ImGui::IsItemActive();
    storage->SetBool(held, active);
    if (active) {
        if constexpr (std::is_same_v<T, float>) storage->SetFloat(kept, value);
        else storage->SetInt(kept, value);
    }
    return ImGui::IsItemDeactivatedAfterEdit();
}

constexpr u64 k_face_groups = 0x6b00000000000000ull; // (undo groups, one a drag)
constexpr float k_press_slop = 4.0f;                  // points the pointer moves before a press is a drag
constexpr float k_wall_thickness = 0.2f;              // a wall drawn as a line (its footprint one grid step across)
constexpr std::array<const char*, k_block_shape_count> k_shape_titles = {"Box", "Ramp", "Stairs", "Cylinder", "Doorway", "Window", "Arch", "Room"};
constexpr std::array<const char*, k_block_shape_count> k_shape_about = {
    "A box.",
    "A slope rising toward where the drag ended.",
    "Stairs rising toward where the drag ended, a step every 18 cm or so.",
    "A round pillar or tower on the footprint.",
    "A wall along the footprint's long side with a door-sized opening.",
    "A wall with a window in it.",
    "A wall with a round-topped opening.",
    "A hollow room: floor and walls (a ceiling and a doorway from the Details card).",
};

BlockShape shape_of(const ViewportTool& tool) { return block_shape_from_string(tool.blockout_shape).value_or(BlockShape::box); }

double snap(double v, double step, bool free) { return free || !(step > 0.0) ? v : std::round(v / step) * step; }

bool walls(BlockShape s) { return s == BlockShape::doorway || s == BlockShape::window || s == BlockShape::arch; }

// The block a footprint from `a` to `b` (on one level) makes, `height` tall: its size, the middle of its bottom and
// its yaw. Ramps and stairs rise toward b; walls run along the longer side (a footprint one step across: a wall
// 20 cm thick); rooms, boxes and cylinders stay square to the world.
struct Drawn {
    Block block;
    DVec3 at;
    float yaw = 0.0f;
};
Drawn drawn_block(BlockShape shape, const DVec3& a, const DVec3& b, float height, double step) {
    Drawn d;
    d.block.shape = shape;
    const double ex = std::max(std::abs(b.x - a.x), static_cast<double>(k_least_block));
    const double ez = std::max(std::abs(b.z - a.z), static_cast<double>(k_least_block));
    d.at = {(a.x + b.x) * 0.5, a.y, (a.z + b.z) * 0.5};
    const bool rises = shape == BlockShape::ramp || shape == BlockShape::stairs;
    const bool along = rises || walls(shape);
    double width = ex, depth = ez;
    if (along && ez > ex) {
        width = ez;
        depth = ex;
        d.yaw = rises && b.z > a.z ? -90.0f : 90.0f; // (a quarter turn to the left takes +x to -z)
    } else if (rises && b.x < a.x) {
        d.yaw = 180.0f;
    }
    if (walls(shape) && depth <= step + 1e-6) depth = k_wall_thickness;
    d.block.size = {static_cast<float>(width), std::max(height, k_least_block), static_cast<float>(depth)};
    return d;
}

// The 8 corners of a block's box where it stands.
std::array<DVec3, 8> corners(const Block& b, const DVec3& at, const Quat& turn) {
    const Vec3 lo = block_lo(b), hi = block_hi(b);
    std::array<DVec3, 8> out{};
    for (usize i = 0; i < 8; ++i) {
        const Vec3 p = rotate(turn, Vec3{(i & 1) != 0 ? hi.x : lo.x, (i & 2) != 0 ? hi.y : lo.y, (i & 4) != 0 ? hi.z : lo.z});
        out[i] = at + DVec3{p.x, p.y, p.z};
    }
    return out;
}

std::string metres_text(double m) {
    char text[32];
    std::snprintf(text, sizeof text, std::abs(m - std::round(m * 10.0) / 10.0) < 1e-4 ? "%.1f" : "%.2f", m);
    return text;
}

std::string size_text(const Block& b) {
    const Block r = resolved(b);
    std::string text = std::string(k_shape_titles[static_cast<usize>(b.shape)]) + "  " + metres_text(b.size.x) + " x " + metres_text(b.size.y) + " x " +
                       metres_text(b.size.z) + " m";
    if (b.shape == BlockShape::stairs) text += "  (" + std::to_string(r.steps) + " steps of " + metres_text(b.size.y / static_cast<float>(r.steps) * 100.0f) + " cm)";
    return text;
}

// The player's reach as it is set (its step height, and how high its jump takes it).
PlayerReach player_reach(const EditorState& state) {
    const PlayerSettings p = state.play != nullptr ? state.play->settings() : PlayerSettings{};
    constexpr float k_gravity = 9.81f; // (sim::PhysicsSettings' gravity, which play keeps)
    return {p.body.height, p.body.step_height, p.jump_speed * p.jump_speed / (2.0f * k_gravity), p.body.max_slope_degrees};
}

// Draws into the viewport (under the panels).
struct Pen {
    const EditorCamera& camera;
    float width, height, ui;
    ImDrawList* draw;
    PlayerReach reach{};
    std::optional<ImVec2> at(const DVec3& p) const {
        const std::optional<WindowPoint> w = project_to_window(camera, p, width, height);
        return w ? std::optional<ImVec2>(ImVec2(w->x, w->y)) : std::nullopt;
    }
    void line(const DVec3& a, const DVec3& b, ImU32 colour, float thick) const {
        const auto pa = at(a), pb = at(b);
        if (pa && pb) draw->AddLine(*pa, *pb, colour, thick * ui);
    }
    void box(const Block& b, const DVec3& where, const Quat& turn, ImU32 colour, float thick) const {
        const std::array<DVec3, 8> c = corners(b, where, turn);
        constexpr int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& e : edges) line(c[static_cast<usize>(e[0])], c[static_cast<usize>(e[1])], colour, thick);
    }
    void label(const ImVec2& p, const std::string& text, ImU32 colour) const {
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        const float pad = ImGui::GetStyle().FramePadding.x;
        draw->AddRectFilled(ImVec2(p.x - pad, p.y - pad * 0.5f), ImVec2(p.x + size.x + pad, p.y + size.y + pad * 0.5f), IM_COL32(20, 20, 24, 210),
                            ImGui::GetStyle().FrameRounding);
        draw->AddText(p, colour, text.c_str());
    }
    void label_at(const DVec3& p, const std::string& text, ImU32 colour) const {
        if (const auto w = at(p)) label(ImVec2(w->x - ImGui::CalcTextSize(text.c_str()).x * 0.5f, w->y - ImGui::GetFontSize() * 0.5f), text, colour);
    }
    // A person's height standing at `feet`: a line up to the head, shoulders, the head, and its height.
    void figure(const DVec3& feet) const {
        const ImU32 c = IM_COL32(120, 210, 235, 220);
        const Vec3 right = rotate(quat_from_euler({0.0f, camera.yaw_degrees, 0.0f}), Vec3{1.0f, 0.0f, 0.0f});
        const DVec3 r{right.x, right.y, right.z};
        const DVec3 up{0.0, 1.0, 0.0};
        const double h = k_player_height;
        line(feet + r * 0.12, feet + r * 0.12 + up * (h * 0.5), c, 2.0f);
        line(feet - r * 0.12, feet - r * 0.12 + up * (h * 0.5), c, 2.0f);
        line(feet + up * (h * 0.5) + r * 0.2, feet + up * (h * 0.82) + r * 0.2, c, 2.0f);
        line(feet + up * (h * 0.5) - r * 0.2, feet + up * (h * 0.82) - r * 0.2, c, 2.0f);
        line(feet + up * (h * 0.82) - r * 0.2, feet + up * (h * 0.82) + r * 0.2, c, 2.0f);
        line(feet + up * (h * 0.5) - r * 0.2, feet + up * (h * 0.5) + r * 0.2, c, 2.0f);
        const auto head = at(feet + up * (h - 0.11)), top = at(feet + up * h);
        if (head && top) draw->AddCircle(*head, std::max(std::abs(top->y - head->y), 2.0f), c, 0, 2.0f * ui);
        if (top) draw->AddText(ImVec2(top->x + 6.0f * ui, top->y), c, "1.8 m");
        // Its reach: how high a step it walks up, and how high a jump takes it.
        const ImU32 walk = IM_COL32(120, 220, 130, 230), jump = IM_COL32(235, 200, 90, 230);
        const auto tick = [&](double y, ImU32 colour, const char* text) {
            line(feet + up * y - r * 0.35, feet + up * y + r * 0.35, colour, 2.0f);
            if (const auto p = at(feet + up * y + r * 0.35)) draw->AddText(ImVec2(p->x + 4.0f * ui, p->y - ImGui::GetFontSize() * 0.5f), colour, text);
        };
        tick(reach.step, walk, ("step " + metres_text(reach.step) + " m").c_str());
        tick(reach.jump, jump, ("jump " + metres_text(reach.jump) + " m").c_str());
    }
    // What a block asks of the player, in its colour: walk, jump or climb.
    static ImU32 reach_colour(PlayerCan can) {
        if (can == PlayerCan::walk) return IM_COL32(120, 220, 130, 240);
        if (can == PlayerCan::jump) return IM_COL32(235, 200, 90, 240);
        return IM_COL32(240, 140, 90, 240);
    }
};

// Where the pointer's ray meets the level y (none: it goes away from it).
std::optional<DVec3> on_level(const EditorCamera& camera, const Vec3& dir, double y) {
    if (std::abs(dir.y) < 1e-6f) return std::nullopt;
    const double t = (y - camera.position.y) / static_cast<double>(dir.y);
    if (t <= 0.0 || t > 1e6) return std::nullopt;
    return camera.position + DVec3{dir.x, dir.y, dir.z} * t;
}

// How far along the line through `o` along unit `d` the point nearest the ray (from `r`, along unit `rd`) lies.
std::optional<double> along_line(const DVec3& o, const Vec3& d, const DVec3& r, const Vec3& rd) {
    const DVec3 w = o - r;
    const double b = static_cast<double>(dot(d, rd));
    const double denom = 1.0 - b * b;
    if (denom < 1e-6) return std::nullopt; // (looking straight along it)
    const double dw = static_cast<double>(d.x) * w.x + static_cast<double>(d.y) * w.y + static_cast<double>(d.z) * w.z;
    const double ew = static_cast<double>(rd.x) * w.x + static_cast<double>(rd.y) * w.y + static_cast<double>(rd.z) * w.z;
    return (b * ew - dw) / denom;
}

// The middle of a face of a block where it stands, and the way it faces.
struct FaceAt {
    DVec3 middle;
    Vec3 out;
};
FaceAt face_at(const Block& b, const world::Transform& t, BlockFace f) {
    Vec3 local{0.0f, b.size.y * 0.5f, 0.0f};
    Vec3 n{};
    const usize axis = face_axis(f);
    const float sign = face_sign(f);
    (axis == 0 ? n.x : axis == 1 ? n.y : n.z) = sign;
    const float half = (axis == 0 ? b.size.x : axis == 1 ? b.size.y : b.size.z) * 0.5f;
    local = local + n * half;
    const Vec3 w = rotate(t.rotation, local);
    return {t.position + DVec3{w.x, w.y, w.z}, rotate(t.rotation, n)};
}

// A box pulled `by` metres out of face `f` of a block: its size, the middle of its bottom.
Drawn pulled_box(const Block& b, const world::Transform& t, BlockFace f, float by) {
    Drawn d;
    d.block.shape = BlockShape::box;
    const usize axis = face_axis(f);
    const float sign = face_sign(f);
    d.block.size = b.size;
    (axis == 0 ? d.block.size.x : axis == 1 ? d.block.size.y : d.block.size.z) = by;
    Vec3 local{};
    if (axis == 1) local.y = sign > 0.0f ? b.size.y : -by;
    else (axis == 0 ? local.x : local.z) = sign * ((axis == 0 ? b.size.x : b.size.z) + by) * 0.5f;
    const Vec3 w = rotate(t.rotation, local);
    d.at = t.position + DVec3{w.x, w.y, w.z};
    return d;
}

std::optional<std::pair<Block, const world::Entity*>> picked_block(const EditorState& state) {
    const world::Entity* e = state.scene.find(state.selected);
    if (e == nullptr || e->person != 0) return std::nullopt;
    const std::optional<Block> b = entity_block(*e);
    if (!b) return std::nullopt;
    return std::make_pair(*b, e);
}

ai::Json rotation_json(const Quat& q) {
    const EulerDegrees r = euler_from_quat(q);
    return {{"pitch", r.pitch}, {"yaw", r.yaw}, {"roll", r.roll}};
}

} // namespace

bool ViewportTools::blockout_face_press(const ImVec2& mouse) {
    const auto picked = picked_block(m_state);
    if (!picked) return false;
    const ImGuiIO& io = ImGui::GetIO();
    const Pen pen{m_state.camera, io.DisplaySize.x, io.DisplaySize.y, ImGui::GetFontSize() / 13.0f, nullptr};
    const auto& [block, e] = *picked;
    float best = 10.0f * pen.ui;
    std::optional<BlockFace> hit;
    for (usize i = 0; i < k_block_faces; ++i) {
        const auto f = static_cast<BlockFace>(i);
        const FaceAt face = face_at(block, e->transform, f);
        const DVec3 to = face.middle - m_state.camera.position;
        if (face.out.x * to.x + face.out.y * to.y + face.out.z * to.z >= 0.0) continue; // (turned away)
        const auto p = pen.at(face.middle);
        if (!p) continue;
        const float off = std::hypot(p->x - mouse.x, p->y - mouse.y);
        if (off < best) {
            best = off;
            hit = f;
        }
    }
    if (!hit) return false;
    const FaceAt face = face_at(block, e->transform, *hit);
    const Vec3 dir = camera_ray(m_state.camera, mouse.x, mouse.y, io.DisplaySize.x, io.DisplaySize.y);
    const std::optional<double> along = along_line(face.middle, face.out, m_state.camera.position, dir);
    if (!along) return false;
    m_face_block = e->id;
    m_face = static_cast<u8>(*hit);
    m_face_extrude = io.KeyShift;
    m_face_along_from = *along;
    m_face_by = 0.0f;
    return true;
}

void ViewportTools::draw_blockout(bool in_view) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const ViewportTool& tool = m_state.tool;
    const EditorCamera& camera = m_state.camera;
    const float width = io.DisplaySize.x, height = io.DisplaySize.y;
    if (width <= 0.0f || height <= 0.0f) return;
    const Pen pen{camera, width, height, ImGui::GetFontSize() / 13.0f, ImGui::GetBackgroundDrawList(), player_reach(m_state)};
    const double step = grid_step(tool.snap_position);
    const bool free = io.KeyCtrl; // (Ctrl: off the grid)
    const BlockShape shape = shape_of(tool);
    const ImU32 drawing = IM_COL32(110, 220, 140, 235);
    const ImU32 pushing = IM_COL32(250, 200, 90, 240);
    const ImU32 quiet = IM_COL32(210, 215, 225, 200);
    const bool flying = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const bool typing = io.WantTextInput || ImGui::IsAnyItemActive();
    if (m_state.mouse_tool_active()) {
        m_block_do = BlockDo::nothing;
        return;
    }
    const Vec3 dir = camera_ray(camera, mouse.x, mouse.y, width, height);
    // The ground under the pointer: found again only when the pointer, the view or the scene moved (a pick tries
    // every entity and the terrain, too dear to do each frame for nothing).
    const auto ground = [&]() -> DVec3 {
        BuildLook key;
        key.x = mouse.x;
        key.y = mouse.y;
        key.width = width;
        key.height = height;
        key.camera = camera.position;
        key.yaw = camera.yaw_degrees;
        key.pitch = camera.pitch_degrees;
        key.changes = m_commands.changes();
        key.level = std::nan("");
        if (!m_block_look.valid || !m_block_look.same(key)) {
            key.ground = drop_point(m_state.scene, m_state.meshes, Ray{camera.position, dir}).point;
            key.valid = true;
            m_block_look = key;
        }
        return m_block_look.ground;
    };
    if (in_view && !typing && !m_escape_taken && ImGui::IsKeyPressed(ImGuiKey_Escape)) m_block_do = BlockDo::nothing;

    // The picked block: its sizes along its edges and a square on each face toward the camera.
    const auto picked = picked_block(m_state);
    if (picked && m_block_do != BlockDo::face) {
        const auto& [block, e] = *picked;
        pen.box(block, e->transform.position, e->transform.rotation, quiet, 1.0f);
        const std::array<DVec3, 8> c = corners(block, e->transform.position, e->transform.rotation);
        pen.label_at((c[0] + c[1]) * 0.5, metres_text(block.size.x) + " m", quiet);
        pen.label_at((c[0] + c[2]) * 0.5, metres_text(block.size.y) + " m", quiet);
        // What it asks of the player, over its top: as it stands (its scale), upright ones only (a block on its side
        // is not climbed as drawn). (Measured from its own foot: the ground under it is not looked for.)
        const Vec3 up_now = rotate(e->transform.rotation, Vec3{0.0f, 1.0f, 0.0f});
        if (up_now.y > 0.999f) {
            Block as = block;
            const Vec3 sc = e->transform.scale;
            as.size = {as.size.x * std::abs(sc.x), as.size.y * std::abs(sc.y), as.size.z * std::abs(sc.z)};
            const ReachSaid said = reach_text(as, pen.reach);
            if (!said.text.empty()) pen.label_at((c[2] + c[3] + c[6] + c[7]) * 0.25, said.text, Pen::reach_colour(said.can));
        }
        pen.label_at((c[0] + c[4]) * 0.5, metres_text(block.size.z) + " m", quiet);
        for (usize i = 0; i < k_block_faces; ++i) {
            const FaceAt face = face_at(block, e->transform, static_cast<BlockFace>(i));
            const DVec3 to = face.middle - camera.position;
            if (face.out.x * to.x + face.out.y * to.y + face.out.z * to.z >= 0.0) continue;
            if (const auto p = pen.at(face.middle)) {
                const float r = 5.0f * pen.ui;
                const bool over = in_view && std::hypot(p->x - mouse.x, p->y - mouse.y) < 10.0f * pen.ui;
                pen.draw->AddRectFilled(ImVec2(p->x - r, p->y - r), ImVec2(p->x + r, p->y + r), over ? pushing : IM_COL32(240, 240, 245, 230), 2.0f * pen.ui);
                pen.draw->AddRect(ImVec2(p->x - r, p->y - r), ImVec2(p->x + r, p->y + r), IM_COL32(20, 20, 24, 230), 2.0f * pen.ui, 0, 1.5f * pen.ui);
            }
        }
    }

    // A press: on a face square its push begins; anywhere else it may become a drawing (or, let go where it was, a pick).
    if (in_view && !flying && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (m_block_do == BlockDo::height) {
            // The height is pulled: this click puts the block down.
            const Drawn d = drawn_block(shape, m_block_from, m_block_to, m_block_height, step);
            ai::Json args = {{"shape", to_string(shape)},
                             {"size", {d.block.size.x, d.block.size.y, d.block.size.z}},
                             {"position", {d.at.x, d.at.y, d.at.z}},
                             {"yaw", d.yaw},
                             {"colour_name", tool.blockout_colour}};
            if (shape == BlockShape::room) args["door"] = true;
            run("add_block", args);
            if (m_block_height != tool.blockout_height) run("set_viewport_tool", {{"blockout_height", m_block_height}});
            m_block_do = BlockDo::nothing;
            m_pressed_in_view = false;
            return;
        }
        m_press_x = mouse.x;
        m_press_y = mouse.y;
        if (blockout_face_press(mouse)) {
            m_block_do = BlockDo::face;
            ++m_drag;
        } else {
            const DVec3 hit = ground();
            m_block_from = {snap(hit.x, step, free), hit.y, snap(hit.z, step, free)};
            m_block_to = m_block_from;
            m_block_do = BlockDo::pressed;
        }
    }

    switch (m_block_do) {
    case BlockDo::nothing: {
        // Where a drag would start: a mark on the grid there, the grid round it and a person for scale.
        if (!in_view || flying) break;
        const DVec3 hit = ground();
        const DVec3 at{snap(hit.x, step, free), hit.y, snap(hit.z, step, free)};
        if (tool.show_grid) draw_grid(at, step);
        if (const auto p = pen.at(at)) pen.draw->AddCircle(*p, 5.0f * pen.ui, drawing, 0, 2.0f * pen.ui);
        if (tool.blockout_figure) pen.figure(at + DVec3{0.6, 0.0, 0.0});
        char text[160];
        std::snprintf(text, sizeof text, "%s: drag to draw   1-8 shape   [ ] grid %s m", k_shape_titles[static_cast<usize>(shape)], metres_text(step).c_str());
        pen.label(ImVec2(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f), text, quiet);
        break;
    }
    case BlockDo::pressed:
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            // Let go where it was pressed: a pick, as any tool's click.
            m_block_do = BlockDo::nothing;
            if (in_view) run("pick_entity", {{"x", mouse.x}, {"y", mouse.y}});
            break;
        }
        if (std::abs(mouse.x - m_press_x) + std::abs(mouse.y - m_press_y) < k_press_slop) break;
        m_block_do = BlockDo::footprint;
        m_block_height = tool.blockout_height;
        [[fallthrough]];
    case BlockDo::footprint: {
        if (const std::optional<DVec3> p = on_level(camera, dir, m_block_from.y)) {
            DVec3 to{snap(p->x, step, free), m_block_from.y, snap(p->z, step, free)};
            // (At least a step each way, so a line drawn is a wall, not nothing.)
            const double least = free ? static_cast<double>(k_least_block) : step;
            if (std::abs(to.x - m_block_from.x) < least) to.x = m_block_from.x + (p->x >= m_block_from.x ? least : -least);
            if (std::abs(to.z - m_block_from.z) < least) to.z = m_block_from.z + (p->z >= m_block_from.z ? least : -least);
            if (io.KeyShift) {
                const double side = std::max(std::abs(to.x - m_block_from.x), std::abs(to.z - m_block_from.z));
                to.x = m_block_from.x + (to.x >= m_block_from.x ? side : -side);
                to.z = m_block_from.z + (to.z >= m_block_from.z ? side : -side);
            }
            m_block_to = to;
        }
        if (tool.show_grid) draw_grid(m_block_to, step);
        const Drawn d = drawn_block(shape, m_block_from, m_block_to, m_block_height, step);
        const Quat turn = quat_from_euler({0.0f, d.yaw, 0.0f});
        Block flat = d.block;
        flat.size.y = k_least_block;
        pen.box(flat, d.at, turn, drawing, 3.0f);
        pen.box(d.block, d.at, turn, IM_COL32(110, 220, 140, 90), 1.0f);
        if (tool.blockout_figure) pen.figure(DVec3{std::max(m_block_from.x, m_block_to.x) + 0.6, m_block_from.y, d.at.z});
        pen.label(ImVec2(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f), size_text(d.block) + "   let go, then pull its height", drawing);
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            // The height next: pulled up and down on an upright plane through the footprint, facing the camera.
            m_block_do = BlockDo::height;
            m_block_height_from = m_block_height;
            m_block_pull_from = mouse.y;
        }
        break;
    }
    case BlockDo::height: {
        if (!flying) {
            // Up the screen is up: the pointer's rise, in metres at the footprint's distance, onto the height it began at.
            const Drawn d0 = drawn_block(shape, m_block_from, m_block_to, m_block_height_from, step);
            const DVec3 rel = d0.at - camera.position;
            const double distance = std::max(std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z), 0.5);
            const double fov = std::tan(static_cast<double>(camera.vertical_fov_degrees) * 0.5 * 3.14159265358979 / 180.0);
            const double per_point = 2.0 * fov * distance / static_cast<double>(height);
            const double h = static_cast<double>(m_block_height_from) + (m_block_pull_from - static_cast<double>(mouse.y)) * per_point;
            const double least = free ? static_cast<double>(k_least_block) : std::max(step, static_cast<double>(k_least_block));
            m_block_height = static_cast<float>(std::clamp(snap(h, step, free), least, static_cast<double>(k_most_block)));
        }
        const Drawn d = drawn_block(shape, m_block_from, m_block_to, m_block_height, step);
        const Quat turn = quat_from_euler({0.0f, d.yaw, 0.0f});
        pen.box(d.block, d.at, turn, drawing, 2.5f);
        if (tool.blockout_figure) pen.figure(DVec3{std::max(m_block_from.x, m_block_to.x) + 0.6, m_block_from.y, d.at.z});
        const std::string problem = block_problem(d.block);
        pen.label(ImVec2(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f),
                  size_text(d.block) + (problem.empty() ? "   click to place, Esc to drop" : "   " + problem), problem.empty() ? drawing : pushing);
        if (problem.empty()) {
            const ReachSaid said = reach_text(d.block, pen.reach);
            if (!said.text.empty()) pen.label(ImVec2(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y + ImGui::GetFontSize() * 0.1f), said.text, Pen::reach_colour(said.can));
        }
        if (in_view && !typing && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))) {
            ai::Json args = {{"shape", to_string(shape)},
                             {"size", {d.block.size.x, d.block.size.y, d.block.size.z}},
                             {"position", {d.at.x, d.at.y, d.at.z}},
                             {"yaw", d.yaw},
                             {"colour_name", tool.blockout_colour}};
            if (shape == BlockShape::room) args["door"] = true;
            run("add_block", args);
            if (m_block_height != tool.blockout_height) run("set_viewport_tool", {{"blockout_height", m_block_height}});
            m_block_do = BlockDo::nothing;
        }
        break;
    }
    case BlockDo::face: {
        const world::Entity* e = m_state.scene.find(m_face_block);
        const std::optional<Block> block = e != nullptr ? entity_block(*e) : std::nullopt;
        if (!block) {
            m_block_do = BlockDo::nothing;
            break;
        }
        const auto f = static_cast<BlockFace>(m_face);
        const FaceAt face = face_at(*block, e->transform, f);
        if (const std::optional<double> along = along_line(face.middle, face.out, camera.position, dir)) {
            const double moved = *along - m_face_along_from;
            m_face_by = static_cast<float>(snap(moved, step, free));
        }
        const usize axis = face_axis(f);
        const float side = axis == 0 ? block->size.x : axis == 1 ? block->size.y : block->size.z;
        std::string text;
        if (m_face_extrude) {
            m_face_by = std::max(m_face_by, 0.0f);
            if (m_face_by > 0.0f) {
                const Drawn d = pulled_box(*block, e->transform, f, m_face_by);
                pen.box(d.block, d.at, e->transform.rotation, pushing, 2.5f);
                text = "New box " + metres_text(m_face_by) + " m out   " + size_text(d.block);
            } else {
                text = "Drag out to pull a new box from this face";
            }
            pen.box(*block, e->transform.position, e->transform.rotation, quiet, 1.0f);
        } else {
            m_face_by = std::max(m_face_by, k_least_block - side);
            const BlockPlace p = push_face(*block, e->transform, f, m_face_by);
            pen.box(p.block, p.transform.position, p.transform.rotation, pushing, 2.5f);
            text = (m_face_by >= 0.0f ? "+" : "") + metres_text(m_face_by) + " m   " + size_text(p.block);
        }
        pen.label(ImVec2(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f), text, pushing);
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            m_block_do = BlockDo::nothing;
            if (m_face_by == 0.0f) break;
            if (m_face_extrude) {
                const Drawn d = pulled_box(*block, e->transform, f, m_face_by);
                run("add_block", {{"shape", "box"},
                                  {"size", {d.block.size.x, d.block.size.y, d.block.size.z}},
                                  {"position", {d.at.x, d.at.y, d.at.z}},
                                  {"rotation", rotation_json(e->transform.rotation)},
                                  {"colour", {e->material.base_color.x, e->material.base_color.y, e->material.base_color.z}}});
            } else {
                run("set_block", {{"id", m_face_block}, {"push", {{"face", to_string(f)}, {"by", m_face_by}}}}, k_face_groups | m_drag);
            }
        }
        break;
    }
    }
}

void ViewportTools::blockout_keys() {
    // Shapes on 1 to 8 (as the toolbar's options list them), the grid halved and doubled, the picked block turned.
    static constexpr std::array<ImGuiKey, k_block_shape_count> k_number = {ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4,
                                                                           ImGuiKey_5, ImGuiKey_6, ImGuiKey_7, ImGuiKey_8};
    for (usize i = 0; i < k_number.size(); ++i) {
        if (viewport_key(k_number[i])) run("set_viewport_tool", {{"blockout_shape", to_string(static_cast<BlockShape>(i))}});
    }
    const float step = m_state.tool.snap_position;
    if (viewport_key(ImGuiKey_LeftBracket)) run("set_viewport_tool", {{"snap_position", std::max(step * 0.5f, 0.0625f)}});
    if (viewport_key(ImGuiKey_RightBracket)) run("set_viewport_tool", {{"snap_position", std::min(step * 2.0f, 64.0f)}});
    // Tab: blocks, cubes and models. A mesh file (a kit piece, an imported prop) only with Shift+Tab, on purpose:
    // it is read and made a model at once, and keeps its exact shape for collision after.
    if (viewport_key(ImGuiKey_Tab) && m_state.selected != 0) {
        const world::Entity* e = m_state.scene.find(m_state.selected);
        const bool easy = e != nullptr && (e->shape == world::Shape::cube || entity_block(*e).has_value() || is_model_path(e->mesh));
        if (easy) enter_model(true);
        else log_info("editor", "Tab edits blocks, cubes and models; Shift+Tab makes this mesh a model to edit");
    }
    if (viewport_key(ImGuiMod_Shift | ImGuiKey_Tab) && m_state.selected != 0) enter_model(true);
    if (viewport_key(ImGuiKey_T)) {
        if (const auto picked = picked_block(m_state)) {
            const EulerDegrees r = euler_from_quat(picked->second->transform.rotation);
            run("set_block", {{"id", picked->second->id}, {"yaw", std::fmod(r.yaw + 90.0f, 360.0f)}});
        }
    }
}

void draw_blockout_options(ai::CommandRegistry& commands, EditorState& state) {
    const ViewportTool& tool = state.tool;
    const auto ask = [&](const char* command, const ai::Json& args) {
        ai::CommandResult r = commands.execute(command, args, {});
        if (!r.ok) log_warning("editor", std::string(command) + ": " + r.error);
        return r;
    };
    const auto run = [&](const char* command, const ai::Json& args) { (void)ask(command, args); };
    ImGui::SeparatorText("Shape");
    for (usize i = 0; i < k_block_shape_count; ++i) {
        const auto s = static_cast<BlockShape>(i);
        char label[48];
        std::snprintf(label, sizeof label, "%zu  %s", i + 1, k_shape_titles[i]);
        if (ImGui::RadioButton(label, tool.blockout_shape == to_string(s))) run("set_viewport_tool", {{"blockout_shape", to_string(s)}});
        item_help(k_shape_titles[i], k_shape_about[i], std::to_string(i + 1));
        if (i % 2 == 0) ImGui::SameLine(ImGui::GetFontSize() * 8.0f);
    }
    ImGui::SeparatorText("Colour of new blocks");
    for (usize i = 0; i < k_block_colours.size(); ++i) {
        const BlockColour& c = k_block_colours[i];
        std::string name = c.name;
        std::transform(name.begin(), name.end(), name.begin(), [](char ch) { return static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); });
        if (i > 0 && i % 4 != 0) ImGui::SameLine();
        ImGui::PushID(static_cast<int>(i));
        const bool chosen = tool.blockout_colour == name;
        if (chosen) ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
        if (ImGui::ColorButton(c.name, ImVec4(std::pow(c.colour.x, 1.0f / 2.2f), std::pow(c.colour.y, 1.0f / 2.2f), std::pow(c.colour.z, 1.0f / 2.2f), 1.0f),
                               ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFontSize() * 1.6f, ImGui::GetFontSize() * 1.6f))) {
            run("set_viewport_tool", {{"blockout_colour", name}});
        }
        if (chosen) ImGui::PopStyleVar();
        item_help(c.name, "New blocks take this colour: a level read at a glance (floors, walls, cover, things to climb, hazards, water, goals).");
        ImGui::PopID();
    }
    ImGui::SeparatorText("Grid");
    static constexpr std::array<float, 7> k_steps = {0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f};
    for (usize i = 0; i < k_steps.size(); ++i) {
        if (i > 0) ImGui::SameLine();
        const std::string label = metres_text(k_steps[i]);
        if (ImGui::RadioButton(label.c_str(), std::abs(tool.snap_position - k_steps[i]) < 1e-4f)) run("set_viewport_tool", {{"snap_position", k_steps[i]}});
    }
    item_help("Grid", "Blocks are drawn and their faces pushed in steps of this many metres ([ and ] halve and double it; Ctrl held: off the grid).", "[ ]");
    bool figure = tool.blockout_figure;
    if (ImGui::Checkbox("Person for scale", &figure)) run("set_viewport_tool", {{"blockout_figure", figure}});
    item_help("Person for scale", "Draws a person 1.8 m tall beside what is drawn, with the player's step and jump heights marked on it, so doors, "
                                  "steps and ceilings are sized for someone. (Whatever this says, a drawn or picked block says what it asks of the "
                                  "player: walk up, jump up or climb up, each step of stairs, a ramp's slope, a doorway's opening, a window's sill.)");
    ImGui::SeparatorText("Blender");
    if (ImGui::Selectable("Export the blockout to Blender")) {
        const ai::CommandResult r = ask("export_blockout", {{"background", true}});
        if (r.ok) log_info("editor", "Exporting the blockout to " + r.value["file"].get<std::string>() + "...");
    }
    item_help("Export the blockout to Blender",
              "Writes exports/blockout.glb: every block, cube and grey-box piece in metres, at true scale in Blender, each its own object.");
    if (ImGui::Selectable("Bring back pieces made in Blender")) {
        const ai::CommandResult r = ask("import_blockout_pieces", {{"file", "exports/blockout_pieces/giant_pieces.json"}});
        if (r.ok) log_info("editor", "Pieces brought back: " + std::to_string(r.value["made"].size()) + " new, " + std::to_string(r.value["moved"].size()) + " moved");
    }
    item_help("Bring back pieces made in Blender",
              "Reads exports/blockout_pieces/giant_pieces.json (Blender's Giant Blockout add-on: Export Pieces to Giant) and puts each piece "
              "where it was modelled, hiding the blocks it replaces.");
}

void add_block_card(EditorState& state) {
    const bool added = state.details_cards.add(
        {.title = "Block",
         .icon = "",
         .about = "A blockout block: its shape and size in metres, its opening, steps or sides, and its colour. The Blockout tool (G) pushes its faces.",
         .settings = {"Shape", "Width", "Height", "Depth", "Steps", "Sides", "Opening width", "Opening height", "Sill", "Wall", "Ceiling", "Door", "Colour", "Turn"},
         .order = 45,
         .shows = [](const world::Entity& e) { return entity_block(e).has_value(); },
         .draw = [](const world::Entity& e, DetailsEdit& edit) {
             const std::optional<Block> had = entity_block(e);
             if (!had) return;
             const Block b = resolved(*had);
             const auto set = [&](ai::Json args) {
                 args["id"] = e.id;
                 edit.run("set_block", std::move(args));
             };
             if (ImGui::BeginCombo("Shape", k_shape_titles[static_cast<usize>(b.shape)])) {
                 for (usize i = 0; i < k_block_shape_count; ++i) {
                     if (ImGui::Selectable(k_shape_titles[i], i == static_cast<usize>(b.shape))) set({{"shape", to_string(static_cast<BlockShape>(i))}});
                     item_help(k_shape_titles[i], k_shape_about[i]);
                 }
                 ImGui::EndCombo();
             }
             item_help("Shape", "What the block is; its size stays.");
             const auto metres = [&](const char* label, float value, const char* field, float least, const char* about) {
                 float v = value;
                 if (held_edit(label, v, [&](float& x) { ImGui::DragFloat(label, &x, 0.05f, least, k_most_block, "%.2f m", ImGuiSliderFlags_AlwaysClamp); })) {
                     set({{field, v}});
                 }
                 item_help(label, about);
             };
             float size[3] = {b.size.x, b.size.y, b.size.z};
             for (int i = 0; i < 3; ++i) {
                 static constexpr const char* k_labels[3] = {"Width", "Height", "Depth"};
                 static constexpr const char* k_about[3] = {"Along its own x: a ramp's or stairs' run, a wall's length.", "Up from its bottom.",
                                                             "Along its own z: a wall's thickness."};
                 if (held_edit(k_labels[i], size[i],
                               [&](float& x) { ImGui::DragFloat(k_labels[i], &x, 0.05f, k_least_block, k_most_block, "%.2f m", ImGuiSliderFlags_AlwaysClamp); })) {
                     set({{"size", {size[0], size[1], size[2]}}});
                 }
                 item_help(k_labels[i], k_about[i]);
             }
             if (b.shape == BlockShape::stairs) {
                 int steps = static_cast<int>(b.steps);
                 if (held_edit("Steps", steps, [&](int& x) { ImGui::SliderInt("Steps", &x, 1, 64); })) set({{"steps", steps}});
                 item_help("Steps", "How many steps (each its height over the count: 15 to 20 cm is comfortable).");
             }
             if (b.shape == BlockShape::cylinder) {
                 int sides = static_cast<int>(b.sides);
                 if (held_edit("Sides", sides, [&](int& x) { ImGui::SliderInt("Sides", &x, 3, 64); })) set({{"sides", sides}});
                 item_help("Sides", "How many flat sides round it.");
             }
             if (b.shape == BlockShape::room) {
                 metres("Wall", b.wall, "wall", 0.01f, "How thick its walls, floor and ceiling are.");
                 bool ceiling = b.ceiling, door = b.door;
                 if (ImGui::Checkbox("Ceiling", &ceiling)) set({{"ceiling", ceiling}});
                 item_help("Ceiling", "Close it over.");
                 ImGui::SameLine();
                 if (ImGui::Checkbox("Door", &door)) set({{"door", door}});
                 item_help("Door", "A doorway in its front wall (-z).");
             }
             if (walls(b.shape) || (b.shape == BlockShape::room && b.door)) {
                 metres("Opening width", b.opening_width, "opening_width", 0.05f, "How wide the opening is, in the middle of the wall.");
                 metres("Opening height", b.opening_height, "opening_height", 0.05f, "How tall the opening is (an arch's to the top of its round).");
             }
             if (b.shape == BlockShape::window) metres("Sill", b.sill, "sill", 0.0f, "How high the window's bottom is off the floor.");
             ImGui::TextUnformatted("Colour");
             item_help("Colour", "What the block stands for in the level, at a glance.");
             for (usize i = 0; i < k_block_colours.size(); ++i) {
                 const BlockColour& c = k_block_colours[i];
                 ImGui::SameLine();
                 ImGui::PushID(static_cast<int>(i));
                 if (ImGui::ColorButton(c.name, ImVec4(std::pow(c.colour.x, 1.0f / 2.2f), std::pow(c.colour.y, 1.0f / 2.2f), std::pow(c.colour.z, 1.0f / 2.2f), 1.0f),
                                        ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFontSize(), ImGui::GetFontSize()))) {
                     set({{"colour", {c.colour.x, c.colour.y, c.colour.z}}});
                 }
                 item_help(c.name);
                 ImGui::PopID();
             }
             if (ImGui::Button("Turn a quarter")) {
                 const EulerDegrees r = euler_from_quat(e.transform.rotation);
                 set({{"yaw", std::fmod(r.yaw + 90.0f, 360.0f)}});
             }
             item_help("Turn", "A quarter turn about up, where it stands (T with the Blockout tool).", "T");
             ImGui::TextDisabled("Blockout tool (G): drag the squares on its faces to push and pull them.");
         }});
    GIANT_ASSERT(added, "the Block card could not be added");
    // A model's card: its whole colour, what it is made of, and the way into modeling.
    const bool model_added = state.details_cards.add(
        {.title = "Model",
         .icon = "",
         .about = "A model made in the blockout tool's modeling mode: its faces, points and colours. Tab with the Blockout tool (G) edits it.",
         .settings = {"Colour", "Whole colour"},
         .order = 46,
         .shows = [](const world::Entity& e) { return e.shape == world::Shape::mesh && is_model_path(e.mesh); },
         .draw = [](const world::Entity& e, DetailsEdit& edit) {
             ImGui::TextDisabled("%zu colour%s. Tab with the Blockout tool (G) to edit its faces.", e.parts.size(), e.parts.size() == 1 ? "" : "s");
             ImGui::TextUnformatted("Whole colour");
             item_help("Whole colour", "Gives every face of it this colour (faces' own colours are picked in modeling mode).");
             for (usize i = 0; i < k_block_colours.size(); ++i) {
                 const BlockColour& c = k_block_colours[i];
                 ImGui::SameLine();
                 ImGui::PushID(static_cast<int>(i));
                 if (ImGui::ColorButton(c.name, ImVec4(std::pow(c.colour.x, 1.0f / 2.2f), std::pow(c.colour.y, 1.0f / 2.2f), std::pow(c.colour.z, 1.0f / 2.2f), 1.0f),
                                        ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFontSize(), ImGui::GetFontSize()))) {
                     edit.run("edit_model", {{"id", e.id}, {"op", "colour_all"}, {"colour", {c.colour.x, c.colour.y, c.colour.z}}});
                 }
                 item_help(c.name);
                 ImGui::PopID();
             }
         }});
    GIANT_ASSERT(model_added, "the Model card could not be added");
}

} // namespace giant::editor
