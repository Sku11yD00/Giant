#include "timeline_panel.h"

#include "../cutscene_state.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace giant::editor {

namespace {

constexpr double k_step_seconds = 1.0 / 30.0; // Step: a frame at 30 a second
constexpr float k_drag_pixels = 3.0f;          // a marker moves once dragged this far
const char* const k_ends[] = {"stop", "hold", "loop"};

ImU32 marker_colour(TimelineRowKind kind) {
    switch (kind) {
    case TimelineRowKind::camera: return IM_COL32(240, 200, 90, 255);
    case TimelineRowKind::track: return IM_COL32(120, 180, 255, 255);
    case TimelineRowKind::clips: return IM_COL32(120, 220, 140, 255);
    case TimelineRowKind::sounds: return IM_COL32(240, 140, 90, 255);
    }
    return IM_COL32_WHITE;
}

// A key is a diamond, a clip a square, a sound a circle.
void draw_marker(ImDrawList* dl, TimelineRowKind kind, ImVec2 at, float r, ImU32 colour, bool picked) {
    switch (kind) {
    case TimelineRowKind::camera:
    case TimelineRowKind::track:
        dl->AddQuadFilled({at.x, at.y - r}, {at.x + r, at.y}, {at.x, at.y + r}, {at.x - r, at.y}, colour);
        if (picked) dl->AddQuad({at.x, at.y - r - 2}, {at.x + r + 2, at.y}, {at.x, at.y + r + 2}, {at.x - r - 2, at.y}, IM_COL32_WHITE, 2.0f);
        break;
    case TimelineRowKind::clips:
        dl->AddRectFilled({at.x - r * 0.8f, at.y - r * 0.8f}, {at.x + r * 0.8f, at.y + r * 0.8f}, colour);
        if (picked) dl->AddRect({at.x - r - 1, at.y - r - 1}, {at.x + r + 1, at.y + r + 1}, IM_COL32_WHITE, 0.0f, 0, 2.0f);
        break;
    case TimelineRowKind::sounds:
        dl->AddCircleFilled(at, r * 0.85f, colour, 12);
        if (picked) dl->AddCircle(at, r + 1.5f, IM_COL32_WHITE, 12, 2.0f);
        break;
    }
}

} // namespace

TimelinePanel::TimelinePanel(ai::CommandRegistry& commands, EditorState& state)
    : m_commands(commands), m_state(state), m_seen_generation(state.scene_generation) {
    // (Made here, not on first use: a row never draws more markers than the strip has pixel columns.)
    m_visible.reserve(4096);
    m_queued.reserve(8);
    m_rows.rows.reserve(3 + world::k_max_cutscene_tracks);
}

const world::Cutscene* TimelinePanel::shown() const {
    for (const world::Cutscene& c : m_state.scene.cutscenes) {
        if (c.name == m_state.timeline_view.cutscene) return &c;
    }
    return nullptr;
}

void TimelinePanel::run(const char* command, ai::Json args, Then then) {
    Queued q;
    q.command = command;
    q.args = std::move(args);
    q.then = then;
    m_queued.push_back(std::move(q));
}

void TimelinePanel::run_queued() {
    TimelineView& view = m_state.timeline_view;
    for (Queued& q : m_queued) {
        const ai::CommandResult r = m_commands.execute(q.command, q.args, {});
        if (!r.ok) {
            m_error = std::string(q.command) + ": " + r.error;
            if (q.then == Then::show_new) m_new_pending.clear();
            continue;
        }
        if (!m_error.empty()) m_error.clear();
        switch (q.then) {
        case Then::nothing: break;
        case Then::previewing: view.previewing = true; break;
        case Then::played: view.previewing = false; break;
        case Then::select: m_picked = q.select; break;
        case Then::show_new:
            view.cutscene = m_new_pending;
            view.playhead = 0.0;
            m_fit = true;
            m_new_name[0] = '\0';
            m_new_pending.clear();
            break;
        }
    }
    m_queued.clear();
}

void TimelinePanel::refresh_rows(const world::Cutscene& c) {
    const RowsKey key{m_state.scene_generation, m_state.scene.identity(), m_state.cutscene_edits};
    if (m_rows_for && *m_rows_for == key && m_rows_name == c.name) {
        if (m_labels_for != m_commands.changes()) {
            label_timeline_rows(m_rows, m_state.scene); // (an entity renamed or deleted, say)
            m_labels_for = m_commands.changes();
        }
        return;
    }
    const bool other = !m_rows_for || m_rows_for->generation != key.generation || m_rows_name != c.name;
    build_timeline_rows(c, m_state.scene, m_rows);
    m_rows_for = key;
    if (m_rows_name != c.name) m_rows_name = c.name;
    m_labels_for = m_commands.changes();
    m_drag.reset(); // (a drag's marker may have moved under it: let go)
    if (other) {
        m_fit = true;
        m_picked.reset();
        return;
    }
    // The marker picked found again (by its row and time): edited since, its place may have moved.
    if (m_picked) {
        Picked& p = *m_picked;
        const TimelineRow* row = nullptr;
        for (const TimelineRow& r : m_rows.rows) {
            if (r.kind == p.marker.kind && (r.kind != TimelineRowKind::track || r.entity == p.entity)) row = &r;
        }
        const auto near = [&](usize i) { return i < (row ? row->times.size() : 0) && std::fabs(row->times[i] - p.t) <= 1e-6; };
        if (row == nullptr) {
            m_picked.reset();
        } else {
            p.marker.track = row->track;
            if (!near(p.marker.index)) {
                const auto it = std::lower_bound(row->times.begin(), row->times.end(), p.t - 1e-6);
                p.marker.index = static_cast<u32>(it - row->times.begin());
                if (!near(p.marker.index)) m_picked.reset();
            }
        }
    }
}

void TimelinePanel::hidden() {
    m_scrubbing = false;
    m_drag.reset();
    m_panning = false;
}

void TimelinePanel::follow(bool panel_open) {
    const u64 before = m_seen_generation;
    (void)settle_timeline_preview(m_state, m_commands, panel_open, m_seen_generation);
    if (before != m_seen_generation) {
        m_picked.reset();
        m_drag.reset();
        m_scrubbing = false;
        m_rows_for.reset();
    }
    if (!panel_open) hidden();
}

void TimelinePanel::draw() {
    TimelineView& view = m_state.timeline_view;
    const world::Cutscene* c = shown();
    if (c == nullptr && !m_state.scene.cutscenes.empty()) {
        // (None shown, or the one shown is gone: the scene's first.)
        view.cutscene = m_state.scene.cutscenes.front().name;
        view.playhead = 0.0;
        m_fit = true;
        c = shown();
    }
    draw_picker();
    if (c == nullptr) {
        ImGui::TextDisabled("The scene has no cutscene: name one and press New (or ask Claude).");
        if (!m_error.empty()) ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", m_error.c_str());
        view.shown_from = view.shown_to = 0.0;
        run_queued();
        return;
    }
    refresh_rows(*c);
    view.playhead = std::clamp(view.playhead, 0.0, c->seconds);
    const CutsceneState* s = m_state.cutscenes;
    if (s != nullptr && s->playing() && s->cutscene().name == c->name && !m_scrubbing) view.playhead = s->time();
    draw_transport(*c);
    draw_edit_buttons(*c);
    if (!m_error.empty()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", m_error.c_str());
        ImGui::PopTextWrapPos();
    }
    draw_timeline(*c);
    // Delete takes the picked marker out (not while a text field has the keys).
    if (m_picked && !m_drag && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
        ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
        std::string why;
        if (std::optional<TimelineEdit> edit = remove_timeline_marker(*c, m_picked->marker, why)) {
            run(edit->command, std::move(edit->args));
            m_picked.reset();
        } else {
            m_error = why;
        }
    }
    view.shown_from = m_ruler.start;
    view.shown_to = m_ruler.end();
    run_queued(); // (after drawing: the cutscene drawn stays as it is while it is drawn)
}

void TimelinePanel::draw_picker() {
    TimelineView& view = m_state.timeline_view;
    const float font = ImGui::GetFontSize();
    ImGui::SetNextItemWidth(font * 12.0f);
    if (ImGui::BeginCombo("##cutscene", view.cutscene.empty() ? "(none)" : view.cutscene.c_str())) {
        for (const world::Cutscene& c : m_state.scene.cutscenes) {
            const bool is = c.name == view.cutscene;
            if (ImGui::Selectable(c.name.c_str(), is) && !is) {
                if (view.previewing && timeline_holds_preview(m_state)) run("stop_cutscene", ai::Json::object(), Then::played);
                view.cutscene = c.name;
                view.playhead = 0.0;
                m_fit = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(font * 8.0f);
    ImGui::InputTextWithHint("##new_name", "new name", m_new_name.data(), m_new_name.size());
    ImGui::SameLine();
    ImGui::BeginDisabled(m_new_name[0] == '\0');
    if (ImGui::Button("New")) {
        m_new_pending = m_new_name.data();
        run("set_cutscene", {{"name", m_new_pending}, {"seconds", 10}}, Then::show_new);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("A new cutscene 10 s long (set_cutscene).");
    ImGui::SameLine();
    ImGui::BeginDisabled(shown() == nullptr);
    if (ImGui::Button("Remove")) run("remove_cutscene", {{"name", view.cutscene}});
    ImGui::EndDisabled();
}

void TimelinePanel::draw_transport(const world::Cutscene& c) {
    TimelineView& view = m_state.timeline_view;
    const CutsceneState* s = m_state.cutscenes;
    const bool this_one = s != nullptr && s->playing() && s->cutscene().name == c.name;
    const bool moving = this_one && s->speed() > 0.0f && !s->held();
    const float font = ImGui::GetFontSize();
    ImGui::BeginDisabled(s == nullptr);
    if (ImGui::Button(moving ? "Pause" : "Play")) {
        if (moving) {
            run("play_cutscene", {{"name", c.name}, {"from", s->time()}, {"speed", 0}}, Then::previewing);
        } else {
            const double from = view.playhead >= c.seconds ? 0.0 : view.playhead;
            run("play_cutscene", {{"name", c.name}, {"from", from}, {"speed", m_speed}}, Then::played);
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!this_one);
    if (ImGui::Button("Stop")) run("stop_cutscene", ai::Json::object(), Then::played);
    ImGui::SameLine();
    if (ImGui::Button("Step")) run("step_cutscene", {{"seconds", k_step_seconds}});
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("On a frame (1/30 s), its events fired (step_cutscene); while it plays or is held.");
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    bool held = view.previewing && timeline_holds_preview(m_state);
    if (ImGui::Checkbox("Preview", &held)) {
        if (held) {
            run("play_cutscene", {{"name", c.name}, {"from", view.playhead}, {"speed", 0}}, Then::previewing);
        } else {
            run("stop_cutscene", ai::Json::object(), Then::played);
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hold it at the playhead in the view (the camera and its entities there).");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Text("%8.3f / %.3f s", view.playhead, c.seconds);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(font * 5.0f);
    ImGui::DragFloat("Speed", &m_speed, 0.01f, 0.01f, CutsceneState::k_max_speed, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit() && moving) {
        run("play_cutscene", {{"name", c.name}, {"from", s->time()}, {"speed", m_speed}}, Then::played);
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(font * 5.0f);
    const int end = static_cast<int>(c.end);
    if (ImGui::BeginCombo("End", k_ends[std::clamp(end, 0, 2)])) {
        for (int i = 0; i < 3; ++i) {
            if (ImGui::Selectable(k_ends[i], i == end) && i != end) {
                run("change_cutscene", {{"name", c.name}, {"end", k_ends[i]}});
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(font * 5.0f);
    double length = c.seconds;
    if (ImGui::InputDouble("Length", &length, 0.0, 0.0, "%.2f", ImGuiInputTextFlags_EnterReturnsTrue) && length != c.seconds) {
        run("change_cutscene", {{"name", c.name}, {"seconds", length}});
    }
}

void TimelinePanel::draw_edit_buttons(const world::Cutscene& c) {
    const double t = m_state.timeline_view.playhead;
    if (ImGui::Button("Key camera here")) run("key_camera_here", {{"name", c.name}, {"t", t}});
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A camera key at the playhead from where the view is (key_camera_here).");
    ImGui::SameLine();
    const world::Entity* e = m_state.selected != 0 ? m_state.scene.find(m_state.selected) : nullptr;
    ImGui::BeginDisabled(e == nullptr);
    if (ImGui::Button("Key selected entity") && e != nullptr) run("set_cutscene_key", key_entity_args(c, *e, t));
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(e == nullptr ? "Pick an entity first." : "A key on its track at the playhead, where the scene has it (set_cutscene_key).");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_picked);
    if (ImGui::Button("Delete") && m_picked) {
        std::string why;
        if (std::optional<TimelineEdit> edit = remove_timeline_marker(c, m_picked->marker, why)) {
            run(edit->command, std::move(edit->args));
            m_picked.reset();
        } else {
            m_error = why;
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Fit")) m_fit = true;
    ImGui::SameLine();
    ImGui::TextDisabled("%zu keys and events", m_rows.markers);
}

void TimelinePanel::begin_scrub(const world::Cutscene& c) {
    const CutsceneState* s = m_state.cutscenes;
    const bool moving = s != nullptr && s->playing() && s->cutscene().name == c.name && s->speed() > 0.0f && !s->held();
    m_scrubbing = true;
    m_scrub_sent = -1.0;
    m_resume_speed = moving ? s->speed() : 0.0f; // (a play scrubbed over goes on from where it is let go)
}

void TimelinePanel::scrub_to(const world::Cutscene& c, double t) {
    t = std::clamp(t, 0.0, c.seconds);
    m_state.timeline_view.playhead = t;
    if (m_state.cutscenes == nullptr || t == m_scrub_sent) return;
    // Held there: the view and the entities show that moment, nothing fires (a command a frame at most).
    run("play_cutscene", {{"name", c.name}, {"from", t}, {"speed", 0}}, Then::previewing);
    m_scrub_sent = t;
}

void TimelinePanel::end_gestures(const world::Cutscene& c) {
    const ImGuiIO& io = ImGui::GetIO();
    if (m_scrubbing) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            scrub_to(c, m_ruler.t_of(io.MousePos.x));
        } else {
            m_scrubbing = false;
            m_scrub_sent = -1.0;
            if (m_resume_speed > 0.0f) {
                run("play_cutscene", {{"name", c.name}, {"from", m_state.timeline_view.playhead}, {"speed", m_resume_speed}}, Then::played);
            }
            m_resume_speed = 0.0f;
        }
    }
    if (m_drag) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (std::fabs(io.MousePos.x - m_drag->pressed_x) >= k_drag_pixels) {
                // (To the millisecond: a key dropped by hand lands on a time that reads back plainly.)
                m_drag->to = std::clamp(std::round(m_ruler.t_of(io.MousePos.x) * 1000.0) / 1000.0, 0.0, c.seconds);
            }
        } else {
            if (std::fabs(m_drag->to - m_drag->what.t) > 1e-9) {
                std::string why;
                if (std::optional<TimelineEdit> edit = move_timeline_marker(c, m_drag->what.marker, m_drag->to, why)) {
                    Queued q;
                    q.command = edit->command;
                    q.args = std::move(edit->args);
                    q.then = Then::select;
                    q.select = Picked{*edit->select, m_drag->what.entity, m_drag->to};
                    m_queued.push_back(std::move(q));
                } else {
                    m_error = why;
                }
            }
            m_drag.reset();
        }
    }
    if (m_panning && !ImGui::IsMouseDown(ImGuiMouseButton_Middle)) m_panning = false;
    if (m_panning) m_ruler.pan(-io.MouseDelta.x, c.seconds);
}

void TimelinePanel::draw_timeline(const world::Cutscene& c) {
    TimelineView& view = m_state.timeline_view;
    const ImGuiIO& io = ImGui::GetIO();
    const float font = ImGui::GetFontSize();
    const float row_height = std::round(font * 1.5f);
    const float label_width = std::round(font * 11.0f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    m_ruler.left = origin.x + label_width;
    m_ruler.width = std::max(avail.x - label_width - ImGui::GetStyle().ScrollbarSize, 40.0f);
    if (m_fit) {
        m_ruler.fit(c.seconds);
        m_fit = false;
    } else {
        m_ruler.clamp(c.seconds);
    }

    // The ruler: seconds ticked, the cutscene's span lit, the playhead's handle. Drag on it to scrub.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float left = m_ruler.left, right = m_ruler.left + m_ruler.width;
    ImGui::SetCursorScreenPos({left, origin.y});
    ImGui::InvisibleButton("##ruler", {m_ruler.width, row_height}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    const bool ruler_hovered = ImGui::IsItemHovered();
    if (ImGui::IsItemActivated() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) begin_scrub(c);
    const float bottom = origin.y + row_height;
    dl->AddRectFilled({left, origin.y}, {right, bottom}, IM_COL32(40, 40, 46, 255));
    const float span_from = std::max(left, m_ruler.x_of(0.0)), span_to = std::min(right, m_ruler.x_of(c.seconds));
    if (span_to > span_from) dl->AddRectFilled({span_from, bottom - 3.0f}, {span_to, bottom}, IM_COL32(90, 110, 160, 255));
    const double step = timeline_tick_step(m_ruler.pixels_per_second, font * 4.5f);
    char text[32];
    for (double t = std::ceil(std::max(m_ruler.start, 0.0) / step) * step; t <= std::min(m_ruler.end(), c.seconds) + step * 1e-6; t += step) {
        const float x = m_ruler.x_of(t);
        dl->AddLine({x, bottom - row_height * 0.4f}, {x, bottom}, IM_COL32(150, 150, 150, 255));
        std::snprintf(text, sizeof text, step < 0.01 ? "%.3f" : step < 0.1 ? "%.2f" : step < 1.0 ? "%.1f" : "%.0f", t);
        dl->AddText({x + 3.0f, origin.y + 1.0f}, IM_COL32(190, 190, 190, 255), text);
    }
    const float head = m_ruler.x_of(view.playhead);
    if (head >= left - 6.0f && head <= right + 6.0f) {
        dl->AddTriangleFilled({head - 6.0f, origin.y}, {head + 6.0f, origin.y}, {head, bottom}, IM_COL32(255, 80, 80, 255));
    }

    // The rows, only those in view drawn (a list clipper), each its markers within the strip.
    ImGui::SetCursorScreenPos({origin.x, bottom + 2.0f});
    bool rows_hovered = false;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 0.0f});
    if (ImGui::BeginChild("##rows", {0.0f, 0.0f}, ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollWithMouse)) {
        rows_hovered = ImGui::IsWindowHovered();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(m_rows.rows.size()), row_height);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) draw_row(c, static_cast<usize>(i), row_height);
        }
        clipper.End();
        // The playhead across every row.
        ImDrawList* rows = ImGui::GetWindowDrawList();
        const ImVec2 top = ImGui::GetWindowPos();
        const float x = m_ruler.x_of(view.playhead);
        if (x >= left && x <= right) rows->AddLine({x, top.y}, {x, top.y + ImGui::GetWindowSize().y}, IM_COL32(255, 80, 80, 200), 1.5f);
        if (rows_hovered && io.KeyShift && io.MouseWheel != 0.0f) {
            ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseWheel * row_height * 3.0f);
        }
        // A press on a row away from its markers scrubs (set by draw_row).
        if (rows_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) m_panning = true;
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    // The wheel zooms about the pointer; sideways (or the middle button dragged) pans.
    const bool hovered = ruler_hovered || rows_hovered;
    if (hovered && !io.KeyShift && io.MouseWheel != 0.0f) {
        m_ruler.zoom_at(std::clamp(io.MousePos.x, left, right), std::pow(1.25, static_cast<double>(io.MouseWheel)), c.seconds);
    }
    if (hovered && io.MouseWheelH != 0.0f) m_ruler.pan(-io.MouseWheelH * font * 4.0f, c.seconds);
    if (ruler_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) m_panning = true;
    end_gestures(c);
}

void TimelinePanel::draw_row(const world::Cutscene& c, usize i, float row_height) {
    const TimelineRow& row = m_rows.rows[i];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float left = m_ruler.left, right = m_ruler.left + m_ruler.width;
    const float mid = p.y + row_height * 0.5f;
    if (i % 2 == 1) dl->AddRectFilled({p.x, p.y}, {right, p.y + row_height}, IM_COL32(255, 255, 255, 10));
    dl->PushClipRect({p.x, p.y}, {left - 4.0f, p.y + row_height}, true);
    const bool missing = row.kind == TimelineRowKind::track && m_state.scene.find(row.entity) == nullptr;
    dl->AddText({p.x + 4.0f, mid - ImGui::GetFontSize() * 0.5f}, missing ? IM_COL32(200, 120, 110, 255) : IM_COL32(220, 220, 220, 255),
                row.label.c_str());
    dl->PopClipRect();

    ImGui::SetCursorScreenPos({left, p.y});
    ImGui::PushID(static_cast<int>(i));
    ImGui::InvisibleButton("##row", {m_ruler.width, row_height}, ImGuiButtonFlags_MouseButtonLeft);
    ImGui::PopID();
    const float radius = std::max(3.0f, row_height * 0.3f);
    const auto marker_of = [&](u32 index) {
        TimelineMarker m{row.kind, row.track, index};
        return Picked{m, row.entity, row.times[index]};
    };
    if (ImGui::IsItemActivated() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (const std::optional<u32> hit = timeline_marker_at(row, m_ruler, io.MousePos.x, radius + 2.0f)) {
            const Picked picked = marker_of(*hit);
            m_picked = picked;
            m_drag = Drag{picked, picked.t, io.MousePos.x};
        } else {
            m_picked.reset();
            begin_scrub(c);
        }
    }
    if (ImGui::IsItemHovered() && !m_drag) {
        if (const std::optional<u32> hit = timeline_marker_at(row, m_ruler, io.MousePos.x, radius + 2.0f)) {
            const double t = row.times[*hit];
            if (row.kind == TimelineRowKind::clips && *hit < c.clips.size()) {
                const world::ClipEvent& e = c.clips[*hit];
                ImGui::SetTooltip("%.3f s: clip %s on #%llu", t, e.clip.c_str(), static_cast<unsigned long long>(e.entity));
            } else if (row.kind == TimelineRowKind::sounds && *hit < c.sounds.size()) {
                const world::SoundEvent& e = c.sounds[*hit];
                ImGui::SetTooltip("%.3f s: sound %s", t, e.sound.c_str());
            } else {
                ImGui::SetTooltip("%.3f s: key (drag to move it, Delete to take it out)", t);
            }
        }
    }

    dl->PushClipRect({left, p.y}, {right, p.y + row_height}, true);
    visible_timeline_markers(row, m_ruler, radius, m_visible);
    const ImU32 colour = marker_colour(row.kind);
    const bool dragging_here = m_drag && m_drag->what.marker.kind == row.kind && m_drag->what.marker.track == row.track;
    for (const u32 index : m_visible) {
        const TimelineMarker m{row.kind, row.track, index};
        const bool picked = m_picked && m_picked->marker == m;
        const bool dragged = dragging_here && m_drag->what.marker.index == index;
        draw_marker(dl, row.kind, {m_ruler.x_of(row.times[index]), mid}, radius, dragged ? (colour & 0x60FFFFFFu) : colour, picked && !dragged);
    }
    if (dragging_here) {
        // Where it goes on release, and when.
        const float x = m_ruler.x_of(m_drag->to);
        draw_marker(dl, row.kind, {x, mid}, radius, colour, true);
        char text[24];
        std::snprintf(text, sizeof text, "%.3f", m_drag->to);
        dl->AddText({x + radius + 3.0f, p.y}, IM_COL32_WHITE, text);
    }
    dl->PopClipRect();
}

} // namespace giant::editor
