#include "panel_sections.h"

#include "editor_commands.h"
#include "physics_state.h"
#include "play_state.h"

#include <algorithm>

namespace giant::editor {

bool PanelSections::add(std::string_view panel, PanelSection section) {
    if (panel.empty() || section.title.empty() || !section.draw) return false;
    if (std::any_of(m_sections.begin(), m_sections.end(),
                    [&](const Entry& e) { return e.panel == panel && e.section.title == section.title; })) {
        return false;
    }
    if (section.icon == nullptr) section.icon = "";
    const auto at = std::upper_bound(m_sections.begin(), m_sections.end(), section.order,
                                     [](i32 order, const Entry& e) { return order < e.section.order; });
    m_sections.insert(at, Entry{std::string(panel), std::move(section)});
    return true;
}

bool PanelSections::remove(std::string_view panel, std::string_view title) {
    return std::erase_if(m_sections, [&](const Entry& e) { return e.panel == panel && e.section.title == title; }) != 0;
}

std::vector<const PanelSection*> PanelSections::of(std::string_view panel) const {
    std::vector<const PanelSection*> out;
    for (const Entry& e : m_sections) {
        if (e.panel == panel) out.push_back(&e.section);
    }
    return out;
}

bool TestActions::add(TestAction action) {
    if (action.name.empty() || action.command.empty()) return false;
    if (std::any_of(m_actions.begin(), m_actions.end(), [&](const TestAction& a) { return a.name == action.name; })) return false;
    if (action.icon == nullptr) action.icon = "";
    if (action.group.empty()) action.group = "Other";
    m_actions.push_back(std::move(action));
    return true;
}

bool TestActions::remove(std::string_view name) {
    return std::erase_if(m_actions, [&](const TestAction& a) { return a.name == name; }) != 0;
}

std::vector<std::string> TestActions::groups() const {
    std::vector<std::string> out;
    for (const TestAction& a : m_actions) {
        if (std::find(out.begin(), out.end(), a.group) == out.end()) out.push_back(a.group);
    }
    return out;
}

std::string TestActions::refusal(const TestAction& action, const EditorState& state) {
    if (action.needs_play && (state.play == nullptr || !state.play->playing())) return "Press Play first. In play, F7 pauses and gives the mouse back.";
    if (action.needs_run && (state.play == nullptr || !state.play->playing()) && (state.physics == nullptr || !state.physics->simulating())) {
        return "Press Play or Simulate first. In play, F7 pauses and gives the mouse back.";
    }
    if (action.needs_pick && state.scene.find(state.selected) == nullptr) return "Pick something first.";
    return {};
}

ai::Json TestActions::args_for(const TestAction& action, const EditorState& state) {
    ai::Json args = action.args;
    const Vec3 ahead = rotate(quat_from_euler({state.camera.pitch_degrees, state.camera.yaw_degrees, 0.0f}), Vec3{0.0f, 0.0f, -1.0f});
    const auto fill = [&](const auto& self, ai::Json& v) -> void {
        if (v.is_string()) {
            const std::string text = v.get<std::string>();
            if (text == "{picked}") v = state.selected;
            if (text == "{camera}") v = ai::Json::array({state.camera.position.x, state.camera.position.y, state.camera.position.z});
            if (text == "{ahead}") v = ai::Json::array({ahead.x, ahead.y, ahead.z});
        } else if (v.is_structured()) {
            for (ai::Json& inner : v) self(self, inner);
        }
    };
    fill(fill, args);
    return args;
}

} // namespace giant::editor
