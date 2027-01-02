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

constexpr float k_live_ms = 25.0f;     // made again slower than this: only when let go
constexpr float k_ms_a_piece = 0.02f;  // how long that takes, guessed before one is timed
constexpr float k_least_shown = 28.0f; // points: a side shorter on the screen has no square
constexpr float k_along_sight = 0.85f; // a line nearer the line of sight than about 32 degrees is not measured along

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

bool ViewportTools::living_make(const world::Building& to, bool wing, bool last) {
    const world::Building& from = m_living_from;
    Json args{{"building", from.name}};
    if (wing) {
        args["push"] = {{"side", m_living_side}, {"by", m_living_by}, {"wing", true}};
    } else if (to == from) {
        args = nullptr;
    } else if (m_living_do == LivingDo::side) {
        args = outline_args(to);
    } else if (m_living_do == LivingDo::top) {
        args["storeys"] = to.storeys;
    } else if (m_living_do == LivingDo::sculpt) {
        args["roof_shape"] = Json(to.roof_shape);
    } else {
        args["position"] = {to.position.x, to.position.y, to.position.z};
    }
    // From what it was when the drag began, its step before undone: what was changed by hand comes through a drag in and
    // out again, and the drag is one undo step.
    const auto began = std::chrono::steady_clock::now();
    const bool had = m_living_step != 0;
    if (had && !m_commands.undo()) return false;
    m_living_step = 0;
    if (args.is_null()) {
        m_living_stands = from;
        return true;
    }
    args["background"] = true;
    const ai::CommandResult r = m_commands.execute("set_building", args, {});
    m_living_asked.reset();
    if (!last && m_living_do == LivingDo::sculpt && r.ok && r.value.contains("loading")) m_living_asked = to;
    if (r.ok && !r.value.contains("loading")) {
        m_living_step = m_commands.undo_step() != m_living_before ? m_commands.undo_step() : 0;
        m_living_stands = to;
        m_living_note.clear();
        m_living_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - began).count();
        return true;
    }
    if (!r.ok) {
        m_living_note = r.error;
        m_living_failed = to;
        log_warning("editor", "set_building: " + r.error);
        if (wing) { // (not the plain push that stood while dragged: that was not asked for)
            m_living_stands = from;
            return false;
        }
    } else if (last) {
        // (Let go before its files are read: it stands as it was until they are, then the whole drag's change is made.)
        (void)build_when_ready(m_commands, m_state, "set_building", std::move(args), [this, id = from.id](const ai::CommandResult& late) {
            if (late.ok || (m_state.building_loads != nullptr && m_state.building_loads->dropping)) return;
            if (m_living == id) m_living_note = late.error;
            log_warning("editor", "set_building: " + late.error);
        });
        return false;
    }
    m_living_again = ImGui::GetTime() + 0.15;
    if (had && m_commands.redo()) m_living_step = m_commands.undo_step(); // (the last that could be made stands on)
    return false;
}

bool ViewportTools::draw_living(bool in_view) {
    const ImGuiIO& io = ImGui::GetIO();
    const float width = io.DisplaySize.x, height = io.DisplaySize.y;
    m_living_over = false;
    // (Another thing picked: a piece picked alone before is its building's again.)
    if (m_state.building_part != 0 && m_state.building_part != m_state.selected) m_state.building_part = 0;
    const world::Building* b = m_living_do != LivingDo::nothing ? find_building(m_state.scene, m_living) : picked_building(m_state);
    // (What the drag made undone, or something else done meanwhile, by a key or a command: the drag is over.)
    const bool ours = m_living_do == LivingDo::nothing || m_commands.undo_step() == (m_living_step != 0 ? m_living_step : m_living_before);
    if (b == nullptr || width <= 0.0f || height <= 0.0f || m_state.mouse_tool_active() || !ours) {
        m_living_do = LivingDo::nothing;
        m_living_note.clear();
        return false;
    }
    if (m_living != b->id) {
        m_living = b->id;
        m_living_note.clear();
        m_living_ms = static_cast<float>(b->pieces) * k_ms_a_piece; // (a guess until one is timed)
    }
    const EditorCamera& camera = m_state.camera;
    const Pen pen{camera, width, height, ImGui::GetFontSize() / 13.0f, ImGui::GetBackgroundDrawList()};
    const ImVec2 mouse = io.MousePos;
    const Vec3 dir = camera_ray(camera, mouse.x, mouse.y, width, height);
    const world::BuildingSet module = module_of(m_state.scene, *b);
    const double w = static_cast<double>(module.width), storey = static_cast<double>(module.height);
    const bool free = io.KeyCtrl;
    const bool flying = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const bool dragging = m_living_do != LivingDo::nothing;

    // What the drag makes of it now (its shape when it began, changed). Not while flying: the view moves, not the side.
    bool wing = false;
    std::string text;
    if (dragging && !flying) {
        const auto measured = [&](const DVec3& at, const DVec3& out) -> double {
            if (m_living_screen) {
                // (A side seen head on comes out toward the camera: down the screen. The top from above: up it.)
                const double way = static_cast<double>(mouse.y - m_living_press_y) * static_cast<double>(m_living_per_point);
                return m_living_do == LivingDo::side ? way : -way;
            }
            const auto along = along_line(at, Vec3{static_cast<float>(out.x), static_cast<float>(out.y), static_cast<float>(out.z)}, camera.position, dir);
            if (!along) return m_living_by;
            const DVec3 to = at + out * *along - camera.position;
            if (to.x * static_cast<double>(dir.x) + to.y * static_cast<double>(dir.y) + to.z * static_cast<double>(dir.z) <= 0.0) return m_living_by; // (behind)
            return *along - m_living_along_from;
        };
        const std::vector<DVec3> from = building_outline(m_living_from);
        const usize n = from.size();
        world::Building next = m_living_from;
        switch (m_living_do) {
        case LivingDo::side: {
            const DVec3 mid = (from[m_living_side] + from[(m_living_side + 1) % n]) * 0.5 + DVec3{0.0, storey * m_living_from.storeys * 0.5, 0.0};
            m_living_by = snap(std::clamp(measured(mid, building_side_out(m_living_from, m_living_side)), -m_living_reach, m_living_reach), w, free);
            wing = io.KeyShift && m_living_by > 0.0;
            if (!wing && m_living_by != m_living_shown_by) {
                // (Worked out when it changes: every side is looked at against every other.)
                m_living_shown_by = m_living_by;
                m_living_refused = false;
                if (std::abs(m_living_by) > 1e-6) {
                    if (auto points = push_building_side(m_living_from, m_living_side, m_living_by)) next.points = std::move(*points);
                    else m_living_refused = true;
                }
                if (!m_living_refused) m_living_shown = std::move(next);
            }
            text = (wing ? "wing " : "") + std::string(m_living_by >= 0.0 ? "+" : "") + metres_text(m_living_by) + " m" +
                   (wing ? "   let go to pull it out" : m_living_refused ? "   that far the side would pass another" : "");
            break;
        }
        case LivingDo::top:
            m_living_by = std::round(std::clamp(measured(middle_of(from) + DVec3{0.0, storey * m_living_from.storeys, 0.0}, DVec3{0.0, 1.0, 0.0}), -m_living_reach, m_living_reach) / storey);
            m_living_by = std::clamp(m_living_by, 1.0 - m_living_from.storeys, static_cast<double>(world::k_max_building_storeys) - m_living_from.storeys);
            next.storeys = static_cast<u32>(static_cast<double>(m_living_from.storeys) + m_living_by);
            text = std::to_string(next.storeys) + (next.storeys == 1 ? " storey, " : " storeys, ") + metres_text(storey * next.storeys) + " m";
            m_living_shown = std::move(next);
            break;
        case LivingDo::move:
            if (const auto p = on_level(camera, dir, m_living_from.position.y)) {
                const double step = m_state.tool.snap ? grid_step(m_state.tool.snap_position) : 0.0;
                const DVec3 d{p->x - m_living_ground_from.x, 0.0, p->z - m_living_ground_from.z};
                if (std::hypot(d.x, d.z) <= m_living_reach) m_living_moved = {snap(d.x, step, free), 0.0, snap(d.z, step, free)}; // (not away over the horizon)
            }
            next.position = m_living_from.position + m_living_moved;
            m_living_shown = std::move(next);
            text = metres_text(m_living_moved.x) + ", " + metres_text(m_living_moved.z) + " m";
            break;
        case LivingDo::sculpt: {
            next.roof_shape = m_living_shown.roof_shape;
            const double by = m_roof_kind == RoofBrushSettings::Kind::grab ? measured(m_roof_grabbed, DVec3{0.0, 1.0, 0.0}) : 0.0;
            m_living_by = std::clamp(by, -10.0, 10.0);
            sculpt(next, m_living_by);
            m_living_shown = std::move(next);
            if (m_roof_kind == RoofBrushSettings::Kind::grab) text = (m_living_by >= 0.0 ? "+" : "") + metres_text(m_living_by) + " m";
            break;
        }
        case LivingDo::nothing: break;
        }
    }
    const bool refused = dragging && m_living_refused && !wing;
    const world::Building& shown = dragging ? m_living_shown : *b;

    // With a brush in hand the roof is the mouse's: no squares.
    const bool brushing = dragging ? m_living_do == LivingDo::sculpt : m_state.roof_brush.kind != RoofBrushSettings::Kind::none && roof_brush_ready(*b);

    // Its outline at the foot and round the top, its sides' lengths and squares.
    const std::vector<DVec3> foot = building_outline(shown);
    const usize n = foot.size();
    const DVec3 up{0.0, storey * shown.storeys, 0.0};
    const DVec3 middle = middle_of(foot);
    const ImU32 line = !dragging ? k_quiet : refused ? k_pushing : k_drawing;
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
        const DVec3 d = c - a, mid = (a + c) * 0.5;
        const DVec3 out = building_side_out(shown, i), to = mid - camera.position;
        if (out.x * to.x + out.z * to.z >= 0.0) continue; // (faces away)
        const auto pa = pen.at(a), pc = pen.at(c);
        if (pa && pc && std::hypot(pa->x - pc->x, pa->y - pc->y) < k_least_shown * pen.ui) continue;
        pen.label_at(mid, metres_text(std::hypot(d.x, d.z)) + " m", k_quiet);
        if (const auto p = pen.at(mid + up * 0.5)) {
            squares.emplace_back(i, *p);
            reach(p, LivingDo::side, i);
        }
    }
    if (brushing) {
        over = LivingDo::nothing;
        best = 0.0f; // (none is reached)
        if (dragging) draw_roof_net();
    }
    const auto top = pen.at(middle + up), ring = pen.at(middle);
    reach(top, LivingDo::top, 0);
    reach(ring, LivingDo::move, 0);
    const ImVec2 beside(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f);
    if (!dragging) {
        // (A change of it waits for its files: no other before that one is made.)
        const bool waits = building_waits(m_state, b->name);
        if (!in_view || flying || waits) over = LivingDo::nothing;
        if (brushing && !waits) {
            draw_roof_brush(*b, in_view && !flying);
            if (m_roof_over) over = LivingDo::sculpt;
            if (!m_escape_taken && ImGui::IsKeyPressed(ImGuiKey_Escape)) run("set_roof_brush", {{"brush", "none"}});
        }
        m_living_over = over != LivingDo::nothing;
        if (!waits && !brushing) {
            for (const auto& [i, p] : squares) pen.square(p, over == LivingDo::side && over_side == i);
            if (top) pen.square(*top, over == LivingDo::top);
            if (ring) pen.draw->AddCircle(*ring, 7.0f * pen.ui, over == LivingDo::move ? k_pushing : IM_COL32(240, 240, 245, 230), 0, 3.0f * pen.ui);
        }
        if (!m_living_note.empty()) {
            pen.label(beside, m_living_note, k_pushing);
        } else if (m_living_over) {
            pen.label(beside,
                      over == LivingDo::side  ? "Drag: push or pull this side   Shift: a wing   Ctrl: any length"
                      : over == LivingDo::top ? "Drag: storeys"
                      : over == LivingDo::sculpt ? (m_state.roof_brush.kind == RoofBrushSettings::Kind::grab ? "Drag: the roof up or down here" : m_state.roof_brush.kind == RoofBrushSettings::Kind::raise ? "Hold: push up   Ctrl: pull down" : "Hold: smooth")
                                              : "Drag: move the building",
                      k_quiet);
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_living_note.clear();
        if (!m_living_over || !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return false;
        // A drag begins, measured from where the pointer took hold.
        m_living_do = over;
        m_living_side = over_side;
        m_living_from = m_living_shown = m_living_stands = *b;
        m_living_by = m_living_shown_by = 0.0;
        m_living_failed.reset();
        m_living_asked.reset();
        m_living_moved = {};
        m_living_refused = false;
        m_living_step = 0;
        m_living_before = m_commands.undo_step();
        m_living_again = 0.0;
        m_press_x = mouse.x;
        m_press_y = mouse.y;
        const DVec3 out = over == LivingDo::side ? building_side_out(*b, over_side) : DVec3{0.0, 1.0, 0.0};
        const DVec3 at = over == LivingDo::side ? (foot[over_side] + foot[(over_side + 1) % n]) * 0.5 + up * 0.5 : over == LivingDo::top ? middle + up : over == LivingDo::sculpt ? m_roof.at(m_roof_along, m_roof_across) : middle;
        const DVec3 off = at - camera.position;
        const double distance = std::max(std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z), 0.5);
        m_living_reach = distance * 4.0 + 50.0;
        m_living_per_point = static_cast<float>(2.0 * std::tan(static_cast<double>(camera.vertical_fov_degrees) * 0.5 * 3.14159265358979 / 180.0) * distance / static_cast<double>(height));
        m_living_press_y = mouse.y;
        const Vec3 o{static_cast<float>(out.x), static_cast<float>(out.y), static_cast<float>(out.z)};
        const std::optional<double> along = along_line(at, o, camera.position, dir);
        m_living_screen = !along || std::abs(dot(o, dir)) > k_along_sight;
        m_living_along_from = along.value_or(0.0);
        m_pressed_on_handles = false;
        m_living_ground_from = on_level(camera, dir, b->position.y).value_or(middle);
        if (over == LivingDo::sculpt) begin_sculpt(*b);
        return true;
    }
    if (!text.empty()) pen.label(beside, text, refused ? k_pushing : k_drawing);

    if (!m_escape_taken && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        // Dropped: as it was when the drag began.
        if (m_living_step != 0) (void)m_commands.undo();
        m_living_step = 0;
        m_living_do = LivingDo::nothing;
        return true;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const bool clicked = std::abs(mouse.x - m_press_x) + std::abs(mouse.y - m_press_y) < 4.0f && m_living_step == 0 && (!brushing || m_living_shown == m_living_from);
        if (!clicked && !flying && (wing || !(m_living_shown == m_living_stands))) (void)living_make(m_living_shown, wing, true);
        else if (refused) m_living_note = "That far the side would pass another: left where it was last";
        m_living_do = LivingDo::nothing;
        // (Pressed and let go where it was: a click, as if no square were there. The tool in hand takes it.)
        m_pressed_in_view = clicked && in_view;
        return !clicked;
    }
    if ((!free || brushing) && !wing && m_living_ms < k_live_ms && !(m_living_shown == m_living_stands) && ImGui::GetTime() >= m_living_again && !(m_living_failed && *m_living_failed == m_living_shown)) {
        // (Of a set's files the brush's newest shape takes a moment to make: the one being made is finished and shown, then the next.)
        if (m_living_asked && m_state.meshes != nullptr) {
            const auto asked = m_state.roof_meshes_asked.find(m_living);
            if (asked != m_state.roof_meshes_asked.end() &&
                std::any_of(asked->second.begin(), asked->second.end(), [&](const std::string& mesh) { return m_state.meshes->is_loading(mesh); })) return true;
        }
        (void)living_make(m_living_asked ? world::Building(*m_living_asked) : m_living_shown, false, false);
        // (A brush changes it every frame: made again with room between for the frames themselves.)
        if (brushing) m_living_again = std::max(m_living_again, ImGui::GetTime() + static_cast<double>(m_living_ms) * 0.003);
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
    if (building_waits(m_state, b->name)) return true; // (one change at a time)
    const auto said = [this, id = b->id](const ai::CommandResult& r) {
        if (r.ok || (m_state.building_loads != nullptr && m_state.building_loads->dropping)) return;
        if (m_living == id) m_living_note = r.error;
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
