// The Weather panel (World > Weather): the presets as buttons, then the
// scene's weather in groups that fold (clouds, wind and fog, rain and snow,
// storms, the ground now), then whether the places with a weather of their own
// are there (each is a thing in the scene: weather_zone_things.h).
// Every change is a command (set_weather, use_weather_zones, ...), so Ctrl+Z
// takes it back and Claude can do the same.
#pragma once

#include "../editor_commands.h"

#include "giant/ai/commands.h"

namespace giant::editor {

class WeatherPanel {
public:
    WeatherPanel(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    static constexpr const char* k_name = "Weather";
    void draw();

private:
    void draw_presets();
    void draw_groups(const world::Weather& w);
    void draw_zones();
    // Runs a command; a failure is logged.
    void run(const char* command, const ai::Json& args = ai::Json::object(), u64 merge_group = 0);
    // One undo step for each hold of the current widget.
    u64 edit_group() const;

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    u64 m_edit_epoch = 0;
};

} // namespace giant::editor
