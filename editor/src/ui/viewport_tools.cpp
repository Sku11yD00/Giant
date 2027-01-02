#include "viewport_tools.h"

#include "asset_browser.h"

#include "../building_commands.h"
#include "../living_building.h"
#include "../play_state.h"
#include "../viewport_pick.h"

#include "giant/core/log.h"

#include "look.h"

#include "../viewport_camera.h"

#include <imgui.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <array>
#include <optional>
#include <span>

namespace giant::editor {

namespace {

constexpr u64 k_drag_groups = 0x6a00000000000000ull; // the handles' undo groups (one a drag)

// The picked entity, if the handles may move it (not a person's: set_person moves those).
const world::Entity* movable_selection(const EditorState& state) {
    const world::Entity* e = state.scene.find(state.selected);
    return e != nullptr && e->person == 0 ? e : nullptr;
}

bool playing(const EditorState& state) { return state.play != nullptr && state.play->playing(); }

} // namespace

void ViewportTools::run(const char* command, const ai::Json& args, u64 merge_group) {
    const ai::CommandResult result = m_state.ground_wait.run(m_state, m_commands, command, args, {merge_group, true});
    if (!result.ok) log_warning("editor", std::string(command) + ": " + result.error);
}

void ViewportTools::draw(float view_min_x, float view_min_y, float view_max_x, float view_max_y) {
    ImGuizmo::BeginFrame();
    if (playing(m_state) || m_state.game_mode) {
        m_dragging = false;
        m_living_do = LivingDo::nothing;
        m_drop.valid = false;
        m_state.nav_view.drawn = 0;
        m_state.nav_view.lines = 0;
        return;
    }
    keys();
    draw_links();
    m_living_over = false;
    const bool building = m_state.tool.kind == ViewportTool::Kind::build;
    const bool blocking = m_state.tool.kind == ViewportTool::Kind::blockout;
    // (A popup or a field open the last frame takes Esc: by the time it reads as pressed it is closed.)
    m_escape_taken = std::exchange(m_popup_before, any_popup() || ImGui::IsAnyItemActive());
    draw_waiting();
    if (!blocking) {
        m_block_do = BlockDo::nothing;
        if (m_model_mode) enter_model(false);
    }
    if (!building) {
        m_build_points.clear();
        m_build_refused.clear();
    }
    const ImVec2 at = ImGui::GetIO().MousePos;
    // (A living building's squares with the Build tool too, until a point is down: a new one is shaped at once.)
    if (blocking) m_living_do = LivingDo::nothing;
    const bool living = !blocking && m_build_points.empty() &&
                        draw_living(at.x >= view_min_x && at.y >= view_min_y && at.x < view_max_x && at.y < view_max_y && over_viewport());
    if (!building && !blocking) {
        if (picked_building(m_state) == nullptr) draw_handles();
        else m_dragging = false;
        m_placed.draw_viewport(ImVec2(view_min_x, view_min_y), ImVec2(view_max_x, view_max_y),
                               at.x >= view_min_x && at.y >= view_min_y && at.x < view_max_x && at.y < view_max_y && over_viewport() &&
                                   !m_dragging && !m_state.mouse_tool_active() && !ImGui::IsMouseDown(ImGuiMouseButton_Right));
    }

    // A click in the viewport (pressed and let go there, not moved, not on the handles) picks what is under it.
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const bool in_view = mouse.x >= view_min_x && mouse.y >= view_min_y && mouse.x < view_max_x && mouse.y < view_max_y && over_viewport();
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !living) {
        m_pressed_in_view = in_view && !m_state.mouse_tool_active();
        m_pressed_on_handles = ImGuizmo::IsOver() || ImGuizmo::IsUsing();
        m_press_x = mouse.x;
        m_press_y = mouse.y;
    }
    if (living) {
        m_pressed_in_view = false; // (the press was a square's)
    } else if (building) {
        draw_build(in_view);
    } else if (blocking && m_model_mode) {
        draw_model(in_view);
    } else if (blocking) {
        draw_blockout(in_view);
    } else if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && m_pressed_in_view && !m_pressed_on_handles) {
        const float moved = std::abs(mouse.x - m_press_x) + std::abs(mouse.y - m_press_y);
        if (in_view && moved < 4.0f) {
            // (A marker under the pointer first, unless something stands well before it.)
            const ai::CommandResult hit = m_commands.execute("pick_entity", {{"x", mouse.x}, {"y", mouse.y}, {"select", false}}, {});
            const double entity = hit.ok && hit.value.value("hit", false) ? hit.value.value("distance", 0.0) : 1e12;
            if (!m_placed.pick_marker(entity + 0.75) && !m_placed.pick_surface(mouse, entity)) {
                // (A double click on a living building picks the one piece; a click, the whole.)
                if (io.MouseClickedLastCount[0] == 2) {
                    (void)living_double_click(mouse);
                } else {
                    run("pick_entity", {{"x", mouse.x}, {"y", mouse.y}});
                    if (m_state.building_part != 0 && m_state.building_part == m_state.selected) run("pick_building_part", {{"alone", false}});
                }
            }
        }
        m_pressed_in_view = false;
    }
    draw_drop(view_min_x, view_min_y, view_max_x, view_max_y);
}

void ViewportTools::draw_drop(float view_min_x, float view_min_y, float view_max_x, float view_max_y) {
    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
    if (payload == nullptr || !payload->IsDataType(k_asset_payload) || payload->DataSize != static_cast<int>(sizeof(AssetPayload)) ||
        m_state.assets == nullptr) {
        m_drop.valid = false;
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    // Over the viewport, not a panel (the dragged item stays active: a panel under it is still hovered).
    const bool over = mouse.x >= view_min_x && mouse.y >= view_min_y && mouse.x < view_max_x && mouse.y < view_max_y &&
                      !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                      !any_popup();
    if (!over) return;
    AssetPayload asset{};
    std::memcpy(&asset, payload->Data, sizeof asset);
    asset.path[sizeof asset.path - 1] = '\0';
    asset.type[sizeof asset.type - 1] = '\0';
    const AssetType* type = m_state.assets->types().find(asset.type);
    if (type == nullptr) return;

    // Where it lands: the pick and the ground march only when something they read moved, and always again on
    // the frame it is let go (a body the simulation moves, a mesh streamed in).
    const float width = io.DisplaySize.x;
    const float height = io.DisplaySize.y;
    const bool letting_go = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    const EditorCamera& camera = m_state.camera;
    DropLook key;
    key.x = mouse.x;
    key.y = mouse.y;
    key.width = width;
    key.height = height;
    key.camera = camera.position;
    key.yaw = camera.yaw_degrees;
    key.pitch = camera.pitch_degrees;
    key.fov = camera.vertical_fov_degrees;
    key.changes = m_commands.changes();
    key.scene = m_state.scene_generation;
    key.meshes = m_state.meshes != nullptr ? m_state.meshes->version() : 0;
    key.path = asset.path;
    const ViewportTool& tool = m_state.tool;
    key.grid = tool.snap != io.KeyCtrl ? static_cast<double>(tool.snap_position) : 0.0; // (Ctrl held: the other way, as dragging)
    if (letting_go || !m_drop.valid || !m_drop.same_place(key)) {
        const Ray ray{camera.position, camera_ray(camera, mouse.x, mouse.y, width, height)};
        key.use = plan_asset_drop(m_state.scene, m_state.meshes, *type, key.path, ray, &key.where, key.grid);
        key.valid = true;
        m_drop = std::move(key);
    }
    const bool can = !m_drop.use.command.empty();
    if (!can) ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);

    // The ring where it lands (flat, half a metre round, or wider far off so it stays in sight), and what letting
    // go does: green, amber (in the air), red (not here). Lines and text as big as the UI.
    const float ui = ImGui::GetFontSize() / 13.0f;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const ImU32 colour = !can ? IM_COL32(235, 110, 90, 235) : m_drop.use.caution ? IM_COL32(240, 190, 80, 235) : IM_COL32(110, 220, 140, 235);
    const DVec3& at = m_drop.where.point;
    if (m_drop.grid > 0.0 && tool.show_grid) draw_grid(at, m_drop.grid);
    const DVec3 rel = at - camera.position;
    const double distance = std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z);
    const double pixels_per_metre =
        height / (2.0 * std::tan(static_cast<double>(camera.vertical_fov_degrees) * 0.5 * 3.14159265358979 / 180.0) * std::max(distance, 0.01));
    const double radius = std::max(0.5, 12.0 * static_cast<double>(ui) / pixels_per_metre);
    constexpr int k_ring = 32;
    ImVec2 ring[k_ring];
    int points = 0;
    for (int i = 0; i < k_ring; ++i) {
        const double a = 6.283185307179586 * i / k_ring;
        const DVec3 p{at.x + radius * std::cos(a), at.y, at.z + radius * std::sin(a)};
        const std::optional<WindowPoint> w = project_to_window(camera, p, width, height);
        if (!w) {
            points = 0;
            break;
        }
        ring[points++] = ImVec2(w->x, w->y);
    }
    if (points == k_ring) draw->AddPolyline(ring, points, colour, ImDrawFlags_Closed, 2.0f * ui);
    if (const std::optional<WindowPoint> c = project_to_window(camera, at, width, height)) {
        draw->AddCircleFilled(ImVec2(c->x, c->y), 3.0f * ui, colour);
    }
    // Beside the pointer, kept inside the viewport.
    const char* text = m_drop.use.label.c_str();
    const ImVec2 size = ImGui::CalcTextSize(text);
    const float pad = ImGui::GetStyle().FramePadding.x;
    ImVec2 label(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - size.y - ImGui::GetFontSize() * 0.6f);
    label.x = std::max(view_min_x + pad, std::min(label.x, view_max_x - size.x - pad));
    label.y = std::max(view_min_y + pad, std::min(label.y, view_max_y - size.y - pad));
    draw->AddRectFilled(ImVec2(label.x - pad, label.y - pad * 0.5f), ImVec2(label.x + size.x + pad, label.y + size.y + pad * 0.5f),
                        IM_COL32(20, 20, 24, 220), ImGui::GetStyle().FrameRounding);
    draw->AddText(label, colour, text);

    // Let go: its kind's command (one undo step), and what it made is picked.
    if (!letting_go || !can) return;
    const ai::CommandResult result = m_commands.execute(m_drop.use.command, m_drop.use.args, {});
    if (!result.ok) {
        log_warning("editor", m_drop.use.command + ": " + result.error);
    } else if (result.value.is_object() && result.value.contains("id")) {
        run("select_entity", {{"id", result.value["id"]}});
    }
    m_drop.valid = false;
}

void ViewportTools::draw_build(bool in_view) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const ViewportTool& tool = m_state.tool;
    const bool building_mode = tool.build_mode == ViewportTool::BuildMode::building;
    const float ui = ImGui::GetFontSize() / 13.0f;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const auto say = [&](const std::string& text, ImU32 colour) {
        if (m_living_over) return; // (a living building's square says what it does)
        const ImVec2 at(mouse.x + ImGui::GetFontSize() * 1.2f, mouse.y - ImGui::GetFontSize() * 1.6f);
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        const float pad = ImGui::GetStyle().FramePadding.x;
        draw->AddRectFilled(ImVec2(at.x - pad, at.y - pad * 0.5f), ImVec2(at.x + size.x + pad, at.y + size.y + pad * 0.5f),
                            IM_COL32(20, 20, 24, 220), ImGui::GetStyle().FrameRounding);
        draw->AddText(at, colour, text.c_str());
    };
    const std::vector<world::BuildingSet>& sets = m_state.scene.building_sets;
    auto set = std::find_if(sets.begin(), sets.end(), [&](const world::BuildingSet& b) { return b.name == tool.build_set; });
    if (set == sets.end() && !sets.empty()) {
        // (Its set gone or none chosen yet: the first there is.)
        run("set_viewport_tool", {{"build_set", sets.front().name}});
        set = sets.begin();
    }
    if (set == sets.end()) {
        m_build_points.clear();
        if (in_view) say("No building set: the arrow beside Build makes a grey-box set", IM_COL32(240, 190, 80, 235));
        return;
    }
    // Another tool has the mouse (a brush, the path pen): Build waits.
    if (m_state.mouse_tool_active()) return;
    // Keys only with the pointer over the viewport and nothing typed or open (Esc closing a popup is not Esc here).
    const bool keys = in_view && !io.WantTextInput && !ImGui::IsAnyItemActive();
    if (keys && !m_escape_taken && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        // (With no points down: the last that waits for its files is not built.)
        if (m_build_points.empty()) (void)drop_waiting_build(m_state);
        m_build_points.clear();
        m_build_refused.clear();
    }
    if (keys && ImGui::IsKeyPressed(ImGuiKey_Backspace) && !m_build_points.empty()) m_build_points.pop_back();
    const double step = static_cast<double>(set->width);
    const float width = io.DisplaySize.x;
    const float height = io.DisplaySize.y;
    const EditorCamera& camera = m_state.camera;

    // The ground under the pointer, once points are down the level of the first (so a point stays under the
    // pointer on a slope), found again only when the pointer, the view or the scene moved.
    BuildLook key;
    key.x = mouse.x;
    key.y = mouse.y;
    key.width = width;
    key.height = height;
    key.camera = camera.position;
    key.yaw = camera.yaw_degrees;
    key.pitch = camera.pitch_degrees;
    key.changes = m_commands.changes();
    key.level = m_build_points.empty() ? std::nan("") : m_build_points.front().y;
    if (!m_build_look.valid || !m_build_look.same(key)) {
        const Vec3 dir = camera_ray(camera, mouse.x, mouse.y, width, height);
        const Ray ray{camera.position, dir};
        key.ground = drop_point(m_state.scene, m_state.meshes, ray).point;
        if (!m_build_points.empty() && std::abs(dir.y) > 1e-6f) {
            const double t = (key.level - camera.position.y) / static_cast<double>(dir.y);
            if (t > 0.0) key.ground = camera.position + DVec3{dir.x, dir.y, dir.z} * t;
        }
        key.valid = true;
        m_build_look = key;
    }
    bool closing = false;
    const DVec3 at = build_point(m_build_look.ground, step, io.KeyCtrl, m_build_points, true, &closing, io.KeyShift);
    if (in_view && tool.show_grid) draw_grid(at, step);

    // What it would build (planned again only when a point or the pointer's point changed): the count and
    // the walls cut to fit, said beside the pointer.
    if (!(m_build_plan.at == at) || m_build_plan.points != m_build_points.size() || m_build_plan.room != building_mode ||
        m_build_plan.set != set->name || m_build_plan.width != set->width || m_build_plan.storeys != tool.build_storeys ||
        m_build_plan.roof != tool.build_roof || m_build_plan.pitch != tool.build_pitch || m_build_plan.overhang != tool.build_overhang || m_build_plan.roof_edges != tool.build_roof_edges || m_build_plan.roof_shape != tool.build_roof_shape ||
        m_build_plan.windows != tool.build_windows || m_build_plan.door != tool.build_door || m_build_plan.stairs != tool.build_stairs ||
        m_build_plan.changes != m_commands.changes()) {
        m_build_plan = {at, m_build_points.size(), building_mode, set->name, set->width, 0, 0, 0.0, tool.build_storeys, tool.build_roof,
                        tool.build_pitch, {}, tool.build_roof_shape, tool.build_windows, tool.build_door, tool.build_stairs,
                        m_commands.changes(), tool.build_overhang, tool.build_roof_edges};
        std::vector<DVec3> next = m_build_points;
        if (!closing) next.push_back(at);
        const bool closed = building_mode || closing;
        for (usize i = 0; i + 1 < next.size() + (closed && next.size() > 2 ? 1 : 0); ++i) {
            const DVec3 d = next[(i + 1) % next.size()] - next[i];
            m_build_plan.length += std::sqrt(d.x * d.x + d.z * d.z);
        }
        m_build_plan.problem.clear();
        if (m_build_plan.length / step >= 20000.0) {
            m_build_plan.problem = "too long: more than 20,000 pieces";
        } else if (building_mode && next.size() >= 3) {
            // (As build_building plans it: the stairwell, windows and door too.)
            const RoofKind shape = tool.build_roof_shape == "flat" ? RoofKind::flat : tool.build_roof_shape == "gable" ? RoofKind::gable : tool.build_roof_shape == "hip" ? RoofKind::hip : RoofKind::automatic;
            // (Its edges' pieces as far as their files are in memory: none is read while pointing.)
            const std::vector<RoofEdgePiece> edges = tool.build_roof && tool.build_roof_edges ? roof_edge_pieces(m_state, *set, false) : std::vector<RoofEdgePiece>{};
            const std::vector<RoofEdgePiece> slopes = edges.empty() || tool.build_roof_shape == "hip" ? std::vector<RoofEdgePiece>{} : roof_edge_pieces(m_state, *set, false, nullptr, RoofEdgeOn::slopes);
            const BuildingPlan whole = plan_building(*set, next, tool.build_storeys, true, tool.build_roof ? shape : RoofKind::none,
                                                     tool.build_pitch, 20000, 0.0, tool.build_windows, tool.build_door, tool.build_stairs, false, 0.0,
                                                     static_cast<double>(tool.build_overhang), edges, slopes);
            m_build_plan.pieces = whole.places.size();
            m_build_plan.cut = whole.cut;
            m_build_plan.problem = whole.problem;
        } else {
            usize cut = 0;
            m_build_plan.pieces = plan_walls(*set, next, closed, true, &cut).size();
            m_build_plan.cut = cut;
        }
    }

    // What is drawn so far and the next side to the pointer, a mark every module (none where they would
    // crowd closer than 6 pixels; at most 2,048 a frame).
    const ImU32 line = IM_COL32(110, 220, 140, 235);
    const ImU32 warn = IM_COL32(240, 190, 80, 235);
    usize marks = 0;
    const auto side = [&](const DVec3& from, const DVec3& to) {
        const auto a = project_to_window(camera, from, width, height);
        const auto b = project_to_window(camera, to, width, height);
        if (a && b) draw->AddLine(ImVec2(a->x, a->y), ImVec2(b->x, b->y), line, 3.0f * ui);
        const DVec3 d = to - from;
        const double length = std::sqrt(d.x * d.x + d.z * d.z);
        if (!(a && b) || length < step) return;
        const double pixels = std::hypot(static_cast<double>(b->x - a->x), static_cast<double>(b->y - a->y)) * step / length;
        if (pixels < 6.0 * static_cast<double>(ui)) return;
        for (double m = step; m < length - 1e-6 && marks < 2048; m += step, ++marks) {
            if (const auto p = project_to_window(camera, from + d * (m / length), width, height)) {
                draw->AddCircleFilled(ImVec2(p->x, p->y), 2.5f * ui, line);
            }
        }
    };
    for (usize i = 0; i + 1 < m_build_points.size(); ++i) side(m_build_points[i], m_build_points[i + 1]);
    if (in_view && !m_build_points.empty()) side(m_build_points.back(), at);
    if (in_view && building_mode && m_build_points.size() >= 2 && !closing) side(at, m_build_points.front());
    for (const DVec3& p : m_build_points) {
        if (const auto w = project_to_window(camera, p, width, height)) draw->AddCircleFilled(ImVec2(w->x, w->y), 4.5f * ui, line);
    }
    if (in_view) {
        if (const auto w = project_to_window(camera, at, width, height)) draw->AddCircle(ImVec2(w->x, w->y), 6.0f * ui, line, 0, 2.0f * ui);
        char text[200];
        const bool full = m_build_points.size() >= k_max_build_points;
        std::snprintf(text, sizeof text, "%s: %.1f m, %zu pieces%s%s", set->name.c_str(), m_build_plan.length, m_build_plan.pieces,
                      m_build_plan.cut > 0 ? (", " + std::to_string(m_build_plan.cut) + " cut to fit").c_str() : "",
                      full ? " (1,024 points: Enter builds)"
                      : closing ? (building_mode ? " (click: build it)" : " (click: close the walls)")
                      : m_build_points.empty() ? " (Shift: 45 degree steps, Ctrl: off the grid)" : " (Enter builds)");
        if (!m_build_refused.empty()) say(m_build_refused, warn);
        else if (!m_build_plan.problem.empty()) say(set->name + ": " + m_build_plan.problem, warn);
        else say(text, m_build_plan.cut > 0 || full ? warn : line);
    }

    // A click (not a drag) adds a point; the first point clicked again closes the walls or builds the room;
    // Enter or a double click builds. (ImGui says a double click on the press only.)
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        m_build_refused.clear();
        m_pressed_in_view = in_view;
        m_press_x = mouse.x;
        m_press_y = mouse.y;
        m_build_double = in_view && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    }
    bool finish = keys && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter));
    bool closed = false;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && m_pressed_in_view) {
        m_pressed_in_view = false;
        const float moved = std::abs(mouse.x - m_press_x) + std::abs(mouse.y - m_press_y);
        if (in_view && moved < 4.0f) {
            if (closing) {
                finish = true;
                closed = true;
            } else if ((m_build_points.empty() || !(m_build_points.back() == at)) && m_build_points.size() < k_max_build_points) {
                m_build_points.push_back(at);
            }
            if (m_build_double) finish = true;
        }
        m_build_double = false;
    }
    const usize needed = building_mode ? 3 : 2;
    if (!finish || m_build_points.size() < needed) return;
    ai::Json points = ai::Json::array();
    for (const DVec3& p : m_build_points) points.push_back({p.x, p.y, p.z});
    const char* command = !building_mode ? "build_walls" : tool.build_living ? "add_building" : "build_building";
    ai::Json args{{"set", set->name}, {"points", std::move(points)}};
    if (!building_mode) args["closed"] = closed;
    if (building_mode) {
        args["storeys"] = tool.build_storeys;
        args["roof"] = tool.build_roof ? tool.build_roof_shape : std::string("none");
        args["pitch"] = tool.build_pitch;
        args["overhang"] = tool.build_overhang;
        args["roof_edges"] = tool.build_roof_edges;
        args["windows"] = tool.build_windows;
        args["door"] = tool.build_door;
        args["stairs"] = tool.build_stairs;
    }
    // (Its files not read yet: it stands once they are. Refused, now or then: the points are there to fix and
    // try again, unless others are down by then.)
    std::vector<DVec3> drawn = std::exchange(m_build_points, {});
    (void)build_when_ready(m_commands, m_state, command, std::move(args), [this, drawn = std::move(drawn), command, building_mode](const ai::CommandResult& result) {
        if (result.ok || m_state.building_loads == nullptr || m_state.building_loads->dropping) return;
        log_warning("editor", std::string(command) + ": " + result.error);
        if (m_state.tool.kind != ViewportTool::Kind::build || (m_state.tool.build_mode == ViewportTool::BuildMode::building) != building_mode) return;
        m_build_refused = result.error;
        if (m_build_points.empty()) m_build_points = drawn;
    });
}

// What was built before its set's files were read: its outline until it stands.
void ViewportTools::draw_waiting() {
    if (m_state.building_loads == nullptr || m_state.building_loads->asks.empty()) return;
    const ImGuiIO& io = ImGui::GetIO();
    // (With the Build tool in hand Esc takes its points first: draw_build.)
    if (m_state.tool.kind != ViewportTool::Kind::build && m_state.tool.kind != ViewportTool::Kind::blockout && !m_escape_taken && m_living_do == LivingDo::nothing && !io.WantTextInput && over_viewport() && !m_state.mouse_tool_active() && ImGui::IsKeyPressed(ImGuiKey_Escape)) (void)drop_waiting_build(m_state);
    ImDrawList* const draw = ImGui::GetBackgroundDrawList();
    const float ui = ImGui::GetFontSize() / 13.0f;
    const float width = io.DisplaySize.x;
    const float height = io.DisplaySize.y;
    const EditorCamera& camera = m_state.camera;
    const ImU32 later = IM_COL32(110, 170, 240, 200);
    for (const BuildingLoads::Ask& ask : m_state.building_loads->asks) {
        if (!ask.args.contains("points")) continue;
        const ai::Json& points = ask.args["points"];
        const usize sides = points.size() - (ask.command == "build_walls" && !ask.args.value("closed", false) ? 1 : 0);
        std::optional<ImVec2> first;
        for (usize i = 0; i < sides; ++i) {
            const auto corner = [&](usize k) {
                const ai::Json& p = points[k % points.size()];
                return project_to_window(camera, DVec3{p[0].get<double>(), p[1].get<double>(), p[2].get<double>()}, width, height);
            };
            const auto a = corner(i), b = corner(i + 1);
            if (a && !first) first = ImVec2(a->x, a->y);
            if (a && b) draw->AddLine(ImVec2(a->x, a->y), ImVec2(b->x, b->y), later, 2.0f * ui);
        }
        if (first) draw->AddText(ImVec2(first->x + 6.0f * ui, first->y), later, "Loading its pieces (Esc: don't build it)");
    }
}

void ViewportTools::keys() {
    // Not while typing in a field, and not while flying (WASD, Q and E move the camera with the right button held).
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || ImGui::IsMouseDown(ImGuiMouseButton_Right) || any_popup()) return;
    // (Not mid-drag: the handles must see the drag end, or they keep the mouse.)
    if (m_dragging || ImGuizmo::IsUsing() || m_living_do != LivingDo::nothing) return;
    if (m_model_mode && m_state.tool.kind == ViewportTool::Kind::blockout) {
        // (Modeling has keys of its own: W, E, R, 1 to 3 and the edits.)
        model_keys();
        return;
    }
    if (viewport_key(ImGuiKey_Q)) run("set_viewport_tool", {{"tool", "pick"}});
    if (viewport_key(ImGuiKey_W)) run("set_viewport_tool", {{"tool", "position"}});
    if (viewport_key(ImGuiKey_E)) run("set_viewport_tool", {{"tool", "rotation"}});
    if (viewport_key(ImGuiKey_R)) run("set_viewport_tool", {{"tool", "scale"}});
    if (viewport_key(ImGuiKey_B)) run("set_viewport_tool", {{"tool", "build"}});
    if (viewport_key(ImGuiKey_G)) run("set_viewport_tool", {{"tool", "blockout"}});
    if (m_state.tool.kind == ViewportTool::Kind::blockout) blockout_keys();
    if (viewport_key(ImGuiKey_F)) do_to_picked(Do::look_at);
    if (viewport_key(ImGuiKey_Delete)) {
        do_to_picked(Do::remove);
    } else if (viewport_key(ImGuiMod_Ctrl | ImGuiKey_D)) {
        do_to_picked(Do::copy);
    } else if (viewport_key(ImGuiKey_V)) {
        if (!picked_placed(m_state) && living_do(LivingKey::vary)) return;
        // A building set's piece: the set's next piece of its role in its place (the command says why not).
        const world::Entity* e = movable_selection(m_state);
        if (e != nullptr && e->shape == world::Shape::kit && !m_state.scene.building_sets.empty()) {
            const ai::CommandResult result = build_when_ready(m_commands, m_state, "swap_building_pieces", {{"ids", {e->id}}});
            if (!result.ok) log_warning("editor", "swap_building_pieces: " + result.error);
        }
    }
}

bool ViewportTools::can_do() const {
    if (m_dragging || m_placed.dragging() || m_living_do != LivingDo::nothing) return false;
    return picked_placed(m_state).has_value() || movable_selection(m_state) != nullptr;
}

void ViewportTools::do_to_picked(Do what) {
    if (!can_do()) return;
    if (picked_placed(m_state)) {
        switch (what) {
        case Do::look_at: m_placed.frame_picked(); break;
        case Do::copy: m_placed.copy_picked(); break;
        case Do::remove: m_placed.delete_picked(); break;
        }
        return;
    }
    if (what != Do::look_at && living_do(what == Do::copy ? LivingKey::copy : LivingKey::remove)) return;
    const world::EntityId id = movable_selection(m_state)->id;
    switch (what) {
    case Do::look_at: run("focus_entity", {{"id", id}}); break;
    case Do::copy: run("duplicate_entities", {{"ids", {id}}, {"offset", {1.0, 0.0, 0.0}}}); break;
    case Do::remove: run("delete_entities", {{"ids", {id}}}); break;
    }
}

void ViewportTools::draw_links() {
    const ImGuiIO& io = ImGui::GetIO();
    // Over the scene, under the panels; the whole window, as the scene is drawn.
    nav_link_lines(m_state.scene, m_state.camera, io.DisplaySize.x, io.DisplaySize.y, m_state.nav_view, m_link_lines,
                   m_link_labels, m_link_scratch);
    if (m_link_lines.empty()) return;
    ImDrawList* list = ImGui::GetBackgroundDrawList();
    for (const NavLinkLine& l : m_link_lines) list->AddLine({l.x0, l.y0}, {l.x1, l.y1}, l.colour, 2.0f);
    for (const NavLinkLabel& l : m_link_labels) {
        if (l.link >= m_state.scene.nav_links.size()) continue;
        const std::string& name = m_state.scene.nav_links[l.link].name;
        list->AddText({l.x + 7.0f, l.y - 7.0f}, 0xC0000000u, name.c_str(), name.c_str() + name.size()); // (a shadow: read over sky and grass)
        list->AddText({l.x + 6.0f, l.y - 8.0f}, l.colour | 0xFF000000u, name.c_str(), name.c_str() + name.size());
    }
}

void ViewportTools::draw_handles() {
    const world::Entity* e = movable_selection(m_state);
    const ViewportTool& tool = m_state.tool;
    if (e == nullptr || m_state.mouse_tool_active() || tool.kind == ViewportTool::Kind::pick) {
        m_dragging = false;
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const float width = io.DisplaySize.x;
    const float height = io.DisplaySize.y;
    if (width <= 0.0f || height <= 0.0f) return;
    // Over the scene, under the panels; the whole window, as the scene is drawn.
    ImGuizmo::SetDrawlist(ImGui::GetBackgroundDrawList());
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetRect(0.0f, 0.0f, width, height);
    // Taken only where the pointer is over the viewport, not a panel, and not
    // while flying (the camera then moves under a drag), unless a drag goes on.
    ImGuizmo::Enable(ImGuizmo::IsUsing() || (over_viewport() && !ImGui::IsMouseDown(ImGuiMouseButton_Right)));

    const Mat4 view = handle_view(m_state.camera);
    const Mat4 projection = handle_projection(m_state.camera, width / height);
    using Kind = ViewportTool::Kind;
    const ImGuizmo::OPERATION operation = tool.kind == Kind::position   ? ImGuizmo::TRANSLATE
                                          : tool.kind == Kind::rotation ? ImGuizmo::ROTATE
                                                                    : ImGuizmo::SCALE;
    // Size handles are always the entity's own axes.
    const ImGuizmo::MODE mode = tool.local || tool.kind == Kind::scale ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
    const bool snapping = tool.snap != io.KeyCtrl; // Ctrl turns snapping the other way for the drag
    const float step = tool.kind == Kind::position ? tool.snap_position : tool.kind == Kind::rotation ? tool.snap_rotation : tool.snap_scale;
    const float snap[3] = {step, step, step};
    // Moving along the world's axes lands on the world grid (and flush with pieces near it), put there below:
    // the handles' own steps count from where the drag began, which keeps a piece that began off the grid off it.
    const bool on_grid = snapping && tool.kind == Kind::position && mode == ImGuizmo::WORLD;
    const bool raw = on_grid && m_dragging && m_raw_drag == m_drag;
    Mat4 model = raw ? m_raw : handle_matrix(e->transform, m_state.camera.position);
    if (!m_dragging) m_drag_from = e->transform.position;
    if (on_grid && tool.show_grid) {
        // The grid on the level of the thing's bottom (its box moved with it while dragged).
        std::optional<WorldBox> box;
        if (m_dragging && m_raw_drag == m_drag) {
            box = m_box_from ? std::optional<WorldBox>(moved(*m_box_from, e->transform.position - m_drag_from)) : std::nullopt;
        } else {
            const u64 changes = m_commands.changes();
            const u64 meshes = m_state.meshes != nullptr ? m_state.meshes->version() : 0;
            GridLook& g = m_grid_look;
            if (!g.valid || g.id != e->id || !(g.transform == e->transform) || g.changes != changes || g.meshes != meshes) {
                g = {e->id, e->transform, changes, meshes, entity_box(m_state.scene, m_state.meshes, *e), true};
            }
            box = g.box;
        }
        draw_grid(box ? DVec3{e->transform.position.x, box->lo.y, e->transform.position.z} : e->transform.position,
                  grid_step(tool.snap_position));
    }
    const bool changed =
        ImGuizmo::Manipulate(view.m, projection.m, operation, mode, model.m, nullptr, snapping && !on_grid ? snap : nullptr);

    const bool using_now = ImGuizmo::IsUsing();
    if (using_now && !m_dragging) { // a new drag: a new undo step
        ++m_drag;
        if (on_grid) m_box_from = entity_box(m_state.scene, m_state.meshes, *e);
    }
    m_dragging = using_now;
    if (on_grid && using_now) {
        if (m_raw_drag != m_drag) { // (snapping turned on mid-drag: from here)
            m_box_from = entity_box(m_state.scene, m_state.meshes, *e);
            m_drag_from = e->transform.position;
        }
        m_raw = model;
        m_raw_drag = m_drag;
    } else if (!on_grid) {
        m_raw_drag = 0; // (Ctrl let go mid-drag: what was kept is stale)
    }
    if (!changed) return;
    world::Transform t = transform_from_handle(model, m_state.camera.position);
    ai::Json args = {{"id", e->id}};
    if (tool.kind == Kind::position) {
        if (on_grid) {
            // The axes this drag moves (an arrow moves one, a square two): the others stay where they were.
            const std::array<bool, 3> axes = moved_axes(m_drag_from, t.position);
            const SnapNeighbours* near = nullptr;
            if (tool.snap_pieces && m_box_from) {
                const WorldBox there = moved(*m_box_from, t.position - m_drag_from);
                if (m_neighbours_drag != m_drag || !m_neighbours.covers(there)) {
                    const world::EntityId skip[1] = {e->id};
                    m_neighbours = snap_neighbours(m_state.scene, m_state.meshes, there, k_snap_gather_radius, skip);
                    m_neighbours_drag = m_drag;
                }
                near = &m_neighbours;
            }
            t.position = snapped_position(tool, m_box_from, m_drag_from, t.position, axes, near);
        }
        args["position"] = ai::Json::array({t.position.x, t.position.y, t.position.z});
    } else if (tool.kind == Kind::rotation) {
        // An upright thing turned about the world's up axis lands on whole steps, not steps from where it began.
        if (snapping && mode == ImGuizmo::WORLD) t.rotation = snapped_yaw(t.rotation, tool.snap_rotation);
        const EulerDegrees r = euler_from_quat(t.rotation);
        args["rotation"] = {{"pitch", r.pitch}, {"yaw", r.yaw}, {"roll", r.roll}};
    } else {
        args["scale"] = ai::Json::array({t.scale.x, t.scale.y, t.scale.z});
    }
    run("set_entity", args, k_drag_groups | m_drag);
}

void ViewportTools::draw_grid(const DVec3& centre, double step) const {
    if (!(step > 0.0)) return;
    const ImGuiIO& io = ImGui::GetIO();
    const float width = io.DisplaySize.x;
    const float height = io.DisplaySize.y;
    if (width <= 0.0f || height <= 0.0f) return;
    const EditorCamera& camera = m_state.camera;
    const render::View view = to_view(camera);
    const Quat back = conjugate(view.orientation);
    const float t = std::tan(view.vertical_fov_degrees * 0.5f * 3.14159265358979f / 180.0f);
    // Lines k_cells each way from the grid point nearest the centre; every 4th brighter. Too fine to see from here
    // (a cell under 6 points across): drawn 4 times coarser, and again, so the lines still show where the steps go.
    constexpr int k_cells = 16;
    constexpr int k_points = 2 * k_cells + 1;
    const DVec3 rel = centre - camera.position;
    const double distance = std::max(std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z), 0.01);
    const double pixels_per_metre = static_cast<double>(height) / (2.0 * static_cast<double>(t) * distance);
    double shown = step;
    while (shown * pixels_per_metre < 6.0 && shown < 1e5) shown *= 4.0;
    const double ox = to_step(centre.x, shown);
    const double oz = to_step(centre.z, shown);
    const double y = centre.y + 0.002; // (just over a floor at that height, so it is not hidden in it)
    const double extent = shown * k_cells;
    // Each grid point once, in the view's own space (camera-relative floats, rule 3).
    std::array<Vec3, static_cast<usize>(k_points * k_points)> at{};
    for (int i = 0; i < k_points; ++i) {
        for (int j = 0; j < k_points; ++j) {
            const DVec3 p{ox + (i - k_cells) * shown, y, oz + (j - k_cells) * shown};
            at[static_cast<usize>(i * k_points + j)] = rotate(back, to_camera_relative(p, camera.position));
        }
    }
    constexpr float k_near = 0.05f; // metres before the camera: a segment reaching behind is cut there
    const auto window = [&](const Vec3& v) {
        return ImVec2((v.x / -v.z / (t * (width / height)) + 1.0f) * 0.5f * width, (1.0f - v.y / -v.z / t) * 0.5f * height);
    };
    const float ui = ImGui::GetFontSize() / 13.0f;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const auto line = [&](int ai, int aj, int bi, int bj, bool major) {
        const double mi = (ai + bi) * 0.5 - k_cells;
        const double mj = (aj + bj) * 0.5 - k_cells;
        const double fade = 1.0 - std::sqrt(mi * mi + mj * mj) * shown / extent;
        if (fade <= 0.0) return;
        Vec3 a = at[static_cast<usize>(ai * k_points + aj)];
        Vec3 b = at[static_cast<usize>(bi * k_points + bj)];
        if (a.z > -k_near && b.z > -k_near) return;
        if (a.z > -k_near) a = a + (b - a) * ((-k_near - a.z) / (b.z - a.z));
        if (b.z > -k_near) b = b + (a - b) * ((-k_near - b.z) / (a.z - b.z));
        const int alpha = static_cast<int>((major ? 150.0 : 80.0) * fade);
        draw->AddLine(window(a), window(b), IM_COL32(200, 215, 230, alpha), (major ? 1.5f : 1.0f) * ui);
    };
    const long long first_x = std::llround(ox / shown) - k_cells;
    const long long first_z = std::llround(oz / shown) - k_cells;
    for (int i = 0; i < k_points; ++i) {
        // (Every 4th line of the world's grid, wherever the centre is.)
        const bool major_x = (first_x + i) % 4 == 0;
        const bool major_z = (first_z + i) % 4 == 0;
        for (int j = 0; j + 1 < k_points; ++j) {
            line(i, j, i, j + 1, major_x); // along z, at x line i
            line(j, i, j + 1, i, major_z); // along x, at z line i
        }
    }
}

} // namespace giant::editor
