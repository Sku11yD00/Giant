#include "quick_find.h"

#include "giant/core/log.h"

#include "look.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstring>

namespace giant::editor {

namespace {

constexpr const char* k_find_popup = "##find_anything";
constexpr const char* k_drawer_window = "Asset drawer##drawer";
// What finding may take of a frame: a twentieth of the 120 Hz budget (150,000 names are looked through in
// about a fifth of a second, with the query split once and most names refused by a quick letter check).
constexpr double k_find_seconds_a_frame = 0.0004;

ImVec4 kind_colour(const std::string& kind) {
    if (kind == "Thing") return ImVec4(0.55f, 0.80f, 1.00f, 1.0f);
    if (kind == "Asset") return ImVec4(0.60f, 0.90f, 0.60f, 1.0f);
    if (kind == "Panel" || kind == "Layout") return ImVec4(0.95f, 0.80f, 0.45f, 1.0f);
    if (kind == "Add" || kind == "Add thing") return ImVec4(0.85f, 0.65f, 1.00f, 1.0f);
    return ImVec4(0.75f, 0.75f, 0.75f, 1.0f);
}

} // namespace

void QuickFind::draw(float view_min_x, float view_min_y, float view_max_x, float view_max_y) {
    // Ctrl+P and Ctrl+Space, unless a text box has the keyboard (ImGui would pass them on to it: Ctrl+Space typed
    // in the chat must not open the drawer, Ctrl+P in the find box must not empty it). Commands, as all are.
    if (!ImGui::GetIO().WantTextInput) {
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_P, ImGuiInputFlags_RouteGlobal)) run("show_find_anything");
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Space, ImGuiInputFlags_RouteGlobal)) {
            run("show_asset_drawer", {{"open", !m_state.asset_drawer}});
        }
    }
    draw_drawer(view_min_x, view_min_y, view_max_x, view_max_y);
    draw_find(view_min_x, view_min_y, view_max_x);
}

void QuickFind::run(const char* command, const ai::Json& args) {
    const ai::CommandResult r = m_state.ground_wait.run(m_state, m_commands, command, args);
    if (!r.ok) log_warning("editor", std::string(command) + ": " + r.error);
}

void QuickFind::choose(const FindHit& hit) {
    std::string why;
    if (!run_find_hit(hit, m_commands, m_state, &why)) log_warning("editor", "find: " + why);
}

void QuickFind::draw_find(float view_min_x, float view_min_y, float view_max_x) {
    if (m_state.find_request) {
        const std::string& words = *m_state.find_request;
        const usize n = std::min(words.size(), m_text.size() - 1);
        std::memcpy(m_text.data(), words.data(), n);
        m_text[n] = '\0';
        m_state.find_request.reset();
        m_find.search(m_text.data());
        m_pick = 0;
        m_open_find = true;
        ImGui::OpenPopup(k_find_popup);
    }
    const float font = ImGui::GetFontSize();
    const float width = std::min(font * 42.0f, std::max(font * 20.0f, view_max_x - view_min_x - font * 2.0f));
    ImGui::SetNextWindowPos(ImVec2((view_min_x + view_max_x) * 0.5f, view_min_y + font * 2.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
    if (!ImGui::BeginPopup(k_find_popup, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) return;

    // The search goes on, a little each frame (and looks again at a list that changed).
    (void)m_find.step(m_state.find_sources, k_find_seconds_a_frame);
    const std::vector<FindHit>& hits = m_find.hits();
    if (m_pick >= hits.size()) m_pick = hits.empty() ? 0 : hits.size() - 1;

    if (m_open_find) {
        ImGui::SetKeyboardFocusHere();
        m_open_find = false;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    // Up and Down move the pick (the box keeps them: they would move the keyboard's focus out of it otherwise).
    struct Keys {
        usize* pick;
        usize count;
        bool* scroll;
    } keys{&m_pick, hits.size(), &m_scroll_to_pick};
    const auto up_down = [](ImGuiInputTextCallbackData* data) -> int {
        Keys& k = *static_cast<Keys*>(data->UserData);
        if (data->EventKey == ImGuiKey_DownArrow && *k.pick + 1 < k.count) ++*k.pick;
        if (data->EventKey == ImGuiKey_UpArrow && *k.pick > 0) --*k.pick;
        *k.scroll = true;
        return 0;
    };
    const bool entered = ImGui::InputTextWithHint("##find_text", "Find things, assets, panels, commands...", m_text.data(), m_text.size(),
                                                  ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory, up_down, &keys);
    if (ImGui::IsItemEdited()) {
        m_find.search(m_text.data());
        (void)m_find.step(m_state.find_sources, k_find_seconds_a_frame); // (no frame of "Looking..." a letter)
        m_pick = 0;
    }
    // Esc closes the box at once (the text box would only give up the keyboard at the first).
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    // Enter chooses the picked one (keeping the focus in the box: ImGui gives it up on Enter).
    if (entered) {
        if (!hits.empty()) {
            const FindHit hit = hits[m_pick];
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            choose(hit);
            return;
        }
        ImGui::SetKeyboardFocusHere(-1);
    }

    if (m_text[0] == '\0') {
        ImGui::TextDisabled("Type a name: a thing in the scene, an asset, a panel, a layout, something to add, a command.");
    } else if (hits.empty()) {
        ImGui::TextDisabled("%s", m_find.done() ? "Nothing matches." : "Looking...");
    } else {
        const float row = ImGui::GetTextLineHeightWithSpacing();
        const float high = row * static_cast<float>(std::min<usize>(hits.size(), 12)) + ImGui::GetStyle().WindowPadding.y;
        if (ImGui::BeginChild("##find_hits", ImVec2(0.0f, high), ImGuiChildFlags_None)) {
            const float kind_w = font * 4.5f;
            for (usize i = 0; i < hits.size(); ++i) {
                const FindHit& h = hits[i];
                ImGui::PushID(static_cast<int>(i));
                const ImVec2 at = ImGui::GetCursorPos();
                if (ImGui::Selectable("##hit", i == m_pick, ImGuiSelectableFlags_None, ImVec2(0.0f, ImGui::GetTextLineHeight()))) {
                    const FindHit hit = h;
                    ImGui::PopID();
                    ImGui::EndChild();
                    ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                    choose(hit);
                    return;
                }
                if (i == m_pick && m_scroll_to_pick) ImGui::SetScrollHereY();
                if (!h.detail.empty()) item_note(h.detail);
                ImGui::SetCursorPos(at);
                ImGui::TextColored(kind_colour(h.kind), "%s", h.kind.c_str());
                ImGui::SameLine(at.x + kind_w);
                ImGui::TextUnformatted(h.label.c_str());
                if (!h.detail.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", h.detail.c_str());
                }
                ImGui::PopID();
            }
            m_scroll_to_pick = false;
        }
        ImGui::EndChild();
        ImGui::TextDisabled("Up, Down: pick   Enter: choose   Esc: close%s", m_find.done() ? "" : "   (looking...)");
    }
    ImGui::EndPopup();
}

void QuickFind::draw_drawer(float view_min_x, float view_min_y, float view_max_x, float view_max_y) {
    if (!m_state.asset_drawer) {
        m_drawer_was_open = false;
        m_drawer_focused = false;
        m_drawer_dragging = false;
        m_drag_left = false;
        return;
    }
    const bool opening = !m_drawer_was_open;
    m_drawer_was_open = true;
    const float font = ImGui::GetFontSize();
    const float high = std::clamp((view_max_y - view_min_y) * 0.4f, std::min(font * 12.0f, view_max_y - view_min_y), view_max_y - view_min_y);
    const ImVec2 at(view_min_x, view_max_y - high);
    const ImVec2 size(view_max_x - view_min_x, high);
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool over_it = mouse.x >= at.x && mouse.y >= at.y && mouse.x < at.x + size.x && mouse.y < at.y + size.y;
    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
    const bool dragging_asset = payload != nullptr && payload->IsDataType(k_asset_payload);
    // An asset dragged out of it (once the pointer has left it): faint, and the pointer goes through it to the
    // world under it. Inside it, a drag onto a folder of its own still moves the file there.
    if (m_drawer_dragging && dragging_asset && !over_it) m_drag_left = true;
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
    if (m_drag_left) flags |= ImGuiWindowFlags_NoInputs;
    ImGui::SetNextWindowPos(at, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    if (opening) ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, m_drag_left ? 0.3f : 1.0f);
    bool open = true;
    if (ImGui::Begin(k_drawer_window, &open, flags)) m_drawer.draw();
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    // Esc closes it, unless a box in it is being typed in (Esc leaves that first) or a menu of its own is open.
    const bool escape = focused && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !dragging_asset &&
                        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    ImGui::End();
    ImGui::PopStyleVar();

    // A drag that began in it (the item held is one of its own).
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (dragging_asset && !m_drawer_dragging && g.ActiveIdWindow != nullptr && g.ActiveIdWindow->RootWindow == window) m_drawer_dragging = true;
    bool close = !open || escape;
    if (m_drawer_dragging && !dragging_asset) {
        // Let go: once it had left the drawer it went to the world (the viewport drops it, under the faint
        // drawer too): the drawer closes, as Unreal's does. A drag kept inside it leaves it open.
        close = close || m_drag_left;
        m_drawer_dragging = false;
        m_drag_left = false;
    } else if (!m_drawer_dragging && m_drawer_focused && !focused && !opening) {
        close = true; // clicked elsewhere
    }
    m_drawer_focused = focused || m_drawer_dragging;
    if (close) run("show_asset_drawer", {{"open", false}});
}

} // namespace giant::editor
