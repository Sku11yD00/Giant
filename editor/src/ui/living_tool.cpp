// A living building in the viewport (ViewportTools::draw_living); its Details card is ui/living_card.cpp.
//
// A piece of a living building picked stands for the whole building: its outline and sides' lengths are drawn, a square
// on each side toward the camera pushes or pulls that side a module at a time (Shift: a wing out of its middle; Ctrl: off
// the module, made when let go), the one on top drags its storeys and the ring at its foot moves it. The pieces follow
// while the mouse moves, unless making them again is slow: then they come when it is let go. A double click picks
// one piece alone.
#include "viewport_pen.h"
#include "viewport_tools.h"

#include "look.h"

#include "../building_commands.h"
#include "../living_building.h"
#include "../play_state.h"

#include "giant/core/log.h"

#include <imgui.h>

#include <chrono>
#include <cmath>

namespace giant::editor {

namespace {

using ai::Json;

constexpr u64 k_living_groups = 0x6c00000000000000ull; // (undo groups, one a drag)
constexpr float k_live_ms = 60.0f;                     // made again slower than this: only when let go
constexpr float k_least_shown = 28.0f;                 // points: a side shorter on the screen has no square

Json points_json(const std::vector<DVec3>& points) {
    Json out = Json::array();
    for (const DVec3& p : points) out.push_back({p.x, p.y, p.z});
    return out;
}

// set_building's outline, its sides' numbers kept.
Json outline_args(const world::Building& b) {
    Json numbers = Json::array();
    for (const world::BuildingPoint& p : b.points) numbers.push_back(p.side);
    return {{"building", b.name}, {"points", points_json(building_outline(b))}, {"side_numbers", std::move(numbers)}};
}

DVec3 middle_of(const std::vector<DVec3>& points) {
    DVec3 lo = points.front(), hi = lo;
    for (const DVec3& p : points) {
        lo = {std::min(lo.x, p.x), lo.y, std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), hi.y, std::max(hi.z, p.z)};
    }
    return (lo + hi) * 0.5;
}

} // namespace

bool ViewportTools::draw_living(bool in_view) {
    const ImGuiIO& io = ImGui::GetIO();
    const float width = io.DisplaySize.x, height = io.DisplaySize.y;
    const world::Building* b = m_living_do != LivingDo::nothing ? find_building(m_state.scene, m_living) : picked_building(m_state);
    if (b == nullptr || width <= 0.0f || height <= 0.0f || m_state.mouse_tool_active()) {
        m_living_do = LivingDo::nothing;
        m_living_note.clear();
        return false;
    }
    if (m_living != b->id) {
        m_living = b->id;
        m_living_note.clear();
        m_living_ms = 0.0f;
    }
    const EditorCamera& camera = m_state.camera;
    const Pen pen{camera, width, height, ImGui::GetFontSize() / 13.0f, ImGui::GetBackgroundDrawList()};
    const ImVec2 mouse = io.MousePos;
    const Vec3 dir = camera_ray(camera, mouse.x, mouse.y, width, height);
    const world::BuildingSet module = module_of(m_state.scene, *b);
    const double w = static_cast<double>(module.width), storey = static_cast<double>(module.height);
    const bool free = io.KeyCtrl;

    // What the drag makes of it now (its shape when it began, changed).
    world::Building shown = m_living_do != LivingDo::nothing ? m_living_from : *b;
    bool wing = false, refused = false;
    std::string text;
    if (m_living_do != LivingDo::nothing) {
        const std::vector<DVec3> from = building_outline(m_living_from);
        const usize n = from.size();
        switch (m_living_do) {
        case LivingDo::side: {
            const DVec3 mid = (from[m_living_side] + from[(m_living_side + 1) % n]) * 0.5 + DVec3{0.0, storey * m_living_from.storeys * 0.5, 0.0};
            const DVec3 out = building_side_out(m_living_from, m_living_side);
            if (const auto along = along_line(mid, Vec3{static_cast<float>(out.x), 0.0f, static_cast<float>(out.z)}, camera.position, dir)) {
                m_living_by = std::clamp(snap(*along - m_living_along_from, w, free), -5000.0, 5000.0);
            }
            wing = io.KeyShift && m_living_by > 0.0;
            if (std::abs(m_living_by) > 1e-6 && !wing) {
                if (auto points = push_building_side(m_living_from, m_living_side, m_living_by)) shown.points = std::move(*points);
                else refused = true;
            }
            text = (wing ? "wing " : "") + std::string(m_living_by >= 0.0 ? "+" : "") + metres_text(m_living_by) + " m" +
                   (refused ? "   that far the side would pass another" : wing ? "   let go to pull it out" : "");
            break;
        }
        case LivingDo::top: {
            const DVec3 top = middle_of(from) + DVec3{0.0, storey * m_living_from.storeys, 0.0};
            if (const auto along = along_line(top, Vec3{0.0f, 1.0f, 0.0f}, camera.position, dir)) m_living_by = std::round((*along - m_living_along_from) / storey);
            m_living_by = std::clamp(m_living_by, 1.0 - m_living_from.storeys, static_cast<double>(world::k_max_building_storeys) - m_living_from.storeys);
            shown.storeys = static_cast<u32>(static_cast<double>(m_living_from.storeys) + m_living_by);
            text = std::to_string(shown.storeys) + (shown.storeys == 1 ? " storey, " : " storeys, ") + metres_text(storey * shown.storeys) + " m";
            break;
        }
        case LivingDo::move:
            if (const auto p = on_level(camera, dir, m_living_from.position.y)) {
                const double step = m_state.tool.snap ? grid_step(m_state.tool.snap_position) : 0.0;
                m_living_moved = {snap(p->x - m_living_ground_from.x, step, free), 0.0, snap(p->z - m_living_ground_from.z, step, free)};
            }
            shown.position = m_living_from.position + m_living_moved;
            text = metres_text(m_living_moved.x) + ", " + metres_text(m_living_moved.z) + " m";
            break;
        case LivingDo::nothing: break;
        }
    }

    // Its outline at the foot and round the top, its sides' lengths and squares.
    const std::vector<DVec3> foot = building_outline(shown);
    const usize n = foot.size();
    const DVec3 up{0.0, storey * shown.storeys, 0.0};
    const DVec3 middle = middle_of(foot);
    const ImU32 line = m_living_do == LivingDo::nothing ? k_quiet : refused ? k_pushing : k_drawing;
    for (usize i = 0; i < n; ++i) {
        pen.line(foot[i], foot[(i + 1) % n], line, 2.0f);
        pen.line(foot[i] + up, foot[(i + 1) % n] + up, line, 1.5f);
        if (n <= 64) pen.line(foot[i], foot[i] + up, line, 1.0f);
    }
    float best = k_square_reach * pen.ui;
    LivingDo over = LivingDo::nothing;
    usize over_side = 0;
    const auto reach = [&](const std::optional<ImVec2>& p, LivingDo what, usize side) {
        if (!p) return;
        const float d = std::hypot(p->x - mouse.x, p->y - mouse.y);
        if (d >= best) return;
        best = d;
        over = what;
        over_side = side;
    };
    std::vector<std::pair<usize, ImVec2>> squares;
    for (usize i = 0; i < n; ++i) {
        const DVec3 a = foot[i], c = foot[(i + 1) % n];
        const auto pa = pen.at(a), pc = pen.at(c);
        if (!pa || !pc || std::hypot(pa->x - pc->x, pa->y - pc->y) < k_least_shown * pen.ui) continue;
        const DVec3 d = c - a, mid = (a + c) * 0.5;
        const DVec3 out = building_side_out(shown, i), to = mid - camera.position;
        if (out.x * to.x + out.z * to.z >= 0.0) continue; // (faces away)
        pen.label_at(mid, metres_text(std::hypot(d.x, d.z)) + " m", k_quiet);
        if (const auto p = pen.at(mid + up * 0.5)) {
            squares.emplace_back(i, *p);
            reach(p, LivingDo::side, i);
        }
    }
    const auto top = pen.at(middle + up), ring = pen.at(middle);
    reach(top, LivingDo::top, 0);
    reach(ring, LivingDo::move, 0);
    if (m_living_do == LivingDo::nothing) {
        const bool may = in_view && !ImGui::IsMouseDown(ImGuiMouseButton_Right);
        if (!may) over = LivingDo::nothing;
        for (const auto& [i, p] : squares) pen.square(p, over == LivingDo::side && over_side == i);
        if (top) pen.square(*top, over == LivingDo::top);
        if (ring) pen.draw->AddCircle(*ring, 7.0f * pen.ui, over == LivingDo::move ? k_pushing : IM_COL32(240, 240, 245, 230), 0, 3.0f * pen.ui);
        const ImVec2 beside(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f);
        if (!m_living_note.empty()) pen.label(beside, m_living_note, k_pushing);
        else if (over != LivingDo::nothing) {
            pen.label(beside,
                      over == LivingDo::side  ? "Drag: push or pull this side   Shift: a wing   Ctrl: any length"
                      : over == LivingDo::top ? "Drag: storeys"
                                              : "Drag: move the building",
                      k_quiet);
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_living_note.clear();
        if (over == LivingDo::nothing || !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return false;
        // A drag begins, measured from where the pointer took hold.
        m_living_do = over;
        m_living_side = over_side;
        m_living_from = *b;
        m_living_by = m_living_made = 0.0;
        m_living_moved = m_living_moved_made = {};
        m_living_ground_from = on_level(camera, dir, b->position.y).value_or(middle);
        const DVec3 out = over == LivingDo::side ? building_side_out(*b, over_side) : DVec3{0.0, 1.0, 0.0};
        const DVec3 at = over == LivingDo::side ? (foot[over_side] + foot[(over_side + 1) % n]) * 0.5 + up * 0.5 : middle + up;
        m_living_along_from = along_line(at, Vec3{static_cast<float>(out.x), static_cast<float>(out.y), static_cast<float>(out.z)}, camera.position, dir).value_or(0.0);
        ++m_living_drag;
        return true;
    }
    pen.label(ImVec2(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f), text, refused ? k_pushing : k_drawing);

    const u64 group = k_living_groups | m_living_drag;
    const auto make = [&](Json args) {
        const auto began = std::chrono::steady_clock::now();
        (void)build_when_ready(
            m_commands, m_state, "set_building", std::move(args),
            [this](const ai::CommandResult& r) {
                if (r.ok || (m_state.building_loads != nullptr && m_state.building_loads->dropping)) return;
                m_living_note = r.error;
                log_warning("editor", "set_building: " + r.error);
            },
            group);
        m_living_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - began).count();
    };
    const bool waits = m_state.building_loads != nullptr && !m_state.building_loads->asks.empty();
    const bool made_any = m_living_made != 0.0 || !(m_living_moved_made == DVec3{});
    if (!m_escape_taken && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        // Dropped: as it was when the drag began.
        if (made_any) {
            if (!waits || !drop_waiting_build(m_state)) run("undo", Json::object());
        }
        m_living_do = LivingDo::nothing;
        return true;
    }
    const bool let_go = !ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool now = let_go || (!waits && !free && !wing && m_living_ms < k_live_ms);
    if (now && !refused) {
        if (m_living_do == LivingDo::move) {
            if (!(m_living_moved == m_living_moved_made)) {
                make({{"building", b->name}, {"position", {shown.position.x, shown.position.y, shown.position.z}}});
                m_living_moved_made = m_living_moved;
            }
        } else if (m_living_by != m_living_made || (wing && let_go)) {
            if (m_living_do == LivingDo::top) {
                make({{"building", b->name}, {"storeys", shown.storeys}});
            } else {
                // (A wing comes out of the side as it was when the drag began.)
                if (wing && m_living_made != 0.0) make(outline_args(m_living_from));
                make(wing ? Json{{"building", b->name}, {"push", {{"side", m_living_side}, {"by", m_living_by}, {"wing", true}}}} : outline_args(shown));
            }
            m_living_made = m_living_by;
        }
    }
    if (let_go) {
        if (refused && m_living_note.empty()) m_living_note = "That far the side would pass another: left where it was last";
        m_living_do = LivingDo::nothing;
    }
    return true;
}

// A double click on a living building: the piece under it, alone. False: none is there.
bool ViewportTools::living_double_click(const ImVec2& mouse) {
    run("pick_entity", {{"x", mouse.x}, {"y", mouse.y}});
    const world::Entity* e = m_state.scene.find(m_state.selected);
    if (e == nullptr || m_state.placed_pick || building_of(m_state.scene, *e) == nullptr) return false;
    run("pick_building_part", {{"alone", true}});
    return true;
}

// The keys a picked living building takes as a whole: Delete, Ctrl+D, V.
bool ViewportTools::living_do(LivingKey key) {
    const world::Building* b = picked_building(m_state);
    if (b == nullptr) return false;
    const Json name{{"building", b->name}};
    const auto said = [this](const ai::CommandResult& r) {
        if (r.ok || (m_state.building_loads != nullptr && m_state.building_loads->dropping)) return;
        m_living_note = r.error;
        log_warning("editor", r.error);
    };
    switch (key) {
    case LivingKey::remove: run("delete_building", name); break;
    case LivingKey::copy: (void)build_when_ready(m_commands, m_state, "duplicate_building", name, said); break;
    case LivingKey::vary: (void)build_when_ready(m_commands, m_state, "set_building", {{"building", b->name}, {"seed", other_building_seed(b->seed)}}, said); break;
    }
    return true;
}

} // namespace giant::editor
