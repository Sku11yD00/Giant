#include "timeline_panel.h"

#include "../audio_state.h"
#include "../cutscene_export.h"
#include "../cutscene_state.h"
#include "../mesh_library.h"
#include "../play_state.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace giant::editor {

namespace {

constexpr float k_drag_pixels = 3.0f; // a marker moves once dragged this far
const char* const k_ends[] = {"stop", "hold", "loop"};
const char* const k_eases[] = {"linear", "smooth"};
// Room for the markers of a row as wide as an 8K screen, and the slack either side: never grown.
constexpr usize k_most_visible = 8192;

ImU32 marker_colour(TimelineRowKind kind) {
    switch (kind) {
    case TimelineRowKind::camera: return IM_COL32(240, 200, 90, 255);
    case TimelineRowKind::track: return IM_COL32(120, 180, 255, 255);
    case TimelineRowKind::clips: return IM_COL32(120, 220, 140, 255);
    case TimelineRowKind::sounds: return IM_COL32(240, 140, 90, 255);
    }
    return IM_COL32_WHITE;
}

// Markers in row order: a row's kind, its track, its place.
bool marker_before(const TimelineMarker& a, const TimelineMarker& b) {
    if (a.kind != b.kind) return a.kind < b.kind;
    if (a.track != b.track) return a.track < b.track;
    return a.index < b.index;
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

bool is_key(TimelineRowKind kind) { return kind == TimelineRowKind::camera || kind == TimelineRowKind::track; }

// play_cutscene's arguments holding `name` at `t` for the timeline: a preview neither holds the
// player still nor is anything to skip past.
ai::Json preview_args(const std::string& name, double t) {
    return {{"name", name}, {"from", t}, {"speed", 0}, {"lock_player", false}, {"skippable", false}};
}

} // namespace

TimelinePanel::TimelinePanel(ai::CommandRegistry& commands, EditorState& state)
    : m_commands(commands), m_state(state), m_seen_generation(state.scene_generation) {
    // (Made here, not on first use: a row never draws more markers than the strip has pixel columns.)
    m_visible.reserve(k_most_visible);
    m_queued.reserve(8);
    m_rows.rows.reserve(3 + world::k_max_cutscene_tracks);
    m_event_names.reserve(64);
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

void TimelinePanel::ran(const ai::CommandResult& r, const Queued& q) {
    TimelineView& view = m_state.timeline_view;
    if (!r.ok) {
        m_error = std::string(q.command) + ": " + r.error;
        if (q.then == Then::show_new) m_new_pending.clear();
        return;
    }
    if (!m_error.empty()) m_error.clear();
    switch (q.then) {
    case Then::nothing: break;
    case Then::previewing:
        // (This play is the timeline's: only it is ended with the panel, not one the AI makes after.
        // Not in Play, nor one holding the player: a game's play paused stays paused, not stopped.)
        (void)adopt_timeline_preview(m_state, m_state.play != nullptr && m_state.play->playing());
        break;
    case Then::played: view.previewing = false; break;
    case Then::select:
        m_picked = q.select;
        m_more.clear();
        break;
    case Then::select_many:
        if (const world::Cutscene* c = shown(); c != nullptr && r.value.contains("markers") && r.value["markers"].is_array()) {
            std::vector<TimelineMarker> markers;
            for (const ai::Json& j : r.value["markers"]) {
                if (const std::optional<TimelineMarker> m = timeline_marker_from(j)) markers.push_back(*m);
            }
            select(*c, markers);
        }
        break;
    case Then::copied:
        if (r.value.contains("copied")) ImGui::SetClipboardText(r.value["copied"].dump().c_str());
        break;
    case Then::show_new:
        view.cutscene = m_new_pending;
        view.playhead = 0.0;
        m_fit = true;
        m_new_name[0] = '\0';
        m_new_pending.clear();
        break;
    }
}

void TimelinePanel::run_now(const char* command, const ai::Json& args, Then then) {
    Queued q;
    q.command = command;
    q.then = then;
    ran(m_commands.execute(command, args, {}), q);
}

void TimelinePanel::run_queued() {
    for (const Queued& q : m_queued) ran(m_commands.execute(q.command, q.args, {}), q);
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
    m_box.reset();
    if (other) {
        m_fit = true;
        m_picked.reset();
        m_more.clear();
        return;
    }
    // The markers picked found again (by their rows and times): edited since, their places may have moved.
    if (m_picked && !refind(*m_picked)) m_picked.reset();
    m_more.erase(std::remove_if(m_more.begin(), m_more.end(), [&](Picked& p) { return !refind(p); }), m_more.end());
    std::sort(m_more.begin(), m_more.end(), [](const Picked& x, const Picked& y) { return marker_before(x.marker, y.marker); });
    // Events at one time are found again at the first of them: one landing where another (or the
    // picked one) already is moves on to the next at its time, else is let go.
    const auto row_of = [&](const TimelineMarker& m) -> const TimelineRow* {
        for (const TimelineRow& r : m_rows.rows) {
            if (r.kind == m.kind && r.track == m.track) return &r;
        }
        return nullptr;
    };
    std::vector<Picked> kept;
    kept.reserve(m_more.size());
    for (Picked& p : m_more) {
        const TimelineRow* row = row_of(p.marker);
        const auto taken = [&](const TimelineMarker& m) {
            return (!kept.empty() && kept.back().marker == m) || (m_picked && m_picked->marker == m);
        };
        while (row != nullptr && taken(p.marker) && p.marker.index + 1 < row->times.size() &&
               std::fabs(row->times[p.marker.index + 1] - p.t) <= 1e-6) {
            ++p.marker.index;
        }
        if (!taken(p.marker)) kept.push_back(p);
    }
    m_more = std::move(kept);
    std::sort(m_more.begin(), m_more.end(), [](const Picked& x, const Picked& y) { return marker_before(x.marker, y.marker); });
    if (!m_picked && !m_more.empty()) {
        m_picked = m_more.front();
        m_more.erase(m_more.begin());
    }
}

bool TimelinePanel::refind(Picked& p) const {
    const TimelineRow* row = nullptr;
    for (const TimelineRow& r : m_rows.rows) {
        if (r.kind == p.marker.kind && (r.kind != TimelineRowKind::track || r.entity == p.entity)) row = &r;
    }
    if (row == nullptr) return false;
    const auto near = [&](usize i) { return i < row->times.size() && std::fabs(row->times[i] - p.t) <= 1e-6; };
    p.marker.track = row->track;
    if (!near(p.marker.index)) {
        const auto it = std::lower_bound(row->times.begin(), row->times.end(), p.t - 1e-6);
        p.marker.index = static_cast<u32>(it - row->times.begin());
        if (!near(p.marker.index)) return false;
    }
    return true;
}

ai::Json TimelinePanel::resume_args() const {
    return {{"name", m_scrub_name},
            {"from", m_state.timeline_view.playhead},
            {"speed", m_resume_speed},
            {"lock_player", m_resume_lock},
            {"skippable", m_resume_skippable}};
}

void TimelinePanel::hidden() {
    // A play scrubbed over goes on from where the scrub left it (not stopped with the panel's preview).
    if (m_scrubbing && m_resume_speed > 0.0f && m_state.cutscenes != nullptr) run_now("play_cutscene", resume_args(), Then::played);
    m_scrubbing = false;
    m_resume_speed = 0.0f;
    m_drag.reset();
    m_box.reset();
    m_panning = false;
}

void TimelinePanel::follow(bool panel_open) {
    if (!panel_open) hidden();
    const u64 before = m_seen_generation;
    const bool in_play = m_state.play != nullptr && m_state.play->playing();
    (void)settle_timeline_preview(m_state, m_commands, panel_open, in_play, m_seen_generation);
    if (before != m_seen_generation) {
        m_picked.reset();
        m_more.clear();
        m_drag.reset();
        m_box.reset();
        m_scrubbing = false;
        m_rows_for.reset();
    }
}

void TimelinePanel::draw() {
    TimelineView& view = m_state.timeline_view;
    // Focused (or its rows), the keys are the panel's: with no keyboard navigation in it ImGui would not
    // say so, and under a pause menu in Play Space and the arrows would reach the menu too.
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) ImGui::SetNextFrameWantCaptureKeyboard(true);
    if (shown() == nullptr && !m_state.scene.cutscenes.empty()) {
        // (None shown, or the one shown is gone: the scene's first.)
        view.cutscene = m_state.scene.cutscenes.front().name;
        view.playhead = 0.0;
        m_fit = true;
    }
    draw_picker();
    // (Taken after the picker: one picked there is drawn from this frame, at its own playhead.)
    const world::Cutscene* c = shown();
    if (c == nullptr) {
        ImGui::TextDisabled("The scene has no cutscene: name one and press New (or ask Claude).");
        if (!m_error.empty()) ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", m_error.c_str());
        view.shown_from = view.shown_to = 0.0;
        keys(nullptr); // (Delete here never deletes the selected entity)
        run_queued();
        return;
    }
    refresh_rows(*c);
    view.playhead = std::clamp(view.playhead, 0.0, c->seconds);
    const CutsceneState* s = m_state.cutscenes;
    if (s != nullptr && s->playing() && s->cutscene().name == c->name && !m_scrubbing) view.playhead = s->shown_time(); // (where its view is posed)
    // (An export under way plays its cutscene itself: a play, scrub or edit here would stop it.)
    const bool exporting = m_state.cutscene_export != nullptr && m_state.cutscene_export->taking_frames();
    if (exporting) { // (a scrub or drag in hand dropped: nothing sent)
        m_scrubbing = false;
        m_drag.reset();
        m_box.reset();
        m_resume_speed = 0.0f;
    }
    ImGui::BeginDisabled(exporting);
    draw_transport(*c);
    draw_edit_buttons(*c);
    ImGui::EndDisabled();
    draw_export_progress();
    ImGui::BeginDisabled(exporting);
    draw_inspector(*c);
    if (!m_error.empty()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", m_error.c_str());
        ImGui::PopTextWrapPos();
    }
    draw_timeline(*c);
    ImGui::EndDisabled();
    keys(exporting ? nullptr : c);
    view.shown_from = m_ruler.start;
    view.shown_to = m_ruler.end();
    run_queued(); // (after drawing: the cutscene drawn stays as it is while it is drawn)
}

void TimelinePanel::keys(const world::Cutscene* c) {
    // The focused route: with the panel (or its rows) focused these keys are its own, ahead of the
    // viewport's global ones (Delete there deletes the selected entity). Asked every frame, with or
    // without a cutscene shown, so the route is held whether or not a marker is picked. Not while a
    // text field has the keys.
    if (ImGui::GetIO().WantTextInput) return;
    const ImGuiInputFlags focused = ImGuiInputFlags_RouteFocused;
    const bool remove = ImGui::Shortcut(ImGuiKey_Delete, focused);
    const bool play = ImGui::Shortcut(ImGuiKey_Space, focused);
    const bool back = ImGui::Shortcut(ImGuiKey_LeftArrow, focused | ImGuiInputFlags_Repeat);
    const bool on = ImGui::Shortcut(ImGuiKey_RightArrow, focused | ImGuiInputFlags_Repeat);
    const bool home = ImGui::Shortcut(ImGuiKey_Home, focused);
    const bool end = ImGui::Shortcut(ImGuiKey_End, focused);
    const bool key = ImGui::Shortcut(ImGuiKey_K, focused);
    const bool all = ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A, focused);
    const bool copy = ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_C, focused);
    const bool put = ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_V, focused);
    if (c == nullptr) return;
    if (!m_drag && !m_box) { // (not mid-gesture: what a drag moves is what was selected when it began)
        if (all) select_all(*c);
        if (copy) copy_selection(*c);
        if (put) paste(*c);
    }
    if (remove && m_picked && !m_drag) remove_picked(*c);
    if (play) toggle_play(*c);
    if (back) step_frame(*c, -1);
    if (on) step_frame(*c, 1);
    if (home) hold_at(*c, 0.0);
    if (end) hold_at(*c, c->seconds);
    if (key) run("key_camera_here", {{"name", c->name}, {"t", m_state.timeline_view.playhead}});
}

void TimelinePanel::draw_picker() {
    TimelineView& view = m_state.timeline_view;
    const float font = ImGui::GetFontSize();
    ImGui::SetNextItemWidth(font * 12.0f);
    if (ImGui::BeginCombo("##cutscene", view.cutscene.empty() ? "(none)" : view.cutscene.c_str())) {
        int index = 0;
        for (const world::Cutscene& c : m_state.scene.cutscenes) {
            ImGui::PushID(index++); // (names alike but for a "##" would share an id)
            const bool is = c.name == view.cutscene;
            if (ImGui::Selectable(c.name.c_str(), is) && !is) {
                if (timeline_holds_preview(m_state)) run("stop_cutscene", ai::Json::object(), Then::played);
                view.cutscene = c.name;
                view.playhead = 0.0;
                m_fit = true;
                m_picked.reset();
                m_more.clear();
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(font * 8.0f);
    ImGui::InputTextWithHint("##new_name", "new name", m_new_name.data(), m_new_name.size());
    ImGui::SameLine();
    const bool taken = std::any_of(m_state.scene.cutscenes.begin(), m_state.scene.cutscenes.end(),
                                   [&](const world::Cutscene& c) { return std::strcmp(c.name.c_str(), m_new_name.data()) == 0; });
    ImGui::BeginDisabled(m_new_name[0] == '\0' || taken);
    if (ImGui::Button("New")) {
        m_new_pending = m_new_name.data();
        run("set_cutscene", {{"name", m_new_pending}, {"seconds", 10}}, Then::show_new);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        // (set_cutscene of a name taken would replace that one whole: New never does.)
        ImGui::SetTooltip(taken ? "A cutscene of that name is in the scene: pick another name." : "A new cutscene 10 s long (set_cutscene).");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(shown() == nullptr);
    if (ImGui::Button("Remove")) run("remove_cutscene", {{"name", view.cutscene}});
    ImGui::EndDisabled();
}

void TimelinePanel::toggle_play(const world::Cutscene& c) {
    const TimelineView& view = m_state.timeline_view;
    const CutsceneState* s = m_state.cutscenes;
    if (s == nullptr) return;
    const bool this_one = s->playing() && s->cutscene().name == c.name;
    const bool moving = this_one && s->speed() > 0.0f && !s->held();
    if (moving) {
        // Paused where it is, as it was played (its player lock and skip kept).
        run("play_cutscene",
            {{"name", c.name}, {"from", s->shown_time()}, {"speed", 0}, {"lock_player", s->lock_player()}, {"skippable", s->skippable_flag()}},
            Then::previewing);
        return;
    }
    // On from the playhead: a play paused goes on as it was played; from a preview (or none), as play_cutscene's defaults.
    ai::Json args = {{"name", c.name}, {"from", view.playhead >= c.seconds ? 0.0 : view.playhead}, {"speed", m_speed}};
    if (this_one && !timeline_holds_preview(m_state)) {
        args["lock_player"] = s->lock_player();
        args["skippable"] = s->skippable_flag();
    }
    run("play_cutscene", std::move(args), Then::played);
}

void TimelinePanel::step_frame(const world::Cutscene& c, int direction) {
    const CutsceneState* s = m_state.cutscenes;
    if (s == nullptr) return;
    const double to = timeline_step_frame(m_state.timeline_view.playhead, fps(), direction, c.seconds);
    if (direction > 0 && s->playing() && s->cutscene().name == c.name) {
        // On while it plays (or is held): its events passed fire, as a frame of play would.
        const double seconds = to - s->time();
        if (seconds > 0.0) run("step_cutscene", {{"seconds", seconds}});
        return;
    }
    hold_at(c, to); // (back, or with nothing playing: the scrub's way, nothing fired)
}

void TimelinePanel::hold_at(const world::Cutscene& c, double t) {
    t = std::clamp(t, 0.0, c.seconds);
    m_state.timeline_view.playhead = t;
    if (m_state.cutscenes != nullptr) run("play_cutscene", preview_args(c.name, t), Then::previewing);
}

void TimelinePanel::move_playhead(const world::Cutscene& c, double t) {
    const CutsceneState* s = m_state.cutscenes;
    const bool moving = s != nullptr && s->playing() && s->cutscene().name == c.name && s->speed() > 0.0f && !s->held();
    if (moving) return; // (a play going on has the playhead)
    if (timeline_holds_preview(m_state)) {
        hold_at(c, t);
    } else {
        m_state.timeline_view.playhead = std::clamp(t, 0.0, c.seconds);
    }
}

void TimelinePanel::remove_picked(const world::Cutscene& c) {
    if (!m_picked) return;
    std::string why;
    std::optional<TimelineEdit> edit = m_more.empty() ? remove_timeline_marker(c, m_picked->marker, why)
                                                      : remove_timeline_markers(c, selection(), why);
    if (edit) {
        run(edit->command, std::move(edit->args));
        m_picked.reset();
        m_more.clear();
    } else {
        m_error = why;
    }
}

std::vector<TimelineMarker> TimelinePanel::selection() const {
    std::vector<TimelineMarker> out;
    if (!m_picked) return out;
    out.reserve(1 + m_more.size());
    out.push_back(m_picked->marker);
    for (const Picked& p : m_more) out.push_back(p.marker);
    return out;
}

bool TimelinePanel::is_selected(const TimelineMarker& m) const {
    if (m_picked && m_picked->marker == m) return true;
    const auto it = std::lower_bound(m_more.begin(), m_more.end(), m, [](const Picked& p, const TimelineMarker& v) { return marker_before(p.marker, v); });
    return it != m_more.end() && it->marker == m;
}

void TimelinePanel::toggle(const TimelineRow& row, u32 index, bool only_add) {
    const TimelineMarker m{row.kind, row.track, index};
    const Picked p{m, row.entity, row.times[index]};
    if (!m_picked) {
        pick(row, index);
        return;
    }
    if (m_picked->marker == m) {
        if (only_add) return;
        // (The picked one taken out: the next becomes the one the inspector shows.)
        if (m_more.empty()) {
            m_picked.reset();
        } else {
            m_picked = m_more.front();
            m_more.erase(m_more.begin());
        }
        return;
    }
    const auto it = std::lower_bound(m_more.begin(), m_more.end(), m, [](const Picked& q, const TimelineMarker& v) { return marker_before(q.marker, v); });
    if (it != m_more.end() && it->marker == m) {
        if (!only_add) m_more.erase(it);
        return;
    }
    m_more.insert(it, p);
}

void TimelinePanel::select(const world::Cutscene& c, const std::vector<TimelineMarker>& markers) {
    m_picked.reset();
    m_more.clear();
    m_more.reserve(markers.size());
    for (const TimelineMarker& m : markers) {
        const std::optional<double> t = timeline_marker_time(c, m);
        if (!t) continue;
        const world::EntityId entity = m.kind == TimelineRowKind::track && m.track < c.tracks.size() ? c.tracks[m.track].entity : 0;
        if (!m_picked) {
            m_picked = Picked{m, entity, *t};
        } else {
            m_more.push_back(Picked{m, entity, *t});
        }
    }
    std::sort(m_more.begin(), m_more.end(), [](const Picked& x, const Picked& y) { return marker_before(x.marker, y.marker); });
    m_more.erase(std::unique(m_more.begin(), m_more.end(), [](const Picked& x, const Picked& y) { return x.marker == y.marker; }), m_more.end());
    if (m_picked) {
        const auto same = std::lower_bound(m_more.begin(), m_more.end(), m_picked->marker,
                                           [](const Picked& q, const TimelineMarker& v) { return marker_before(q.marker, v); });
        if (same != m_more.end() && same->marker == m_picked->marker) m_more.erase(same);
    }
    m_inspect_time_editing = m_inspect_position_editing = false;
}

void TimelinePanel::select_all(const world::Cutscene& c) { select(c, all_timeline_markers(m_rows)); }

void TimelinePanel::copy_selection(const world::Cutscene& c) {
    if (!m_picked) return;
    ai::Json list = ai::Json::array();
    for (const TimelineMarker& m : selection()) list.push_back(timeline_marker_json(m));
    run("copy_cutscene_markers", {{"name", c.name}, {"markers", std::move(list)}}, Then::copied);
}

void TimelinePanel::paste(const world::Cutscene& c) {
    const char* text = ImGui::GetClipboardText();
    if (text == nullptr || *text == '\0') return;
    ai::Json copied = ai::Json::parse(text, nullptr, false);
    if (copied.is_discarded() || !copied.is_object()) {
        m_error = "the clipboard holds no copied keys (Ctrl+C on the timeline copies them)";
        return;
    }
    run("paste_cutscene_markers", {{"name", c.name}, {"at", m_state.timeline_view.playhead}, {"markers", std::move(copied)}}, Then::select_many);
}

void TimelinePanel::draw_transport(const world::Cutscene& c) {
    TimelineView& view = m_state.timeline_view;
    const CutsceneState* s = m_state.cutscenes;
    const bool this_one = s != nullptr && s->playing() && s->cutscene().name == c.name;
    const bool moving = this_one && s->speed() > 0.0f && !s->held();
    const float font = ImGui::GetFontSize();
    ImGui::BeginDisabled(s == nullptr);
    if (ImGui::Button(moving ? "Pause###play" : "Play###play")) toggle_play(c);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Play from the playhead, or pause (Space).");
    ImGui::SameLine();
    ImGui::BeginDisabled(!this_one);
    if (ImGui::Button("Stop")) run("stop_cutscene", ai::Json::object(), Then::played);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Step")) step_frame(c, 1);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("On to the next frame (Right; Left goes back): while it plays or is held by step_cutscene, its "
                          "events fired; else held there.");
    }
    ImGui::SameLine();
    bool held = timeline_holds_preview(m_state);
    if (ImGui::Checkbox("Preview", &held)) {
        if (held) {
            run("play_cutscene", preview_args(c.name, view.playhead), Then::previewing);
        } else {
            run("stop_cutscene", ai::Json::object(), Then::played);
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Hold it at the playhead in the view (the camera and its entities there). Fly the camera "
                          "(right mouse) and it lets go of the camera until the next scrub, to key it from there.");
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Text("%8.3f / %.3f s  f %d", view.playhead, c.seconds, static_cast<int>(std::floor(view.playhead * fps() + 1e-6)));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(font * 5.0f);
    ImGui::DragFloat("Speed", &m_speed, 0.01f, 0.01f, CutsceneState::k_max_speed, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit() && moving) {
        run("play_cutscene",
            {{"name", c.name}, {"from", s->shown_time()}, {"speed", m_speed}, {"lock_player", s->lock_player()}, {"skippable", s->skippable_flag()}},
            Then::played);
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
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A camera key at the playhead from where the view is (key_camera_here; K).");
    ImGui::SameLine();
    const world::Entity* e = m_state.selected != 0 ? m_state.scene.find(m_state.selected) : nullptr;
    ImGui::BeginDisabled(e == nullptr);
    if (ImGui::Button("Key selected entity") && e != nullptr) run("set_cutscene_key", key_entity_args(c, *e, t));
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(e == nullptr ? "Pick an entity first." : "A key on its track at the playhead, where the scene has it (set_cutscene_key).");
    }
    ImGui::SameLine();
    draw_add_event(c);
    ImGui::SameLine();
    draw_export(c);
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_picked);
    if (ImGui::Button("Delete")) remove_picked(c);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Fit")) m_fit = true;
    ImGui::SameLine();
    char rate[8];
    std::snprintf(rate, sizeof rate, "%d", k_frame_rates[m_fps]);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 3.5f);
    if (ImGui::BeginCombo("fps", rate)) {
        for (int i = 0; i < 3; ++i) {
            std::snprintf(rate, sizeof rate, "%d", k_frame_rates[i]);
            if (ImGui::Selectable(rate, i == m_fps)) m_fps = i;
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Frames a second: a drag and the scrub snap to them (hold Alt: no snapping), Step goes one.");
    ImGui::SameLine();
    ImGui::TextDisabled("%zu keys and events", m_rows.markers);
}

void TimelinePanel::draw_add_event(const world::Cutscene& c) {
    const world::Entity* e = m_state.selected != 0 ? m_state.scene.find(m_state.selected) : nullptr;
    // (The names are taken when it opens or the kind changes, not each frame: a clip's from the
    // selected entity's skinned mesh, a sound's from those loaded.)
    const auto take_names = [&] {
        m_event_names.clear();
        if (m_event_clip) {
            if (e != nullptr && e->shape == world::Shape::mesh && m_state.meshes != nullptr) {
                if (const MeshLibrary::Mesh* mesh = m_state.meshes->find_normalized(e->mesh); mesh != nullptr && mesh->skinned) {
                    for (const anim::Clip& clip : mesh->skinned->clips) m_event_names.push_back(clip.name);
                }
            }
        } else if (m_state.audio != nullptr) {
            m_event_names = m_state.audio->names();
            std::sort(m_event_names.begin(), m_event_names.end());
        }
        if (!m_event_names.empty() && m_event_name[0] == '\0') {
            std::snprintf(m_event_name.data(), m_event_name.size(), "%s", m_event_names.front().c_str());
        }
    };
    if (ImGui::Button("Add event")) {
        take_names();
        ImGui::OpenPopup("##add_event");
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A clip or a sound at the playhead (add_cutscene_event).");
    if (!ImGui::BeginPopup("##add_event")) return;
    const double t = m_state.timeline_view.playhead;
    ImGui::Text("At %.3f s", t);
    if (ImGui::RadioButton("Clip", m_event_clip) && !m_event_clip) {
        m_event_clip = true;
        m_event_name[0] = '\0';
        take_names();
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Sound", !m_event_clip) && m_event_clip) {
        m_event_clip = false;
        m_event_name[0] = '\0';
        take_names();
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    ImGui::InputText("Name", m_event_name.data(), m_event_name.size());
    if (!m_event_names.empty()) {
        ImGui::SameLine();
        if (ImGui::BeginCombo("##names", nullptr, ImGuiComboFlags_NoPreview)) {
            int index = 0;
            for (const std::string& name : m_event_names) {
                ImGui::PushID(index++);
                if (ImGui::Selectable(name.c_str(), name == m_event_name.data())) {
                    std::snprintf(m_event_name.data(), m_event_name.size(), "%s", name.c_str());
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    bool ready = m_event_name[0] != '\0';
    std::optional<DVec3> at; // a sound made where the view is (none: said by the entity)
    if (m_event_clip) {
        if (e == nullptr) {
            ImGui::TextDisabled("Pick the entity it plays on first.");
            ready = false;
        } else {
            ImGui::Text("On %s #%llu", e->name.empty() ? "Entity" : e->name.c_str(), static_cast<unsigned long long>(e->id));
        }
        ImGui::Checkbox("Loop", &m_event_loop);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
        ImGui::DragFloat("Speed##clip", &m_event_speed, 0.01f, -world::k_max_cutscene_clip_speed, world::k_max_cutscene_clip_speed, "%.2f",
                         ImGuiSliderFlags_AlwaysClamp);
    } else {
        ImGui::BeginDisabled(e == nullptr);
        bool said = m_event_said && e != nullptr;
        if (ImGui::Checkbox("Said by the selected entity", &said)) m_event_said = said;
        ImGui::EndDisabled();
        if (!said) {
            // (Else made where the view is now.)
            const double reach = world::k_max_cutscene_reach;
            const DVec3& p = m_state.camera.position;
            at = DVec3{std::clamp(p.x, -reach, reach), std::clamp(p.y, -reach, reach), std::clamp(p.z, -reach, reach)};
            ImGui::TextDisabled("Made where the view is (%.1f, %.1f, %.1f)", at->x, at->y, at->z);
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
        ImGui::DragFloat("Loudness", &m_event_loudness, 0.01f, 0.0f, world::k_max_cutscene_loudness, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    ImGui::BeginDisabled(!ready);
    if (ImGui::Button("Add")) {
        ai::Json args = {{"name", c.name}, {"t", t}, {m_event_clip ? "clip" : "sound", m_event_name.data()}};
        if (m_event_clip) {
            args["entity"] = e->id;
            args["loop"] = m_event_loop;
            args["speed"] = m_event_speed;
        } else {
            if (at) {
                args["at"] = {at->x, at->y, at->z};
            } else {
                args["entity"] = e->id;
            }
            args["loudness"] = m_event_loudness;
        }
        run("add_cutscene_event", std::move(args));
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

void TimelinePanel::draw_export(const world::Cutscene& c) {
    const CutsceneExport* e = m_state.cutscene_export;
    ImGui::BeginDisabled(e == nullptr || e->running());
    if (ImGui::Button("Export...")) {
        if (m_export.width == 0 && m_state.window != nullptr) {
            m_export.width = std::clamp(m_state.window->pixel_width() & ~1u, k_export_least_side, k_export_widest);
            m_export.height = std::clamp(m_state.window->pixel_height() & ~1u, k_export_least_side, k_export_tallest);
        }
        if (m_export_folder_for != c.name) {
            // (Named for the cutscene again when another is shown; one typed for this one is kept.)
            std::snprintf(m_export_folder.data(), m_export_folder.size(), "exports/%s", export_file_stem(c.name).c_str());
            m_export_folder_for = c.name;
        }
        ImGui::OpenPopup("##export");
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(e != nullptr && e->running() ? "An export is under way (below: Cancel)."
                                                       : "Render it to disk: PNG frames, sound.wav and, with ffmpeg on PATH, an .mp4 (export_cutscene).");
    }
    if (!ImGui::BeginPopup("##export")) return;
    const float font = ImGui::GetFontSize();
    char rate[8];
    std::snprintf(rate, sizeof rate, "%u", k_export_frame_rates[static_cast<usize>(m_export_fps)]);
    ImGui::SetNextItemWidth(font * 4.0f);
    if (ImGui::BeginCombo("fps##export", rate)) {
        for (int i = 0; i < static_cast<int>(k_export_frame_rates.size()); ++i) {
            std::snprintf(rate, sizeof rate, "%u", k_export_frame_rates[static_cast<usize>(i)]);
            if (ImGui::Selectable(rate, i == m_export_fps)) m_export_fps = i;
        }
        ImGui::EndCombo();
    }
    int size[2] = {static_cast<int>(m_export.width), static_cast<int>(m_export.height)};
    ImGui::SetNextItemWidth(font * 8.0f);
    if (ImGui::InputInt2("Size", size)) {
        m_export.width = export_side(size[0], k_export_widest);
        m_export.height = export_side(size[1], k_export_tallest);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pixels, up to 7680 x 4320 (an odd number is made even, one less).");
    ImGui::SetNextItemWidth(font * 16.0f);
    ImGui::InputText("Folder", m_export_folder.data(), m_export_folder.size());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Inside the working folder, '/' between parts.");
    ImGui::Checkbox("Video (ffmpeg)", &m_export.video);
    ImGui::Checkbox("Keep PNG frames", &m_export.png);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Each frame also as a PNG (without it, with ffmpeg, they go straight into the video).");
    ImGui::SetNextItemWidth(font * 6.0f);
    if (ImGui::InputFloat("Preroll (s)", &m_export.preroll, 0.5f, 1.0f, "%.1f")) {
        m_export.preroll = std::isfinite(m_export.preroll) ? std::clamp(m_export.preroll, 0.0f, static_cast<float>(k_export_most_preroll)) : 0.0f;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Seconds the game runs before the first frame, the cutscene held at its start: cloth, hair, particles, physics and water come to rest (0 to 10).");
    }
    ImGui::Checkbox("Settle", &m_export.settle);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Each frame waits for the world near the camera to finish streaming in (120 frames at most).");
    m_export.fps = k_export_frame_rates[static_cast<usize>(m_export_fps)];
    ImGui::TextDisabled("%llu frames, %.2f s", static_cast<unsigned long long>(export_frame_count(0.0, c.seconds, m_export.fps)), c.seconds);
    if (ImGui::Button("Export")) {
        m_export.folder = m_export_folder.data();
        run("export_cutscene", timeline_export_args(c.name, m_export));
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void TimelinePanel::draw_export_progress() {
    const CutsceneExport* e = m_state.cutscene_export;
    if (e == nullptr || e->phase() == CutsceneExport::Phase::idle) return;
    const ExportProgress p = export_progress(*e);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
    ImGui::ProgressBar(p.done, {ImGui::GetFontSize() * 16.0f, 0.0f}, p.words.data());
    ImGui::SameLine();
    if (e->running()) {
        if (ImGui::Button("Cancel##export")) run("cancel_export", ai::Json::object());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop the export (cancel_export); what it wrote stays.");
        ImGui::SameLine();
    }
    ImGui::TextDisabled("%s", e->job().folder_shown.c_str());
    if (!e->last_error().empty()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "Export: %s", e->last_error().c_str());
        ImGui::PopTextWrapPos();
    }
}

void TimelinePanel::draw_inspector(const world::Cutscene& c) {
    if (!m_picked) return;
    const TimelineMarker& m = m_picked->marker;
    const std::optional<double> t = timeline_marker_time(c, m);
    if (!t) return;
    const float font = ImGui::GetFontSize();
    ImGui::PushID("##inspector");
    // What it is.
    if (m.kind == TimelineRowKind::camera) {
        ImGui::TextUnformatted("Camera key");
    } else if (m.kind == TimelineRowKind::track) {
        ImGui::Text("Key of #%llu", static_cast<unsigned long long>(m_picked->entity));
    } else if (m.kind == TimelineRowKind::clips) {
        const world::ClipEvent& e = c.clips[m.index];
        ImGui::Text("Clip %s on #%llu%s", e.clip.c_str(), static_cast<unsigned long long>(e.entity), e.loop ? " (loops)" : "");
    } else {
        const world::SoundEvent& e = c.sounds[m.index];
        if (e.entity != 0) {
            ImGui::Text("Sound %s said by #%llu", e.sound.c_str(), static_cast<unsigned long long>(e.entity));
        } else {
            ImGui::Text("Sound %s", e.sound.c_str());
        }
    }
    // Its time, exactly: moved there when the field is left (move_cutscene_key or move_cutscene_event).
    ImGui::SameLine();
    if (!m_inspect_time_editing) m_inspect_time = *t;
    ImGui::SetNextItemWidth(font * 6.0f);
    ImGui::InputDouble("s", &m_inspect_time, 0.0, 0.0, "%.4f");
    m_inspect_time_editing = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit() && std::fabs(m_inspect_time - *t) > world::k_cutscene_same_time) {
        std::string why;
        if (std::optional<TimelineEdit> edit = move_timeline_marker(c, m, m_inspect_time, why)) {
            Queued q;
            q.command = edit->command;
            q.args = std::move(edit->args);
            q.then = Then::select;
            q.select = Picked{*edit->select, m_picked->entity, std::clamp(m_inspect_time, 0.0, c.seconds)};
            m_queued.push_back(std::move(q));
        } else {
            m_error = why;
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("f %.2f", *t * fps());
    if (is_key(m.kind)) {
        const bool camera = m.kind == TimelineRowKind::camera;
        const DVec3 position = camera ? c.camera[m.index].position : c.tracks[m.track].keys[m.index].position;
        const world::CutsceneEase ease = camera ? c.camera[m.index].ease : c.tracks[m.track].keys[m.index].ease;
        const auto change = [&](const TimelineKeyChange& what) {
            std::string why;
            if (std::optional<TimelineEdit> edit = change_timeline_key(c, m, what, why)) {
                run(edit->command, std::move(edit->args));
            } else {
                m_error = why;
            }
        };
        ImGui::SameLine();
        ImGui::SetNextItemWidth(font * 5.0f);
        const int eased = static_cast<int>(ease);
        if (ImGui::BeginCombo("Ease", k_eases[std::clamp(eased, 0, 1)])) {
            for (int i = 0; i < 2; ++i) {
                if (ImGui::Selectable(k_eases[i], i == eased) && i != eased) {
                    change({std::nullopt, static_cast<world::CutsceneEase>(i), std::nullopt});
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (!m_inspect_position_editing) m_inspect_position = position;
        ImGui::SetNextItemWidth(font * 15.0f);
        ImGui::InputScalarN("Position", ImGuiDataType_Double, &m_inspect_position.x, 3, nullptr, nullptr, "%.3f");
        m_inspect_position_editing = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit() && !(m_inspect_position == position)) change({m_inspect_position, std::nullopt, std::nullopt});
        if (camera) {
            if (const std::optional<TimelineKeyChange> look = draw_look_at(c, c.camera[m.index])) change(*look);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Go to")) move_playhead(c, *t);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The playhead to it (held there while previewing).");
    ImGui::PopID();
}

std::optional<TimelineKeyChange> TimelinePanel::draw_look_at(const world::Cutscene& c, const world::CameraKey& key) {
    std::optional<TimelineKeyChange> change;
    const auto ask = [&](const world::CameraLook& wanted) { change = TimelineKeyChange{std::nullopt, std::nullopt, wanted}; };
    // What it looks at (its own, or the cutscene's for keys without), from the selection, its own
    // view, or cleared.
    const world::CameraLook& look = key.look_at.on() ? key.look_at : c.look_at;
    const char* whose = key.look_at.on() ? "" : " (the cutscene's)";
    switch (look.kind) {
    case world::CameraLook::Kind::entity: {
        const bool here = m_state.scene.find(look.entity) != nullptr;
        ImGui::Text("Looks at #%llu%s%s", static_cast<unsigned long long>(look.entity), here ? "" : " (missing)", whose);
        break;
    }
    case world::CameraLook::Kind::point:
        ImGui::Text("Looks at %.2f, %.2f, %.2f%s", look.point.x, look.point.y, look.point.z, whose);
        break;
    case world::CameraLook::Kind::own:
        ImGui::TextDisabled("Own view: yaw %.1f, pitch %.1f (not the cutscene's look)", key.yaw_degrees, key.pitch_degrees);
        break;
    case world::CameraLook::Kind::none: ImGui::TextDisabled("Looks by its yaw %.1f, pitch %.1f", key.yaw_degrees, key.pitch_degrees); break;
    }
    ImGui::SameLine();
    const world::EntityId selected = m_state.selected;
    ImGui::BeginDisabled(selected == 0 || m_state.scene.find(selected) == nullptr ||
                         (key.look_at.kind == world::CameraLook::Kind::entity && key.look_at.entity == selected));
    if (ImGui::Button("Look at selected")) ask(world::CameraLook{world::CameraLook::Kind::entity, selected, {}, std::nullopt});
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("This key faces the selected entity, wherever it is drawn (set_cutscene_key look_at).");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(key.look_at.kind == world::CameraLook::Kind::own);
    if (ImGui::Button("Own view")) ask(world::CameraLook{world::CameraLook::Kind::own, 0, {}, std::nullopt});
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("This key keeps its own yaw and pitch, not the cutscene's look_at (set_cutscene_key look_at \"own\").");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!key.look_at.on());
    if (ImGui::Button("Clear look")) ask(world::CameraLook{});
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Back to its own yaw and pitch (or the cutscene's look_at), facing as it did.");
    }
    return change;
}

void TimelinePanel::pick(const TimelineRow& row, u32 index) {
    m_picked = Picked{TimelineMarker{row.kind, row.track, index}, row.entity, row.times[index]};
    m_inspect_time_editing = m_inspect_position_editing = false;
}

void TimelinePanel::begin_scrub(const world::Cutscene& c) {
    const CutsceneState* s = m_state.cutscenes;
    const bool moving = s != nullptr && s->playing() && s->cutscene().name == c.name && s->speed() > 0.0f && !s->held();
    m_scrubbing = true;
    m_scrub_sent = -1.0;
    m_scrub_name = c.name;
    // (A play scrubbed over goes on from where it is let go, as it was played.)
    m_resume_speed = moving ? s->speed() : 0.0f;
    m_resume_lock = moving ? s->lock_player() : true;
    m_resume_skippable = moving ? s->skippable_flag() : true;
}

void TimelinePanel::scrub_to(const world::Cutscene& c, double t) {
    // On a frame (Alt: a millisecond), so a move within one sends nothing.
    t = timeline_frame_time(t, fps(), !ImGui::GetIO().KeyAlt, c.seconds);
    m_state.timeline_view.playhead = t;
    if (m_state.cutscenes == nullptr || t == m_scrub_sent) return;
    // Held there: the view and the entities show that moment, nothing fires (a command a frame at most).
    run("play_cutscene", preview_args(c.name, t), Then::previewing);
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
            if (m_resume_speed > 0.0f) run("play_cutscene", resume_args(), Then::played);
            m_resume_speed = 0.0f;
        }
    }
    if (m_drag) {
        Drag& d = *m_drag;
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (std::fabs(io.MousePos.x - d.pressed_x) >= k_drag_pixels) d.moved = true;
            if (d.moved && d.row < m_rows.rows.size()) {
                TimelineSnap snap;
                snap.on = !io.KeyAlt;
                snap.fps = fps();
                snap.playhead = m_state.timeline_view.playhead;
                snap.pixels_per_second = m_ruler.pixels_per_second;
                // (Many: to frames only. Snapping to other markers would look at the held one's row
                // alone, and its own selected neighbours move with it.)
                d.to = m_more.empty() ? snap_timeline_time(m_ruler.t_of(io.MousePos.x), m_rows, d.row, d.what.marker.index, snap, c.seconds)
                                      : d.what.t + (timeline_frame_time(m_ruler.t_of(io.MousePos.x), fps(), snap.on, c.seconds) -
                                                    timeline_frame_time(d.what.t, fps(), snap.on, c.seconds));
            }
        } else {
            if (d.moved && std::fabs(d.to - d.what.t) > world::k_cutscene_same_time && !m_more.empty()) {
                // Many selected: all moved by the dragged one's move, one undo step.
                std::string why;
                if (std::optional<TimelineEdit> edit = shift_timeline_markers(c, selection(), d.to - d.what.t, why)) {
                    run(edit->command, std::move(edit->args), Then::select_many);
                } else {
                    m_error = why;
                }
            } else if (!d.moved && d.collapse) {
                // A click on one of many, unmoved: it alone is selected (the inspector shows it).
                m_picked = d.what;
                m_more.clear();
                m_inspect_time_editing = m_inspect_position_editing = false;
            } else if (d.moved && std::fabs(d.to - d.what.t) > world::k_cutscene_same_time) {
                std::string why;
                if (std::optional<TimelineEdit> edit = move_timeline_marker(c, d.what.marker, d.to, why)) {
                    Queued q;
                    q.command = edit->command;
                    q.args = std::move(edit->args);
                    q.then = Then::select;
                    q.select = Picked{*edit->select, d.what.entity, d.to};
                    m_queued.push_back(std::move(q));
                } else {
                    m_error = why;
                }
            }
            m_drag.reset();
            m_box.reset();
        }
    }
    if (m_box && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const Box b = *m_box;
        m_box.reset();
        if (std::fabs(io.MousePos.x - b.pressed_x) < k_drag_pixels && std::fabs(io.MousePos.y - b.pressed_y) < k_drag_pixels) {
            // (Too small for a box: a Shift+click on an empty part, as a click there: none picked, the playhead there.)
            if (!b.add) {
                m_picked.reset();
                m_more.clear();
            }
            move_playhead(c, timeline_frame_time(b.from, fps(), !io.KeyAlt, c.seconds));
        } else {
        const float row_height = std::round(ImGui::GetFontSize() * 1.5f);
        const double row_to = static_cast<double>((io.MousePos.y - m_rows_top) / row_height);
        const double lo = std::max(0.0, std::min(b.row_from, row_to)), hi = std::max(b.row_from, row_to);
        std::vector<TimelineMarker> within =
            m_rows.rows.empty() || hi < 0.0
                ? std::vector<TimelineMarker>{}
                : timeline_markers_within(m_rows, static_cast<usize>(lo), static_cast<usize>(std::min(hi, static_cast<double>(m_rows.rows.size() - 1))),
                                          b.from, m_ruler.t_of(io.MousePos.x));
        if (b.add) {
            std::vector<TimelineMarker> all = selection();
            all.insert(all.end(), within.begin(), within.end());
            within = std::move(all);
        }
        select(c, within);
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
    // (No keyboard navigation in it: the arrow keys and Space are the timeline's own.)
    if (ImGui::BeginChild("##rows", {0.0f, 0.0f}, ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavInputs)) {
        rows_hovered = ImGui::IsWindowHovered();
        m_rows_top = ImGui::GetWindowPos().y - ImGui::GetScrollY();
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
        if (m_box) {
            // The box being dragged: from where it started to the pointer.
            const ImVec2 a{m_ruler.x_of(m_box->from), m_rows_top + static_cast<float>(m_box->row_from) * row_height};
            const ImVec2 lo{std::min(a.x, io.MousePos.x), std::min(a.y, io.MousePos.y)}, hi{std::max(a.x, io.MousePos.x), std::max(a.y, io.MousePos.y)};
            rows->AddRectFilled(lo, hi, IM_COL32(120, 160, 255, 40));
            rows->AddRect(lo, hi, IM_COL32(120, 160, 255, 200));
        }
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
    if (ImGui::IsItemActivated() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (const std::optional<u32> hit = timeline_marker_at(row, m_ruler, io.MousePos.x, radius + 2.0f)) {
            const TimelineMarker m{row.kind, row.track, *hit};
            const bool plain_on_many = !io.KeyCtrl && !io.KeyShift && !m_more.empty() && is_selected(m);
            if (io.KeyCtrl || io.KeyShift) {
                toggle(row, *hit, io.KeyShift); // (Ctrl: in or out; Shift: in)
            } else if (!is_selected(m)) {
                pick(row, *hit);
                m_more.clear();
            }
            if (is_selected(m)) {
                // (Dragged, every one selected moves with it.)
                const Picked held{m, row.entity, row.times[*hit]};
                m_drag = Drag{held, i, held.t, io.MousePos.x, false, plain_on_many};
                move_playhead(c, held.t); // (picked: the playhead goes to it)
            }
        } else if (io.KeyShift) {
            // A box: the markers it takes in are selected on release (Ctrl too: added).
            m_box = Box{m_ruler.t_of(io.MousePos.x), static_cast<double>(i) + static_cast<double>((io.MousePos.y - p.y) / row_height), io.KeyCtrl,
                        io.MousePos.x, io.MousePos.y};
        } else {
            m_picked.reset();
            m_more.clear();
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
    const bool dragging_here = m_drag && m_drag->moved && m_drag->row == i;
    const bool dragging_many = m_drag && m_drag->moved && !m_more.empty();
    for (const u32 index : m_visible) {
        const bool dragged = (dragging_here && m_drag->what.marker.index == index) ||
                             (dragging_many && is_selected(TimelineMarker{row.kind, row.track, index}));
        draw_marker(dl, row.kind, {m_ruler.x_of(row.times[index]), mid}, radius, dragged ? (colour & 0x60FFFFFFu) : colour, false);
    }
    // The others selected, on top (those of this row: a binary search; one a pixel column). Dragged
    // as many, each is dimmed where it was and drawn where it goes (by the held one's move).
    const double by = dragging_many ? m_drag->to - m_drag->what.t : 0.0;
    float last_x = -1e30f, last_ghost = -1e30f;
    const auto selected_one = [&](const Picked& q) {
        if (q.marker.index >= row.times.size()) return;
        const float x = m_ruler.x_of(row.times[q.marker.index]);
        if (!dragging_many) { // (dragged: the main loop dimmed it where it was)
            if (x >= left - radius && x <= right + radius && std::floor(x) != std::floor(last_x)) {
                draw_marker(dl, row.kind, {x, mid}, radius, colour, true);
                last_x = x;
            }
            return;
        }
        const float g = m_ruler.x_of(row.times[q.marker.index] + by);
        if (g >= left - radius && g <= right + radius && std::floor(g) != std::floor(last_ghost)) {
            draw_marker(dl, row.kind, {g, mid}, radius, colour, true);
            last_ghost = g;
        }
    };
    if (dragging_many && m_picked && m_picked->marker.kind == row.kind && m_picked->marker.track == row.track) selected_one(*m_picked);
    if (!m_more.empty()) {
        const TimelineMarker first{row.kind, row.track, 0};
        auto it = std::lower_bound(m_more.begin(), m_more.end(), first, [](const Picked& q, const TimelineMarker& v) { return marker_before(q.marker, v); });
        // (From the first within the strip: the times are in order along the row.)
        const double from_t = m_ruler.t_of(left - radius) - std::max(by, 0.0);
        const double to_t = m_ruler.t_of(right + radius) - std::min(by, 0.0);
        const TimelineMarker past{row.kind, row.track, std::numeric_limits<u32>::max()};
        const auto row_end = std::upper_bound(it, m_more.end(), past, [](const TimelineMarker& v, const Picked& q) { return marker_before(v, q.marker); });
        it = std::lower_bound(it, row_end, from_t, [&](const Picked& q, double t) { return q.marker.index < row.times.size() && row.times[q.marker.index] < t; });
        for (; it != row_end; ++it) {
            if (it->marker.index < row.times.size() && row.times[it->marker.index] > to_t) break;
            selected_one(*it);
        }
    }
    // The marker picked, on top: also when its column shows another (culled) one.
    const bool picked_here = m_picked && m_picked->marker.kind == row.kind && m_picked->marker.track == row.track &&
                             m_picked->marker.index < row.times.size();
    if (picked_here && !dragging_here && !dragging_many) {
        const float x = m_ruler.x_of(row.times[m_picked->marker.index]);
        if (x >= left - radius && x <= right + radius) draw_marker(dl, row.kind, {x, mid}, radius, colour, true);
    }
    if (dragging_here) {
        // Where it goes on release, and when (and its frame).
        const float x = m_ruler.x_of(m_drag->to);
        draw_marker(dl, row.kind, {x, mid}, radius, colour, true);
        char text[48];
        std::snprintf(text, sizeof text, "%.3f  f %.2f", m_drag->to, m_drag->to * fps());
        dl->AddText({x + radius + 3.0f, p.y}, IM_COL32_WHITE, text);
    }
    dl->PopClipRect();
}

} // namespace giant::editor
