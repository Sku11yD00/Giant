// What the editor's window is made of: its panels, the things the Add menu
// places, the layouts to pick from and how big the UI is drawn. A plain list
// that the panels (ui/panels.cpp) draw from, so a new feature adds itself
// with one `add_panel` or `add_placeable` call and shows up in the menus, the
// layouts and the commands (list_panels, show_panel, set_editor_layout)
// without other code changing. Which panels are open, the layout and the
// UI's size are view state: not undoable, kept between runs with the panel
// layout. No ImGui here, so tests can drive it.
#pragma once

#include "giant/ai/commands.h"
#include "giant/core/types.h"
#include "ui/theme_settings.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace giant::editor {

// Where a panel docks in the built-in layouts: the four corners round the
// viewport, the strip under it, or floating over it.
enum class DockSlot : u8 { left, left_bottom, right, right_bottom, bottom, floating };

struct PanelSpec {
    std::string name;  // its title and its name in commands; unique
    std::string menu;  // its group in the Window menu ("Scene", "World", "Tools", "Debug")
    std::string about; // one line: what it is for (the menu's tooltip, list_panels)
    DockSlot slot = DockSlot::right;
    bool open = true;  // open now (and, as added, open in the Default layout)
    int window_flags = 0; // ImGuiWindowFlags for its window
    // Draws its contents inside its window (begun and ended for it).
    std::function<void()> draw;
    // Optional: called instead while its window is open but not shown (a
    // tab behind another, or collapsed).
    std::function<void()> hidden;
    // Its button on the side rail: one icon (ui/icons.h, UTF-8). Empty: the rail shows its first letter.
    std::string icon;
};

// Something the Add menu places in front of the camera: create_entity's
// arguments (position left out), or another command's, in a group of the menu.
struct Placeable {
    std::string name;  // "Cube", "Lantern"
    std::string group; // "Shapes", "Lights"
    ai::Json args;
    // Another command that takes a `position` and returns the `id` of what it made ("": create_entity).
    std::string command = {};
};

// A layout: the panels it shows. Picking one opens those, closes the rest
// and docks them in their slots.
struct LayoutPreset {
    std::string name;
    std::string about;
    std::vector<std::string> panels; // empty: those open as added (Default)
};

// What a layout's sizes were made for: the dock space's size and the font's height, in points.
struct DockFrame {
    float width = 0.0f;
    float height = 0.0f;
    float em = 0.0f;

    bool valid() const { return width >= 100.0f && height >= 100.0f && em >= 4.0f; }
    bool operator==(const DockFrame&) const = default;
};

class EditorLayout {
public:
    EditorLayout();

    // False (nothing added) if the name is empty or taken.
    bool add_panel(PanelSpec spec);
    bool add_placeable(Placeable placeable);
    bool add_preset(LayoutPreset preset);

    const std::vector<PanelSpec>& panels() const { return m_panels; }
    std::vector<PanelSpec>& panels() { return m_panels; }
    const std::vector<Placeable>& placeables() const { return m_placeables; }
    const std::vector<LayoutPreset>& presets() const { return m_presets; }
    // The menu groups, in the order first added.
    std::vector<std::string> menus() const;
    std::vector<std::string> placeable_groups() const;

    PanelSpec* find(std::string_view name);
    const PanelSpec* find(std::string_view name) const;
    // False if there is no such panel.
    bool set_open(std::string_view name, bool open);
    // Opens it and brings its tab to the front of its place (show_panel,
    // show_assets): a panel opened behind another tab is not shown. False if
    // there is no such panel.
    bool show(std::string_view name);
    // The panels show() asked to bring forward since the last call, once.
    std::vector<std::string> take_to_front() { return std::exchange(m_to_front, {}); }

    // Opens the preset's panels and closes the others; its docking is built
    // at the next frame (take_dock_request). False if there is no such preset.
    bool apply_preset(std::string_view name);
    // The layout asked for since the last call (docking to build), once.
    std::optional<std::string> take_dock_request();
    void request_dock(std::string name) { m_dock_request = std::move(name); }
    const std::string& preset() const { return m_preset; } // the last one picked

    // What the docked places' sizes were last made for (ui/dock_layout.h), kept with them: a
    // layout kept in one window opens in proportion in another. Not valid(): not known.
    const DockFrame& dock_frame() const { return m_dock_frame; }
    void set_dock_frame(const DockFrame& frame) { m_dock_frame = frame; }

    // The UI's size: 0 is automatic (by the window's height in points and
    // the system's display scaling), else the scale itself (0.5 to 3).
    float ui_scale_setting() const { return m_ui_scale; }
    bool set_ui_scale_setting(float scale); // false if out of range
    // What the UI is drawn at in a window `points_high` points high, on a screen whose system asks
    // for text `system_scale` times as big (platform::Window::point_scale).
    float ui_scale(float points_high, float system_scale = 1.0f) const;
    static float auto_ui_scale(float points_high, float system_scale = 1.0f);
    // The same while the window is resized, or dragged to a screen with another
    // display scaling: they are followed only once they have held still for k_resize_settle_seconds (`now`, seconds), so the
    // font is not made again at each step of a drag.
    float settled_ui_scale(float points_high, double now, float system_scale = 1.0f);
    static constexpr double k_resize_settle_seconds = 0.3;
    static constexpr float k_min_ui_scale = 0.5f;
    static constexpr float k_max_ui_scale = 3.0f;

    // Every sound muted (the toolbar's speaker button, Ctrl+M, mute_sounds):
    // the mix still runs, so what plays keeps its time, only none of it
    // reaches the speakers. The setting is kept between runs; a run started
    // muted (the editor's --muted launch option: test and probe runs) is
    // muted until the person or a command sets it, and that alone is not kept.
    bool muted() const { return m_muted || m_muted_for_run; }
    bool muted_setting() const { return m_muted; } // what is kept
    void set_muted(bool on) {
        m_muted = on;
        m_muted_for_run = false;
    }
    void mute_for_run() { m_muted_for_run = true; }

    // The look: theme, accent and density (ui/theme.h; the View menu,
    // set_editor_theme). Kept with the layout.
    const ThemeSettings& theme() const { return m_theme; }
    // False (nothing changed) for a theme that is not one of themes().
    bool set_theme(const ThemeSettings& theme);

    // Kept between runs (in the panel layout's file): one "key=value" line
    // each. Unknown keys and bad values are ignored.
    std::vector<std::string> settings_lines() const;
    void read_setting_line(std::string_view line);
    // Whether a kept line was read (a layout file from before this list has none).
    bool settings_read() const { return m_settings_read; }

    // What drawing each panel costs (its contents, on the main thread), smoothed over the last 20 frames
    // or so (a panel behind another tab costs about nothing, so its number falls; a closed one keeps its
    // last). The rest under "(menu bar)", "(toolbar)", "(status bar)", "(side rail)", "(viewport)" (with
    // the play ring), "(viewport tools)" (scatter graph overlay, path pen) and "(find anything)" (with the
    // asset drawer). Shown in list_panels (`ui_ms`): which panel to look at when the UI grows slow.
    void note_ui_ms(std::string_view panel, float ms);
    float ui_ms(std::string_view panel) const;
    const std::vector<std::pair<std::string, float>>& ui_costs() const { return m_ui_costs; }

    // What list_panels says.
    ai::Json to_json() const;

private:
    std::vector<PanelSpec> m_panels;
    std::vector<Placeable> m_placeables;
    std::vector<LayoutPreset> m_presets;
    std::vector<std::string> m_default_open; // the panels open as added (the Default layout)
    std::optional<std::string> m_dock_request;
    std::vector<std::string> m_to_front;
    std::string m_preset = "Default";
    DockFrame m_dock_frame;
    float m_ui_scale = 0.0f;
    bool m_muted = false, m_muted_for_run = false;
    ThemeSettings m_theme;
    bool m_settings_read = false;
    float m_settled_high = 0.0f; // the window height the UI follows (settled_ui_scale)
    float m_settled_system = 1.0f; // and the system's display scaling with it
    float m_seen_high = 0.0f;    // those last seen, and since when
    float m_seen_system = 1.0f;
    double m_seen_since = 0.0;
    std::vector<std::pair<std::string, float>> m_ui_costs; // (few: a panel's name and its smoothed ms)
};

const char* dock_slot_name(DockSlot slot);

// The things the Add menu places by default (shapes, lights, decals, cloth,
// a mirror, hair): every one a create_entity the scene accepts.
std::vector<Placeable> default_placeables();

} // namespace giant::editor
