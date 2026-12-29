#include "panels.h"

#include "../mesh_library.h"
#include "../path_draw_tool.h"
#include "../terrain_brush_tool.h"
#include "../viewport_pick.h"
#include "../mesh_collision.h"
#include "../photo_mode.h"
#include "../physics_state.h"
#include "../rope_state.h"
#include "../play_state.h"
#include "../people_routines.h"
#include "../people_senses.h"
#include "../people_travel.h"
#include "../clock_state.h"
#include "../game_saves.h"
#include "../world_streaming.h"

#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/sim/swing.h"
#include "giant/world/prefab.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/people.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/scene.h"
#include "giant/world/water.h"
#include "giant/world/effects.h"
#include "../effects_state.h"
#include "../water_falls.h"
#include "../water_rocks.h"
#include "../water_wake.h"
#include "../hair_state.h"

#include "bars.h"
#include "command_section.h"
#include "weather_zone_things.h"
#include "cards.h"
#include "destruction_panel.h"
#include "entity_kinds.h"
#include "icons.h"
#include "look.h"
#include "scatter_items.h"
#include "setting_tips.h"

#include <imgui.h>
#include <imgui_internal.h> // DockBuilder (the layouts), settings handlers

#include "giant/core/assert.h"

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

constexpr const char* k_outliner = "Outliner";
constexpr const char* k_details = "Details";
constexpr const char* k_lighting = "Lighting";
constexpr const char* k_terrain = "Terrain";
constexpr const char* k_scatter = "Scatter";
constexpr const char* k_water = "Water";
constexpr const char* k_effects = "Effects";
constexpr const char* k_people = "People";
constexpr const char* k_picture = "Picture";
constexpr const char* k_game = "Game";
constexpr const char* k_chat = "Chat";
constexpr const char* k_assets = "Assets";
constexpr const char* k_log = "Log";
constexpr const char* k_commands = "Commands";
constexpr const char* k_engine = "Engine";

// Each built-in panel's icon on the side rail (a panel from elsewhere sets PanelSpec::icon itself).
const char* panel_icon(std::string_view name) {
    struct Named {
        std::string_view name;
        const char* icon;
    };
    static constexpr Named k_icons[] = {
        {"Outliner", icons::list},          {"Details", icons::sliders_horizontal}, {"Lighting", icons::sun},
        {"Terrain", icons::mountain},       {"Scatter", icons::trees},              {"Scatter graph", icons::waypoints},
        {"Timeline", icons::clapperboard},  {"Water", icons::waves},                {"Effects", icons::sparkles},
        {"People", icons::users},           {"Chat", icons::message_square},        {"Commands", icons::terminal},
        {"Assets", icons::folder},          {"Log", icons::file},                   {"Engine", icons::gauge},
        {"Profiler", icons::activity},      {"Weather", icons::cloud},                {"Picture", icons::image},                  {"Game", icons::gamepad_2},
        {"Destruction", icons::hammer},
    };
    for (const Named& n : k_icons) {
        if (n.name == name) return n.icon;
    }
    return "";
}
constexpr float k_question_width = 520.0f; // a question window's (draw_questions)

const char* const k_levels[] = {"trace", "info", "warning", "error"};

ImVec4 level_color(LogLevel level) {
    switch (level) {
    case LogLevel::error: return {1.0f, 0.45f, 0.4f, 1.0f};
    case LogLevel::warning: return {1.0f, 0.8f, 0.35f, 1.0f};
    case LogLevel::trace: return {0.6f, 0.6f, 0.6f, 1.0f};
    default: return {0.9f, 0.9f, 0.9f, 1.0f};
    }
}

bool contains_ignoring_case(const std::string& text, const std::string& needle) {
    if (needle.empty()) {
        return true;
    }
    const auto it = std::search(text.begin(), text.end(), needle.begin(), needle.end(),
                                [](char a, char b) {
                                    const auto lower = [](char c) {
                                        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32)
                                                                      : c;
                                    };
                                    return lower(a) == lower(b);
                                });
    return it != text.end();
}

} // namespace

EditorPanels::EditorPanels(ai::CommandRegistry& commands, EditorState& state, const LogHistory& log)
    : m_commands(commands), m_state(state), m_log(log), m_viewport(commands, state), m_scatter_graph(commands, state), m_timeline(commands, state), m_destruction(commands, state), m_assets(commands, state), m_quick(commands, state),
      m_leaks(commands), m_profiler(commands, state), m_weather(commands, state), m_building(commands, state), m_commands_panel(commands, state),
      m_file_menu(commands, state,
                  {[this] { return work_unsaved(); }, [this] { return m_commands.execute("save_world", ai::Json::object(), {0, true}).ok; },
                   [this] { return in_world(); }, [this] { m_save_as = true; }}) {
    // Every panel, in one list (editor_layout.h): a new one is one more line here (or an add_panel from
    // its own file), and it is in the Window menu, the layouts and list_panels/show_panel by itself.
    EditorLayout& layout = m_state.layout;
    const auto add = [&layout](const char* name, const char* menu, DockSlot slot, const char* about, std::function<void()> draw,
                               bool open = true) {
        PanelSpec spec;
        spec.name = name;
        spec.icon = panel_icon(name);
        spec.menu = menu;
        spec.slot = slot;
        spec.about = about;
        spec.open = open;
        spec.draw = std::move(draw);
        const bool added = layout.add_panel(std::move(spec));
        GIANT_ASSERT(added, "two panels of one name");
    };
    add(k_outliner, "Scene", DockSlot::left, "Everything in the scene: pick one to edit it.", [this] { draw_outliner(); });
    add(k_details, "Scene", DockSlot::right, "The picked thing's settings.", [this] { draw_properties(); });
    add(k_lighting, "World", DockSlot::left_bottom, "Sun, sky and the time of day.", [this] {
        draw_lighting();
        draw_clock();
    });
    add(WeatherPanel::k_name, "World", DockSlot::left_bottom, "Clouds, wind, fog, rain, snow and storms, and places with a weather of their own.",
        [this] { m_weather.draw(); });
    add(k_picture, "World", DockSlot::left_bottom, "How the picture is made: tone, bloom, colour grading, HDR, depth of field and grime.", [this] { draw_picture(); });
    add(k_terrain, "World", DockSlot::left_bottom, "The ground: brush, layers and the ground recipe.", [this] {
        draw_terrain_brush();
        draw_terrain_layers();
        draw_ground_recipe();
    });
    add(k_scatter, "World", DockSlot::left_bottom, "Plants and rocks spread over the ground.", [this] { draw_scatter(); });
    add(ScatterGraphPanel::k_name, "World", DockSlot::bottom,
        "A scatter layer's graph as wired boxes, its points shown live, and the scatter brush.",
        [this] { m_scatter_graph.draw(); }, false);
    add(TimelinePanel::k_name, "Scene", DockSlot::bottom,
        "A cutscene's camera keys, tracks, clips and sounds along a time ruler: scrub, key, move and delete.",
        [this] { m_timeline.draw(); }, false);
    add(k_water, "World", DockSlot::left_bottom, "Lakes, rivers and the sea.", [this] { draw_water(); });
    add(k_effects, "World", DockSlot::left_bottom, "Effects running, and buttons to play each once.", [this] { draw_effects(); });
    add(DestructionPanel::k_name, "World", DockSlot::left_bottom, "Breaking, blasts and fire: how much at once, dust, marks and smoke.",
        [this] { m_destruction.draw(); }, false);
    add_breaking_card(commands, state);
    add(k_people, "World", DockSlot::right_bottom, "The people: who they are, what they do and why.", [this] { draw_people(); });
    add(k_game, "World", DockSlot::right_bottom, "The game's own rules: falling, subtitles, bullets, footsteps, what people notice, crowds.",
        {}, false);
    add(k_chat, "Tools", DockSlot::right_bottom, "Talk with Claude, who can drive the editor.", [this] { draw_chat(); });
    add(k_commands, "Tools", DockSlot::right_bottom, "Undo history and every command.", [this] { m_commands_panel.draw(); });
    add(k_assets, "Scene", DockSlot::bottom, "The models, textures, sounds and worlds in the working folder: double-click to use one.",
        [this] { m_assets.draw(); });
    add(k_log, "Debug", DockSlot::bottom, "Messages, warnings and errors.", [this] { draw_log(); });
    add(k_engine, "Debug", DockSlot::bottom, "Frame times, GPU passes and counts.", [this] { draw_engine(m_frame); });
    add(BuildingPanel::k_name, "Scene", DockSlot::left_bottom,
        "Building sets of modular pieces (their roles and module) and what the Build tool's next building gets.",
        [this] { m_building.draw(); }, false);
    add(ProfilerPanel::k_name, "Debug", DockSlot::bottom,
        "The last 600 frames as bars split by what each was spent on, hitches caught, a frame's phases and GPU passes.",
        [this] { m_profiler.draw(); }, false);
    add(LeakPanel::k_name, "Debug", DockSlot::bottom, "Memory made and never let go: snapshots of what is held, and what grew between them.",
        [this] { m_leaks.draw(); }, false);
    m_file_menu.add({"Snapshots", "What the editor holds in memory, noted down and compared: finds what is never let go.", {}, [this] {
        // (Each shows its answer in the Leak finder panel.)
        const auto show = [this] { run("show_panel", {{"name", LeakPanel::k_name}, {"open", true}}); };
        if (ImGui::IsWindowAppearing()) m_leaks.refresh();
        if (ImGui::MenuItem("Take a snapshot")) {
            m_leaks.take();
            show();
        }
        item_help("Take a snapshot", "Notes everything the editor holds in memory now. To find a leak, take one, do something, take another.");
        if (ImGui::MenuItem("Compare", nullptr, false, m_leaks.kept() >= 2)) {
            m_leaks.compare();
            show();
        }
        item_help("Compare", m_leaks.kept() >= 2 ? "What grew from the first snapshot to the last." : "Take two snapshots first.");
        if (ImGui::MenuItem("Forget all", nullptr, false, m_leaks.kept() > 0)) m_leaks.clear();
        item_help("Forget all", "Empties the list, to start on something else.");
    }});
    // (Not every frame: whenever it is next looked at, the chat's box takes the keys only when asked.)
    layout.find(k_chat)->hidden = [this] { m_chat_focus = false; };
    layout.find(ScatterGraphPanel::k_name)->hidden = [this] { m_scatter_graph.hidden(); };
    layout.find(TimelinePanel::k_name)->hidden = [this] { m_timeline.hidden(); };
    // (No keyboard navigation in it: Space, the arrows, Home and End are the timeline's own keys.)
    layout.find(TimelinePanel::k_name)->window_flags = ImGuiWindowFlags_NoNavInputs;

    layout.add_preset({"Big viewport", "Only the outliner, the details and the assets: the most room for the scene.", {k_outliner, k_details, k_assets}});
    layout.add_preset({"World building",
                       "The ground, plants, water and light beside the scene.",
                       {k_outliner, k_details, k_lighting, WeatherPanel::k_name, k_picture, k_terrain, k_scatter, k_water, k_assets, k_log}});
    layout.add_preset({"Debug", "The log, commands and engine numbers.", {k_outliner, k_details, k_log, k_commands, k_engine}});
    for (Placeable& p : default_placeables()) (void)layout.add_placeable(std::move(p));
    add_engine_sections(m_commands, m_state);
    add_engine_placed_cards(m_commands, m_state);
    for (PlacedCard& card : weather_zone_cards(m_state)) (void)m_state.placed.add_card("weather_zone", std::move(card));

    // Which panels are open, the layout and the UI's size, kept in the layout's file.
    if (ImGui::GetCurrentContext() != nullptr) {
        ImGuiSettingsHandler handler;
        handler.TypeName = "GiantEditor";
        handler.TypeHash = ImHashStr("GiantEditor");
        // (The layout, not the panels: ImGui writes the file as its context is destroyed, after the panels.)
        handler.UserData = &layout;
        handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler* h, const char* name) -> void* {
            return std::strcmp(name, "Layout") == 0 ? h->UserData : nullptr;
        };
        handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
            static_cast<EditorLayout*>(entry)->read_setting_line(line);
        };
        handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* out) {
            out->appendf("[%s][Layout]\n", h->TypeName);
            for (const std::string& line : static_cast<const EditorLayout*>(h->UserData)->settings_lines()) out->appendf("%s\n", line.c_str());
            out->append("\n");
        };
        ImGui::AddSettingsHandler(&handler);
    }
}

u64 EditorPanels::layout_signature() const {
    // (No allocation: a hash of what is kept.)
    u64 h = 1469598103934665603ull;
    const auto mix = [&h](u64 v) { h = (h ^ v) * 1099511628211ull; };
    for (const PanelSpec& p : m_state.layout.panels()) mix(p.open ? 1u : 2u);
    float scale = m_state.layout.ui_scale_setting();
    u32 bits = 0;
    std::memcpy(&bits, &scale, sizeof bits);
    mix(bits);
    mix(std::hash<std::string>{}(m_state.layout.preset()));
    mix(m_state.layout.muted_setting() ? 3u : 4u);
    return h;
}

void EditorPanels::run(const char* command, const ai::Json& args, u64 merge_group) {
    const ai::CommandResult result = m_commands.execute(command, args, {merge_group, true});
    if (!result.ok) {
        log_warning("editor", std::string(command) + ": " + result.error);
    }
}

u64 EditorPanels::edit_group() const {
    return (static_cast<u64>(ImGui::GetItemID()) << 32) | m_edit_epoch;
}

void EditorPanels::draw(const FrameInfo& frame) {
    m_frame = frame;
    EditorLayout& layout = m_state.layout;
    m_viewport.placed().begin_frame();
    if (in_world()) m_left_unsaved = unsaved();
    // The bars first: the dock space fills what they leave.
    using Clock = std::chrono::steady_clock;
    const auto ms_since = [](Clock::time_point t) { return std::chrono::duration<float, std::milli>(Clock::now() - t).count(); };
    Clock::time_point from_bar = Clock::now();
    const auto bar_done = [&](std::string_view name) {
        layout.note_ui_ms(name, ms_since(from_bar));
        from_bar = Clock::now();
    };
    draw_menu_bar();
    bar_done("(menu bar)");
    draw_toolbar();
    bar_done("(toolbar)");
    draw_status_bar();
    bar_done("(status bar)");
    draw_rail();
    bar_done("(side rail)");
    // (Asked before the dock space is drawn, which gives it this window's size.)
    DockFrame kept_docks;
    if (!m_layout_built && layout.settings_read() && !layout.dock_frame().valid()) {
        // A layout kept before its sizes were known: made for a window about a bar or three higher.
        kept_dockspace_size(kept_docks.width, kept_docks.height);
        kept_docks.em = ImGui::GetStyle().FontSizeBase * layout.ui_scale(kept_docks.height * 1.08f);
    }
    const ImGuiID dockspace =
        ImGui::DockSpaceOverViewport(0, nullptr, ImGuiDockNodeFlags_PassthruCentralNode);
    const bool asked = layout.take_dock_request().has_value();
    if (asked || (!m_layout_built && !layout.settings_read())) {
        build_default_layout(dockspace); // asked for, a first run, or a layout from before these panels
    } else {
        follow_window(dockspace, kept_docks);
    }
    m_layout_built = true;
    ImVec2 view_min(0.0f, 0.0f);
    ImVec2 view_max = ImGui::GetIO().DisplaySize;
    if (const ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(dockspace)) {
        view_min = central->Pos;
        view_max = ImVec2(central->Pos.x + central->Size.x, central->Pos.y + central->Size.y);
        const Clock::time_point view_from = Clock::now();
        m_viewport.draw(view_min.x, view_min.y, view_max.x, view_max.y);
        draw_play_ring(view_min.x, view_min.y, view_max.x, view_max.y);
        layout.note_ui_ms("(viewport)", ms_since(view_from));
    }
    {
        const ImVec2 all = ImGui::GetIO().DisplaySize;
        if (all.x > 0.0f && all.y > 0.0f && view_max.x > view_min.x && view_max.y > view_min.y) {
            m_state.view_area[0] = std::clamp(view_min.x / all.x, 0.0f, 1.0f);
            m_state.view_area[1] = std::clamp(view_min.y / all.y, 0.0f, 1.0f);
            m_state.view_area[2] = std::clamp(view_max.x / all.x, 0.0f, 1.0f);
            m_state.view_area[3] = std::clamp(view_max.y / all.y, 0.0f, 1.0f);
        }
    }
    if (!m_state.game_mode) {
        const PanelSpec* graph_panel = layout.find(ScatterGraphPanel::k_name);
        const Clock::time_point overlays_from = Clock::now();
        m_scatter_graph.draw_overlay(graph_panel != nullptr && graph_panel->open);
        draw_path_pen();
        layout.note_ui_ms("(viewport tools)", ms_since(overlays_from));
    }

    // Global shortcuts, unless a text field has the keyboard.
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z, ImGuiInputFlags_RouteGlobal)) {
        run("undo");
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y, ImGuiInputFlags_RouteGlobal) ||
        ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z, ImGuiInputFlags_RouteGlobal)) {
        run("redo");
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteGlobal)) {
        save();
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_M, ImGuiInputFlags_RouteGlobal)) {
        run("mute_sounds", {{"on", !m_state.layout.muted()}});
    }

    // show_scatter_graph asked: its panel brought forward (its tab picked) until it takes the request.
    const ScatterGraphView& graph_view = m_state.scatter_graph_view;
    if (graph_view.serial != m_scatter_graph_asked) {
        m_scatter_graph_asked = graph_view.serial;
        m_scatter_graph_focus = 30; // (given up after: the window may not appear at once)
    }
    if (m_scatter_graph_focus > 0) {
        --m_scatter_graph_focus;
        if (graph_view.taken == graph_view.serial) {
            m_scatter_graph_focus = 0;
        } else if (ImGui::FindWindowByName(ScatterGraphPanel::k_name) != nullptr) {
            ImGui::SetWindowFocus(ScatterGraphPanel::k_name);
        }
    }
    for (PanelSpec& panel : layout.panels()) {
        if (!panel.open) continue;
        const Clock::time_point from = Clock::now();
        dock_new_panel(panel);
        const bool shown = ImGui::Begin(panel.name.c_str(), &panel.open, panel.window_flags);
        // Its tab (or title bar) explains the panel when hovered (Begin leaves it as the last item).
        item_help(panel.name, panel.about);
        if (shown) {
            // Sliders leave the label at their right its room, however narrow the panel.
            ImGui::PushItemWidth(labelled_width(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize()));
            if (panel.draw) panel.draw();
            draw_sections(panel.name);
            ImGui::PopItemWidth();
        } else if (panel.hidden) {
            panel.hidden();
        }
        ImGui::End();
        layout.note_ui_ms(panel.name, ms_since(from));
    }
    // (A preview the timeline holds ends with its panel, or another scene.)
    const PanelSpec* timeline_panel = layout.find(TimelinePanel::k_name);
    m_timeline.follow(timeline_panel != nullptr && timeline_panel->open);
    {
        const Clock::time_point quick_from = Clock::now();
        m_quick.draw(view_min.x, view_min.y, view_max.x, view_max.y); // over the panels
        layout.note_ui_ms("(find anything)", ms_since(quick_from)); // and the asset drawer
    }
    // A panel shown since (show_panel, show_assets): its tab in front, over the fresh layout's choice in its place,
    // until it has stayed in front a few frames (a tab bar picks each tab newly added to it).
    for (std::string& name : m_state.layout.take_to_front()) {
        std::erase_if(m_shown_tabs, [&name](const ShownTab& t) { return t.name == name; });
        m_shown_tabs.push_back({std::move(name), m_frame_number + 60, 0});
    }
    // Brings a panel's tab to the front of its place (true once it is). Only where the keyboard focus is in that
    // place does the focus move with it (a tab bar keeps the focused window's tab chosen); elsewhere the tab is
    // chosen without taking the focus from what is being typed in or dragged. A floating panel is raised.
    const auto in_front = [](const std::string& name) {
        ImGuiWindow* w = ImGui::FindWindowByName(name.c_str());
        if (w == nullptr) return false;
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        if (w->DockNode == nullptr) {
            if (!w->WasActive) return false;
            if (g.ActiveId == 0) ImGui::FocusWindow(w);
            return g.ActiveId == 0;
        }
        ImGuiTabBar* bar = w->DockNode->TabBar;
        if (bar == nullptr) return false;
        bar->NextScrollToTabId = w->TabId; // (among more tabs than fit, its own in sight: a chosen tab is not by itself)
        if (bar->SelectedTabId == w->TabId) return true;
        const bool focus_here = g.NavWindow != nullptr && g.NavWindow->RootWindow != nullptr &&
                                g.NavWindow->RootWindow->DockNode == w->DockNode;
        if (focus_here) {
            // (Not mid-drag or mid-typing: the focus moves to it, which would end that.)
            if (g.ActiveId == 0) {
                bar->NextSelectedTabId = w->TabId;
                ImGui::FocusWindow(w);
            }
        } else {
            bar->SelectedTabId = w->TabId;
            w->DockNode->SelectedTabId = w->TabId;
        }
        return false;
    };
    std::erase_if(m_shown_tabs, [&](ShownTab& t) {
        const PanelSpec* panel = m_state.layout.find(t.name);
        if (panel == nullptr || !panel->open || m_frame_number > t.until) return true;
        t.frames_in_front = in_front(t.name) ? t.frames_in_front + 1 : 0;
        return t.frames_in_front >= 3;
    });
    // A fresh layout: each place shows its first panel's tab (Assets, not the Log, under the viewport),
    // chosen in its tab bar over the layout's first few frames, while the windows are docked there.
    if (!m_front_tabs.empty()) {
        std::erase_if(m_front_tabs, [this, &in_front](const std::string& name) {
            const PanelSpec* panel = m_state.layout.find(name);
            if (panel == nullptr || !panel->open || m_frame_number > m_front_tabs_until) return true;
            // (Not over a panel shown in the same place.)
            for (const ShownTab& t : m_shown_tabs) {
                const PanelSpec* shown = m_state.layout.find(t.name);
                if (shown != nullptr && shown->slot == panel->slot) return true;
            }
            (void)in_front(name);
            return false;
        });
    }
    ++m_frame_number;
    if (m_show_demo) ImGui::ShowDemoWindow(&m_show_demo);
    // Open panels, the layout and the UI's size are kept with the layout.
    const u64 kept = layout_signature();
    if (kept != m_kept_signature) {
        m_kept_signature = kept;
        ImGui::MarkIniSettingsDirty();
    }
    draw_questions();
    m_file_menu.draw();
    draw_noted_tip();

    if (!ImGui::IsAnyItemActive()) {
        ++m_edit_epoch; // the next edit starts a new undo step
    }
}

namespace {

struct QuestionButton {
    const char* label;
    bool waits; // a yes: it can be pressed only a moment after the question appeared
};

// A question put to the person in the middle of the editor's window: `body` draws what is asked,
// then the buttons. The button pressed (its place), or -1. `ready`: the buttons that wait can be
// pressed. (It does not take the keyboard or the mouse's click as it appears: what was being
// typed or pressed elsewhere is not an answer.)
template <typename Body>
int question_window(const char* title, const std::string& key, bool ready, const Body& body, std::initializer_list<QuestionButton> buttons) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(k_question_width, 0.0f), ImGuiCond_Always);
    int pressed = -1;
    if (ImGui::Begin(title, nullptr,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
        ImGui::PushID(key.c_str());
        body();
        ImGui::Spacing();
        int place = 0;
        for (const QuestionButton& button : buttons) {
            if (place > 0) {
                ImGui::SameLine();
            }
            // (Not at once: time to read what is asked, and no click already on its way lands here.)
            const bool can = ready || !button.waits;
            ImGui::BeginDisabled(!can);
            if (ImGui::Button(button.label) && can) {
                pressed = place;
            }
            ImGui::EndDisabled();
            ++place;
        }
        ImGui::PopID();
    }
    ImGui::End();
    return pressed;
}

} // namespace

// What a command asked the person: theirs to answer, here and nowhere else (not a command: a
// command may come from the chat's AI, an MCP client or a script). One question at a time.
void EditorPanels::draw_questions() {
    const ChatGate::Request* change = m_state.chat_gate.answered() ? nullptr : m_state.chat_gate.request();
    if (m_state.mods_scripts_request) {
        draw_mods_scripts_request();
    } else if (m_state.scripts_request) {
        draw_scripts_request();
    } else if (change != nullptr) {
        draw_chat_request(*change);
    } else {
        m_question.clear();
    }
}

// Whether the question `key` has been shown for `seconds` (its yes can be pressed then).
bool EditorPanels::question_ready(const std::string& key, double seconds) {
    if (m_question != key) {
        m_question = key;
        m_question_at = ImGui::GetTime();
    }
    return ImGui::GetTime() - m_question_at >= seconds;
}

namespace {
constexpr const char* k_script_warning = "A script is a program. It runs with your own rights: it can read and change your files and use the "
                                         "network, not only change the game.";
}

// A mod's scripts a command asked to have allowed (EditorState::mods_scripts_request).
void EditorPanels::draw_mods_scripts_request() {
    const ModsScriptsRequest request = *m_state.mods_scripts_request;
    const std::string key = "mod\n" + request.world + "\n" + request.mod;
    const int pressed = question_window(
        "Allow this mod's scripts?", key, question_ready(key, k_scripts_ask_seconds),
        [&request] {
            ImGui::TextWrapped("The mod \"%s\" of the world in", request.mod.c_str());
            ImGui::TextWrapped("%s", request.world.c_str());
            ImGui::TextWrapped("wants to run scripts on this machine.");
            ImGui::Spacing();
            ImGui::TextWrapped("%s Allow it only if you trust who made this mod.", k_script_warning);
        },
        {{"Don't allow", false}, {"Allow this mod's scripts", true}});
    if (pressed >= 0) {
        log_info("editor", answer_mods_scripts_request(m_state, pressed == 1));
        m_question.clear(); // (asked again, even at once, it is a new question: its yes waits anew)
    }
}

// A script file a command asked to load (EditorState::scripts_request).
void EditorPanels::draw_scripts_request() {
    const std::string file = *m_state.scripts_request;
    const std::string key = "scripts\n" + file;
    const int pressed = question_window(
        "Load these scripts?", key, question_ready(key, k_scripts_ask_seconds),
        [&file] {
            ImGui::TextWrapped("A command asked the editor to load and run the scripts in");
            ImGui::TextWrapped("%s", file.c_str());
            ImGui::Spacing();
            ImGui::TextWrapped("%s Load it only if it is yours, or you trust who made it. Once you allow it, this file can be "
                               "loaded again without asking until you close the editor.",
                               k_script_warning);
        },
        {{"Don't load", false}, {"Load these scripts", true}});
    if (pressed >= 0) {
        log_info("editor", answer_scripts_request(m_state, pressed == 1));
        m_question.clear();
    }
}

// A command of Claude's that changes something, held until the person has answered (ChatGate).
void EditorPanels::draw_chat_request(const ChatGate::Request& request) {
    const std::string key = "chat\n" + std::to_string(request.serial);
    const bool ready = question_ready(key, k_change_ask_seconds);
    if (m_change_measured != request.serial) {
        // (Once a question, not every frame: the arguments may be long.)
        m_change_measured = request.serial;
        const float wrap = k_question_width - 2.0f * ImGui::GetStyle().WindowPadding.x - ImGui::GetStyle().ScrollbarSize -
                           2.0f * ImGui::GetStyle().FramePadding.x;
        m_change_height = std::min(ImGui::CalcTextSize(request.args.c_str(), nullptr, false, wrap).y + 2.0f * ImGui::GetStyle().WindowPadding.y, 260.0f);
    }
    const float height = m_change_height;
    const int pressed = question_window(
        "Let Claude do this?", key, ready,
        [&request, height] {
            ImGui::TextWrapped("Claude wants to run the command");
            ImGui::TextColored({0.55f, 0.8f, 1.0f, 1.0f}, "%s", request.command.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", request.about.c_str());
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::TextUnformatted("with:");
            // (All of it can be read: scrolled when it is long.)
            if (ImGui::BeginChild("args", ImVec2(0.0f, height), ImGuiChildFlags_Borders)) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(request.args.c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndChild();
            if (request.args_hidden > 0) {
                ImGui::TextColored(level_color(LogLevel::warning), "The rest is too long to show here: %llu more bytes.",
                                   static_cast<unsigned long long>(request.args_hidden));
            }
            ImGui::Spacing();
            ImGui::TextWrapped("Changes to the scene can be undone afterwards; changes to files cannot.");
        },
        {{"Don't allow", false}, {"Allow", true}, {"Allow everything for this message", true}});
    if (pressed >= 0) {
        m_state.chat_gate.answer(pressed >= 1, pressed == 2);
        m_question.clear();
    }
}

namespace {

// What the docked places have to fit now.
DockFrame dock_frame_now() {
    // (What this frame's bars leave: WorkSize has last frame's, and on the first none at all.)
    const ImVec2 size = static_cast<const ImGuiViewportP*>(ImGui::GetMainViewport())->GetBuildWorkRect().GetSize();
    return {size.x, size.y, ImGui::GetFontSize()};
}

} // namespace

void EditorPanels::follow_window(unsigned int dockspace_id, const DockFrame& kept) {
    DockFrame made_for = m_state.layout.dock_frame();
    const ImVec2 window = ImGui::GetMainViewport()->Size;
    if (m_dock_follower.follow(dockspace_id, made_for, dock_frame_now(), kept, window.x, window.y, ImGui::GetTime())) {
        ImGui::MarkIniSettingsDirty();
    }
    m_state.layout.set_dock_frame(made_for);
}

void EditorPanels::build_default_layout(unsigned int dockspace_id) {
    // Columns left and right of the viewport, a strip under it; each column parts in two (top and
    // bottom) only where both halves have an open panel, so no empty space is left.
    const auto any_open = [this](DockSlot slot) {
        for (const PanelSpec& p : m_state.layout.panels()) {
            if (p.open && p.slot == slot) return true;
        }
        return false;
    };
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    const DockFrame frame = dock_frame_now();
    ImGui::DockBuilderSetNodeSize(dockspace_id, ImVec2(frame.width, frame.height));
    const DockSizes sizes = default_dock_sizes(frame);
    m_state.layout.set_dock_frame(frame);
    ImGuiID center = dockspace_id;
    ImGuiID slots[6] = {};
    if (any_open(DockSlot::left) || any_open(DockSlot::left_bottom)) {
        const ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.2f, nullptr, &center);
        ImGui::DockBuilderGetNode(left)->SizeRef.x = sizes.left;
        slots[static_cast<int>(DockSlot::left)] = left;
        slots[static_cast<int>(DockSlot::left_bottom)] = left;
        if (any_open(DockSlot::left) && any_open(DockSlot::left_bottom)) {
            ImGuiID top = left;
            slots[static_cast<int>(DockSlot::left_bottom)] = ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.55f, nullptr, &top);
            slots[static_cast<int>(DockSlot::left)] = top;
        }
    }
    if (any_open(DockSlot::right) || any_open(DockSlot::right_bottom)) {
        const ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.26f, nullptr, &center);
        ImGui::DockBuilderGetNode(right)->SizeRef.x = sizes.right;
        slots[static_cast<int>(DockSlot::right)] = right;
        slots[static_cast<int>(DockSlot::right_bottom)] = right;
        if (any_open(DockSlot::right) && any_open(DockSlot::right_bottom)) {
            ImGuiID top = right;
            slots[static_cast<int>(DockSlot::right_bottom)] = ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.45f, nullptr, &top);
            slots[static_cast<int>(DockSlot::right)] = top;
        }
    }
    if (any_open(DockSlot::bottom)) {
        const ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.26f, nullptr, &center);
        ImGui::DockBuilderGetNode(bottom)->SizeRef.y = sizes.bottom;
        slots[static_cast<int>(DockSlot::bottom)] = bottom;
    }
    bool front_chosen[6] = {};
    m_front_tabs.clear();
    m_front_tabs_until = m_frame_number + 10;
    for (const PanelSpec& p : m_state.layout.panels()) {
        const ImGuiID node = slots[static_cast<int>(p.slot)];
        if (node == 0) continue;
        ImGui::DockBuilderDockWindow(p.name.c_str(), node);
        // Each place shows its first open panel's tab (in the order added: Assets before Log under the viewport).
        bool& chosen = front_chosen[static_cast<int>(p.slot)];
        if (p.open && !chosen) {
            chosen = true;
            m_front_tabs.push_back(p.name); // (brought forward once the windows are docked: draw())
        }
    }
    ImGui::DockBuilderFinish(dockspace_id);
}

void EditorPanels::dock_new_panel(const PanelSpec& panel) {
    const char* name = panel.name.c_str();
    if (ImGui::FindWindowByName(name) != nullptr || ImGui::FindWindowSettingsByID(ImHashStr(name)) != nullptr) return;
    // Where the saved layout (or this session) has a panel of the same place.
    const auto dock_of = [](const PanelSpec& p) -> ImGuiID {
        if (const ImGuiWindow* w = ImGui::FindWindowByName(p.name.c_str())) return w->DockId;
        const ImGuiWindowSettings* saved = ImGui::FindWindowSettingsByID(ImHashStr(p.name.c_str()));
        return saved != nullptr ? saved->DockId : 0;
    };
    for (const PanelSpec& beside : m_state.layout.panels()) {
        if (&beside == &panel || !beside.open || beside.slot != panel.slot) continue;
        const ImGuiID dock = dock_of(beside);
        const ImGuiDockNode* node = dock != 0 ? ImGui::DockBuilderGetNode(dock) : nullptr;
        if (node == nullptr) continue;
        ImGui::SetNextWindowDockID(dock);
        // (A tab bar picks each tab newly added to it: the one in front stays there.)
        for (const PanelSpec& p : m_state.layout.panels()) {
            if (node->SelectedTabId == ImHashStr("#TAB", 0, ImHashStr(p.name.c_str()))) m_shown_tabs.push_back({p.name, m_frame_number + 60, 0});
        }
        return;
    }
}

void EditorPanels::save() {
    if (in_world()) {
        run("save_world");
    } else {
        m_save_as = true; // no world yet: asks for a folder to make one in (the toolbar's popup)
    }
}

void EditorPanels::draw_menu_bar() {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    if (ImGui::BeginMenu("File")) {
        m_file_menu.draw_entries();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, m_commands.can_undo())) {
            run("undo");
        }
        item_help("Takes back the last change.");
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, m_commands.can_redo())) {
            run("redo");
        }
        item_help("Does again what undo took back.");
        ImGui::Separator();
        const bool picked = m_viewport.can_do();
        if (ImGui::MenuItem("Look at it", "F", false, picked)) m_viewport.do_to_picked(ViewportTools::Do::look_at);
        item_help("Brings the camera to what is picked.");
        if (ImGui::MenuItem("Copy it", "Ctrl+D", false, picked && (m_state.selected != 0 || m_viewport.placed().can_copy()))) m_viewport.do_to_picked(ViewportTools::Do::copy);
        item_help("Another one beside what is picked.");
        if (ImGui::MenuItem("Delete", "Del", false, picked)) m_viewport.do_to_picked(ViewportTools::Do::remove);
        item_help("Takes away what is picked. Undo brings it back.");
        ImGui::Separator();
        if (ImGui::MenuItem("Find anything", "Ctrl+P")) run("show_find_anything");
        item_help("Things, assets, settings, panels and commands by a part of their name.");
        ImGui::EndMenu();
    }
    EditorLayout& layout = m_state.layout;
    if (ImGui::BeginMenu("View")) {
        // The look (set_editor_theme): every choice shows at once.
        const ThemeSettings& theme = layout.theme();
        menu_heading("Theme");
        for (const ThemeColors& t : themes()) {
            const std::string name(t.name);
            if (ImGui::MenuItem(name.c_str(), nullptr, theme.theme == t.name)) run("set_editor_theme", {{"theme", name}});
            item_help(t.name == "Dark"       ? "Soft graphite greys: the default."
                      : t.name == "Midnight" ? "Near black, for a dark room or an OLED screen."
                                             : "Light greys, for a bright room.");
        }
        menu_heading("Accent");
        for (const AccentChoice& a : accent_choices()) {
            // (Room for the swatch in spaces: a menu lines its labels up by their text.)
            std::string label;
            while (ImGui::CalcTextSize(label.c_str()).x < ImGui::GetFontSize() * 1.1f) label += ' ';
            label += std::string(a.name) + "##accent";
            const bool picked = theme.accent == a.rgb;
            // A swatch before the name.
            const ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::MenuItem(label.c_str(), nullptr, picked)) run("set_editor_theme", {{"accent", to_hex(a.rgb)}});
            const float h = ImGui::GetFontSize();
            ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + h * 0.4f, at.y + ImGui::GetTextLineHeight() * 0.5f), h * 0.32f,
                                                        ImGui::ColorConvertFloat4ToU32(to_imvec(a.rgb)));
            item_help(std::string(a.name) + ": the colour of what is picked, held or chosen.");
        }
        menu_heading("In the viewport");
        if (ImGui::MenuItem("Markers", nullptr, m_state.placed_markers)) run("set_placed_markers", {{"on", !m_state.placed_markers}});
        item_help("Markers", "Icons where zones, sounds, places and other things that are not models stand. Click one to pick it.");
        menu_heading("Spacing");
        if (ImGui::MenuItem("Comfortable", nullptr, theme.density == Density::comfortable)) run("set_editor_theme", {{"density", "comfortable"}});
        item_help("Room round every button and row: easy to hit.");
        if (ImGui::MenuItem("Compact", nullptr, theme.density == Density::compact)) run("set_editor_theme", {{"density", "compact"}});
        item_help("Less padding, more rows on screen. The text stays the same size.");
        ImGui::SeparatorText("In the viewport");
        {
            const NavLinkView& nav = m_state.nav_view;
            if (ImGui::MenuItem("Walking links", nullptr, nav.links)) run("set_nav_view", {{"links", !nav.links}});
            item_help("Walking links", "The jumps, drops and climbs people may take, drawn as arrows: yellow jumps, orange drops, blue "
                                       "climbs, grey ones switched off. Not drawn while playing.");
            ImGui::BeginDisabled(!nav.links);
            float distance = nav.distance;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
            if (ImGui::DragFloat("Shown within", &distance, 2.0f, 1.0f, NavLinkView::k_max_distance, "%.0f m", ImGuiSliderFlags_AlwaysClamp)) {
                run("set_nav_view", {{"distance", distance}});
            }
            ImGui::EndDisabled();
            item_help("Shown within", "How far from the camera walking links are drawn. They fade over the last third.");
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Window")) {
        for (const std::string& menu : layout.menus()) {
            menu_heading(menu.c_str());
            for (PanelSpec& p : layout.panels()) {
                if (p.menu != menu) continue;
                bool open = p.open;
                if (ImGui::MenuItem(p.name.c_str(), nullptr, &open)) {
                    run("show_panel", {{"name", p.name}, {"open", open}});
                }
                if (!p.about.empty()) item_note(p.about);
            }
        }
        ImGui::Separator();
        if (ImGui::BeginMenu("Layout")) {
            for (const LayoutPreset& preset : layout.presets()) {
                if (ImGui::MenuItem(preset.name.c_str(), nullptr, layout.preset() == preset.name)) {
                    run("set_editor_layout", {{"preset", preset.name}});
                }
                if (!preset.about.empty()) item_note(preset.about);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Put panels back in place")) {
                run("set_editor_layout", {{"redock", true}}); // the open panels, docked again
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("UI size")) {
            const float setting = layout.ui_scale_setting();
            if (ImGui::MenuItem("Automatic (by screen size)", nullptr, setting == 0.0f)) {
                run("set_editor_layout", {{"ui_scale", 0.0}});
            }
            for (const float s : {0.75f, 1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f}) {
                char label[16];
                std::snprintf(label, sizeof label, "%d%%", static_cast<int>(s * 100.0f + 0.5f));
                if (ImGui::MenuItem(label, nullptr, setting == s)) {
                    run("set_editor_layout", {{"ui_scale", s}});
                }
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        ImGui::MenuItem("UI demo (for developers)", nullptr, &m_show_demo);
        ImGui::EndMenu();
    }
    // The world at the right: its folder's name, and a dot while it has changes not saved; the find box
    // in the room between (centred while it fits).
    const ImGuiStyle& style = ImGui::GetStyle();
    const bool world_open = m_state.world != nullptr && m_state.world->is_open();
    const std::string name = world_open ? m_state.world->folder().filename().string() : std::string("Unsaved scene");
    const bool dirty = world_open && unsaved();
    const float dot = ImGui::GetFontSize() * 0.7f;
    const float name_w = ImGui::CalcTextSize(name.c_str()).x + (dirty ? dot + style.ItemInnerSpacing.x : 0.0f);
    // (The menu bar's right margin: as BeginMenuBar keeps it.)
    const float name_x = ImGui::GetWindowWidth() - name_w - std::max(style.WindowPadding.x, style.ItemSpacing.x);
    draw_find_box(name_x - style.ItemSpacing.x * 2.0f);
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), name_x)); // (not SameLine(x): that counts from the bar's group)
    ImGui::BeginGroup();
    ImGui::TextColored(look().text2, "%s", name.c_str());
    if (dirty) {
        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(dot, ImGui::GetTextLineHeight()));
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + dot * 0.5f, at.y + ImGui::GetFrameHeight() * 0.5f), dot * 0.3f,
                                                    ImGui::ColorConvertFloat4ToU32(to_imvec(k_warn)));
    }
    ImGui::EndGroup();
    if (!world_open) {
        item_help("Unsaved scene", "Not a world yet. Save makes it one, in a folder of its own.", "Ctrl+S");
    } else if (dirty) {
        item_help(name, "Has changes not saved yet. Save keeps them.", "Ctrl+S");
    } else {
        item_help(name, "The world open now. Everything is saved.");
    }
    ImGui::EndMainMenuBar();
}

namespace {

// Whether a panel's window was shown last frame in front: its tab the one picked in its dock place, or a
// floating window not folded and the one with the focus.
bool panel_in_front(const std::string& name) {
    ImGuiWindow* w = ImGui::FindWindowByName(name.c_str());
    if (w == nullptr || !w->WasActive) return false;
    if (w->DockNode != nullptr) {
        const ImGuiTabBar* bar = w->DockNode->TabBar;
        return bar == nullptr || bar->SelectedTabId == w->TabId; // (no tab bar: alone in its place)
    }
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    return !w->Collapsed && g.NavWindow != nullptr && g.NavWindow->RootWindow == w;
}

} // namespace

// The side rail: every panel registered (EditorLayout::panels) as an icon button, in the Window menu's
// groups, lit while open; its card says what the panel is for. A click opens a closed panel or brings it
// to the front; on a panel already in front it closes it (show_panel). Panels added later appear here by
// themselves; more than fit scroll with the wheel.
void EditorPanels::draw_rail() {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float button = ImGui::GetFrameHeight() * 1.25f;
    const float width = button + style.WindowPadding.x * 2.0f * 0.5f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.WindowPadding.x * 0.5f, style.WindowPadding.y));
    const bool shown = ImGui::BeginViewportSideBar("##rail", ImGui::GetMainViewport(), ImGuiDir_Left, width,
                                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    if (shown) {
        const Look& l = look();
        EditorLayout& layout = m_state.layout;
        bool first_group = true;
        for (const std::string& menu : layout.menus()) {
            if (!first_group) {
                // A short line between groups.
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float y = at.y + style.ItemSpacing.y * 0.5f;
                ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x + button * 0.25f, y), ImVec2(at.x + button * 0.75f, y),
                                                    ImGui::ColorConvertFloat4ToU32(l.line), 1.0f);
                ImGui::Dummy(ImVec2(button, style.ItemSpacing.y));
            }
            first_group = false;
            for (const PanelSpec& p : layout.panels()) {
                if (p.menu != menu) continue;
                const bool in_front = p.open && panel_in_front(p.name);
                ImGui::PushID(p.name.c_str());
                // Open: a tint of the accent behind it; closed: flat, its icon dimmer.
                ImGui::PushStyleColor(ImGuiCol_Button, p.open ? ImVec4(l.accent.x, l.accent.y, l.accent.z, 0.16f) : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, p.open ? l.text : l.text2);
                const std::string label = p.icon.empty() ? std::string(icons::layout_panel_left) : p.icon;
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const bool pressed = ImGui::Button(label.c_str(), ImVec2(button, button));
                ImGui::PopStyleColor(2);
                if (in_front) {
                    // A bar of the accent down the button's left edge: shown now.
                    const float inset = button * 0.22f;
                    const float bar = std::max(2.0f, std::round(ImGui::GetFontSize() * 0.13f));
                    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x, at.y + inset), ImVec2(at.x + bar, at.y + button - inset),
                                                              ImGui::ColorConvertFloat4ToU32(l.control), bar * 0.5f);
                }
                item_help(p.name, std::string(p.about) +
                                      (!p.open ? " Click to open it." : in_front ? " Click to close it." : " Click to bring it to the front."));
                if (pressed) run("show_panel", {{"name", p.name}, {"open", !(p.open && in_front)}});
                ImGui::PopID();
            }
        }
        // (More panels than fit: the wheel scrolls the rail, as any window.)
    }
    ImGui::End();
}

// The menu bar's middle: a box that looks like a search field and opens find anything (show_find_anything).
// Between the menus and `room_end` (a window x): narrower as the window narrows, then the icon alone.
void EditorPanels::draw_find_box(float room_end) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float start = ImGui::GetCursorPosX() + style.ItemSpacing.x * 2.0f;
    const float room = room_end - start;
    const float frame = ImGui::GetFrameHeight();
    if (room < frame) return; // (no room at all: Ctrl+P and the Window menu still find)
    const float wanted = std::clamp(ImGui::GetWindowWidth() * 0.3f, font * 12.0f, font * 26.0f);
    const float width = std::max(frame, std::min(wanted, room));
    const bool icon_only = width < font * 8.0f;
    const float box_w = icon_only ? frame : width;
    // The menu bar's row is a frame high (BeginMenuBar), the box a little less, in its middle.
    const float inset = std::max(1.0f, std::round(style.FramePadding.y * 0.3f));
    const float height = frame - inset * 2.0f;
    ImGui::SameLine(std::max(start, (ImGui::GetWindowWidth() - box_w) * 0.5f));
    if (ImGui::GetCursorPosX() + box_w > room_end) ImGui::SameLine(start);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float top = at.y + inset; // (the button the row's height, the box drawn inside it: the row's line stays the bar's)
    const bool pressed = ImGui::InvisibleButton("##find_anything", ImVec2(box_w, frame));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const Look& l = look();
    const ImVec4 fill = held ? ImGui::GetStyleColorVec4(ImGuiCol_FrameBgActive) : hovered ? l.raised : l.field;
    draw->AddRectFilled(ImVec2(at.x, top), ImVec2(at.x + box_w, top + height), ImGui::ColorConvertFloat4ToU32(fill), style.FrameRounding);
    draw->AddRect(ImVec2(at.x, top), ImVec2(at.x + box_w, top + height), ImGui::ColorConvertFloat4ToU32(l.line), style.FrameRounding);
    const float pad = style.FramePadding.x;
    const float text_y = top + (height - ImGui::GetTextLineHeight()) * 0.5f;
    const ImU32 hint = ImGui::ColorConvertFloat4ToU32(l.text3);
    if (icon_only) {
        const float icon_w = ImGui::CalcTextSize(icons::search).x;
        draw->AddText(ImVec2(at.x + (box_w - icon_w) * 0.5f, text_y), hint, icons::search);
    } else {
        const std::string label = std::string(icons::search) + "  Find anything";
        draw->PushClipRect(ImVec2(at.x, top), ImVec2(at.x + box_w - pad * 0.5f, top + height), true);
        draw->AddText(ImVec2(at.x + pad, text_y), hint, label.c_str());
        draw->PopClipRect();
        const char* keys = "Ctrl P";
        const float keys_w = ImGui::CalcTextSize(keys).x;
        if (keys_w + ImGui::CalcTextSize(label.c_str()).x + pad * 4.0f < box_w) {
            draw->AddText(ImVec2(at.x + box_w - pad - keys_w, text_y), hint, keys);
        }
    }
    item_help("Find anything", "Things in the scene, assets, panels, layouts, what Add makes and every command, as you type.", "Ctrl+P");
    if (pressed) run("show_find_anything");
}

// While playing or simulating, the viewport's edge is lit (amber in play, the accent simulating) with a
// banner at its top saying so and how to stop: never mistaken for editing (changes in play are lost).
void EditorPanels::draw_play_ring(float min_x, float min_y, float max_x, float max_y) {
    const bool playing = m_state.play != nullptr && m_state.play->playing();
    const bool simulating = m_state.physics != nullptr && m_state.physics->simulating();
    if ((!playing && !simulating) || max_x <= min_x || max_y <= min_y) return;
    ImDrawList* draw = ImGui::GetBackgroundDrawList(); // over the scene, under the panels
    const ImVec4 colour = playing ? to_imvec(k_warn) : look().accent_fill;
    const ImU32 ring = ImGui::ColorConvertFloat4ToU32(colour);
    const float thick = std::max(2.0f, std::round(ImGui::GetFontSize() * 0.13f)); // 2 points at 100%
    draw->AddRect(ImVec2(min_x + thick * 0.5f, min_y + thick * 0.5f), ImVec2(max_x - thick * 0.5f, max_y - thick * 0.5f), ring, 0.0f, 0,
                  thick);
    const bool paused = m_state.pause.on;
    std::string text = playing ? "Playing" : "Simulating";
    if (paused) text += ", paused   F7 resumes, F8 steps";
    else text += playing ? "   Esc stops, F7 pauses" : "   F7 pauses";
    ImFont* bold = look().bold_font;
    const float size = ImGui::GetFontSize();
    const ImVec2 t = bold != nullptr ? bold->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str()) : ImGui::CalcTextSize(text.c_str());
    const float pad_x = size * 0.8f, pad_y = size * 0.3f;
    const float x = (min_x + max_x - t.x) * 0.5f;
    const float y = min_y + thick + size * 0.4f;
    if (x - pad_x < min_x || x + t.x + pad_x > max_x) return; // (too narrow a viewport: the edge alone)
    draw->AddRectFilled(ImVec2(x - pad_x, y - pad_y), ImVec2(x + t.x + pad_x, y + t.y + pad_y), ring, (t.y + pad_y * 2.0f) * 0.5f);
    const ImU32 ink = ImGui::ColorConvertFloat4ToU32(playing ? to_imvec(text_on(k_warn)) : look().on_accent);
    draw->AddText(bold, size, ImVec2(x, y), ink, text.c_str());
}

bool EditorPanels::ask_to_close() {
    if (!m_file_menu.ask_to_close()) return false;
    // (The question cannot be clicked while playing: the mouse is the player's.)
    if (m_state.play != nullptr && m_state.play->playing()) run("play", {{"on", false}});
    return true;
}

bool EditorPanels::in_world() const { return m_state.world != nullptr && m_state.world->active(m_state.scene_generation); }

bool EditorPanels::work_unsaved() {
    // (A scene that is no world, or replaced the open one: anything made in it since the start.)
    return in_world() ? unsaved() : m_commands.can_undo();
}

bool EditorPanels::unsaved() {
    if (m_state.world == nullptr || !m_state.world->is_open()) return false;
    // Changes made since the world was opened or last saved (not the world's own diff of every
    // cell, which costs too much to make each frame; an edit undone again still counts).
    const WorldStreaming& w = *m_state.world;
    if (w.session() != m_world_session || w.saves() != m_world_saves) {
        m_world_session = w.session();
        m_world_saves = w.saves();
        m_changes_at_save = m_commands.changes();
    }
    return m_commands.changes() != m_changes_at_save;
}

namespace {

// A bar button with an icon (and a label, or none: square): lit in the accent while `on`; its tooltip card
// says what it does. `id` keeps it apart from another with the same icon.
bool bar_button(const char* icon, const char* label, const char* id, bool on, std::string_view title, std::string_view about,
                std::string_view keys = {}, const Rgb* fill = nullptr, float width = 0.0f) {
    const Look& l = look();
    int colours = 0;
    if (on) {
        ImGui::PushStyleColor(ImGuiCol_Button, l.accent_fill);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, l.accent_fill);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, l.accent_fill);
        ImGui::PushStyleColor(ImGuiCol_Text, l.on_accent);
        colours = 4;
    } else if (fill != nullptr) {
        // Its own colour throughout (lighter hovered, darker held), with text readable on it.
        ImGui::PushStyleColor(ImGuiCol_Button, to_imvec(*fill));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, to_imvec(mix(*fill, Rgb{255, 255, 255}, 0.15f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, to_imvec(mix(*fill, Rgb{0, 0, 0}, 0.15f)));
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec(text_on(*fill)));
        colours = 4;
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f)); // flat until hovered
        colours = 1;
    }
    std::string text = icon;
    if (label != nullptr && label[0] != '\0') (text += "  ") += label;
    (text += "##") += id;
    const float side = ImGui::GetFrameHeight();
    const bool icon_only = label == nullptr || label[0] == '\0';
    const bool pressed = ImGui::Button(text.c_str(), ImVec2(icon_only ? side : width, icon_only ? side : 0.0f));
    ImGui::PopStyleColor(colours);
    item_help(title, about, keys);
    return pressed;
}

// How wide bar_button draws.
float bar_button_width(const char* icon, const char* label) {
    if (label == nullptr || label[0] == '\0') return ImGui::GetFrameHeight();
    const std::string text = std::string(icon) + "  " + label;
    return ImGui::CalcTextSize(text.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

// A narrow arrow beside a toolbar button, opening its options (nobody finds a right-click alone).
bool bar_arrow(const char* id, std::string_view title, std::string_view about) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const std::string text = std::string(icons::chevron_down) + "##" + id;
    const bool pressed = ImGui::Button(text.c_str(), ImVec2(ImGui::GetFrameHeight() * 0.6f, ImGui::GetFrameHeight()));
    ImGui::PopStyleColor();
    item_help(title, about);
    return pressed;
}

float bar_tight() { return ImGui::GetStyle().ItemSpacing.x * 0.35f; }

// A thin upright line between groups, and how wide it is with the room on each side.
float bar_divider_width() { return ImGui::GetStyle().ItemSpacing.x * 4.0f + 1.0f; }
void bar_divider() {
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::SameLine(0.0f, style.ItemSpacing.x * 2.0f);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y + h * 0.2f), ImVec2(at.x, at.y + h * 0.8f),
                                        ImGui::ColorConvertFloat4ToU32(look().line), 1.0f);
    ImGui::Dummy(ImVec2(1.0f, h));
    ImGui::SameLine(0.0f, style.ItemSpacing.x * 2.0f);
}

struct ToolChoice {
    ViewportTool::Kind kind;
    const char* icon;
    const char* name;
    const char* about;
    const char* key;
};
constexpr std::array<ToolChoice, 5> k_tools = {{
    {ViewportTool::Kind::pick, icons::mouse_pointer_2, "Pick", "Click a thing in the viewport to pick it. No handles.", "Q"},
    {ViewportTool::Kind::position, icons::move, "Position", "Arrows on what is picked: drag one to change its position along it.", "W"},
    {ViewportTool::Kind::rotation, icons::rotate_cw, "Rotation", "Rings on what is picked: drag one to change its rotation.", "E"},
    {ViewportTool::Kind::scale, icons::scale_3d, "Scale", "Boxes on what is picked: drag one to change its scale (bigger or smaller).", "R"},
    {ViewportTool::Kind::build, icons::house, "Build",
     "Click on the ground to draw walls or a building's footprint from a building set, on its grid. Enter or "
     "double-click builds; Backspace takes a point back, Esc all. The arrow beside it for its options. V swaps a "
     "picked piece for its next variant.",
     "B"},
}};

} // namespace

// The strip under the menus, in three groups: on the left how the viewport's mouse works (the tool, its
// axes and steps) and Add; in the middle Play, Simulate, Pause and Step; on the right undo, redo, sound,
// save and the layout. The middle stays centred and the groups never overlap as the window narrows
// (place_bar_groups).
void EditorPanels::draw_toolbar() {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float height = ImGui::GetFrameHeight() + style.WindowPadding.y * 1.2f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.WindowPadding.x, style.WindowPadding.y * 0.6f));
    const bool shown = ImGui::BeginViewportSideBar("##toolbar", ImGui::GetMainViewport(), ImGuiDir_Up, height,
                                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    if (shown) {
        const float tight = bar_tight();
        // The tool, its axes and its steps (set_viewport_tool).
        const ViewportTool& tool = m_state.tool;
        for (const ToolChoice& t : k_tools) {
            if (t.kind != ViewportTool::Kind::pick) ImGui::SameLine(0.0f, tight);
            if (bar_button(t.icon, nullptr, t.name, tool.kind == t.kind, t.name, t.about, t.key)) {
                run("set_viewport_tool", {{"tool", tool_name(t.kind)}});
            }
        }
        // Build's options: the arrow beside it (or a right-click on it) opens them; the rest on the Building panel.
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("build settings");
        ImGui::SameLine(0.0f, 0.0f);
        if (bar_arrow("build_arrow", "Build options", "The building set, walls or a whole building, storeys and roof.")) ImGui::OpenPopup("build settings");
        if (ImGui::BeginPopup("build settings")) {
            if (m_state.scene.building_sets.empty()) {
                ImGui::TextDisabled("No building sets yet.");
                if (ImGui::Selectable("Make a grey-box set")) {
                    const ai::CommandResult made = m_commands.execute("make_grey_box_set", ai::Json::object(), {});
                    if (made.ok) run("set_viewport_tool", {{"build_set", "grey box"}});
                    else log_warning("editor", "make_grey_box_set: " + made.error);
                }
                item_help("Make a grey-box set", "Breakable concrete blocks for every role, to block out buildings before the art exists.");
            }
            // (The Build tool's set, else the first, as it builds with.)
            const bool known = std::any_of(m_state.scene.building_sets.begin(), m_state.scene.building_sets.end(),
                                           [&](const world::BuildingSet& b) { return b.name == tool.build_set; });
            for (usize i = 0; i < m_state.scene.building_sets.size(); ++i) {
                const world::BuildingSet& b = m_state.scene.building_sets[i];
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::RadioButton(b.name.c_str(), known ? tool.build_set == b.name : i == 0)) run("set_viewport_tool", {{"build_set", b.name}});
                ImGui::PopID();
                item_help(b.name, "Build with this building set.");
            }
            ImGui::Separator();
            const bool whole = tool.build_mode == ViewportTool::BuildMode::building;
            if (ImGui::RadioButton("Walls along the points", !whole)) run("set_viewport_tool", {{"build_mode", "walls"}});
            item_help("Walls along the points", "Clicks put down walls along a line, corners where it turns.");
            if (ImGui::RadioButton("A building round them", whole)) run("set_viewport_tool", {{"build_mode", "building"}});
            item_help("A building round them", "Clicks draw a footprint; a whole building goes up round it.");
            ImGui::BeginDisabled(!whole);
            int storeys = static_cast<int>(tool.build_storeys);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
            if (ImGui::SliderInt("Storeys", &storeys, 1, 50)) run("set_viewport_tool", {{"build_storeys", storeys}});
            item_help("Storeys", "How many storeys, each the set's storey height over the last.");
            bool roofed = tool.build_roof;
            if (ImGui::Checkbox("Roof", &roofed)) run("set_viewport_tool", {{"build_roof", roofed}});
            item_help("Roof", "Put a roof on top (its shape and pitch on the Building panel).");
            ImGui::EndDisabled();
            ImGui::Separator();
            if (ImGui::Selectable("More...")) run("show_panel", {{"name", BuildingPanel::k_name}});
            item_help("More", "The Building panel: the sets' pieces and module, roof shape and pitch, windows, door and stairs.");
            ImGui::EndPopup();
        }
        bar_divider();
        {
            const bool sizing = tool.kind == ViewportTool::Kind::scale;
            ImGui::BeginDisabled(sizing || tool.kind == ViewportTool::Kind::pick);
            const bool local = tool.local || sizing; // (size handles: always the thing's own)
            if (bar_button(local ? icons::box : icons::globe, local ? "Local" : "World", "axes", false, local ? "Local axes" : "World axes",
                           sizing ? "Scale handles always follow the thing's own axes."
                                  : "Click to switch: handles along the world's axes, or the thing's own (Local).")) {
                run("set_viewport_tool", {{"local", !tool.local}});
            }
            ImGui::EndDisabled();
        }
        ImGui::SameLine(0.0f, tight);
        if (bar_button(icons::magnet, nullptr, "snap", tool.snap, "Snap",
                       "Place things exactly: moves and drops land on one world grid (the step beside it), pieces click flush with "
                       "the walls, floors and roofs near them, turns land on whole steps. Holding Ctrl while dragging does the "
                       "opposite. The arrow beside it (or a right-click) for the grid's settings.")) {
            run("set_viewport_tool", {{"snap", !tool.snap}});
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("snap settings");
        ImGui::SameLine(0.0f, 0.0f);
        if (bar_arrow("snap_arrow", "Snap options", "Snap to pieces, the grid shown, reach, which point lands on the grid.")) {
            ImGui::OpenPopup("snap settings");
        }
        if (ImGui::BeginPopup("snap settings")) {
            ImGui::BeginDisabled(m_state.scene.find(m_state.selected) == nullptr);
            if (ImGui::Selectable("Snap the picked thing to the grid")) run("snap_to_grid", {{"ids", {m_state.selected}}});
            ImGui::EndDisabled();
            item_help("Snap the picked thing to the grid", "Line the picked thing up on the grid now, its turn on whole steps, flush with "
                                                            "pieces near it (one undo step).");
            ImGui::Separator();
            if (ImGui::MenuItem("Snap to pieces", nullptr, tool.snap_pieces)) run("set_viewport_tool", {{"snap_pieces", !tool.snap_pieces}});
            item_help("Snap to pieces", "A moved thing clicks flush with the faces of things near it, so modular pieces meet edge to edge.");
            if (ImGui::MenuItem("Show grid", nullptr, tool.show_grid)) run("set_viewport_tool", {{"show_grid", !tool.show_grid}});
            item_help("Show grid", "Draw the grid under what is moved or dropped while snapping.");
            float reach = tool.snap_reach;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
            if (ImGui::DragFloat("Reach", &reach, 0.01f, 0.01f, 10.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp)) {
                run("set_viewport_tool", {{"snap_reach", reach}});
            }
            item_help("Reach", "How close a piece must come to another before it clicks flush with it.");
            ImGui::SeparatorText("Lands on the grid");
            constexpr GridAnchor k_anchors[] = {GridAnchor::automatic, GridAnchor::pivot, GridAnchor::corner};
            constexpr const char* k_anchor_labels[] = {"Automatic", "Origin", "Box corner"};
            for (usize i = 0; i < std::size(k_anchors); ++i) {
                if (ImGui::RadioButton(k_anchor_labels[i], tool.grid_anchor == k_anchors[i])) {
                    run("set_viewport_tool", {{"grid_anchor", to_string(k_anchors[i])}});
                }
            }
            item_help("Lands on the grid", "Automatic: a piece's origin where it sits on a corner or edge of the piece (as modular kits "
                                           "are made), else the piece's lowest corner. Origin: always its origin. Box corner: always its "
                                           "lowest corner.");
            ImGui::EndPopup();
        }
        ImGui::SameLine(0.0f, tight);
        {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.0f);
            float step = tool.kind == ViewportTool::Kind::rotation ? tool.snap_rotation : tool.kind == ViewportTool::Kind::scale ? tool.snap_scale : tool.snap_position;
            const char* field = tool.kind == ViewportTool::Kind::rotation ? "snap_rotation" : tool.kind == ViewportTool::Kind::scale ? "snap_scale" : "snap_position";
            bool changed = false;
            if (tool.kind == ViewportTool::Kind::rotation) {
                changed = ImGui::DragFloat("##step", &step, 0.5f, 1.0f, 90.0f, "%.0f deg", ImGuiSliderFlags_AlwaysClamp);
            } else if (tool.kind == ViewportTool::Kind::scale) {
                changed = ImGui::DragFloat("##step", &step, 0.01f, 0.01f, 10.0f, "x%.2f", ImGuiSliderFlags_AlwaysClamp);
            } else {
                changed = ImGui::DragFloat("##step", &step, 0.05f, 0.01f, 100.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
            }
            if (changed) run("set_viewport_tool", {{field, step}});
            item_help("Snap step", "How far each step goes while snapping: metres for position, degrees for rotation, a part of the scale for scale. "
                                   "Drag sideways or double-click to type.");
        }
        bar_divider();
        if (bar_button(icons::plus, "Add", "add", false, "Add", "Put something in front of the camera: shapes, lights, zones, sounds, people's places, kits or a model file."))
            ImGui::OpenPopup("add");
        draw_add_menu();
        const float left_end = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;

        // The middle group: Play, Simulate, Pause, Step.
        const bool playing = m_state.play != nullptr && m_state.play->playing();
        const bool simulating = m_state.physics != nullptr && m_state.physics->simulating();
        const char* play_label = playing ? "Stop" : "Play";
        const char* sim_label = simulating ? "Stop" : "Simulate";
        const bool words = m_bar_words; // (dropped in a narrow window or at a large UI size: the icons and tips stay)
        // (Play and Stop one width, so the group stays put as it changes.)
        const float play_words = std::max(bar_button_width(icons::play, "Play"), bar_button_width(icons::square, "Stop"));
        const float sim_words = std::max(bar_button_width(icons::atom, "Simulate"), bar_button_width(icons::square, "Stop"));
        const float play_w = words ? play_words : bar_button_width(icons::play, nullptr);
        const float sim_w = words ? sim_words : bar_button_width(icons::atom, nullptr);
        float middle = 0.0f;
        if (m_state.play != nullptr) middle += play_w + tight;
        if (m_state.physics != nullptr) middle += sim_w + tight;
        middle += ImGui::GetFrameHeight() * 3.0f + tight * 2.0f; // Pause, Step, Test
        // The right group: undo, redo, sound, save, then the layout.
        EditorLayout& layout = m_state.layout;
        const float combo = ImGui::CalcTextSize("World building").x + ImGui::GetFrameHeight() + style.FramePadding.x * 2.0f;
        // (Undo, Redo | Photo, Mute, Save | the layout: what is drawn below, in order.)
        const float right = ImGui::GetFrameHeight() * 5.0f + tight * 3.0f + bar_divider_width() * 2.0f + combo;
        const BarPlaces places = place_bar_groups(ImGui::GetWindowWidth() * 0.5f, ImGui::GetWindowContentRegionMax().x, left_end, middle,
                                                  right, style.ItemSpacing.x * 3.0f);

        {
            // Whether the words fit, told from what the groups take with them (so it does not flicker between the two).
            float full = middle;
            if (!words && m_state.play != nullptr) full += play_words - play_w;
            if (!words && m_state.physics != nullptr) full += sim_words - sim_w;
            m_bar_words = left_end + full + right + style.ItemSpacing.x * 6.0f <= ImGui::GetWindowContentRegionMax().x;
        }

        ImGui::SameLine(places.middle);
        bool first = true;
        const auto next = [&] {
            if (!first) ImGui::SameLine(0.0f, tight);
            first = false;
        };
        if (m_state.play != nullptr) {
            next();
            if (bar_button(playing ? icons::square : icons::play, words ? play_label : nullptr, "play", playing, playing ? "Stop playing" : "Play",
                           playing ? "Back to editing: the player is taken away, the camera put back." :
                                     "Walk the scene as the player, from where the camera is. Changes made in play are not kept.",
                           playing ? "Esc" : "", playing ? nullptr : &k_ok, play_w)) {
                run("play", {{"on", !playing}});
            }
        }
        if (m_state.physics != nullptr) {
            next();
            if (bar_button(simulating ? icons::square : icons::atom, words ? sim_label : nullptr, "simulate", simulating, simulating ? "Stop simulating" : "Simulate",
                           simulating ? "Things go back to where they were." : "Things fall and move, without a player. Stopping puts them back.",
                           {}, nullptr, sim_w)) {
                run("simulate", {{"on", !simulating}});
            }
        }
        {
            const bool running = playing || simulating;
            ImGui::BeginDisabled(!running);
            next();
            if (bar_button(icons::pause, nullptr, "pause", m_state.pause.on, m_state.pause.on ? "Resume" : "Pause",
                           running ? (m_state.pause.on ? "Let play and simulating go on." : "Hold play and simulating still: nothing moves, and the mouse is yours.")
                                   : "Pauses play or simulating: start one first.",
                           "F7")) {
                run("pause_game", {{"on", !m_state.pause.on}});
            }
            next();
            if (bar_button(icons::step_forward, nullptr, "step", false, "Step", running ? "Move on one frame (1/60 s), then hold still again." : "Steps play or simulating: start one first.", "F8")) {
                run("pause_game", {{"step", 1}});
            }
            ImGui::EndDisabled();
            next();
            if (bar_button(icons::flask_conical, nullptr, "tests", false, "Test", "Things to try while playing or simulating: grow it, knock it down, fire a shot, save and load."))
                ImGui::OpenPopup("tests");
            draw_test_menu();
        }

        ImGui::SameLine(places.right);
        ImGui::BeginDisabled(!m_commands.can_undo());
        if (bar_button(icons::undo_2, nullptr, "undo", false, "Undo", "Take back the last change.", "Ctrl+Z")) run("undo");
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, tight);
        ImGui::BeginDisabled(!m_commands.can_redo());
        if (bar_button(icons::redo_2, nullptr, "redo", false, "Redo", "Do again what Undo took back.", "Ctrl+Y")) run("redo");
        ImGui::EndDisabled();
        bar_divider();
        {
            const bool photo = m_state.photo != nullptr && m_state.photo->on();
            const std::string refused = photo || !playing ? std::string() : photo_mode_refusal(m_state);
            ImGui::BeginDisabled(!photo && (!playing || !refused.empty()));
            if (bar_button(icons::camera, nullptr, "photo", photo, "Photo mode",
                           photo              ? "On: fly round and take pictures. Enter takes one, Esc leaves."
                           : !playing         ? "Fly round a moment of the game and take its picture. Press Play first, then F9."
                           : !refused.empty() ? "Not now: " + refused + "."
                                              : "Stops the game to fly round the moment and take its picture. Enter takes one, Esc leaves.",
                           "F9")) {
                run("set_photo_mode", {{"on", !photo}});
            }
            ImGui::EndDisabled();
        }
        ImGui::SameLine(0.0f, tight);
        {
            // Lit while every sound is muted, so a muted editor is seen at a glance.
            const bool muted = layout.muted();
            if (bar_button(muted ? icons::volume_x : icons::volume_2, nullptr, "mute", muted, muted ? "Muted" : "Mute",
                           muted ? "Every sound is muted. Click to hear them again." : "Mute every sound in the editor.", "Ctrl+M")) {
                run("mute_sounds", {{"on", !muted}});
            }
        }
        ImGui::SameLine(0.0f, tight);
        {
            const bool world_open = m_state.world != nullptr && m_state.world->is_open();
            if (bar_button(icons::save, nullptr, "save", false, "Save",
                           world_open ? "Save the world." : "Save the scene as a new world, in a folder of its own.", "Ctrl+S")) {
                save();
            }
        }
        bar_divider();
        ImGui::SetNextItemWidth(combo);
        if (ImGui::BeginCombo("##layout", layout.preset().c_str())) {
            for (const LayoutPreset& preset : layout.presets()) {
                if (ImGui::Selectable(preset.name.c_str(), layout.preset() == preset.name)) {
                    run("set_editor_layout", {{"preset", preset.name}});
                }
                if (!preset.about.empty()) item_note(preset.about);
            }
            ImGui::EndCombo();
        }
        item_help("Layout", "Which panels show and where, made for a kind of work. Window > Layout puts panels back.");
        draw_save_as();
    }
    ImGui::End();
}

// The Add menu: everything placeable (editor_layout.h) by group, the scene's kits, and a model by its file.
void EditorPanels::draw_add_menu() {
    if (!ImGui::BeginPopup("add")) return;
    const EditorLayout& layout = m_state.layout;
    // Models on the left, zones, sounds and other things that are not models on the right: a list as long as
    // both would not fit a 1080p screen.
    const bool two = ImGui::BeginTable("##things", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_PadOuterX);
    if (two) {
        const float width = ImGui::GetFontSize() * 9.5f;
        ImGui::TableSetupColumn("Models", ImGuiTableColumnFlags_WidthFixed, width);
        ImGui::TableSetupColumn("Others", ImGuiTableColumnFlags_WidthFixed, width);
        ImGui::TableNextColumn();
    }
    for (const std::string& group : layout.placeable_groups()) {
        menu_heading(group.c_str());
        for (const Placeable& p : layout.placeables()) {
            if (p.group == group && ImGui::MenuItem(p.name.c_str())) create_ahead(p.args, p.command);
        }
    }
    if (!m_state.scene.kits.empty()) {
        menu_heading("Kits");
        for (const world::Kit& kit : m_state.scene.kits) {
            ImGui::PushID(kit.name.c_str());
            if (ImGui::MenuItem(kit.name.c_str())) create_ahead({{"kit", kit.name}});
            ImGui::PopID();
        }
    }
    if (two) ImGui::TableNextColumn();
    m_viewport.placed().draw_add_entries();
    if (two) ImGui::EndTable();
    menu_heading("Model from a file");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
    const bool entered = ImGui::InputTextWithHint("##mesh_path", "assets/model.glb or .fbx", m_import_path.data(), m_import_path.size(),
                                                  ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(m_import_path[0] == '\0');
    if (ImGui::Button("Add") || (entered && m_import_path[0] != '\0')) {
        create_ahead({{"mesh", std::string(m_import_path.data())}});
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

// Saving with no world open: a folder to make a new world in (save_world with folder).
void EditorPanels::draw_save_as() {
    if (m_save_as) {
        m_save_as = false;
        m_save_as_error.clear();
        ImGui::OpenPopup("Save as a new world");
    }
    if (ImGui::BeginPopupModal("Save as a new world", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        m_save_as_up = true;
        ImGui::TextUnformatted("The scene becomes a world, saved in its own folder.");
        if (m_state.world != nullptr && m_state.world->is_open() && !in_world() && m_left_unsaved) {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
            ImGui::TextColored(to_imvec(k_warn), "The world open before (%s) has changes that were not saved. Saving here loses them. To keep them: Cancel, Undo until it is back, and save it.",
                               path_to_utf8(m_state.world->folder().filename()).c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 24.0f);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool entered = ImGui::InputTextWithHint("##folder", "worlds/my_world", m_world_folder.data(), m_world_folder.size(),
                                                      ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::BeginDisabled(m_world_folder[0] == '\0');
        if (ImGui::Button("Save") || (entered && m_world_folder[0] != '\0')) {
            // (A world still open though its scene was replaced is let go of, once the folder is found fit.)
            const ai::CommandResult saved = m_commands.execute("save_world", {{"folder", std::string(m_world_folder.data())}, {"replace_open", true}}, {0, true});
            m_save_as_error = saved.error;
            if (saved.ok) {
                m_save_as_up = false;
                ImGui::CloseCurrentPopup();
                m_file_menu.saved_as(true);
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            m_save_as_up = false;
            ImGui::CloseCurrentPopup();
            m_file_menu.saved_as(false);
        }
        if (!m_save_as_error.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
            ImGui::TextWrapped("Not saved: %s", m_save_as_error.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::EndPopup();
    } else if (m_save_as_up) {
        m_save_as_up = false; // (closed by something else)
        m_file_menu.saved_as(false);
    }
}

// The strip at the bottom: what is picked, how big the scene is, whether the world is saved; at the right
// the frame's numbers (the panels' time, the GPU's, video memory, the frame), made again twice a second.
void EditorPanels::draw_status_bar() {
    const float height = ImGui::GetFrameHeight();
    if (ImGui::BeginViewportSideBar("##status", ImGui::GetMainViewport(), ImGuiDir_Down, height,
                                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar)) {
        if (ImGui::BeginMenuBar()) {
            const world::Entity* picked = m_state.scene.find(m_state.selected);
            if (picked != nullptr) {
                ImGui::Text("Picked: %s", picked->name.empty() ? "(unnamed)" : picked->name.c_str());
            } else if (picked_placed(m_state)) {
                ImGui::Text("Picked: %s", m_state.placed_pick->name.c_str());
            } else {
                ImGui::TextDisabled("Nothing picked");
            }
            ImGui::Separator();
            ImGui::TextDisabled("%zu things", m_state.scene.entities().size());
            if (m_state.world != nullptr && m_state.world->is_open()) {
                ImGui::Separator();
                if (unsaved()) {
                    ImGui::TextColored(to_imvec(k_warn), "Unsaved changes");
                    item_help("Unsaved changes", "The world has changes not saved yet.", "Ctrl+S");
                } else {
                    ImGui::TextDisabled("Saved");
                }
            }
            // A file being read in the background (MeshLibrary::load_later): which, and how far.
            if (m_state.meshes != nullptr) {
                if (const auto on_its_way = m_state.meshes->loading(); !on_its_way.empty()) {
                    const auto& [path, far] = on_its_way.front();
                    const usize slash = path.rfind('/');
                    std::string text = "Importing " + (slash == std::string::npos ? path : path.substr(slash + 1));
                    if (far.meshes > 0) text += ": " + std::to_string(far.meshes_made) + " of " + std::to_string(far.meshes) + " meshes";
                    text += ", " + std::to_string(static_cast<int>(far.seconds)) + " s";
                    if (on_its_way.size() > 1) text += " (and " + std::to_string(on_its_way.size() - 1) + " more)";
                    ImGui::Separator();
                    ImGui::TextUnformatted(text.c_str());
                    item_help("Importing", "Files being read and made ready in the background. The editor can be used meanwhile.");
                }
            }
            const double now = ImGui::GetTime();
            if (m_frame_numbers_at < 0.0 || now - m_frame_numbers_at >= 0.5) {
                m_frame_numbers_at = now;
                FrameNumbers n;
                n.frame_ms = m_state.frame_times.size() > 0 ? m_state.frame_times.average() : m_frame.frame_ms;
                n.ui_ms = m_frame.ui_ms;
                if (m_state.device != nullptr) {
                    n.gpu_ms = m_state.device->gpu_frame_ms();
                    const rhi::VideoMemory video = m_state.device->video_memory();
                    n.vram_used = video.used;
                    n.vram_budget = video.budget;
                }
                m_frame_numbers = frame_numbers_text(n);
            }
            const char* numbers = m_frame_numbers.c_str();
            // How to move about, in the middle, where there is room for it.
            const float free = ImGui::GetWindowWidth() - ImGui::GetCursorPosX() - ImGui::CalcTextSize(numbers).x;
            constexpr const char* k_fly = "Fly: hold the right mouse button, with W A S D, Q and E, Shift faster";
            if (const float width = ImGui::CalcTextSize(k_fly).x; free > width + ImGui::GetFontSize() * 4.0f) {
                ImGui::Separator();
                ImGui::TextDisabled("%s", k_fly);
            }
            // (Not SameLine(x): that counts from the bar's group, and put the last letters at the window's edge.)
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + ImGui::GetStyle().ItemSpacing.x * 2.0f,
                                          ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - ImGui::CalcTextSize(numbers).x));
            ImGui::TextDisabled("%s", numbers);
            item_help("This frame", "UI: the panels' time on the main thread. GPU: the graphics card's frame. VRAM: video memory "
                                    "used of what the card offers. Then the whole frame, averaged, and frames a second. "
                                    "Window > Profiler shows more.");
            ImGui::EndMenuBar();
        }
    }
    ImGui::End();
}

namespace {
ai::Json triple_json(const float v[3]) { return ai::Json::array({v[0], v[1], v[2]}); }
ai::Json triple_json(const Vec3& v) { return ai::Json::array({v.x, v.y, v.z}); }
// Alike to what a slider or a text round trip can leave (a reset dot is not shown for 0.5000001).
bool near(float a, float b) { return std::abs(a - b) <= 1e-4f; }
bool same3(const Vec3& a, const Vec3& b) { return near(a.x, b.x) && near(a.y, b.y) && near(a.z, b.z); }
} // namespace

void EditorPanels::draw_scatter() {
    if (ImGui::SmallButton("+ Layer")) run("show_command", {{"name", "add_scatter_layer"}});
    item_help("A new layer of plants or stones: its mesh, how close together, and where it grows.");
    ImGui::SameLine();
    if (ImGui::SmallButton("+ Biome")) run("show_command", {{"name", "add_scatter_biome"}});
    item_help("Ready-made layers for a forest, meadow, riverbank or rocky slope.");
    if (m_state.scene.scatter.empty()) {
        hint("Nothing is scattered yet. A layer covers the ground with plants or stones by itself.");
        return;
    }
    for (const world::ScatterLayer& l : m_state.scene.scatter) {
        ImGui::PushID(l.name.c_str());
        const std::string name = l.name; // set_scatter_layer replaces the layer (the list keeps its size)
        const auto set = [&](const char* field, ai::Json value) {
            run("set_scatter_layer", {{"name", name}, {field, std::move(value)}}, edit_group());
        };
        const auto its_things = [&] {
            draw_scatter_items(l, [&](usize item, ai::Json grime) {
                run("set_scatter_item_grime", {{"layer", name}, {"item", item}, {"grime", std::move(grime)}}, edit_group());
            });
        };
        bool visible = l.visible;
        if (ImGui::Checkbox(name.c_str(), &visible)) set("visible", visible);
        item_help("Draws this layer. Off: kept, but nothing of it is seen or planted.");
        {
            if (!l.dense) {
                ImGui::SameLine();
                if (ImGui::SmallButton(l.graph ? "Edit graph" : "Graph...")) {
                    m_scatter_graph.show_layer(name);
                    m_state.layout.set_open(ScatterGraphPanel::k_name, true);
                    ImGui::SetWindowFocus(ScatterGraphPanel::k_name);
                }
            }
            ImGui::SameLine();
            // On and off; on brings up the Scatter graph panel (its settings), and closing it turns it off.
            const bool brushing = m_state.scatter_brush.enabled && m_state.scatter_brush.layer == name;
            if (brushing) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::SmallButton(brushing ? "Brush: on###brush" : "Brush: off###brush")) {
                if (brushing) {
                    m_state.scatter_brush.enabled = false;
                    m_state.scatter_brush.ring_at.reset();
                } else {
                    m_scatter_graph.brush_layer(name);
                    m_state.layout.set_open(ScatterGraphPanel::k_name, true);
                    ImGui::SetWindowFocus(ScatterGraphPanel::k_name);
                }
            }
            if (brushing) ImGui::PopStyleColor();
            item_help(l.dense ? "Erase or restore it by dragging over the ground (Scatter graph panel: its "
                                            "settings; closing that panel turns the brush off)"
                                          : "Erase, paint or restore it by dragging over the ground (Scatter graph panel: its "
                                            "settings; closing that panel turns the brush off)");
        }
        if (!l.dense) {
            bool limited = l.draw_distance > 0.0f;
            if (ImGui::Checkbox("Limit draw distance", &limited)) set("draw_distance", limited ? 300.0f : 0.0f);
            item_help("Cells farther away draw none of this layer: small things stop near");
            if (limited) {
                float far = l.draw_distance;
                if (ImGui::SliderFloat("Draw distance (m)", &far, world::k_min_scatter_draw_distance, world::k_max_scatter_draw_distance, "%.0f",
                                       ImGuiSliderFlags_Logarithmic)) {
                    set("draw_distance", std::clamp(far, world::k_min_scatter_draw_distance, world::k_max_scatter_draw_distance));
                }
            }
        }
        if (l.graph) { // its nodes say where (set_scatter_layer graph; inspect_scatter_graph)
            ImGui::TextDisabled("Placed by a graph of %zu nodes", l.graph->nodes.size());
            its_things();
            ImGui::PopID();
            continue;
        }
        // Layers that avoid this one keep it at least a quarter of their distance apart.
        float fewest = world::k_min_scatter_spacing;
        for (const world::ScatterLayer& other : m_state.scene.scatter) {
            for (const world::ScatterAvoid& a : other.avoid) {
                if (a.layer == name) fewest = std::max(fewest, a.distance / world::k_scatter_avoid_reach);
            }
        }
        float spacing = l.spacing;
        // (A dense layer, grass and pebbles grown by the GPU, stands far closer.)
        if (ImGui::SliderFloat("Spacing (m)", &spacing, l.dense ? fewest : std::max(1.0f, fewest), l.dense ? 8.0f : 64.0f,
                               "%.2f", ImGuiSliderFlags_Logarithmic)) {
            set("spacing", std::clamp(spacing, fewest, world::k_max_scatter_spacing));
        }
        bool bare = l.keep_off_paths;
        if (ImGui::Checkbox("Keep off trails and roads", &bare)) set("keep_off_paths", bare);
        item_help("Off the ground recipe's trails and roads, and off the poles and wires along them (a graph that looks at paths itself is left alone)");
        if (l.dense) {
            hint("Dense: grown by the GPU round the camera");
            bool dry = l.keep_out_of_water;
            if (ImGui::Checkbox("Keep out of water", &dry)) set("keep_out_of_water", dry);
            item_help("Off ground under lakes, rivers and the sea (no cost without water)");
            const bool outlined = l.outline.size() >= 3;
            if (l.area || outlined || !l.erase.empty()) {
                hint("%s%s%zu erased dabs", l.area ? "Inside an area; " : "", outlined ? "inside an outline; " : "",
                                    l.erase.size());
            }
            float reach = l.reach;
            if (ImGui::SliderFloat("Reach (m)", &reach, world::k_min_dense_reach, world::k_max_dense_reach, "%.0f",
                                   ImGuiSliderFlags_Logarithmic)) {
                set("reach", std::clamp(reach, world::k_min_dense_reach, world::k_max_dense_reach));
            }
        }
        float density = l.density;
        if (ImGui::SliderFloat("Density", &density, 0.0f, 1.0f, "%.2f")) set("density", std::clamp(density, 0.0f, 1.0f));
        float slope = l.slope_max;
        if (ImGui::SliderFloat("Steepest (deg)", &slope, l.slope_min, 90.0f, "%.0f")) {
            set("slope_max", std::clamp(slope, l.slope_min, 90.0f));
        }
        if (!l.outline.empty()) ImGui::TextDisabled("Inside an outline of %zu points", l.outline.size());
        // Its avoid rules' distances (set_scatter_layer's avoid adds or takes them out).
        for (usize k = 0; k < l.avoid.size(); ++k) {
            const world::ScatterAvoid& a = l.avoid[k];
            float most = world::k_max_scatter_avoid_distance;
            for (const world::ScatterLayer& other : m_state.scene.scatter) {
                if (other.name == a.layer) {
                    most = std::min(most, world::k_scatter_avoid_reach * world::scatter_layer_spacing(other));
                }
            }
            float distance = a.distance;
            ImGui::PushID(static_cast<int>(k));
            const std::string label = "Clear of " + a.layer + " (m)";
            if (ImGui::SliderFloat(label.c_str(), &distance, 0.01f, std::max(most, 0.01f), "%.2f")) {
                ai::Json rules = ai::Json::array();
                for (usize n = 0; n < l.avoid.size(); ++n) {
                    rules.push_back({{"layer", l.avoid[n].layer},
                                     {"distance", n == k ? std::clamp(distance, 0.01f, std::max(most, 0.01f)) : l.avoid[n].distance}});
                }
                set("avoid", std::move(rules));
            }
            item_help("Metres this layer keeps away from the plants of that one.");
            ImGui::PopID();
        }
        its_things();
        ImGui::PopID();
    }
}

void EditorPanels::draw_water() {
    if (m_state.water_wake != nullptr) {
        // Live water: an edit moves the water to its new shape, then it bakes (set_live_water, settle_water).
        const WaterWake& wake = *m_state.water_wake;
        bool live = wake.settings().on && wake.settings().live_edits;
        if (ImGui::Checkbox("Live water (edits flow, then bake)", &live)) run("set_live_water", {{"on", live}}, 0);
        if (wake.editing()) {
            ImGui::SameLine();
            if (wake.ready_to_bake()) {
                ImGui::TextDisabled("baking");
            } else {
                // (Still for the water's own seconds, which run edit_speed times as fast.)
                hint("water moving (still %.1f s)",
                                    wake.still_for() / static_cast<double>(std::max(wake.settings().edit_speed, 1.0f)));
            }
        } else if (wake.bakes() > 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("baked");
        }
        if (live) {
            float speed = wake.settings().edit_speed;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
            if (ImGui::SliderFloat("Settle speed", &speed, 1.0f, 16.0f, "%.0fx")) {
                run("set_live_water", {{"edit_speed", speed}}, 0);
            }
            item_help("How many times real time an edit's water runs before it bakes");
        }
    }
    if (m_state.water_rocks != nullptr) {
        bool on = m_state.water_rocks->settings().on;
        if (ImGui::Checkbox("Flow round rocks", &on)) run("set_water_rocks", {{"on", on}}, 0);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Water parts round rocks and posts standing in it: bow wave, eddies, foam");
        }
        if (on) {
            const WaterRocks::Stats& r = m_state.water_rocks->stats();
            ImGui::SameLine();
            ImGui::TextDisabled("%u near (%u drawn)", r.found, r.given);
        }
    }
    if (ImGui::SmallButton("+ Water")) run("show_command", {{"name", "create_water"}});
    item_help("A new lake, river or sea: its kind, where it lies and how deep it is.");
    if (m_state.scene.water.empty()) {
        hint("No water yet: a lake, a river or the sea.");
        return;
    }
    for (const world::Water& w : m_state.scene.water) {
        ImGui::PushID(w.name.c_str());
        const std::string name = w.name; // set_water replaces the body (the list keeps its size)
        const auto set = [&](const char* field, ai::Json value) {
            run("set_water", {{"name", name}, {field, std::move(value)}}, edit_group());
        };
        bool visible = w.visible;
        if (ImGui::Checkbox(name.c_str(), &visible)) set("visible", visible);
        item_help("Draws this water. Off: kept, but not seen.");
        ImGui::SameLine();
        ImGui::TextDisabled("%s", std::string(world::water_kind_name(w.kind)).c_str());
        if (w.kind != world::WaterKind::river) {
            float level = w.level;
            if (ImGui::DragFloat("Level (m)", &level, 0.05f, -world::k_max_terrain_height, world::k_max_terrain_height)) {
                set("level", std::clamp(level, -world::k_max_terrain_height, world::k_max_terrain_height));
            }
        } else {
            float flow = w.flow;
            if (ImGui::SliderFloat("Flow (m/s)", &flow, 0.0f, 20.0f, "%.1f")) set("flow", std::clamp(flow, 0.0f, 20.0f));
        }
        float waves = w.waves;
        if (ImGui::SliderFloat("Waves", &waves, 0.0f, 4.0f, "%.2f")) set("waves", std::clamp(waves, 0.0f, 4.0f));
        float turbidity = w.turbidity;
        if (ImGui::SliderFloat("Murk", &turbidity, 0.0f, 1.0f, "%.2f")) set("turbidity", std::clamp(turbidity, 0.0f, 1.0f));
        float color[3] = {w.color.x, w.color.y, w.color.z};
        room_for_numbers("Colour");
        if (ImGui::ColorEdit3("Colour", color)) {
            set("color", {std::clamp(color[0], 0.0f, 1.0f), std::clamp(color[1], 0.0f, 1.0f), std::clamp(color[2], 0.0f, 1.0f)});
        }
        ImGui::PopID();
    }
}

void EditorPanels::draw_effects() {
    if (m_state.effects != nullptr) {
        const EffectsState::Stats& st = m_state.effects->stats();
        hint("%u running, %u particles born, %u cut, %u far", st.running, st.born, st.cut, st.far);
        hint("%u effect lights (%u past the nearest %u)", st.lights, st.lights_cut,
                            EffectsState::k_max_effect_lights);
        hint("Weather: %u particles, %u cut", st.weather, st.weather_cut);
        if (m_state.water_falls != nullptr && m_state.water_falls->stats().falls > 0) {
            const WaterFalls::Stats& f = m_state.water_falls->stats();
            hint("Waterfalls: %u (%u near), mist %u, spray %u, %u cut", f.falls, f.near, f.mist,
                                f.spray, f.cut);
            bool on = m_state.water_falls->settings().on;
            if (ImGui::Checkbox("Waterfall mist and spray", &on)) run("set_water_falls", {{"on", on}}, 0);
        }
        const EffectsState::EventCounts& ev = m_state.effects->events;
        hint("From events: %llu hits, %llu splashes, %llu dust, %llu steps, %llu refused",
                            static_cast<unsigned long long>(ev.hits), static_cast<unsigned long long>(ev.splashes),
                            static_cast<unsigned long long>(ev.dust), static_cast<unsigned long long>(ev.steps),
                            static_cast<unsigned long long>(ev.refused));
        if (st.missing > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "%u emitters or entities name nothing (get_effects)",
                               st.missing);
        }
    }
    // Played once, 10 m in front of the camera (spawn_effect).
    if (!ImGui::TreeNode("Play one 10 m ahead")) return;
    usize shown = 0;
    const auto offer = [&](const std::string& name) {
        if (shown++ % 4 != 0) ImGui::SameLine();
        const bool play = ImGui::SmallButton(name.c_str());
        item_help("Plays this effect once, 10 m in front of the camera.");
        if (play) {
            const EditorCamera& c = m_state.camera;
            const double yaw = static_cast<double>(c.yaw_degrees) * 0.017453292519943295;
            const double pitch = static_cast<double>(c.pitch_degrees) * 0.017453292519943295;
            const double ahead = 10.0;
            const double x = c.position.x - std::sin(yaw) * std::cos(pitch) * ahead;
            const double y = c.position.y + std::sin(pitch) * ahead;
            const double z = c.position.z - std::cos(yaw) * std::cos(pitch) * ahead;
            run("spawn_effect", {{"name", name}, {"position", {x, y, z}}}, 0);
        }
    };
    for (const world::Effect& f : m_state.scene.effects) offer(f.name);
    for (const world::Effect& f : world::built_in_effects()) {
        if (world::find_effect(m_state.scene.effects, f.name) == &f) offer(f.name);
    }
    ImGui::TreePop();
}

void EditorPanels::draw_terrain_brush() {
    ImGui::SeparatorText("Terrain brush");
    BrushSettings& b = m_state.brush;
    if (ImGui::Checkbox("Sculpt or paint (left mouse in the viewport)", &b.enabled) && b.enabled) {
        m_state.scatter_brush.enabled = false; // (one brush has the mouse)
        m_state.path_draw.enabled = false;
    }
    // (hole: a cave's or a dungeon's mouth; fill: ground in a hole again.)
    static constexpr const char* k_ops[] = {"raise", "lower", "smooth", "flatten", "hole", "fill", "paint", "erase"};
    static constexpr const char* k_labels[] = {"Raise", "Lower", "Smooth", "Flatten", "Hole", "Fill", "Paint", "Erase"};
    constexpr int ops = 8;
    int op = 0;
    for (int k = 0; k < ops; ++k) {
        if (b.op == k_ops[k]) op = k;
    }
    for (int k = 0; k < ops; ++k) {
        if (k > 0 && k != 4 && k != 6) beside(checkbox_width(k_labels[k]));
        if (ImGui::RadioButton(k_labels[k], op == k)) b.op = k_ops[k];
    }
    if (b.op == "paint" || b.op == "erase") {
        // Numbered as the layers below (1 lies everywhere under the others,
        // so 2 and up paint); paint_terrain's layer counts from 0.
        const auto count = static_cast<int>(m_state.scene.terrain.material.layers.size());
        if (count < 2) hint("Add a second terrain layer to paint it.");
        const int last = static_cast<int>(world::k_paintable_layers) + 1;
        int layer = static_cast<int>(b.layer) + 1;
        if (ImGui::SliderInt("Layer", &layer, 2, last)) b.layer = static_cast<u32>(std::clamp(layer, 2, last) - 1);
    }
    // Up to 128 samples (a dab stays a small part of a frame); larger
    // shapes come from import_height_map or sculpt_terrain over MCP.
    const double spacing = m_state.scene.terrain.empty() ? 1.0 : m_state.scene.terrain.spacing();
    const auto most = static_cast<float>(std::max(1.0, BrushSettings::max_radius(spacing)));
    b.radius = std::min(b.radius, static_cast<double>(most));
    float radius = static_cast<float>(b.radius);
    if (ImGui::SliderFloat("Radius (m)", &radius, 0.5f, most, "%.1f", ImGuiSliderFlags_Logarithmic)) {
        b.radius = std::clamp(static_cast<double>(radius), 0.5, static_cast<double>(most));
    }
    const bool metres = b.op == "raise" || b.op == "lower";
    if (!metres) b.strength = std::clamp(b.strength, 0.0f, 1.0f); // a raise's metres left from before
    ImGui::SliderFloat(metres ? "Strength (m a dab)" : "Strength", &b.strength, 0.0f, metres ? 10.0f : 1.0f, "%.2f");
    ImGui::SliderFloat("Falloff", &b.falloff, 0.0f, 1.0f, "%.2f");
    if (b.op == "flatten") {
        ImGui::Checkbox("To the ground where the stroke starts", &b.flatten_to_start);
        if (!b.flatten_to_start) ImGui::DragFloat("Height (m)", &b.height, 0.1f, -10000.0f, 10000.0f, "%.1f");
    }
}

void EditorPanels::draw_terrain_layers() {
    ImGui::SeparatorText("Terrain layers");
    // A copy: an edit replaces the scene's layers at once, mid-draw.
    const std::vector<world::TerrainLayer> layers = m_state.scene.terrain.material.layers;
    // All layers as set_terrain_layers takes them (it replaces the lot).
    const auto all = [&layers] {
        ai::Json out = ai::Json::array();
        for (const world::TerrainLayer& l : layers) {
            ai::Json maps = ai::Json::object();
            if (!l.maps.base_color.empty()) maps["base_color"] = l.maps.base_color;
            if (!l.maps.normal.empty()) maps["normal"] = l.maps.normal;
            if (!l.maps.roughness_metal.empty()) maps["roughness_metal"] = l.maps.roughness_metal;
            if (!l.maps.roughness.empty()) maps["roughness"] = l.maps.roughness;
            if (!l.maps.occlusion.empty()) maps["occlusion"] = l.maps.occlusion;
            if (l.maps.normal_green_down) maps["normal_green_down"] = true;
            out.push_back({{"base_color", triple_json(l.base_color)},
                           {"roughness", l.roughness},
                           {"maps", std::move(maps)},
                           {"tiling", l.tiling},
                           {"far_tiling", l.far_tiling},
                           {"patches", l.patches},
                           {"min_slope", l.min_slope},
                           {"max_slope", l.max_slope},
                           {"slope_blend", l.slope_blend},
                           {"min_height", l.min_height},
                           {"max_height", l.max_height},
                           {"height_blend", l.height_blend},
                           {"relief_map", l.relief_map},
                           {"relief", l.relief},
                           {"ground", world::to_string(l.ground)}});
        }
        return out;
    };
    const auto set = [this](ai::Json list) { run("set_terrain_layers", {{"layers", std::move(list)}}, edit_group()); };
    if (layers.empty()) {
        hint("No layers: the whole ground is one material.");
        if (ImGui::SmallButton("Change the material...")) run("show_command", {{"name", "set_terrain_material"}});
        item_help("Its colour, roughness and picture files. A layer added below covers it.");
    }
    for (usize i = 0; i < layers.size(); ++i) {
        const world::TerrainLayer& l = layers[i];
        ImGui::PushID(static_cast<int>(i));
        const bool open = ImGui::TreeNode("layer", "Layer %u%s", static_cast<unsigned>(i + 1),
                                          i == 0 ? " (everywhere)" : "");
        ImGui::SameLine();
        if (ImGui::SmallButton("Remove")) {
            ai::Json list = all();
            list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
            set(std::move(list));
        }
        if (open) {
            const auto field = [&](const char* key, ai::Json value) {
                ai::Json list = all();
                list[i][key] = std::move(value);
                set(std::move(list));
            };
            float color[3] = {l.base_color.x, l.base_color.y, l.base_color.z};
            room_for_numbers("Colour");
            if (ImGui::ColorEdit3("Colour", color, ImGuiColorEditFlags_Float)) {
                field("base_color", triple_json(Vec3{std::clamp(color[0], 0.0f, 1.0f), std::clamp(color[1], 0.0f, 1.0f),
                                                     std::clamp(color[2], 0.0f, 1.0f)}));
            }
            float rough = l.roughness;
            if (ImGui::SliderFloat("Roughness", &rough, 0.0f, 1.0f)) field("roughness", std::clamp(rough, 0.0f, 1.0f));
            float tiling = l.tiling;
            if (ImGui::SliderFloat("Tiling (m)", &tiling, world::k_min_terrain_tiling, 64.0f, "%.2f",
                                   ImGuiSliderFlags_Logarithmic)) {
                field("tiling", std::clamp(tiling, world::k_min_terrain_tiling, world::k_max_terrain_tiling));
            }
            float far_tiling = l.far_tiling;
            if (ImGui::SliderFloat("Far tiling (x)", &far_tiling, 1.0f, world::k_max_terrain_far_tiling, "%.1f")) {
                field("far_tiling", std::clamp(far_tiling, 1.0f, world::k_max_terrain_far_tiling));
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Far off the images are shown this many times larger (2 or more), turned, so their\n"
                                  "repeats do not show as a grid. 1: off (for paving, cobbles and other ground whose\n"
                                  "pieces have a size the eye knows).");
            }
            bool patches = l.patches;
            if (ImGui::Checkbox("Patches near by", &patches)) field("patches", patches);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Near by the images lie in irregular patches (turned, moved), so the same stone does not\n"
                                  "stand in rows. Off for ground with a direction: wind ripples, paving. Needs far tiling on.");
            }
            {
                // What the ground is to a foot: automatic (as found from the images), or set.
                static constexpr world::GroundKind k_kinds[] = {world::GroundKind::automatic, world::GroundKind::rock,
                                                                world::GroundKind::gravel,    world::GroundKind::dirt,
                                                                world::GroundKind::grass,     world::GroundKind::sand,
                                                                world::GroundKind::mud,       world::GroundKind::snow};
                const std::string shown = l.ground == world::GroundKind::automatic
                                              ? std::string("automatic (") + world::to_string(world::ground_kind_of(l)) + ")"
                                              : std::string(world::to_string(l.ground));
                if (ImGui::BeginCombo("Ground", shown.c_str())) {
                    for (const world::GroundKind k : k_kinds) {
                        if (ImGui::Selectable(world::to_string(k), k == l.ground)) field("ground", world::to_string(k));
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("What this ground is to a foot pressed into it: how deep footprints sink (snow deepest,\n"
                                      "then mud, sand, dirt, grass, gravel; rock takes none), the rim pushed up round them\n"
                                      "(mud's highest) and how soft their edges are (sand's softest). Automatic: from the\n"
                                      "images' file names, else pale grey ground is snow, else dirt. Wet weather turns it\n"
                                      "toward mud and lying snow toward snow on top of this.");
                }
            }
            if (!l.relief_map.empty()) {
                float relief = l.relief;
                if (ImGui::SliderFloat("Relief (m)", &relief, 0.0f, world::k_max_terrain_relief, "%.2f")) {
                    field("relief", std::clamp(relief, 0.0f, world::k_max_terrain_relief));
                }
            }
            if (i > 0) {
                float slope[2] = {l.min_slope, l.max_slope};
                if (ImGui::SliderFloat2("Slope (deg)", slope, 0.0f, 90.0f, "%.0f")) {
                    ai::Json list = all();
                    list[i]["min_slope"] = std::clamp(slope[0], 0.0f, 90.0f);
                    list[i]["max_slope"] = std::clamp(slope[1], 0.0f, 90.0f);
                    set(std::move(list));
                }
                float slope_blend = l.slope_blend;
                if (ImGui::SliderFloat("Slope blend", &slope_blend, 0.0f, 45.0f, "%.1f")) {
                    field("slope_blend", std::clamp(slope_blend, 0.0f, 90.0f));
                }
                float height[2] = {l.min_height, l.max_height};
                const float h = world::k_max_terrain_layer_height;
                if (ImGui::DragFloat2("Height (m)", height, 1.0f, -h, h, "%.0f")) {
                    ai::Json list = all();
                    list[i]["min_height"] = std::clamp(height[0], -h, h);
                    list[i]["max_height"] = std::clamp(height[1], -h, h);
                    set(std::move(list));
                }
                float height_blend = l.height_blend;
                if (ImGui::SliderFloat("Height blend", &height_blend, 0.0f, 500.0f, "%.0f", ImGuiSliderFlags_Logarithmic)) {
                    field("height_blend", std::clamp(height_blend, 0.0f, h));
                }
            }
            if (!l.maps.empty()) {
                std::string images;
                for (const std::string* path :
                     {&l.maps.base_color, &l.maps.normal, &l.maps.roughness_metal, &l.maps.roughness, &l.maps.occlusion}) {
                    if (!path->empty()) images += (images.empty() ? "" : ", ") + *path;
                }
                ImGui::TextWrapped("Images: %s", images.c_str());
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ImGui::BeginDisabled(layers.size() >= world::k_max_terrain_layers);
    if (ImGui::SmallButton("+ Layer")) {
        // A new layer over the rest on steep ground (rock), as a start.
        ai::Json list = all();
        list.push_back(layers.empty() ? ai::Json{{"base_color", {0.23, 0.2, 0.15}}}
                                      : ai::Json{{"base_color", {0.35, 0.34, 0.32}}, {"min_slope", 35.0}});
        set(std::move(list));
    }
    // A scan's folder as a new layer, at the size and height its own json says (set_terrain_layer_scan).
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
    const bool entered = ImGui::InputTextWithHint("##scan", "a ground scan's folder", m_scan_folder.data(),
                                                  m_scan_folder.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(m_scan_folder[0] == '\0');
    if (ImGui::SmallButton("+ From scan") || (entered && m_scan_folder[0] != '\0')) {
        run("set_terrain_layer_scan", {{"folder", std::string(m_scan_folder.data())}});
        m_scan_folder.fill('\0'); // (Enter twice is not two layers)
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("A new layer from a ground scan's folder: its colour, normal, roughness, occlusion and\n"
                          "height images are found by their names, and it lies at the size and height the scan's\n"
                          "own json says. It lies everywhere, over the layers before it, until its slope and\n"
                          "height are set.");
    }
    ImGui::EndDisabled();
}

void EditorPanels::draw_ground_recipe() {
    ImGui::SeparatorText("Ground recipe");
    ImGui::PushID("ground recipe"); // (its steps' buttons are not the terrain layers')
    // A number let go of in a way its widget never saw (its step gone, the panel hidden): dropped.
    if (m_recipe_step >= 0 && (ImGui::GetFrameCount() - m_recipe_frame > 1 ||
                               m_recipe_step >= static_cast<int>(m_state.scene.recipe.steps.size()))) {
        m_recipe_step = -1;
        m_recipe_key.clear();
    }
    if (m_road_color_step >= 0 && (ImGui::GetFrameCount() - m_road_color_frame > 1 ||
                                   m_road_color_step >= static_cast<int>(m_state.scene.recipe.steps.size()))) {
        m_road_color_step = -1; // (as a number let go of unseen)
    }
    // A copy: an edit replaces the scene's recipe at once, mid-draw.
    const world::GroundRecipe recipe = m_state.scene.recipe;
    // All steps as set_ground_recipe takes them (it takes the whole list).
    // (A path's baked stretches named by their step, not sent as text: set_ground_recipe's baked_from.)
    const auto all = [&recipe] {
        ai::Json list = ai::Json::parse(world::save_ground_recipe(recipe, false));
        for (usize k = 0; k < recipe.steps.size() && k < list.size(); ++k) {
            if (!recipe.steps[k].baked.empty()) list[k]["baked_from"] = k;
        }
        return list;
    };
    // In an open world the ground the steps reach may have to be loaded first: the command says
    // so ("loading ground") and the same steps are given again, a few times a second, until taken.
    const auto give = [this](const ai::Json& list) {
        const ai::CommandResult result = m_commands.execute("set_ground_recipe", {{"steps", list}}, {0, true});
        if (result.ok) {
            m_recipe_waiting = nullptr;
        } else if (result.error.rfind("loading ground", 0) == 0) {
            if (m_recipe_waiting.is_null()) {
                m_recipe_waiting_scene = m_state.scene_generation;
                m_recipe_waiting_on = m_state.scene.recipe;
            }
            m_recipe_waiting = list;
        } else {
            m_recipe_waiting = nullptr;
            log_warning("editor", "set_ground_recipe: " + result.error);
        }
    };
    const auto set = [&give](ai::Json list) { give(list); };
    const auto give_up = [this] {
        m_recipe_waiting = nullptr;
        if (m_state.world != nullptr && m_state.world->active(m_state.scene_generation)) m_state.world->bring({});
    };
    // Steps waiting for their ground are dropped once the scene, or its recipe, is no longer what
    // they were made from (another scene, an undo, a command from elsewhere): given late, they
    // would undo what came since.
    if (!m_recipe_waiting.is_null() &&
        (m_recipe_waiting_scene != m_state.scene_generation || !(m_recipe_waiting_on == m_state.scene.recipe))) {
        give_up();
    }
    if (!m_recipe_waiting.is_null()) {
        hint("Loading the ground the steps reach...");
        ImGui::SameLine();
        if (ImGui::SmallButton("Give up")) {
            give_up();
        } else if (ImGui::GetFrameCount() % 20 == 0) {
            // Given again only once the ground asked for is in (each try reads the maps again).
            bool coming = false;
            if (m_state.world != nullptr && m_state.world->active(m_state.scene_generation)) {
                for (const world::CellCoord c : m_state.world->brought()) coming = coming || m_state.world->ground_coming(c);
            }
            if (!coming) {
                const ai::Json again = m_recipe_waiting;
                give(again);
            }
        }
    }
    if (recipe.steps.empty()) {
        hint("No steps: the ground is as sculpted. Steps shape it without changing a file.");
    }
    for (usize i = 0; i < recipe.steps.size(); ++i) {
        const world::RecipeStep& s = recipe.steps[i];
        ImGui::PushID(static_cast<int>(i));
        bool enabled = s.enabled;
        if (ImGui::Checkbox("##on", &enabled)) {
            ai::Json list = all();
            if (enabled) list[i].erase("enabled"); else list[i]["enabled"] = false;
            set(std::move(list));
        }
        ImGui::SameLine();
        const bool open = ImGui::TreeNode("step", "%u %s%s%s", static_cast<unsigned>(i + 1),
                                          world::recipe_step_kind_name(s.kind), s.name.empty() ? "" : ": ", s.name.c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(i == 0);
        if (ImGui::SmallButton("Up")) {
            ai::Json list = all();
            std::swap(list[i], list[i - 1]);
            set(std::move(list));
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == recipe.steps.size());
        if (ImGui::SmallButton("Down")) {
            ai::Json list = all();
            std::swap(list[i], list[i + 1]);
            set(std::move(list));
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::SmallButton("Remove")) {
            ai::Json list = all();
            list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
            set(std::move(list));
        }
        if (open) {
            // A number: dragged freely, and the ground made again when it is let go.
            const auto number = [&](const char* label, const char* key, float value, float speed, float low, float high,
                                    const char* format) {
                if (m_recipe_step == static_cast<int>(i) && m_recipe_key == key && m_recipe_from != value) {
                    m_recipe_step = -1; // (the list changed under the hand: this is another step, or another number)
                    m_recipe_key.clear();
                }
                const bool mine = m_recipe_step == static_cast<int>(i) && m_recipe_key == key;
                float v = mine ? m_recipe_value : value;
                if (ImGui::DragFloat(label, &v, speed, low, high, format, ImGuiSliderFlags_AlwaysClamp)) {
                    m_recipe_step = static_cast<int>(i);
                    m_recipe_key = key;
                    m_recipe_value = v;
                    m_recipe_from = value;
                }
                if (m_recipe_step == static_cast<int>(i) && m_recipe_key == key &&
                    (ImGui::IsItemActive() || ImGui::IsItemDeactivated())) {
                    m_recipe_frame = ImGui::GetFrameCount();
                }
                if (ImGui::IsItemDeactivated() && m_recipe_step == static_cast<int>(i) && m_recipe_key == key) {
                    ai::Json list = all();
                    // ("road.tiling": a field of the step's road look, made whole if it had none.)
                    const std::string k = key;
                    const usize dot = k.find('.');
                    if (dot == std::string::npos) {
                        list[i][key] = std::clamp(m_recipe_value, low, high);
                    } else {
                        list[i][k.substr(0, dot)][k.substr(dot + 1)] = std::clamp(m_recipe_value, low, high);
                    }
                    m_recipe_step = -1;
                    m_recipe_key.clear();
                    if (m_recipe_value != value) set(std::move(list));
                }
            };
            number("Strength", "strength", s.strength, 0.01f, 0.0f, 1.0f, "%.2f");
            number("Falloff (m)", "falloff", s.falloff, 0.5f, 0.0f, world::k_max_recipe_falloff, "%.1f");
            switch (s.kind) {
            case world::RecipeStepKind::import:
            case world::RecipeStepKind::stamp:
                ImGui::TextWrapped("Map: %s", s.file.c_str());
                ImGui::Text("From %.0f, %.0f to %.0f, %.0f m", s.from.x, s.from.z, s.to.x, s.to.z);
                number("Black at (m)", "low", s.low, 0.5f, -10000.0f, 10000.0f, "%.1f");
                number("White at (m)", "high", s.high, 0.5f, -10000.0f, 10000.0f, "%.1f");
                if (ImGui::SmallButton("Read the map again")) set(all());
                break;
            case world::RecipeStepKind::noise: {
                number("Height (m)", "amount", s.amount, 0.1f, -10000.0f, 10000.0f, "%.1f");
                number("Size (m)", "wavelength", s.wavelength, 1.0f, 0.5f, world::k_max_recipe_wavelength, "%.1f");
                if (m_recipe_step == static_cast<int>(i) && m_recipe_key == "octaves" &&
                    m_recipe_from != static_cast<float>(s.octaves)) {
                    m_recipe_step = -1;
                    m_recipe_key.clear();
                }
                const bool held = m_recipe_step == static_cast<int>(i) && m_recipe_key == "octaves";
                int octaves = held ? static_cast<int>(m_recipe_value) : static_cast<int>(s.octaves);
                if (ImGui::SliderInt("Layers", &octaves, 1, static_cast<int>(world::k_max_recipe_octaves))) {
                    m_recipe_step = static_cast<int>(i);
                    m_recipe_key = "octaves";
                    m_recipe_value = static_cast<float>(octaves);
                    m_recipe_from = static_cast<float>(s.octaves);
                }
                if (m_recipe_step == static_cast<int>(i) && m_recipe_key == "octaves" &&
                    (ImGui::IsItemActive() || ImGui::IsItemDeactivated())) {
                    m_recipe_frame = ImGui::GetFrameCount();
                }
                if (ImGui::IsItemDeactivated() && m_recipe_step == static_cast<int>(i) && m_recipe_key == "octaves") {
                    const int to = std::clamp(static_cast<int>(m_recipe_value), 1, static_cast<int>(world::k_max_recipe_octaves));
                    ai::Json list = all();
                    list[i]["octaves"] = to;
                    m_recipe_step = -1;
                    m_recipe_key.clear();
                    if (to != static_cast<int>(s.octaves)) set(std::move(list));
                }
                bool ridged = s.ridged;
                if (ImGui::Checkbox("Ridged", &ridged)) {
                    ai::Json list = all();
                    list[i]["ridged"] = ridged;
                    set(std::move(list));
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Another seed")) {
                    ai::Json list = all();
                    list[i]["seed"] = (s.seed * 1664525u + 1013904223u) & world::k_max_recipe_seed;
                    set(std::move(list));
                }
                break;
            }
            case world::RecipeStepKind::terrace:
                number("Step height (m)", "amount", s.amount, 0.1f, 0.05f, 10000.0f, "%.2f");
                number("Sharpness", "sharpness", s.sharpness, 0.01f, 0.0f, 1.0f, "%.2f");
                break;
            case world::RecipeStepKind::raise:
                number("Raise (m)", "amount", s.amount, 0.1f, -10000.0f, 10000.0f, "%.1f");
                break;
            case world::RecipeStepKind::flatten:
                number("Height (m)", "height", s.height, 0.1f, -10000.0f, 10000.0f, "%.1f");
                break;
            case world::RecipeStepKind::river:
                ImGui::Text("Along %u points", static_cast<unsigned>(s.path.size()));
                number("Water depth (m)", "amount", s.amount, 0.05f, 0.1f, 50.0f, "%.2f");
                break;
            case world::RecipeStepKind::path: {
                ImGui::Text("Along %u points", static_cast<unsigned>(s.path.size()));
                number("Steepest grade", "amount", s.amount, 0.005f, 0.01f, 1.0f, "%.3f");
                // What lies on it: plain shaped ground, a trail worn in, or a road.
                int surface = static_cast<int>(s.surface);
                if (ImGui::Combo("Surface", &surface, "Plain\0Trail\0Road\0")) {
                    ai::Json list = all();
                    list[i]["surface"] = world::path_surface_name(static_cast<world::PathSurface>(surface));
                    if (surface == static_cast<int>(world::PathSurface::plain)) { // (a plain path takes no roadside)
                        list[i].erase("props");
                        list[i].erase("prop_changes");
                    }
                    set(std::move(list));
                }
                if (s.surface != world::PathSurface::plain) {
                    int layer = static_cast<int>(s.layer);
                    if (ImGui::Combo("Ground layer", &layer, "none\0layer 1\0layer 2\0layer 3\0layer 4\0layer 5\0layer 6\0layer 7\0") &&
                        layer != static_cast<int>(s.layer)) {
                        ai::Json list = all();
                        list[i]["layer"] = layer;
                        set(std::move(list));
                    }
                    item_help("The terrain layer painted over it (drawn, not stored)");
                    number("Edge (m)", "edge", s.edge, 0.05f, 0.0f, world::k_max_path_edge, "%.2f");
                    if (s.surface == world::PathSurface::trail) {
                        number("Worn dip (m)", "dip", s.dip, 0.01f, 0.0f, world::k_max_path_dip, "%.2f");
                    }
                    if (s.surface != world::PathSurface::plain) {
                        number("Wear", "wear", s.wear, 0.01f, 0.0f, 1.0f, "%.2f");
                        // Its roadside: a ready-made one put on (dress_road), or what its rules make.
                        int style = 0;
                        const std::string shown = s.props.empty() ? "Roadside: bare" : "Roadside: " + std::to_string(s.props.size()) + " rules";
                        ImGui::TextUnformatted(shown.c_str());
                        if (ImGui::Combo("Dress", &style, "Choose...\0Bare\0Country\0Town\0Highway\0Trail\0") && style > 0) {
                            static constexpr const char* k_styles[] = {"", "none", "country", "town", "highway", "trail"};
                            run("dress_road", {{"step", i}, {"style", k_styles[style]}}, 0);
                        }
                        item_help("Poles and wires, signs, guard rails on bends and drops, street lamps: placed along it by themselves");
                    }
                    if (s.surface == world::PathSurface::road) {
                        // The road mesh's look (its maps: the set_ground_recipe command's road.maps).
                        const Vec3 shown = m_road_color_step == static_cast<int>(i) ? m_road_color : s.road_color;
                        float color[3] = {shown.x, shown.y, shown.z};
                        room_for_numbers("Road colour");
                        if (ImGui::ColorEdit3("Road colour", color, ImGuiColorEditFlags_Float)) {
                            m_road_color = {color[0], color[1], color[2]};
                            m_road_color_step = static_cast<int>(i);
                        }
                        if (m_road_color_step == static_cast<int>(i)) m_road_color_frame = ImGui::GetFrameCount();
                        if (ImGui::IsItemDeactivatedAfterEdit() && m_road_color_step == static_cast<int>(i)) {
                            ai::Json list = all();
                            list[i]["road"]["color"] = {m_road_color.x, m_road_color.y, m_road_color.z};
                            m_road_color_step = -1;
                            set(std::move(list));
                        }
                        number("Road roughness", "road.roughness", s.road_roughness, 0.01f, 0.0f, 1.0f, "%.2f");
                        number("Texture size (m)", "road.tiling", s.road_tiling, 0.05f, world::k_min_road_tiling, world::k_max_road_tiling, "%.2f");
                        number("Soft edge", "road.soft_edge", s.road_soft_edge, 0.01f, 0.0f, 1.0f, "%.2f");
                    }
                }
                // Baking: its wear and the things its along-path scatter places, frozen (bake_path).
                if (s.baked.empty()) {
                    ImGui::TextDisabled("Procedural all along");
                } else {
                    usize things = 0;
                    for (const world::BakedStretch& b : s.baked) things += b.items.size() + b.decals.size();
                    ImGui::Text("Baked: %u stretches to %.0f m, %u things", static_cast<unsigned>(s.baked.size()),
                                s.baked.back().to, static_cast<unsigned>(things));
                }
                if (ImGui::SmallButton("Bake next 64 m")) run("bake_path", {{"step", i}, {"mode", "next"}, {"length", 64}}, 0);
                item_help("Freeze its wear and scatter on from where the last baked stretch ends");
                ImGui::SameLine();
                if (ImGui::SmallButton("Bake whole")) run("bake_path", {{"step", i}, {"mode", "whole"}}, 0);
                if (!s.baked.empty()) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Unbake")) run("unbake_path", {{"step", i}}, 0);
                    item_help("Hand every baked stretch back to the rules");
                }
                break;
            }
            case world::RecipeStepKind::erode:
                number("Rain (drops a square metre)", "amount", s.amount, 0.01f, 0.05f, 4.0f, "%.2f");
                if (ImGui::SmallButton("Other drops")) {
                    ai::Json list = all();
                    list[i]["seed"] = (s.seed * 1664525u + 1013904223u) & world::k_max_recipe_seed;
                    set(std::move(list));
                }
                break;
            }
            const bool along_path = s.kind == world::RecipeStepKind::river || s.kind == world::RecipeStepKind::path;
            if (along_path) {
                // (A river or path lies along its spline: no outline.)
            } else if (!s.outline.empty()) {
                ImGui::Text("Inside an outline of %u points", static_cast<unsigned>(s.outline.size()));
                ImGui::SameLine();
                // (Rain falls only inside an outline: an erode step keeps its own.)
                if (s.kind != world::RecipeStepKind::erode && ImGui::SmallButton("Everywhere")) {
                    ai::Json list = all();
                    list[i].erase("outline");
                    set(std::move(list));
                }
            } else if (ImGui::SmallButton("Only round the camera (128 m)")) {
                const DVec3 c = m_state.camera.position;
                ai::Json list = all();
                list[i]["outline"] = {{c.x - 64.0, c.z - 64.0}, {c.x + 64.0, c.z - 64.0}, {c.x + 64.0, c.z + 64.0}, {c.x - 64.0, c.z + 64.0}};
                if (!(s.falloff > 0.0f)) list[i]["falloff"] = 16.0;
                set(std::move(list));
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    // The path pen: click the ground to lay a new trail or road (path_draw_tool.h).
    PathDrawSettings& pen = m_state.path_draw;
    ImGui::BeginDisabled(recipe.steps.size() >= world::k_max_recipe_steps);
    for (const world::PathSurface surface : {world::PathSurface::trail, world::PathSurface::road}) {
        const bool on = pen.enabled && pen.surface == surface;
        const char* label = surface == world::PathSurface::trail ? "Draw trail" : "Draw road";
        if (ImGui::Selectable(label, on, 0, ImVec2(ImGui::CalcTextSize("Draw trail").x + 8.0f, 0.0f))) {
            if (on) {
                pen.enabled = false;
            } else {
                if (pen.surface != surface) pen.width = surface == world::PathSurface::road ? 7.0f : 2.5f;
                pen.enabled = true;
                pen.surface = surface;
                m_state.brush.enabled = false; // (one tool has the mouse)
                m_state.scatter_brush.enabled = false;
            }
        }
        ImGui::SameLine();
    }
    ImGui::NewLine();
    ImGui::EndDisabled();
    if (pen.enabled) {
        ImGui::SliderFloat("Width (m)", &pen.width, 0.5f, 40.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
        int layer = static_cast<int>(pen.layer);
        if (ImGui::Combo("Paint layer", &layer, "none\0layer 1\0layer 2\0layer 3\0layer 4\0layer 5\0layer 6\0layer 7\0")) {
            pen.layer = static_cast<u32>(layer);
        }
        if (pen.surface == world::PathSurface::road) {
            static constexpr const char* k_styles[] = {"none", "country", "town", "highway"};
            int style = 0;
            for (int s = 0; s < 4; ++s) style = pen.roadside == k_styles[s] ? s : style;
            if (ImGui::Combo("Roadside", &style, "Bare\0Country\0Town\0Highway\0")) pen.roadside = k_styles[style];
            item_help("What stands along it by itself: poles and wires, signs, guard rails on bends and drops, street lamps");
        }
        hint("%zu points: click the ground; Backspace takes one back, Enter finishes, Escape drops it and puts the pen away",
                            pen.points.size());
        ImGui::BeginDisabled(pen.points.size() < 2);
        if (ImGui::SmallButton("Finish")) finish_path_draw(m_state, m_commands);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(pen.points.empty());
        if (ImGui::SmallButton("Take a point back")) pen.points.pop_back();
        ImGui::SameLine();
        if (ImGui::SmallButton("Drop")) pen.points.clear();
        ImGui::EndDisabled();
        if (!pen.error.empty()) ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", pen.error.c_str());
    }
    ImGui::BeginDisabled(recipe.steps.size() >= world::k_max_recipe_steps);
    const auto add = [&](ai::Json step) {
        ai::Json list = all();
        list.push_back(std::move(step));
        set(std::move(list));
    };
    if (ImGui::SmallButton("+ Noise")) add({{"kind", "noise"}, {"amount", 4.0}, {"wavelength", 96.0}});
    beside(button_width("+ Terrace"));
    if (ImGui::SmallButton("+ Terrace")) add({{"kind", "terrace"}, {"amount", 4.0}});
    beside(button_width("+ Raise"));
    if (ImGui::SmallButton("+ Raise")) add({{"kind", "raise"}, {"amount", 1.0}});
    beside(button_width("+ Erode"));
    if (ImGui::SmallButton("+ Erode")) {
        // Rain over 256 m round the camera, as a start.
        const DVec3 c = m_state.camera.position;
        add({{"kind", "erode"}, {"amount", 1.0}, {"falloff", 16.0},
             {"outline", {{c.x - 128.0, c.z - 128.0}, {c.x + 128.0, c.z - 128.0}, {c.x + 128.0, c.z + 128.0}, {c.x - 128.0, c.z + 128.0}}}});
    }
    beside(button_width("+ Flatten"));
    if (ImGui::SmallButton("+ Flatten")) {
        // To the ground under the camera, as a start.
        const DVec3 c = m_state.camera.position;
        add({{"kind", "flatten"}, {"height", m_state.scene.terrain.height_at(c.x, c.z).value_or(0.0)}});
    }
    // A height map, laid over the square of 1 km the camera stands in the middle of (the
    // numbers are the step's own after; set_ground_recipe over MCP places it exactly).
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    ImGui::InputTextWithHint("##map", "height map (.png, .r16)", m_recipe_file.data(), m_recipe_file.size());
    beside(button_width("+ Import"));
    ImGui::BeginDisabled(m_recipe_file[0] == '\0');
    const auto map = [&](const char* kind) {
        const DVec3 c = m_state.camera.position;
        add({{"kind", kind}, {"file", std::string(m_recipe_file.data())},
             {"from", {c.x - 512.0, c.z - 512.0}}, {"to", {c.x + 512.0, c.z + 512.0}}});
    };
    if (ImGui::SmallButton("+ Import")) map("import");
    beside(button_width("+ Stamp"));
    if (ImGui::SmallButton("+ Stamp")) map("stamp");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::PopID();
}

void EditorPanels::create_ahead(ai::Json args, const std::string& command) {
    // In front of the camera, so it shows up where the person looks.
    const std::string name = command.empty() ? "create_entity" : command;
    const DVec3 at = place_ahead(m_state.camera, name);
    args["position"] = {at.x, at.y, at.z};
    const ai::CommandResult result = m_commands.execute(name.c_str(), args, {});
    if (result.ok) {
        if (result.value.contains("id")) run("select_entity", {{"id", result.value["id"]}});
    } else {
        log_warning("editor", name + ": " + result.error);
    }
}

void EditorPanels::draw_outliner() {
    // (Adding is the toolbar's + Add.)
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##outliner_filter", "Search the scene", m_outliner_filter.data(), m_outliner_filter.size());
    const bool placed_picked = picked_placed(m_state).has_value();
    ImGui::BeginDisabled(!placed_picked && m_state.scene.find(m_state.selected) == nullptr);
    if (ImGui::SmallButton("Delete")) {
        if (placed_picked) {
            m_viewport.placed().delete_picked();
        } else {
            run("delete_entities", {{"ids", {m_state.selected}}});
        }
    }
    ImGui::EndDisabled();
    item_help("Delete", "Takes the picked thing away. Undo brings it back.", "Del");
    beside(button_width("Selected to kit"));
    {
        const world::Entity* selected = m_state.scene.find(m_state.selected);
        ImGui::BeginDisabled(selected == nullptr || selected->shape == world::Shape::kit);
        if (ImGui::SmallButton("Selected to kit")) {
            usize n = m_state.scene.kits.size() + 1;
            while (m_state.scene.find_kit("kit " + std::to_string(n)) != nullptr) ++n;
            const std::string name = "kit " + std::to_string(n);
            run("create_kit", {{"name", name}, {"from_entities", {m_state.selected}}, {"replace_entities", true}});
        }
        ImGui::EndDisabled();
        // Prefabs: the selected entity made one, or, in an instance, its changes applied to every
        // instance, undone, or unlinked.
        const bool linked = selected != nullptr && !selected->prefab.name.empty();
        beside(button_width("Selected to prefab"));
        ImGui::BeginDisabled(selected == nullptr || linked || selected->person != 0);
        if (ImGui::SmallButton("Selected to prefab")) {
            usize n = m_state.scene.prefabs.size() + 1;
            const auto used = [&](const std::string& name) {
                if (m_state.scene.find_prefab(name) != nullptr) return true;
                // (Nor a name entities are still linked to: a prefab undone away.)
                return std::any_of(m_state.scene.entities().begin(), m_state.scene.entities().end(),
                                   [&](const world::Entity& e) { return e.prefab.name == name; });
            };
            while (used("prefab " + std::to_string(n))) ++n;
            run("create_prefab", {{"name", "prefab " + std::to_string(n)}, {"from_entities", {m_state.selected}}});
        }
        ImGui::EndDisabled();
        if (linked) {
            ImGui::TextDisabled("In prefab \"%s\"", selected->prefab.name.c_str());
            const world::EntityId id = m_state.selected;
            // (This entity's changes alone: another's in the instance stay its own.)
            beside(button_width("Apply to all"));
            if (ImGui::SmallButton("Apply to all")) run("apply_prefab", {{"id", id}, {"ids", {id}}});
            beside(button_width("Revert"));
            if (ImGui::SmallButton("Revert")) run("revert_prefab", {{"id", id}});
            beside(button_width("Unpack"));
            if (ImGui::SmallButton("Unpack")) run("unpack_prefab", {{"id", id}});
        }
    }

    const auto& entities = m_state.scene.entities();
    // Those the search finds, worked out again only when the search, the scene or its size changed
    // (an open world may hold a great many: not every frame).
    const std::string_view filter(m_outliner_filter.data());
    // (A rename, or one gone and another come in one step, is a change: commands' count. Cells streamed
    // in or out change the size.)
    // (At most four times a second for those: cells streaming in change the size each frame.)
    const bool other = entities.size() != m_outliner_rows_of || m_state.scene_generation != m_outliner_rows_scene ||
                       m_commands.changes() != m_outliner_rows_changes;
    const bool new_search = filter != m_outliner_rows_filter;
    if (new_search || (other && !m_outliner_searching && ImGui::GetTime() - m_outliner_rows_at >= 0.25)) {
        m_outliner_rows_at = ImGui::GetTime();
        m_outliner_rows_filter = filter;
        m_outliner_rows_of = entities.size();
        m_outliner_rows_scene = m_state.scene_generation;
        m_outliner_rows_changes = m_commands.changes();
        m_outliner_finding.clear();
        m_outliner_find_at = 0;
        m_outliner_searching = !filter.empty();
        // A new search shows its finds as they come; a search again (the scene changed) keeps showing the
        // last one's until it is through.
        if (new_search) m_outliner_rows.clear();
    }
    if (m_outliner_searching) {
        // At most a fifth of a millisecond a frame (the clock read every 1,024 names).
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(200);
        usize& at = m_outliner_find_at;
        at = std::min(at, entities.size()); // (fewer since: the rest is looked at again next time)
        while (at < entities.size()) {
            if (contains_ignoring_case(entities[at].name, m_outliner_rows_filter)) m_outliner_finding.push_back(entities[at].id);
            if ((++at & 1023u) == 0 && std::chrono::steady_clock::now() >= until) break;
        }
        if (at >= entities.size()) {
            m_outliner_rows.swap(m_outliner_finding);
            m_outliner_finding.clear();
            m_outliner_searching = false;
        }
    }
    const usize shown = filter.empty() ? entities.size() : m_outliner_rows.size();
    if (ImGui::BeginChild("outliner", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        // Zones, sounds, places and the like by group first (few, and folded with a click), then every entity.
        const usize placed_shown = m_viewport.placed().draw_rows(filter);
        const std::span<const EntityKind> kinds = entity_kinds();
        const std::span<const Rgb> colours = entity_kind_colours(*look().colors, look().settings.accent);
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const world::Entity* found = filter.empty() ? &entities[static_cast<usize>(i)] : m_state.scene.find(m_outliner_rows[static_cast<usize>(i)]);
                if (found == nullptr) continue; // (removed since the search)
                const world::Entity& e = *found;
                ImGui::PushID(static_cast<int>(e.id));
                // A row: its kind's icon in its colour, its name (dimmed while hidden), and an eye at the right
                // while the row is hovered or the thing hidden that shows or hides it (set_entity visible; not a
                // person's, which set_person changes).
                const usize kind = entity_kind_index(e);
                const char* label = e.name.empty() ? "(unnamed)" : e.name.c_str();
                const float row_x = ImGui::GetCursorPosX();
                const float row_end = row_x + ImGui::GetContentRegionAvail().x;
                const bool clicked = ImGui::Selectable("##row", e.id == m_state.selected, ImGuiSelectableFlags_AllowOverlap);
                // (Over the eye too: else the eye, hovered, would take the row's hover and vanish.)
                const bool row_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
                if (ImGui::IsItemHovered()) {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        run("focus_entity", {{"id", e.id}}); // (as Unreal and Unity: a double click frames it)
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) { // (the card's text made only when it shows)
                        std::string about(kinds[kind].name);
                        if (!e.prefab.name.empty()) about += " in prefab \"" + e.prefab.name + "\"";
                        if (!e.visible) about += ", hidden";
                        item_help(label, about + ". Click to pick it, double-click to frame it.");
                    }
                }
                ImGui::SameLine(row_x, 0.0f);
                ImGui::TextColored(to_imvec(colours[kind], e.visible ? 1.0f : 0.5f), "%s", kinds[kind].icon);
                ImGui::SameLine();
                if (e.visible) {
                    ImGui::TextUnformatted(label);
                } else {
                    ImGui::TextDisabled("%s", label);
                }
                if ((row_hovered || !e.visible) && e.person == 0) {
                    const char* eye = e.visible ? icons::eye : icons::eye_off;
                    const float eye_w = ImGui::CalcTextSize(eye).x + ImGui::GetStyle().FramePadding.x * 2.0f;
                    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), row_end - eye_w));
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    if (ImGui::SmallButton(eye)) run("set_entity", {{"id", e.id}, {"visible", !e.visible}});
                    ImGui::PopStyleColor();
                    item_help(e.visible ? "Hide" : "Show", e.visible ? "Hide it: not drawn and not solid. Click again to show it."
                                                                     : "It is hidden. Click to show it again.");
                }
                if (clicked) run("select_entity", {{"id", e.id}});
                ImGui::PopID();
            }
        }
        if (entities.empty() && placed_shown == 0) {
            hint("Empty scene. Use + Add in the toolbar, or ask Claude in the Chat to build one.");
        } else if (shown == 0 && placed_shown == 0) {
            ImGui::TextDisabled("Nothing is called that.");
        }
    }
    ImGui::EndChild();
}

void EditorPanels::draw_properties() {
    const world::Entity* e = m_state.scene.find(m_state.selected);
    if (e == nullptr && m_viewport.placed().draw_details(m_details_cards)) return; // (a zone, a sound, a place...)
    if (e == nullptr) {
        ImGui::PushTextWrapPos(0.0f);
        hint("Nothing picked. Pick something in the Outliner to see its settings here.");
        ImGui::PopTextWrapPos();
        return;
    }
    const ai::Json id = e->id;
    const auto set = [this, &id](const char* field, ai::Json value) {
        run("set_entity", {{"id", id}, {field, std::move(value)}}, edit_group());
    };

    std::array<char, 129> name{};
    std::snprintf(name.data(), name.size(), "%s", e->name.c_str());
    if (ImGui::InputText("Name", name.data(), name.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
        set("name", std::string(name.data()));
    }
    Cards& cards = m_details_cards;
    cards.find_box();
    if (cards.begin("Transform", icons::move, {"Position", "Rotation", "Scale"})) {
        double position[3] = {e->transform.position.x, e->transform.position.y,
                              e->transform.position.z};
        room_for_numbers("Position");
        if (ImGui::DragScalarN("Position", ImGuiDataType_Double, position, 3, 0.05f, nullptr, nullptr,
                               "%.3f")) {
            set("position", {position[0], position[1], position[2]});
        }
        const EulerDegrees r = euler_from_quat(e->transform.rotation);
        float rotation[3] = {r.pitch, r.yaw, r.roll};
        if (Cards::reset_dot(std::abs(r.pitch) + std::abs(r.yaw) + std::abs(r.roll) > 1e-3f, "Rotation")) {
            set("rotation", {{"pitch", 0.0}, {"yaw", 0.0}, {"roll", 0.0}});
        }
        room_for_numbers("Rotation");
        if (ImGui::DragFloat3("Rotation", rotation, 0.5f, -360.0f, 360.0f, "%.1f")) {
            set("rotation", {{"pitch", rotation[0]}, {"yaw", rotation[1]}, {"roll", rotation[2]}});
        }
        float scale[3] = {e->transform.scale.x, e->transform.scale.y, e->transform.scale.z};
        if (Cards::reset_dot(!same3(e->transform.scale, Vec3{1.0f, 1.0f, 1.0f}), "Scale")) set("scale", {1.0, 1.0, 1.0});
        room_for_numbers("Scale");
        if (ImGui::DragFloat3("Scale", scale, 0.02f, 0.0001f, 1e6f, "%.3f")) {
            for (float& v : scale) {
                v = std::max(v, 0.0001f);
            }
            set("scale", triple_json(scale));
        }
        cards.end();
    }
    if (cards.begin("Shape", icons::box, {"Shape", "Kit", "Stamp", "Opacity", "Softness", "Seed", "Hole depth", "Width", "Height",
                                           "Held by", "Weight", "Stiffness", "Other end", "Slack", "Thickness", "Drawn as", "Mesh",
                                           "Reload", "Triangles"})) {
        // "kit" needs a kit to place: offered only when the scene has one.
        const bool kits = !m_state.scene.kits.empty() || e->shape == world::Shape::kit;
        std::vector<const char*> shapes = {"cube", "sphere", "plane", "mesh"};
        if (kits) shapes.push_back("kit");
        shapes.push_back("decal");
        shapes.push_back("cloth");
        shapes.push_back("rope");
        const char* current = world::to_string(e->shape);
        int shape = 0;
        for (usize i = 0; i < shapes.size(); ++i) {
            if (std::string_view(shapes[i]) == current) shape = static_cast<int>(i);
        }
        if (ImGui::Combo("Shape", &shape, shapes.data(), static_cast<int>(shapes.size()))) {
            const std::string_view chosen = shapes[static_cast<usize>(shape)];
            if (chosen == "kit" && m_state.scene.find_kit(e->kit) == nullptr) {
                if (!m_state.scene.kits.empty()) {
                    run("set_entity", {{"id", id}, {"kit", m_state.scene.kits.front().name}}, edit_group());
                }
            } else {
                set("shape", std::string(chosen));
            }
        }
        if (e->shape == world::Shape::kit) {
            if (ImGui::BeginCombo("Kit", e->kit.c_str())) {
                for (const world::Kit& kit : m_state.scene.kits) {
                    if (ImGui::Selectable(kit.name.c_str(), kit.name == e->kit)) {
                        set("kit", kit.name);
                    }
                }
                ImGui::EndCombo();
            }
            if (const world::Kit* kit = m_state.scene.find_kit(e->kit)) {
                ImGui::TextDisabled("%zu pieces (their own materials)", kit->pieces.size());
            }
        }
        if (e->shape == world::Shape::decal) {
            int mask = static_cast<int>(e->decal.shape);
            const char* const masks[] = {"disc", "rectangle", "ring", "splat", "cracks", "image"};
            if (ImGui::Combo("Stamp", &mask, masks, IM_ARRAYSIZE(masks))) {
                set("decal", {{"shape", masks[mask]}});
            }
            float opacity = e->decal.opacity;
            if (ImGui::SliderFloat("Opacity", &opacity, 0.0f, 1.0f)) {
                set("decal", {{"opacity", std::clamp(opacity, 0.0f, 1.0f)}});
            }
            float softness = e->decal.softness;
            if (ImGui::SliderFloat("Softness", &softness, 0.0f, 1.0f)) {
                set("decal", {{"softness", std::clamp(softness, 0.0f, 1.0f)}});
            }
            u32 seed = e->decal.seed;
            const u32 step = 1;
            if (ImGui::InputScalar("Seed", ImGuiDataType_U32, &seed, &step)) {
                set("decal", {{"seed", seed}});
            }
            float hole = e->decal.depth;
            if (ImGui::DragFloat("Hole depth (m)", &hole, 0.01f, 0.0f, world::k_max_decal_depth, "%.2f",
                                 ImGuiSliderFlags_AlwaysClamp)) {
                set("decal", {{"depth", std::clamp(hole, 0.0f, world::k_max_decal_depth)}});
            }
            item_help("A pothole or crater seen in the stamp (disc, rectangle, splat); 0: flat");
        }
        if (e->shape == world::Shape::cloth) {
            float width = e->cloth.width;
            if (ImGui::DragFloat("Width", &width, 0.01f, 0.05f, 20.0f, "%.2f m")) {
                set("cloth", {{"width", std::clamp(width, 0.05f, 20.0f)}});
            }
            float height = e->cloth.height;
            if (ImGui::DragFloat("Height", &height, 0.01f, 0.05f, 20.0f, "%.2f m")) {
                set("cloth", {{"height", std::clamp(height, 0.05f, 20.0f)}});
            }
            int pin = static_cast<int>(e->cloth.pin);
            const char* const pins[] = {"top", "corners", "left"};
            if (ImGui::Combo("Held by", &pin, pins, IM_ARRAYSIZE(pins))) {
                set("cloth", {{"pin", pins[pin]}});
            }
            float weight = e->cloth.weight;
            if (ImGui::SliderFloat("Weight", &weight, 0.02f, 5.0f, "%.2f kg/m2", ImGuiSliderFlags_Logarithmic)) {
                set("cloth", {{"weight", std::clamp(weight, 0.02f, 5.0f)}});
            }
            float stiffness = e->cloth.stiffness;
            if (ImGui::SliderFloat("Stiffness", &stiffness, 0.0f, 1.0f)) {
                set("cloth", {{"stiffness", std::clamp(stiffness, 0.0f, 1.0f)}});
            }
        }
        if (e->shape == world::Shape::rope) {
            float end[3] = {e->rope.end.x, e->rope.end.y, e->rope.end.z};
            room_for_numbers("Other end");
            if (ImGui::DragFloat3("Other end", end, 0.02f, -100.0f, 100.0f, "%.2f m")) {
                world::RopeSettings tried = e->rope;
                tried.end = {end[0], end[1], end[2]};
                if (world::rope_problem(tried).empty()) set("rope", {{"end", {end[0], end[1], end[2]}}}); // (0.05 to 100 m away)
            }
            bool held = e->rope.hold_end;
            if (ImGui::Checkbox("Other end held", &held)) {
                set("rope", {{"hold_end", held}});
            }
            float slack = e->rope.slack;
            if (ImGui::SliderFloat("Slack", &slack, 1.0f, 3.0f, "%.2f x")) {
                set("rope", {{"slack", std::clamp(slack, 1.0f, 3.0f)}});
            }
            float thickness = e->rope.thickness;
            if (ImGui::SliderFloat("Thickness", &thickness, 0.005f, 0.5f, "%.3f m", ImGuiSliderFlags_Logarithmic)) {
                set("rope", {{"thickness", std::clamp(thickness, 0.005f, 0.5f)}});
            }
            int look = static_cast<int>(e->rope.look);
            const char* const looks[] = {"rope", "chain"};
            if (ImGui::Combo("Drawn as", &look, looks, IM_ARRAYSIZE(looks))) {
                set("rope", {{"look", looks[look]}});
            }
            float rope_weight = e->rope.weight;
            if (ImGui::SliderFloat("Weight", &rope_weight, 0.01f, 50.0f, "%.2f kg/m", ImGuiSliderFlags_Logarithmic)) {
                set("rope", {{"weight", std::clamp(rope_weight, 0.01f, 50.0f)}});
            }
            for (const bool start : {true, false}) {
                const world::RopeTie& tie = start ? e->rope.tie_start : e->rope.tie_end;
                const char* const key = start ? "tie_start" : "tie_end";
                ImGui::PushID(key);
                const char* const which = start ? "First end" : "Other end";
                if (!tie.tied()) {
                    if (ImGui::Button("Tie to what it is at")) set("rope", {{key, ai::Json::object()}});
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s: not tied", which);
                } else {
                    // (Hidden, or not followed yet: looked for in the scene.)
                    world::EntityId to = m_state.ropes != nullptr ? m_state.ropes->tied_to(e->id)[start ? 0 : 1] : 0;
                    if (to == 0) to = world::tied_to(m_state.scene, *e, tie);
                    const world::Entity* thing = m_state.scene.find(to);
                    if (ImGui::Button("Untie")) set("rope", {{key, nullptr}});
                    ImGui::SameLine();
                    if (thing == nullptr) ImGui::TextDisabled("%s: tied to a thing that is gone", which);
                    else ImGui::Text("%s: tied to %s (%llu)", which, thing->name.c_str(), static_cast<unsigned long long>(to));
                    float at[3] = {tie.at.x, tie.at.y, tie.at.z};
                    if (thing != nullptr && ImGui::DragFloat3("Where on it", at, 0.01f, -world::k_max_rope_tie_at, world::k_max_rope_tie_at, "%.2f")) {
                        set("rope", {{key, {{"at", {at[0], at[1], at[2]}}}}});
                    }
                }
                ImGui::PopID();
            }
        }
        if (e->shape == world::Shape::mesh || !e->mesh.empty()) {
            ImGui::TextWrapped("Mesh: %s", e->mesh.empty() ? "(none)" : e->mesh.c_str());
            if (m_state.meshes != nullptr && !e->mesh.empty()) {
                if (const MeshLibrary::Mesh* m = m_state.meshes->find(e->mesh)) {
                    ImGui::TextDisabled("%u triangles, %u clusters, %u levels", m->triangles, m->clusters,
                                        m->levels);
                } else {
                    ImGui::TextDisabled("not loaded (see the log)");
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Reimport")) {
                    run("import_mesh", {{"path", e->mesh}, {"reload", true}});
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Read the file again (after it changed on disk).");
                // What the import kept apart or left out, and why (import_mesh's warnings).
                if (const MeshLibrary::Mesh* m = m_state.meshes->find(e->mesh); m != nullptr && !m->warnings.empty()) {
                    if (ImGui::TreeNode("import_notes", "Import notes (%zu)", m->warnings.size())) {
                        ImGui::PushTextWrapPos(0.0f);
                        for (const std::string& w : m->warnings) ImGui::TextDisabled("%s", w.c_str());
                        ImGui::PopTextWrapPos();
                        ImGui::TreePop();
                    }
                }
            }
        }
        cards.end();
    }
    if (cards.begin("Look", icons::palette, {"Base colour", "Colour", "Roughness", "Metallic", "Emissive", "Glow", "Glow map", "Glass",
                                              "Glass bends", "Two-sided", "Cut-out", "Light through", "Light through colour",
                                              "Light through map", "Visible", "Mirror", "Mirror faces", "Mirror size", "Mirror offset"})) {
        const world::Material plain{};
        float color[3] = {e->material.base_color.x, e->material.base_color.y, e->material.base_color.z};
        if (Cards::reset_dot(!same3(e->material.base_color, plain.base_color), "Base colour")) set("base_color", triple_json(plain.base_color));
        room_for_numbers("Base colour");
        if (ImGui::ColorEdit3("Base colour", color, ImGuiColorEditFlags_Float)) {
            for (float& v : color) {
                v = std::clamp(v, 0.0f, 1.0f);
            }
            set("base_color", triple_json(color));
        }
        float roughness = e->material.roughness;
        if (Cards::reset_dot(!near(roughness, plain.roughness), "Roughness")) set("roughness", plain.roughness);
        if (ImGui::SliderFloat("Roughness", &roughness, 0.0f, 1.0f)) {
            set("roughness", std::clamp(roughness, 0.0f, 1.0f));
        }
        float metallic = e->material.metallic;
        if (Cards::reset_dot(!near(metallic, plain.metallic), "Metallic")) set("metallic", plain.metallic);
        if (ImGui::SliderFloat("Metallic", &metallic, 0.0f, 1.0f)) {
            set("metallic", std::clamp(metallic, 0.0f, 1.0f));
        }
        float emissive[3] = {e->material.emissive.x, e->material.emissive.y, e->material.emissive.z};
        if (Cards::reset_dot(!same3(e->material.emissive, plain.emissive), "Emissive")) set("emissive", triple_json(plain.emissive));
        room_for_numbers("Emissive");
        if (ImGui::ColorEdit3("Emissive", emissive, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)) {
            for (float& v : emissive) {
                v = std::clamp(v, 0.0f, 1000.0f);
            }
            set("emissive", triple_json(emissive));
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Light it gives off (Glow). With a glow map: the map's colour times this,\n"
                              "so [1, 1, 1] shows the map as painted.");
        }
        // A map's file by name, with a button to take it off (set from a file's own look or by command).
        const auto map_line = [&](const char* label, const std::string& path, const char* field, const char* tip) {
            if (path.empty()) return;
            const usize slash = path.find_last_of("/\\");
            ImGui::TextDisabled("%s: %s", label, slash == std::string::npos ? path.c_str() : path.c_str() + slash + 1);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", tip, path.c_str());
            ImGui::SameLine();
            ImGui::PushID(field);
            if (ImGui::SmallButton("Remove")) set("maps", {{field, ""}});
            ImGui::PopID();
        };
        map_line("Glow map", e->material.maps.emissive, "emissive", "Where it glows and in what colour (times Emissive).");
        bool glass = e->material.glass;
        if (Cards::reset_dot(glass, "Glass")) set("glass", false);
        if (ImGui::Checkbox("Glass", &glass)) {
            set("glass", glass);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Seen through: tinted by its colour (white is clear),\n"
                              "frosted by its roughness. Casts no shadow.");
        }
        if (glass) {
            float refraction = e->material.refraction;
            if (ImGui::SliderFloat("Glass bends", &refraction, 0.0f, 1.0f)) {
                set("refraction", std::clamp(refraction, 0.0f, 1.0f));
            }
        }
        bool two_sided = e->material.two_sided;
        if (Cards::reset_dot(two_sided, "Two-sided")) set("two_sided", false);
        if (ImGui::Checkbox("Two-sided", &two_sided)) set("two_sided", two_sided);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Drawn from both sides, the back lit as the front\n(leaves, grass, cloth, thin sheets).");
        }
        float cut = e->material.alpha_cutoff;
        if (Cards::reset_dot(cut != 0.0f, "Cut-out")) set("alpha_cutoff", 0.0f);
        if (ImGui::SliderFloat("Cut-out", &cut, 0.0f, 1.0f, cut == 0.0f ? "off" : "%.2f")) {
            set("alpha_cutoff", std::clamp(cut, 0.0f, 1.0f));
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Nothing is drawn where the colour map's alpha is under this\n(leaves on cards, fences). 0: solid.");
        }
        if (!glass) {
            float through = e->material.translucency;
            if (Cards::reset_dot(through != 0.0f, "Light through")) set("translucency", 0.0f);
            if (ImGui::SliderFloat("Light through", &through, 0.0f, 1.0f)) {
                set("translucency", std::clamp(through, 0.0f, 1.0f));
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("How much sun shines through it to the side away from the sun\n"
                                  "(leaves 0.3 to 0.6; 1 with a colour of its own below).");
            }
            if (through > 0.0f) {
                bool own = e->material.through_color.has_value();
                if (Cards::reset_dot(own, "Light through colour")) set("through_color", nullptr);
                if (ImGui::Checkbox("Own colour", &own)) {
                    set("through_color", own ? triple_json(Vec3{1.0f, 1.0f, 1.0f}) : ai::Json(nullptr));
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Off: the light through it takes its base colour.\n"
                                      "On: a colour of its own (a leaf's is yellower than its face).");
                }
                if (own) {
                    const Vec3 c = *e->material.through_color;
                    float tint[3] = {c.x, c.y, c.z};
                    room_for_numbers("Light through colour");
                    if (ImGui::ColorEdit3("Light through colour", tint, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)) {
                        for (float& v : tint) v = std::clamp(v, 0.0f, 4.0f);
                        set("through_color", triple_json(tint));
                    }
                    map_line("Light through map", e->material.maps.through, "through", "The light through it, times its colour.");
                }
            }
        }
        bool visible = e->visible;
        if (Cards::reset_dot(!visible, "Visible")) set("visible", true);
        if (ImGui::Checkbox("Visible", &visible)) {
            set("visible", visible);
        }
        if (e->shape == world::Shape::cube || e->shape == world::Shape::plane || e->shape == world::Shape::mesh ||
            (e->shape == world::Shape::kit && !(e->mirror == world::Mirror{}))) { // (one made breakable)
            const world::Mirror& mirror = e->mirror;
            bool on = mirror.on;
            if (ImGui::Checkbox("Mirror", &on)) {
                if (on && mirror == world::Mirror{}) {
                    // First turned on: where this shape's surface is (a plane's as it lies, a cube's front face).
                    if (e->shape == world::Shape::plane) {
                        set("mirror", {{"on", true}, {"facing", "up"}});
                    } else {
                        set("mirror", {{"on", true}, {"offset", {0.0, 0.0, e->shape == world::Shape::cube ? 0.5 : 0.0}}});
                    }
                } else {
                    set("mirror", {{"on", on}});
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("A true mirror on its flat face: it shows what is behind you too.\n"
                                  "Give it Metallic 1 and Roughness under 0.1 to show the image.");
            }
            if (mirror.on) {
                int facing = static_cast<int>(mirror.facing);
                const char* const facings[] = {"front", "up"};
                if (ImGui::Combo("Mirror faces", &facing, facings, IM_ARRAYSIZE(facings))) {
                    set("mirror", {{"facing", facings[facing]}});
                }
                float size[2] = {mirror.width, mirror.height};
                if (ImGui::DragFloat2("Mirror size", size, 0.01f, 0.01f, 1000.0f, "%.2f")) {
                    set("mirror", {{"width", std::max(static_cast<double>(std::clamp(size[0], 0.01f, 1000.0f)), 0.01)},
                                   {"height", std::max(static_cast<double>(std::clamp(size[1], 0.01f, 1000.0f)), 0.01)}});
                }
                float offset[3] = {mirror.offset.x, mirror.offset.y, mirror.offset.z};
                room_for_numbers("Mirror offset");
                if (ImGui::DragFloat3("Mirror offset", offset, 0.01f, -100.0f, 100.0f, "%.2f")) {
                    set("mirror", {{"offset", {std::clamp(offset[0], -100.0f, 100.0f), std::clamp(offset[1], -100.0f, 100.0f),
                                               std::clamp(offset[2], -100.0f, 100.0f)}}});
                }
                if (e->material.roughness > 0.2f) {
                    hint("Too rough to show its image: set Roughness under 0.1.");
                }
            }
        }
        cards.end();
    }
    if (cards.begin("Light", icons::lamp, {"Gives light", "Light colour", "Intensity", "Range", "Light offset", "Inner cone", "Outer cone",
                                            "Panel size", "Bulb size", "Casts shadows", "Shadow start"})) {
        {
            bool lit = e->lamp.on;
            if (ImGui::Checkbox("Gives light", &lit)) {
                set("lamp", {{"on", lit}});
            }
            if (e->lamp.on) {
                int kind = static_cast<int>(e->lamp.kind);
                const char* const kinds[] = {"point", "spot", "rect"};
                if (ImGui::Combo("Light", &kind, kinds, IM_ARRAYSIZE(kinds))) {
                    set("lamp", {{"kind", kinds[kind]}});
                }
                float color[3] = {e->lamp.color.x, e->lamp.color.y, e->lamp.color.z};
                room_for_numbers("Light colour");
                if (ImGui::ColorEdit3("Light colour", color)) {
                    set("lamp", {{"color", {std::clamp(color[0], 0.0f, 1.0f), std::clamp(color[1], 0.0f, 1.0f),
                                            std::clamp(color[2], 0.0f, 1.0f)}}});
                }
                float intensity = e->lamp.intensity;
                if (ImGui::SliderFloat("Intensity", &intensity, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_Logarithmic)) {
                    set("lamp", {{"intensity", std::clamp(intensity, 0.0f, world::k_max_lamp_intensity)}});
                }
                float range = e->lamp.range;
                if (ImGui::SliderFloat("Range", &range, 0.1f, 1000.0f, "%.1f m", ImGuiSliderFlags_Logarithmic)) {
                    set("lamp", {{"range", std::clamp(range, 0.1f, 1000.0f)}});
                }
                float offset[3] = {e->lamp.offset.x, e->lamp.offset.y, e->lamp.offset.z};
                room_for_numbers("Light offset");
                if (ImGui::DragFloat3("Light offset", offset, 0.01f, -100.0f, 100.0f, "%.2f")) {
                    set("lamp", {{"offset", {std::clamp(offset[0], -100.0f, 100.0f), std::clamp(offset[1], -100.0f, 100.0f),
                                             std::clamp(offset[2], -100.0f, 100.0f)}}});
                }
                if (e->lamp.kind == world::LampKind::spot) {
                    float inner = e->lamp.inner_degrees;
                    if (ImGui::SliderFloat("Inner cone", &inner, 0.0f, 89.0f, "%.0f deg")) {
                        set("lamp", {{"inner_degrees", std::clamp(inner, 0.0f, 89.0f)}});
                    }
                    float outer = e->lamp.outer_degrees;
                    if (ImGui::SliderFloat("Outer cone", &outer, 0.1f, 89.0f, "%.0f deg")) {
                        set("lamp", {{"outer_degrees", std::clamp(outer, 0.1f, 89.0f)}});
                    }
                }
                if (e->lamp.kind == world::LampKind::rect) {
                    float size[2] = {e->lamp.width, e->lamp.height};
                    if (ImGui::DragFloat2("Panel size", size, 0.01f, 0.01f, 100.0f, "%.2f m")) {
                        set("lamp", {{"width", std::max(static_cast<double>(std::clamp(size[0], 0.01f, 100.0f)), 0.01)},
                                     {"height", std::max(static_cast<double>(std::clamp(size[1], 0.01f, 100.0f)), 0.01)}});
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Width along the entity's own X, height along its own Z (scaled with it; plain metres on cloth).\n"
                                          "It shines down its own -Y: rotate the entity to aim it.");
                    }
                } else {
                    float radius = e->lamp.source_radius;
                    if (ImGui::SliderFloat("Bulb size", &radius, 0.0f, 10.0f, "%.2f m", ImGuiSliderFlags_Logarithmic)) {
                        set("lamp", {{"source_radius", std::clamp(radius, 0.0f, 10.0f)}});
                    }
                }
                bool shadows = e->lamp.shadows;
                if (ImGui::Checkbox("Casts shadows", &shadows)) {
                    set("lamp", {{"shadows", shadows}});
                }
                if (e->lamp.shadows) {
                    float near = e->lamp.shadow_near;
                    if (ImGui::SliderFloat("Shadow start", &near, 0.01f, 10.0f, "%.2f m", ImGuiSliderFlags_Logarithmic)) {
                        // (0.01f as a double is under the command's least of 0.01.)
                        set("lamp", {{"shadow_near", std::max(static_cast<double>(std::clamp(near, 0.01f, 10.0f)), 0.01)}});
                    }
                }
            }
        }
        cards.end();
    }
    if (cards.begin("Physics", icons::atom, {"Body", "Collision", "Swings", "Hangs below", "Hinge", "Swing weight", "Swing limit"})) {
        {
            // How it collides: fixed, falls (while simulating), or not at all.
            const char* bodies[] = {"fixed", "dynamic", "none"};
            int body = static_cast<int>(e->body);
            if (Cards::reset_dot(e->body != world::BodyKind::fixed, "Body")) set("body", "fixed");
            if (ImGui::Combo("Body", &body, bodies, IM_ARRAYSIZE(bodies))) {
                set("body", std::string(bodies[body]));
            }
            if (e->shape == world::Shape::mesh && e->body != world::BodyKind::none) {
                const char* ways[] = {"automatic", "exact", "hulls", "hull", "box"};
                int way = static_cast<int>(e->collision);
                if (Cards::reset_dot(e->collision != world::Collision::automatic, "Collision")) set("collision", "automatic");
                if (ImGui::Combo("Collision", &way, ways, IM_ARRAYSIZE(ways))) set("collision", std::string(ways[way]));
            }
        }
        if (sim::can_swing(e->shape)) {
            bool swings = e->swing.on;
            if (ImGui::Checkbox("Swings", &swings)) {
                set("swing", {{"on", swings}});
            }
            if (e->swing.on) {
                float length = e->swing.length;
                if (ImGui::DragFloat("Hangs below", &length, 0.01f, 0.02f, 20.0f, "%.2f m")) {
                    set("swing", {{"length", std::clamp(length, 0.02f, 20.0f)}});
                }
                int hinge = static_cast<int>(e->swing.hinge);
                const char* const hinges[] = {"free", "x"};
                if (ImGui::Combo("Hinge", &hinge, hinges, IM_ARRAYSIZE(hinges))) {
                    set("swing", {{"hinge", hinges[hinge]}});
                }
                float weight = e->swing.weight;
                if (ImGui::SliderFloat("Swing weight", &weight, 0.05f, 1000.0f, "%.2f kg", ImGuiSliderFlags_Logarithmic)) {
                    set("swing", {{"weight", std::clamp(weight, 0.05f, 1000.0f)}});
                }
                float limit = e->swing.limit;
                if (ImGui::SliderFloat("Swing limit", &limit, 5.0f, 175.0f, "%.0f deg")) {
                    set("swing", {{"limit", std::clamp(limit, 5.0f, 175.0f)}});
                }
            }
        }
        cards.end();
    }
    if (cards.begin("Effect", icons::flame, {"Effect", "Smoke", "Fire"})) {
        {
            // An effect it runs where it stands (chimney smoke, a torch's fire).
            bool on = e->effect.on;
            const std::string current_effect = e->effect.effect.empty() ? std::string("smoke") : e->effect.effect;
            if (ImGui::Checkbox("Effect", &on)) set("effect", {{"on", on}, {"effect", current_effect}});
            ImGui::SameLine();
            if (ImGui::BeginCombo("##effect", current_effect.c_str())) {
                const auto offer = [&](const std::string& n) {
                    if (ImGui::Selectable(n.c_str(), n == e->effect.effect)) set("effect", {{"effect", n}});
                };
                for (const world::Effect& f : m_state.scene.effects) offer(f.name);
                for (const world::Effect& f : world::built_in_effects()) {
                    if (world::find_effect(m_state.scene.effects, f.name) == &f) offer(f.name); // (not stood in for)
                }
                ImGui::EndCombo();
            }
        }
        cards.end();
    }
    if (e->shape == world::Shape::cube || e->shape == world::Shape::sphere || e->shape == world::Shape::mesh) {
        if (cards.begin("Hair", icons::user, {"Wears hair", "Strands", "Groom file", "File axes", "File units", "Hair from its file", "Hair joint", "Grows from the top", "Hair length", "Droop",
                                               "Curl radius", "Curl turns", "Frizz", "Clump", "Darkness", "Redness", "Dye", "Hair roughness",
                                               "Hair moves", "Hair stiffness", "Hair damping"})) {
            const world::Hair& h = e->hair;
            bool wears = h.on;
            if (ImGui::Checkbox("Wears hair", &wears)) {
                set("hair", {{"on", wears}});
            }
            if (h.on) {
                // What it is doing (grown on a worker; a character's joint may be missing).
                HairState::View view;
                if (m_state.hair != nullptr && m_state.hair->view(e->id, view)) {
                    if (!view.problem.empty()) {
                        ImGui::TextWrapped("No hair: %s", view.problem.c_str());
                    } else if (view.left_out) {
                        hint("Left out: too much hair in this world");
                    } else if (view.waiting) {
                        hint("Waiting: as many groom files as may be held are worn");
                    } else if (view.reading) {
                        ImGui::TextDisabled("Reading its groom file...");
                    } else {
                        hint("%u strands, %u guides%s%s", view.strands, view.guides, view.growing ? ", growing" : "",
                                            view.simulated ? ", moving" : "");
                    }
                }
                // A groom file (Alembic) worn instead of grown hair, and how its points are meant.
                std::array<char, world::k_max_mesh_path_bytes + 1> groom{};
                std::snprintf(groom.data(), groom.size(), "%s", h.file.c_str());
                if (ImGui::InputTextWithHint("Groom file", "assets/hair.abc", groom.data(), groom.size(),
                                             ImGuiInputTextFlags_EnterReturnsTrue)) {
                    set("hair", {{"file", std::string(groom.data())}});
                }
                if (!h.file.empty()) {
                    float file_scale = h.file_scale;
                    if (ImGui::InputFloat("File units (m)", &file_scale, 0.0f, 0.0f, "%g", ImGuiInputTextFlags_EnterReturnsTrue)) {
                        set("hair", {{"file_scale", std::clamp(static_cast<double>(file_scale), 0.0001, 10000.0)}});
                    }
                    const std::array<const char*, 3> axes_names{"y_up", "z_up", "z_up_left"};
                    const std::array<const char*, 3> axes_labels{"Y up", "Z up", "Z up, left-handed (Unreal)"};
                    int axes = static_cast<int>(h.file_axes);
                    if (ImGui::Combo("File axes", &axes, axes_labels.data(), static_cast<int>(axes_labels.size()))) {
                        set("hair", {{"file_axes", axes_names[static_cast<usize>(std::clamp(axes, 0, 2))]}});
                    }
                }
                if (e->shape == world::Shape::mesh) {
                    const MeshLibrary::Mesh* mesh = m_state.meshes != nullptr ? m_state.meshes->find_normalized(e->mesh) : nullptr;
                    if ((mesh != nullptr && mesh->curves != nullptr) || h.from_file) { // (shown while on, to turn it off)
                        bool brought = h.from_file;
                        if (ImGui::Checkbox("Hair from its file", &brought)) set("hair", {{"from_file", brought}});
                    }
                    if (mesh != nullptr && mesh->skinned != nullptr) {
                        if (ImGui::BeginCombo("Hair joint", h.joint.empty() ? "(the head)" : h.joint.c_str())) {
                            if (ImGui::Selectable("(the head)", h.joint.empty())) set("hair", {{"joint", ""}});
                            int joint_index = 0;
                            for (const std::string& joint_name : mesh->skinned->skeleton.names) {
                                ++joint_index;
                                if (joint_name.empty() || joint_name.size() > world::k_max_hair_joint_bytes) continue;
                                ImGui::PushID(joint_index); // (files may name two joints alike)
                                if (ImGui::Selectable(joint_name.c_str(), joint_name == h.joint)) set("hair", {{"joint", joint_name}});
                                ImGui::PopID();
                            }
                            ImGui::EndCombo();
                        }
                    }
                }
                int strands = h.strands;
                if (ImGui::SliderInt("Strands", &strands, 100, world::k_max_hair_strands, "%d", ImGuiSliderFlags_Logarithmic)) {
                    set("hair", {{"strands", std::clamp(strands, 1, world::k_max_hair_strands)}});
                }
                float top = h.top;
                if (ImGui::SliderFloat("Grows from the top", &top, 0.02f, 1.0f, "%.2f")) {
                    // (0.01f as a double is under the command's least of 0.01.)
                    set("hair", {{"top", std::clamp(top, 0.02f, 1.0f)}});
                }
                float length = h.length;
                if (ImGui::SliderFloat("Hair length", &length, 0.005f, 2.0f, "%.3f m", ImGuiSliderFlags_Logarithmic)) {
                    set("hair", {{"length", std::clamp(length, 0.001f, 10.0f)}});
                }
                float droop = h.droop;
                if (ImGui::SliderFloat("Droop", &droop, 0.0f, 1.0f, "%.2f")) set("hair", {{"droop", std::clamp(droop, 0.0f, 1.0f)}});
                float curl = h.curl_radius;
                if (ImGui::SliderFloat("Curl radius", &curl, 0.0f, 0.05f, "%.3f m")) {
                    set("hair", {{"curl_radius", std::clamp(curl, 0.0f, 1.0f)}});
                }
                float turns = h.curl_turns;
                if (ImGui::SliderFloat("Curl turns", &turns, 0.0f, 30.0f, "%.1f")) {
                    set("hair", {{"curl_turns", std::clamp(turns, 0.0f, 100.0f)}});
                }
                float frizz = h.frizz;
                if (ImGui::SliderFloat("Frizz", &frizz, 0.0f, 0.05f, "%.3f m")) set("hair", {{"frizz", std::clamp(frizz, 0.0f, 1.0f)}});
                float clump = h.clump;
                if (ImGui::SliderFloat("Clump", &clump, 0.0f, 1.0f, "%.2f")) set("hair", {{"clump", std::clamp(clump, 0.0f, 1.0f)}});
                float melanin = h.melanin;
                if (ImGui::SliderFloat("Darkness", &melanin, 0.0f, 1.0f, "%.2f")) {
                    set("hair", {{"melanin", std::clamp(melanin, 0.0f, 1.0f)}});
                }
                float redness = h.redness;
                if (ImGui::SliderFloat("Redness", &redness, 0.0f, 1.0f, "%.2f")) {
                    set("hair", {{"redness", std::clamp(redness, 0.0f, 1.0f)}});
                }
                float tint[3] = {h.tint.x, h.tint.y, h.tint.z};
                room_for_numbers("Dye");
                if (ImGui::ColorEdit3("Dye", tint)) {
                    set("hair", {{"tint", {std::clamp(tint[0], 0.0f, 1.0f), std::clamp(tint[1], 0.0f, 1.0f), std::clamp(tint[2], 0.0f, 1.0f)}}});
                }
                float shine = h.roughness;
                if (ImGui::SliderFloat("Hair roughness", &shine, 0.05f, 1.0f, "%.2f")) {
                    set("hair", {{"roughness", std::clamp(shine, 0.05f, 1.0f)}});
                }
                bool moves = h.moves;
                if (ImGui::Checkbox("Hair moves", &moves)) set("hair", {{"moves", moves}});
                if (h.moves) {
                    float stiffness = h.stiffness;
                    if (ImGui::SliderFloat("Hair stiffness", &stiffness, 0.0f, 60.0f, "%.1f Hz")) {
                        set("hair", {{"stiffness", std::clamp(stiffness, 0.0f, 60.0f)}});
                    }
                    float damping = h.damping;
                    if (ImGui::SliderFloat("Hair damping", &damping, 0.0f, 60.0f, "%.1f /s")) {
                        set("hair", {{"damping", std::clamp(damping, 0.0f, 60.0f)}});
                    }
                }
            }
            cards.end();
        }
    }
    // Cards other parts of the editor added (details_cards.h), for the things they show on.
    if (!m_state.details_cards.cards().empty()) {
        DetailsEdit edit;
        edit.set = [this, &id](std::string_view field, ai::Json value) {
            run("set_entity", {{"id", id}, {std::string(field), std::move(value)}}, edit_group());
        };
        edit.run = [this](std::string_view command, ai::Json args) { run(std::string(command).c_str(), args, edit_group()); };
        const world::EntityId picked = e->id;
        // (By index, the picked thing found again after each card: a card's command may add or remove things,
        // or a card, which moves them.)
        for (usize i = 0; i < m_state.details_cards.cards().size(); ++i) {
            e = m_state.scene.find(picked);
            if (e == nullptr) break;
            const DetailsCardSpec& card = m_state.details_cards.cards()[i];
            if (card.shows && !card.shows(*e)) continue;
            ImGui::PushID(card.title.c_str());
            if (cards.begin(card.title, card.icon, std::span<const std::string>(card.settings), card.about)) {
                // (Its controls are this thing's: one typed in or dragged as another is picked is let go, not carried over.)
                ImGui::PushID(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(picked)));
                card.draw(*e, edit);
                ImGui::PopID();
                cards.end();
            }
            ImGui::PopID();
        }
    }
    cards.finish();
}

void EditorPanels::draw_lighting() {
    ImGui::SeparatorText("Lighting");
    const world::Lighting& l = m_state.scene.lighting;
    const auto set = [this](const char* field, ai::Json value) {
        run("set_lighting", {{field, std::move(value)}}, edit_group());
    };
    float elevation = l.sun_elevation_degrees;
    if (ImGui::SliderFloat("Sun height", &elevation, -90.0f, 90.0f, "%.1f deg")) {
        set("sun_elevation_degrees", std::clamp(elevation, -90.0f, 90.0f));
    }
    float azimuth = l.sun_azimuth_degrees;
    if (ImGui::SliderFloat("Sun direction", &azimuth, 0.0f, 360.0f, "%.1f deg")) {
        set("sun_azimuth_degrees", std::clamp(azimuth, 0.0f, 360.0f));
    }
    float sun_color[3] = {l.sun_color.x, l.sun_color.y, l.sun_color.z};
    room_for_numbers("Sun colour");
    if (ImGui::ColorEdit3("Sun colour", sun_color, ImGuiColorEditFlags_Float)) {
        set("sun_color", triple_json(Vec3{std::clamp(sun_color[0], 0.0f, 1.0f),
                                          std::clamp(sun_color[1], 0.0f, 1.0f),
                                          std::clamp(sun_color[2], 0.0f, 1.0f)}));
    }
    float sun = l.sun_intensity;
    if (ImGui::SliderFloat("Sun strength", &sun, 0.0f, 20.0f)) {
        set("sun_intensity", std::clamp(sun, 0.0f, 100.0f));
    }
    float sky[3] = {l.sky_color.x, l.sky_color.y, l.sky_color.z};
    room_for_numbers("Sky colour");
    if (ImGui::ColorEdit3("Sky colour", sky, ImGuiColorEditFlags_Float)) {
        set("sky_color", triple_json(Vec3{std::clamp(sky[0], 0.0f, 1.0f),
                                          std::clamp(sky[1], 0.0f, 1.0f),
                                          std::clamp(sky[2], 0.0f, 1.0f)}));
    }
    float ground[3] = {l.ground_color.x, l.ground_color.y, l.ground_color.z};
    room_for_numbers("Ground bounce");
    if (ImGui::ColorEdit3("Ground bounce", ground, ImGuiColorEditFlags_Float)) {
        set("ground_color", triple_json(Vec3{std::clamp(ground[0], 0.0f, 1.0f),
                                             std::clamp(ground[1], 0.0f, 1.0f),
                                             std::clamp(ground[2], 0.0f, 1.0f)}));
    }
    float ambient = l.ambient_intensity;
    if (ImGui::SliderFloat("Ambient", &ambient, 0.0f, 5.0f)) {
        set("ambient_intensity", std::clamp(ambient, 0.0f, 100.0f));
    }
    float exposure = l.exposure;
    if (ImGui::SliderFloat("Exposure", &exposure, 0.05f, 8.0f, "%.2f",
                           ImGuiSliderFlags_Logarithmic)) {
        set("exposure", std::clamp(exposure, 0.01f, 100.0f));
    }
}

void EditorPanels::draw_look() {
    ImGui::SeparatorText("Look");
    const render::RenderSettings& r = m_state.render_settings;
    const char* const labels[] = {"PBR Neutral",     "AgX",          "AgX punchy",          "AgX golden",
                                  "ACES",            "ACES (fast)",  "Filmic (Uncharted 2)", "Gran Turismo",
                                  "Lottes (AMD)",    "Reinhard",     "Reinhard (luminance)", "Unreal classic",
                                  "Linear",          "Exposure check"};
    static_assert(IM_ARRAYSIZE(labels) == render::k_tone_mapper_count);
    int mapper = static_cast<int>(r.tone_mapper);
    if (ImGui::Combo("Tone mapper", &mapper, labels, IM_ARRAYSIZE(labels))) {
        run("set_render_settings", {{"tone_mapper", render::k_tone_mapper_names[mapper]}});
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("How the light is brought into the screen's range. Changes at once,\n"
                          "also while the game runs, at no cost.\n"
                          "PBR Neutral: base colours true. AgX: bright colours go gently to white.\n"
                          "ACES: film-like contrast. Filmic: soft toe and shoulder.\n"
                          "Gran Turismo: true contrast, soft shoulder. Lottes: bright, long shoulder.\n"
                          "Reinhard: flat. Unreal classic: punchy, dark shadows. Linear: none, clipped.\n"
                          "Exposure check: brightness in one-stop colour bands, cyan is middle grey.");
    }
    const bool has_white = r.tone_mapper == render::ToneMapper::aces || r.tone_mapper == render::ToneMapper::filmic ||
                           r.tone_mapper == render::ToneMapper::lottes || r.tone_mapper == render::ToneMapper::reinhard ||
                           r.tone_mapper == render::ToneMapper::reinhard_luminance;
    ImGui::BeginDisabled(!has_white);
    float white = r.tone_white;
    if (ImGui::SliderFloat("White point", &white, 0.5f, 64.0f, "%.2f", ImGuiSliderFlags_Logarithmic)) {
        run("set_render_settings", {{"tone_white", std::clamp(white, 0.5f, 64.0f)}});
    }
    ImGui::EndDisabled();
    float contrast = r.tone_contrast;
    if (ImGui::SliderFloat("Contrast", &contrast, 0.5f, 2.0f, "%.2f")) {
        run("set_render_settings", {{"tone_contrast", std::clamp(contrast, 0.5f, 2.0f)}});
    }
    float saturation = r.tone_saturation;
    if (ImGui::SliderFloat("Saturation", &saturation, 0.0f, 2.0f, "%.2f")) {
        run("set_render_settings", {{"tone_saturation", std::clamp(saturation, 0.0f, 2.0f)}});
    }
    float compensation = r.exposure_compensation;
    if (ImGui::SliderFloat("Exposure compensation", &compensation, -10.0f, 10.0f, "%.2f stops")) {
        run("set_render_settings", {{"exposure_compensation", std::clamp(compensation, -10.0f, 10.0f)}});
    }
    bool bloom = r.bloom;
    if (ImGui::Checkbox("Bloom", &bloom)) {
        run("set_render_settings", {{"bloom", bloom}});
    }
    ImGui::SameLine();
    float bloom_strength = r.bloom_strength;
    ImGui::BeginDisabled(!r.bloom);
    if (ImGui::SliderFloat("##bloom_strength", &bloom_strength, 0.0f, 0.3f, "strength %.3f")) {
        run("set_render_settings", {{"bloom_strength", std::clamp(bloom_strength, 0.0f, 1.0f)}});
    }
    ImGui::EndDisabled();
    ImGui::SeparatorText("HDR screen");
    bool hdr = r.hdr_output;
    if (ImGui::Checkbox("HDR output", &hdr)) {
        run("set_render_settings", {{"hdr_output", hdr}});
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("HDR10 output where this window's screen is in HDR mode.\n"
                          "The picture is as on an SDR screen up to the middle tones;\n"
                          "highlights (sun, sky, lamps, fire) go on up to the screen's peak.");
    }
    const rhi::DisplayInfo& screen = m_state.display;
    if (m_state.scene_stats.hdr) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "on, up to %.0f nits", m_state.scene_stats.hdr_peak_nits);
    } else if (r.hdr_output && !screen.hdr_capable) {
        ImGui::SameLine();
        hint("(turn on Use HDR in Windows' display settings)");
    } else if (r.hdr_output) {
        ImGui::SameLine();
        hint("(the screen refused HDR10: showing SDR)");
    }
    ImGui::BeginDisabled(!r.hdr_output);
    float paper = r.hdr_paper_white_nits;
    if (ImGui::SliderFloat("Paper white (nits)", &paper, 80.0f, 1000.0f, "%.0f")) {
        run("set_render_settings", {{"hdr_paper_white_nits", std::clamp(paper, 80.0f, 1000.0f)}});
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("How bright white paper and the UI are on an HDR screen. Raise it in a bright room.");
    }
    bool own_peak = r.hdr_peak_nits > 0.0f;
    if (ImGui::Checkbox("Set the peak myself", &own_peak)) {
        const float screen_peak = screen.peak_nits >= 400.0f ? screen.peak_nits : 1000.0f;
        run("set_render_settings", {{"hdr_peak_nits", own_peak ? std::min(screen_peak, 10000.0f) : 0.0f}});
    }
    if (!own_peak) {
        ImGui::SameLine();
        if (screen.peak_nits > 0.0f) {
            hint("(the screen says %.0f nits)", screen.peak_nits);
        } else {
            hint("(the screen does not say: 1000 nits)");
        }
    } else {
        float peak = r.hdr_peak_nits;
        if (ImGui::SliderFloat("Peak (nits)", &peak, 400.0f, 10000.0f, "%.0f", ImGuiSliderFlags_Logarithmic)) {
            run("set_render_settings", {{"hdr_peak_nits", std::clamp(peak, 400.0f, 10000.0f)}});
        }
    }
    ImGui::EndDisabled();
    // The picture's look: white balance, lift/gamma/gain, vignette, grain.
    ImGui::SeparatorText("Colour grading");
    float temperature = r.grade_temperature;
    if (ImGui::SliderFloat("Temperature", &temperature, -1.0f, 1.0f, "%.2f")) {
        run("set_render_settings", {{"grade_temperature", std::clamp(temperature, -1.0f, 1.0f)}});
    }
    float tint = r.grade_tint;
    if (ImGui::SliderFloat("Tint", &tint, -1.0f, 1.0f, "%.2f")) {
        run("set_render_settings", {{"grade_tint", std::clamp(tint, -1.0f, 1.0f)}});
    }
    const auto grade = [&](const char* label, const char* key, const Vec3& now, float lo, float hi) {
        float v[3] = {now.x, now.y, now.z};
        room_for_numbers(label);
        if (ImGui::SliderFloat3(label, v, lo, hi, "%.2f")) {
            run("set_render_settings", {{key, ai::Json::array({std::clamp(v[0], lo, hi), std::clamp(v[1], lo, hi), std::clamp(v[2], lo, hi)})}});
        }
    };
    grade("Lift (darks)", "grade_lift", r.grade_lift, -0.5f, 0.5f);
    grade("Gamma (middle)", "grade_gamma", r.grade_gamma, 0.25f, 4.0f);
    grade("Gain (all)", "grade_gain", r.grade_gain, 0.0f, 4.0f);
    float vignette = r.vignette;
    if (ImGui::SliderFloat("Vignette", &vignette, 0.0f, 1.0f, "%.2f")) {
        run("set_render_settings", {{"vignette", std::clamp(vignette, 0.0f, 1.0f)}});
    }
    float vignette_start = r.vignette_start;
    if (ImGui::SliderFloat("Vignette start", &vignette_start, 0.0f, 0.95f, "%.2f")) {
        run("set_render_settings", {{"vignette_start", std::clamp(vignette_start, 0.0f, 0.95f)}});
    }
    float grain = r.film_grain;
    if (ImGui::SliderFloat("Film grain", &grain, 0.0f, 1.0f, "%.2f")) {
        run("set_render_settings", {{"film_grain", std::clamp(grain, 0.0f, 1.0f)}});
    }
    // (The view's own: a player's is the game's Accessibility page.)
    static const char* const filters[] = {"None", "Protanopia (red-weak)", "Deuteranopia (green-weak)", "Tritanopia (blue-weak)"};
    static_assert(IM_ARRAYSIZE(filters) == render::k_colour_filter_count);
    int filter = static_cast<int>(static_cast<u32>(r.colour_filter) % render::k_colour_filter_count);
    if (ImGui::Combo("Colour-blind filter", &filter, filters, IM_ARRAYSIZE(filters))) {
        run("set_render_settings", {{"colour_filter", render::k_colour_filter_names[filter]}});
    }
    if (r.colour_filter != render::ColourFilter::none) {
        float filter_strength = r.colour_filter_strength;
        if (ImGui::SliderFloat("Filter strength", &filter_strength, 0.0f, 1.0f, "%.2f")) {
            run("set_render_settings", {{"colour_filter_strength", std::clamp(filter_strength, 0.0f, 1.0f)}});
        }
    }
    ImGui::SeparatorText("Depth of field");
    if (m_state.shot_focus > 0.0f) {
        hint("The cutscene's shot is focused at %.2f m: its depth of field is shown, not these.",
                            static_cast<double>(m_state.shot_focus));
    }
    bool dof = r.depth_of_field;
    if (ImGui::Checkbox("Depth of field", &dof)) run("set_render_settings", {{"depth_of_field", dof}});
    ImGui::BeginDisabled(!r.depth_of_field);
    const auto focus_slider = [&](const char* label, const char* key, float now, float lo, float hi, const char* format) {
        float v = now;
        if (ImGui::SliderFloat(label, &v, lo, hi, format, ImGuiSliderFlags_Logarithmic)) {
            run("set_render_settings", {{key, std::clamp(v, lo, hi)}});
        }
    };
    focus_slider("Focus", "dof_focus", r.dof_focus, 0.05f, 1000.0f, "%.2f m");
    focus_slider("Sharp either side", "dof_range", r.dof_range, 0.0f, 1000.0f, "%.2f m");
    focus_slider("Falloff", "dof_falloff", r.dof_falloff, 0.01f, 1000.0f, "%.2f m");
    float dof_blur = r.dof_blur;
    if (ImGui::SliderFloat("Blur", &dof_blur, 0.0f, 1.0f, "%.2f")) run("set_render_settings", {{"dof_blur", std::clamp(dof_blur, 0.0f, 1.0f)}});
    ImGui::EndDisabled();
    if (m_state.look_zones_in > 0) {
        // (The picture shown has their look over these settings: said, so the sliders are not a puzzle.)
        hint("%zu look zone%s here lay%s a look over these.", m_state.look_zones_in,
                            m_state.look_zones_in == 1 ? "" : "s", m_state.look_zones_in == 1 ? "s" : "");
    }
    hint("The look is a view setting: Reset look, not Ctrl+Z, undoes it.");
    if (ImGui::Button("Reset look")) {
        run("set_render_settings", {{"tone_mapper", "pbr_neutral"},
                                    {"tone_white", 6.0},
                                    {"tone_contrast", 1.0},
                                    {"tone_saturation", 1.0},
                                    {"exposure_compensation", 0.0},
                                    {"bloom", true},
                                    {"bloom_strength", 0.04},
                                    {"grade_temperature", 0.0},
                                    {"grade_tint", 0.0},
                                    {"grade_lift", ai::Json::array({0.0, 0.0, 0.0})},
                                    {"grade_gamma", ai::Json::array({1.0, 1.0, 1.0})},
                                    {"grade_gain", ai::Json::array({1.0, 1.0, 1.0})},
                                    {"vignette", 0.0},
                                    {"vignette_start", 0.4},
                                    {"film_grain", 0.0},
                                    {"depth_of_field", false}});
    }
}

void EditorPanels::draw_clock() {
    ImGui::SeparatorText("Time of day");
    const world::Clock& c = m_state.scene.clock;
    bool on = c.on;
    if (ImGui::Checkbox("Clock places the sun and moon", &on)) run("set_time", {{"on", on}});
    if (!c.on) return;
    // What play reached shows (a slider moves the scene's clock there).
    const world::Clock& shown =
        m_state.clock != nullptr && m_state.clock->follows(c) ? m_state.clock->shown() : c;
    float hours = static_cast<float>(shown.hours);
    if (ImGui::SliderFloat("Hour", &hours, 0.0f, 24.0f, "%.2f h")) {
        run("set_time", {{"hours", std::clamp(hours, 0.0f, 24.0f)}}, edit_group());
    }
    int day = shown.day;
    if (ImGui::SliderInt("Day of year", &day, 1, 365)) run("set_time", {{"day", std::clamp(day, 1, 365)}}, edit_group());
    float latitude = c.latitude;
    if (ImGui::SliderFloat("Latitude", &latitude, -90.0f, 90.0f, "%.1f deg")) {
        run("set_time", {{"latitude", std::clamp(latitude, -90.0f, 90.0f)}}, edit_group());
    }
    float north = c.north_degrees;
    if (ImGui::SliderFloat("North", &north, 0.0f, 360.0f, "%.0f deg")) {
        run("set_time", {{"north_degrees", std::clamp(north, 0.0f, 360.0f)}}, edit_group());
    }
    float speed = c.speed;
    if (ImGui::SliderFloat("Speed in play", &speed, 0.0f, 86400.0f, "%.0f x", ImGuiSliderFlags_Logarithmic)) {
        run("set_time", {{"speed", std::clamp(speed, 0.0f, 86400.0f)}}, edit_group());
    }
    const world::SkyBodies b = world::sky_bodies(shown);
    hint("Sun %.1f deg up; moon %.1f deg up, %.0f%% lit; light: %s", b.sun_elevation_degrees,
                        b.moon_elevation_degrees, b.moon_lit * 100.0f, world::moon_leads(b) ? "moon" : "sun");
}

void EditorPanels::draw_people() {
    const world::Scene& scene = m_state.scene;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    if (ImGui::InputTextWithHint("##people_filter", "Find a person", m_people_filter_buffer.data(),
                                 m_people_filter_buffer.size())) {
        m_people_list.filter.text = m_people_filter_buffer.data();
    }
    item_help("By name, look, home, routine, behaviour or id.");
    beside(checkbox_width("Alarmed"));
    ImGui::Checkbox("Alarmed", &m_people_list.filter.alarmed);
    beside(checkbox_width("Travelling"));
    ImGui::Checkbox("Travelling", &m_people_list.filter.travelling);
    // Not drawn for a while (closed, or behind another tab): the list begins again.
    const int frame = ImGui::GetFrameCount();
    if (frame != m_people_frame + 1) {
        m_people_list.restart();
    }
    m_people_frame = frame;
    m_people_list.update(m_state);
    if (m_person_scene != scene.identity()) { // another scene's ids are other people
        m_person_scene = scene.identity();
        m_person_shown = 0;
    }

    const std::vector<world::PersonId>& shown = m_people_list.shown();
    if (!m_people_list.whole()) {
        hint("Looking through %zu people...", scene.people.size());
    } else if (m_people_list.matching() > shown.size()) {
        hint("%zu of %zu people match (the first %zu shown)", m_people_list.matching(),
                            scene.people.size(), shown.size());
    } else {
        ImGui::TextDisabled("%zu of %zu people match", m_people_list.matching(), scene.people.size());
    }

    const world::PersonId followed = m_state.follow.person;
    const float list_height = std::max(120.0f, ImGui::GetContentRegionAvail().y * 0.5f);
    if (ImGui::BeginTable("people", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
                              ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, list_height))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Look");
        ImGui::TableSetupColumn("Doing");
        ImGui::TableSetupColumn("Alarm", ImGuiTableColumnFlags_WidthFixed, 50.0f);
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const world::PersonId id = shown[static_cast<usize>(row)];
                const world::Person* person = world::find_person(scene.people, id);
                ImGui::TableNextRow(); // (every index a row, or the clipper cannot measure)
                ImGui::TableNextColumn();
                if (person == nullptr) {
                    ImGui::TextDisabled("(gone)"); // removed since the list was made: out of it the next time through
                    continue;
                }
                const usize index = static_cast<usize>(person - scene.people.data());
                ImGui::PushID(static_cast<int>(id));
                // (The name is drawn apart: "##" in one would cut a label short.)
                if (ImGui::Selectable("##person", id == m_person_shown, ImGuiSelectableFlags_SpanAllColumns)) {
                    m_person_shown = id;
                    m_person_why_frame = -1;
                }
                ImGui::PopID();
                ImGui::SameLine(0.0f, 0.0f);
                if (id == followed) {
                    ImGui::TextUnformatted("> ");
                    ImGui::SameLine(0.0f, 0.0f);
                }
                ImGui::TextUnformatted(person->name.empty() ? "(no name)" : person->name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(person->look.c_str());
                ImGui::TableNextColumn();
                PeopleRoutines::Doing doing;
                if (m_state.routines != nullptr && m_state.routines->doing(scene, id, doing)) {
                    ImGui::TextUnformatted(doing.activity.data(), doing.activity.data() + doing.activity.size());
                } else if (const PeopleTravel::Trip* trip = m_state.travel != nullptr ? m_state.travel->trip(id) : nullptr;
                           trip != nullptr && trip->phase != PeopleTravel::Phase::failed) {
                    ImGui::TextUnformatted("travelling");
                }
                ImGui::TableNextColumn();
                const float alarm = m_state.senses != nullptr ? m_state.senses->alarm_at(scene, index) : 0.0f;
                if (alarm > 0.0f) {
                    ImGui::Text("%.2f", static_cast<double>(alarm));
                }
            }
        }
        ImGui::EndTable();
    }

    const world::Person* person = m_person_shown != 0 ? world::find_person(scene.people, m_person_shown) : nullptr;
    if (person == nullptr) {
        m_person_shown = 0;
        hint("Pick a person to see what it does and why.");
    } else {
        ImGui::Separator();
        ImGui::TextUnformatted(person->name.empty() ? "(no name)" : person->name.c_str());
        ImGui::Text("Id %llu   look %s   home %s", static_cast<unsigned long long>(person->id),
                    person->look.empty() ? "-" : person->look.c_str(),
                    person->home.empty() ? "-" : person->home.c_str());
        // The words are made anew six times a second or so, not every frame.
        if (m_person_why_frame < 0 || frame - m_person_why_frame >= 10) {
            m_person_why = person_why(m_state, *person);
            m_person_why_frame = frame;
        }
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(m_person_why.c_str());
        ImGui::PopTextWrapPos();
        const bool playing = m_state.play != nullptr && m_state.play->playing();
        ImGui::BeginDisabled(playing);
        if (followed == person->id) {
            if (ImGui::Button("Stop following")) {
                run("follow_person", {{"id", nullptr}});
            }
        } else if (ImGui::Button("Follow")) {
            run("follow_person", {{"id", person->id}});
        }
        if (followed == person->id) {
            ImGui::SameLine();
            float distance = m_state.follow.distance;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.5f);
            if (ImGui::SliderFloat("Distance (m)", &distance, 1.0f, 200.0f, "%.0f", ImGuiSliderFlags_Logarithmic)) {
                run("follow_person",
                    {{"id", person->id}, {"distance", static_cast<double>(std::clamp(distance, 1.0f, 200.0f))}});
            }
        }
        ImGui::EndDisabled();
    }
}

namespace {
// Claude's words: a line of the conversation, or the answer as far as it has come.
void claude_says(const std::string& text) {
    ImGui::Spacing();
    ImGui::TextColored({0.95f, 0.7f, 0.45f, 1.0f}, "Claude");
    ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
}
} // namespace

// The Chat panel: the conversation with Claude (chat.h). Sending, stopping
// and clearing are the chat's commands; the lines are read (get_chat) only
// when the conversation changed.
void EditorPanels::draw_chat() {
    static constexpr const char* k_still_working = "Claude is still working on your last message. Wait for it to finish, or press Stop.";
    const usize writing_before = m_chat.writing().size();
    m_chat_grew = m_chat.update(m_commands, m_state) || m_chat.writing().size() != writing_before || m_chat_grew;
    const bool busy = m_state.chat_busy;
    if (!busy && m_chat_error == k_still_working) {
        m_chat_error.clear(); // (no longer so)
    }
    const std::vector<ChatView::Line>& lines = m_chat.lines();

    // The top: the conversation's buttons, then what Claude is doing.
    ImGui::BeginDisabled(!busy);
    if (ImGui::SmallButton("Stop")) {
        run("stop_chat");
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(lines.empty());
    if (ImGui::SmallButton("Clear")) {
        run("clear_chat");
        m_chat_error.clear();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 0.0f)); // (as low as the small buttons)
    ImGui::Checkbox("Details", &m_chat_details);
    beside(checkbox_width("Ask me before changes"));
    // (The person's own setting, and no command's: Claude cannot switch its being asked off.)
    ImGui::Checkbox("Ask me before changes", &m_state.chat_gate.asks);
    item_help("Claude waits for your yes before each command that changes something.\nLooking at the scene (and taking a screenshot of it) never asks.");
    ImGui::PopStyleVar();
    if (busy && !m_state.chat_gate.answered()) {
        ImGui::TextColored(level_color(LogLevel::warning), "Claude is waiting for your answer");
    } else if (busy) {
        ImGui::TextColored({0.55f, 0.8f, 1.0f, 1.0f}, "Claude is working...");
    } else if (m_chat.started() && !m_chat.key_found()) {
        ImGui::TextColored(level_color(LogLevel::warning), "No Claude key found");
    } else if (m_chat.started()) {
        ImGui::TextDisabled("%s  -  %llu tokens in, %llu out", m_chat.model().c_str(),
                            static_cast<unsigned long long>(m_chat.input_tokens()),
                            static_cast<unsigned long long>(m_chat.output_tokens()));
    } else {
        ImGui::TextDisabled("Claude works in this editor.");
    }
    ImGui::Separator();

    // The conversation, over the box to write in.
    const float input_height = ImGui::GetTextLineHeight() * 4.0f + ImGui::GetStyle().FramePadding.y * 2.0f;
    const float error_height =
        m_chat_error.empty() ? 0.0f
                             : ImGui::CalcTextSize(m_chat_error.c_str(), nullptr, false, std::max(1.0f, ImGui::GetContentRegionAvail().x)).y +
                                   ImGui::GetStyle().ItemSpacing.y;
    const float below = input_height + ImGui::GetStyle().ItemSpacing.y * 2.0f + error_height;
    if (ImGui::BeginChild("conversation", ImVec2(0.0f, std::max(60.0f, ImGui::GetContentRegionAvail().y - below)))) {
        if (lines.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("Say what you want in plain words, for example:\n"
                                "  Put a row of ten trees along the road.\n"
                                "  Make it a rainy evening.\n"
                                "  Why is the person I selected standing still?\n\n"
                                "What Claude changes can be undone with Ctrl+Z, like your own work. It needs your Claude "
                                "key: see docs/ai-control.md.");
            ImGui::PopTextWrapPos();
        }
        // The newest few hundred: wrapped text is measured every frame it is drawn.
        constexpr usize k_most_drawn = 300;
        const usize first = lines.size() > k_most_drawn ? lines.size() - k_most_drawn : 0;
        if (first > 0) {
            ImGui::TextDisabled("(%zu earlier lines not shown)", first);
        }
        ImGui::PushTextWrapPos(0.0f);
        for (usize i = first; i < lines.size(); ++i) {
            const ChatView::Line& line = lines[i];
            const char* text = line.text.c_str();
            const char* end = text + line.text.size();
            if (line.kind == "you") {
                ImGui::Spacing();
                ImGui::TextColored({0.55f, 0.8f, 1.0f, 1.0f}, "You");
                ImGui::TextUnformatted(text, end);
            } else if (line.kind == "claude") {
                claude_says(line.text);
            } else if (line.kind == "tool") {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                if (m_chat_details) {
                    ImGui::Text("> %s", line.tool.c_str());
                    ImGui::TextUnformatted(text, end);
                } else {
                    // One line: the tool, and the start of what it was given (not through the middle of a character).
                    usize shown = std::min<usize>(line.text.size(), 80);
                    while (shown > 0 && shown < line.text.size() && (static_cast<unsigned char>(line.text[shown]) & 0xC0) == 0x80) {
                        --shown;
                    }
                    ImGui::Text("> %s %.*s%s", line.tool.c_str(), static_cast<int>(shown), text, shown < line.text.size() ? "..." : "");
                }
                ImGui::PopStyleColor();
            } else if (line.kind == "result") {
                if (!line.ok) {
                    ImGui::PushStyleColor(ImGuiCol_Text, level_color(LogLevel::warning));
                    ImGui::TextUnformatted("  did not work: ");
                    ImGui::SameLine(0.0f, 0.0f);
                    ImGui::TextUnformatted(text, end);
                    ImGui::PopStyleColor();
                } else if (m_chat_details) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                    ImGui::TextUnformatted(text, end);
                    ImGui::PopStyleColor();
                }
            } else {
                const bool error = line.kind == "error";
                ImGui::PushStyleColor(ImGuiCol_Text, error ? level_color(LogLevel::error) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextUnformatted(text, end);
                ImGui::PopStyleColor();
            }
        }
        if (const std::string& writing = m_chat.writing(); !writing.empty()) {
            // The reply as far as it has come: a line once it is whole.
            claude_says(writing);
        }
        ImGui::PopTextWrapPos();
        // (What Claude adds is followed down only by who is at the end: reading further up is left alone.)
        if (m_chat_to_end || (m_chat_grew && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f)) {
            m_chat_to_end = false;
            ImGui::SetScrollHereY(1.0f);
        }
        m_chat_grew = false;
    }
    ImGui::EndChild();

    if (!m_chat_error.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(level_color(LogLevel::warning), "%s", m_chat_error.c_str());
        ImGui::PopTextWrapPos();
    }
    // Enter sends, Ctrl+Enter (or Shift+Enter) starts a new line.
    if (m_chat_focus) {
        m_chat_focus = false;
        ImGui::SetKeyboardFocusHere();
    }
    const float send_width = 60.0f;
    const bool entered = ImGui::InputTextMultiline("##chat_input", m_chat_input.data(), m_chat_input.size(),
                                          ImVec2(std::max(60.0f, ImGui::GetContentRegionAvail().x - send_width - ImGui::GetStyle().ItemSpacing.x), input_height),
                                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine);
    ImGui::SameLine();
    // What was written, without the blank space round it.
    std::string_view written(m_chat_input.data());
    const usize from = written.find_first_not_of(" \t\r\n");
    written = from == std::string_view::npos ? std::string_view() : written.substr(from, written.find_last_not_of(" \t\r\n") - from + 1);
    const bool empty = written.empty();
    ImGui::BeginDisabled(busy || empty);
    const bool pressed = ImGui::Button("Send", ImVec2(send_width, input_height));
    ImGui::EndDisabled();
    if (entered) {
        m_chat_focus = true; // (Enter takes the keyboard from the box: back to it, sent or not)
        if (busy) {
            m_chat_error = k_still_working;
        }
    }
    if ((entered || pressed) && !busy && !empty) {
        // (Not through run(): why it could not be sent, the missing key say, is for this panel, not only the log.)
        const ai::CommandResult sent = m_commands.execute("chat_send", {{"text", std::string(written)}});
        if (sent.ok) {
            m_chat_input[0] = '\0';
            m_chat_error.clear();
            m_chat_to_end = true;
        } else {
            m_chat_error = sent.error;
        }
        m_chat_focus = true;
    }
}

void EditorPanels::draw_log() {
    {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.5f);
        ImGui::Combo("##level", &m_log_level, k_levels, IM_ARRAYSIZE(k_levels));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15.0f);
        if (ImGui::InputTextWithHint("##filter", "filter", m_log_filter_buffer.data(),
                                     m_log_filter_buffer.size())) {
            m_log_filter = m_log_filter_buffer.data();
        }
        ImGui::SameLine();
        ImGui::Checkbox("Follow", &m_log_follow);
        ImGui::SameLine();
        if (const u64 newest = m_log.newest();
            newest != m_log_seen || m_log_level != m_log_seen_level || m_log_hidden_before != m_log_seen_hidden ||
            m_log_filter != m_log_seen_filter) {
            m_log_seen = newest;
            m_log_seen_level = m_log_level;
            m_log_seen_hidden = m_log_hidden_before;
            m_log_seen_filter = m_log_filter;
            m_log_all = m_log.recent(2000, static_cast<LogLevel>(m_log_level));
            m_log_shown.clear();
            for (u32 i = 0; i < m_log_all.size(); ++i) {
                const StoredLogRecord& record = m_log_all[i];
                if (record.sequence > m_log_hidden_before &&
                    (contains_ignoring_case(record.text, m_log_filter) ||
                     contains_ignoring_case(record.channel, m_log_filter))) {
                    m_log_shown.push_back(i);
                }
            }
        }
        if (ImGui::Button("Clear") && !m_log_all.empty()) {
            m_log_hidden_before = m_log_all.back().sequence; // view only: the AI still sees them
        }
        ImGui::Separator();

        if (ImGui::BeginChild("lines", ImVec2(0, 0), ImGuiChildFlags_None,
                              ImGuiWindowFlags_HorizontalScrollbar)) {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(m_log_shown.size()));
            while (clipper.Step()) {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                    const StoredLogRecord& r = m_log_all[m_log_shown[static_cast<usize>(i)]];
                    ImGui::TextColored(level_color(r.level), "[%s] %s: %s", to_string(r.level),
                                       r.channel.c_str(), r.text.c_str());
                }
            }
            if (m_log_follow && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f) {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
    }
}

void EditorPanels::draw_picture() {
    draw_look();
}

void EditorPanels::draw_sections(const std::string& panel) {
    const std::vector<const PanelSection*> sections = m_state.sections.of(panel);
    if (sections.empty()) return;
    Cards& cards = m_section_cards[panel];
    if (sections.size() > 1) cards.find_box(); // (one card needs no finding: the Picture panel's Grime)
    // (What a control changed runs once the sections are drawn: a command may add or take one away.)
    std::vector<std::tuple<std::string, ai::Json, u64>> todo;
    DetailsEdit edit;
    edit.set = [](std::string_view, ai::Json) {};
    edit.run = [&](std::string_view command, ai::Json args) { todo.emplace_back(std::string(command), std::move(args), edit_group()); };
    for (const PanelSection* s : sections) {
        if (s->shows && !s->shows()) continue;
        ImGui::PushID(s->title.c_str());
        if (cards.begin(s->title, s->icon, std::span<const std::string>(s->settings), s->about)) {
            s->draw(edit);
            cards.end();
        }
        ImGui::PopID();
    }
    cards.finish();
    for (const auto& [command, args, group] : todo) run(command.c_str(), args, group);
}

// The Test menu: things to try while the world runs (panel_sections.h), by group; one that cannot run now
// is greyed and says what it needs.
void EditorPanels::draw_test_menu() {
    if (!ImGui::BeginPopup("tests")) return;
    std::optional<usize> chosen;
    const std::vector<TestAction>& actions = m_state.tests.actions();
    for (const std::string& group : m_state.tests.groups()) {
        menu_heading(group.c_str());
        for (usize i = 0; i < actions.size(); ++i) {
            const TestAction& a = actions[i];
            if (a.group != group) continue;
            const std::string why = TestActions::refusal(a, m_state);
            if (ImGui::MenuItem((std::string(a.icon) + "  " + a.name).c_str(), nullptr, false, why.empty())) chosen = i;
            item_help(a.name, why.empty() ? a.about : a.about + " " + why);
        }
    }
    ImGui::EndPopup();
    if (chosen) {
        const TestAction a = actions[*chosen]; // (its command may change the list)
        run(a.command.c_str(), TestActions::args_for(a, m_state));
    }
}

void EditorPanels::draw_engine(const FrameInfo& frame) {
    {
        const rhi::AdapterInfo& adapter = m_state.device->adapter();
        ImGui::SeparatorText("Graphics");
        ImGui::Text("Backend: %s", rhi::to_string(m_state.device->backend()));
        ImGui::TextWrapped("GPU: %s%s", adapter.name.c_str(),
                           adapter.software ? " (software)" : "");
        ImGui::Text("Minimum spec: %s", adapter.meets_minimum_spec() ? "yes" : "no");
        ImGui::Text("Validation layer: %s", m_state.device->validation_enabled() ? "on" : "off");
        ImGui::SeparatorText("Frame");
        ImGui::Text("Frame time: %.2f ms", static_cast<double>(frame.frame_ms));
        // GPU timestamps of the newest finished frame (a frame or two back).
        ImGui::Text("GPU time: %.2f ms", static_cast<double>(m_state.device->gpu_frame_ms()));
        if (ImGui::BeginTable("gpu passes", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
            // (Rows that hold still while passes run in some frames only: steady_passes.h.)
            editor::steady_passes(m_gpu_rows, editor::gpu_passes(*m_state.device), ++m_gpu_rows_frame, 600);
            for (const editor::ShownPass& pass : m_gpu_rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(pass.name.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%.3f ms", static_cast<double>(pass.ms));
            }
            ImGui::EndTable();
        }
        const render::RenderStats& stats = m_state.scene_stats;
        ImGui::Text("Scene: %u instances in %u draws (+%u full-screen)", stats.instances, stats.draws,
                    stats.post_draws);
        ImGui::Text("Clusters: %u, triangles: %u", stats.clusters, stats.triangles);
        if (stats.from_gpu) {
            ImGui::Text("Occluded: %u instances, %u clusters", stats.occluded_instances,
                        stats.occluded_clusters);
            if (stats.overflow) {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f),
                                   "GPU lists full: some geometry dropped");
            }
        }
        ImGui::Text("Geometry pool: %.0f / %.0f MiB, %u of %u groups",
                    static_cast<double>(stats.pool_used_bytes) / (1024.0 * 1024.0),
                    static_cast<double>(stats.pool_bytes) / (1024.0 * 1024.0), stats.resident_groups,
                    stats.total_groups);
        if (stats.waiting > 0 || stats.streamed_in > 0) {
            ImGui::Text("Streaming: %u loaded, %u waiting", stats.streamed_in, stats.waiting);
        }
        ImGui::Text("Voxel world: %u of %u bricks, %u waiting (%.2f ms CPU)", stats.voxel_bricks,
                    stats.voxel_capacity, stats.voxel_pending, static_cast<double>(stats.voxel_cpu_ms));
        if (stats.voxel_overflow) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Voxel brick pool full: %u bricks missing",
                               stats.voxel_missing);
        }
        if (stats.far_field) {
            ImGui::Text("Far field: %u instances left to the voxels", stats.far_culled);
        }
        if (stats.shadows) {
            ImGui::Text("Shadow pages: %u of %u, %u drawn, %u waiting", stats.shadow_pages, stats.shadow_capacity,
                        stats.shadow_drawn, stats.shadow_waiting);
            if (stats.shadow_missing > 0) {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Shadow page pool full: %u pages missing",
                                   stats.shadow_missing);
            }
        }
        if (stats.gi) {
            ImGui::Text("GI: %u bricks lit, %u waiting, %u lamps, %u bodies", stats.gi_lit, stats.gi_waiting, stats.gi_lamps,
                        stats.gi_bodies);
        }
        if (stats.reflections || stats.screen_reflections) {
            ImGui::Text("Reflections: %s%s", stats.reflections ? "voxel cones" : "",
                        stats.screen_reflections ? (stats.reflections ? " + screen" : "screen") : "");
        }
        ImGui::Text("Materials: %u shared, decals: %u in view", stats.materials, stats.decals);
        if (stats.decal_overflow) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Too many decals on screen: some not drawn");
        }
        ImGui::Text("Lights: %u in view (%u lamps; %u of the lights far lamps merged)", stats.lights,
                    stats.light_lamps, stats.lights_merged);
        if (stats.light_overflow) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Too many lights in view: the furthest left out");
        }
        ImGui::Text("Lamp shadows: %u lamps (%u on small tiles, %u without room), %u faces drawn, %u waiting, %u tiles",
                    stats.local_shadows, stats.local_shadow_small, stats.local_shadow_no_room, stats.local_shadow_drawn,
                    stats.local_shadow_waiting, stats.local_shadow_tiles);
        ImGui::Text("Water: %u triangles%s", stats.water_triangles, stats.underwater ? " (camera under water)" : "");
        if (m_state.water_broken_lakes > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Water: %u lakes not drawn (their shore crosses itself)",
                               m_state.water_broken_lakes);
        }
        if (stats.water_overflow || stats.water_dropped > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Water: %u bad triangles dropped%s", stats.water_dropped,
                               stats.water_overflow ? ", too many: some left out" : "");
        }
        ImGui::Text("UI draw calls: %u", frame.ui_draw_calls);
        ImGui::Text("Window: %u x %u pixels", m_state.window->pixel_width(),
                    m_state.window->pixel_height());
        if (const MeshCollision* shapes = m_state.physics != nullptr ? m_state.physics->mesh_shapes() : nullptr; shapes != nullptr) {
            const MeshCollision::Stats s = shapes->stats();
            ImGui::SeparatorText("Solid models");
            ImGui::Text("Models: %u, solid shapes ready: %u", s.meshes, s.shapes);
            item_help("Solid models", "Models people and things bump into, stand on and are hit by, in the shape they are drawn. "
                                    "Each is worked out once, beside the game.");
            if (s.waiting > 0) {
                ImGui::TextColored(to_imvec(k_warn), "Still being made solid: %u", s.waiting);
                item_help("Still being made solid", "Things on it wait until it is ready, so nothing falls through.");
            }
            if (s.failed > 0) {
                ImGui::TextColored(to_imvec(k_warn), "Could not be made solid: %u", s.failed);
                item_help("Could not be made solid", "Their triangles are all slivers with no surface.");
            }
            ImGui::Text("Triangles in them: %llu", static_cast<unsigned long long>(s.triangles));
        }
        ImGui::SeparatorText("Geometry");
        const render::RenderSettings& r = m_state.render_settings;
        int view = static_cast<int>(r.debug_view);
        const char* const views[] = {"lit", "clusters", "lod_levels", "triangles", "voxels", "lighting", "far_woods"};
        const char* const labels[] = {"Lit", "Clusters", "LOD levels", "Triangles", "Voxels", "Lighting only"};
        if (ImGui::Combo("View", &view, labels, IM_ARRAYSIZE(labels))) {
            run("set_render_settings", {{"debug_view", views[view]}});
        }
        float error = r.lod_error_pixels;
        if (ImGui::SliderFloat("LOD error (px)", &error, 0.1f, 16.0f, "%.2f", ImGuiSliderFlags_Logarithmic)) {
            run("set_render_settings", {{"lod_error_pixels", std::clamp(error, 0.1f, 64.0f)}});
        }
        // A few steps, not a slider: each size makes the frame's targets anew.
        const float scales[] = {1.0f, 1.25f, 1.5f, 2.0f};
        const char* const scale_labels[] = {"Off", "1.25 x", "1.5 x", "2 x"};
        // (A value between, set by command, shows as it is.)
        char scale_now[16];
        std::snprintf(scale_now, sizeof(scale_now), "%.2f x", static_cast<double>(r.supersampling));
        const char* shown_scale = scale_now;
        for (int i = 0; i < IM_ARRAYSIZE(scales); ++i) {
            if (r.supersampling == scales[i]) shown_scale = scale_labels[i];
        }
        if (ImGui::BeginCombo("Supersampling", shown_scale)) {
            for (int i = 0; i < IM_ARRAYSIZE(scales); ++i) {
                if (ImGui::Selectable(scale_labels[i], r.supersampling == scales[i])) {
                    run("set_render_settings", {{"supersampling", scales[i]}});
                }
            }
            ImGui::EndCombo();
        }
        bool multisampling = r.multisampling;
        if (ImGui::Checkbox("Multisampling (samples on edges)", &multisampling)) {
            run("set_render_settings", {{"multisampling", multisampling}});
        }
        if (ImGui::BeginCombo("Samples on an edge", r.multisampling_samples == 8 ? "8" : "4")) {
            if (ImGui::Selectable("4", r.multisampling_samples != 8)) {
                run("set_render_settings", {{"multisampling_samples", 4}});
            }
            if (ImGui::Selectable("8", r.multisampling_samples == 8)) {
                run("set_render_settings", {{"multisampling_samples", 8}});
            }
            ImGui::EndCombo();
        }
        int surfaces = static_cast<int>(r.multisampling_surfaces);
        if (ImGui::SliderInt("Surfaces shaded on an edge", &surfaces, 2, 4)) {
            run("set_render_settings", {{"multisampling_surfaces", surfaces}});
        }
        bool hair_layers = r.multisampling_hair_layers;
        if (ImGui::Checkbox("Hair cards in layers (one surface)", &hair_layers)) {
            run("set_render_settings", {{"multisampling_hair_layers", hair_layers}});
        }
        bool gpu = r.gpu_culling;
        if (ImGui::Checkbox("GPU culling", &gpu)) {
            run("set_render_settings", {{"gpu_culling", gpu}});
        }
        ImGui::BeginDisabled(!r.gpu_culling);
        bool occlusion = r.occlusion_culling;
        if (ImGui::Checkbox("Occlusion culling", &occlusion)) {
            run("set_render_settings", {{"occlusion_culling", occlusion}});
        }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!adapter.mesh_shaders);
        bool mesh = r.mesh_shaders;
        if (ImGui::Checkbox("Mesh shaders", &mesh)) {
            run("set_render_settings", {{"mesh_shaders", mesh}});
        }
        ImGui::EndDisabled();
        bool aa = r.antialiasing;
        if (ImGui::Checkbox("Anti-aliasing (SMAA)", &aa)) {
            run("set_render_settings", {{"antialiasing", aa}});
        }
        bool specular = r.specular_antialiasing;
        if (ImGui::Checkbox("Specular anti-aliasing", &specular)) {
            run("set_render_settings", {{"specular_antialiasing", specular}});
        }
        bool voxels = r.voxel_world;
        if (ImGui::Checkbox("Voxel world", &voxels)) {
            run("set_render_settings", {{"voxel_world", voxels}});
        }
        bool far = r.voxel_far_field;
        if (ImGui::Checkbox("Voxel far field", &far)) {
            run("set_render_settings", {{"voxel_far_field", far}});
        }
        float far_distance = r.far_field_distance;
        if (ImGui::DragFloat("Far field from (m)", &far_distance, 10.0f, 0.0f, 100000.0f, "%.0f")) {
            run("set_render_settings", {{"far_field_distance", far_distance}});
        }
        ImGui::BeginDisabled(!r.gpu_culling);
        bool shadows = r.shadows;
        if (ImGui::Checkbox("Sun shadows", &shadows)) {
            run("set_render_settings", {{"shadows", shadows}});
        }
        int pages = static_cast<int>(r.shadow_pages_per_frame);
        if (ImGui::SliderInt("Shadow pages a frame", &pages, 1, 512, "%d", ImGuiSliderFlags_Logarithmic)) {
            run("set_render_settings", {{"shadow_pages_per_frame", std::clamp(pages, 1, 4096)}});
        }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!r.voxel_world);
        bool gi = r.gi;
        if (ImGui::Checkbox("Global illumination", &gi)) {
            run("set_render_settings", {{"gi", gi}});
        }
        int gi_bricks = static_cast<int>(r.gi_bricks_per_frame);
        if (ImGui::SliderInt("GI bricks a frame", &gi_bricks, 1, 4096, "%d", ImGuiSliderFlags_Logarithmic)) {
            run("set_render_settings", {{"gi_bricks_per_frame", std::clamp(gi_bricks, 1, 4096)}});
        }
        ImGui::EndDisabled();
        bool reflections = r.reflections;
        if (ImGui::Checkbox("Reflections", &reflections)) {
            run("set_render_settings", {{"reflections", reflections}});
        }
        ImGui::BeginDisabled(!r.reflections);
        bool ssr = r.screen_space_reflections;
        if (ImGui::Checkbox("Screen-space reflections", &ssr)) {
            run("set_render_settings", {{"screen_space_reflections", ssr}});
        }
        ImGui::BeginDisabled(!r.screen_space_reflections);
        bool glossy = r.glossy_reflections;
        if (ImGui::Checkbox("Blurry reflections on rougher surfaces", &glossy)) {
            run("set_render_settings", {{"glossy_reflections", glossy}});
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Brushed metal, worn floors, wet stone: their reflections\n"
                              "from the screen are blurred as their roughness asks.\n"
                              "Off: every screen reflection is mirror sharp.");
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        bool ao = r.ambient_occlusion;
        if (ImGui::Checkbox("Ambient occlusion", &ao)) {
            run("set_render_settings", {{"ambient_occlusion", ao}});
        }
        bool contact = r.contact_shadows;
        if (ImGui::Checkbox("Contact shadows", &contact)) {
            run("set_render_settings", {{"contact_shadows", contact}});
        }
        float softness = r.shadow_softness;
        if (ImGui::SliderFloat("Shadow softness", &softness, 0.0f, 4.0f, "%.2f")) {
            run("set_render_settings", {{"shadow_softness", std::clamp(softness, 0.0f, 4.0f)}});
        }
        bool mirrors = r.planar_reflections;
        if (ImGui::Checkbox("Mirrors", &mirrors)) {
            run("set_render_settings", {{"planar_reflections", mirrors}});
        }
        if (r.planar_reflections) {
            // (Set when the slider is let go: each new size makes the image's targets again.)
            static float mirror_scale_drag = -1.0f;
            float mirror_scale = mirror_scale_drag > 0.0f ? mirror_scale_drag : r.planar_reflection_scale;
            if (ImGui::SliderFloat("Mirror image size", &mirror_scale, 0.25f, 1.0f, "%.2f")) {
                mirror_scale_drag = std::clamp(mirror_scale, 0.25f, 1.0f);
            }
            if (ImGui::IsItemDeactivatedAfterEdit() && mirror_scale_drag > 0.0f) {
                run("set_render_settings", {{"planar_reflection_scale", mirror_scale_drag}});
            }
            if (!ImGui::IsItemActive()) {
                mirror_scale_drag = -1.0f;
            }
            float mirror_distance = r.planar_reflection_distance;
            if (ImGui::SliderFloat("Mirror distance", &mirror_distance, 5.0f, 500.0f, "%.0f m")) {
                run("set_render_settings", {{"planar_reflection_distance", std::clamp(mirror_distance, 5.0f, 500.0f)}});
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Mirrors further from the camera than this show no image.");
            }
            float mirror_far = r.planar_reflection_far;
            if (ImGui::SliderFloat("Mirror sees", &mirror_far, 0.0f, 2000.0f, "%.0f m")) {
                run("set_render_settings", {{"planar_reflection_far", std::clamp(mirror_far, 0.0f, 2000.0f)}});
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("How far a mirror's image reaches (the sky past it). 0: no limit, dearer.");
            }
            bool water_mirror = r.planar_water;
            if (ImGui::Checkbox("Water mirrors the world", &water_mirror)) {
                run("set_render_settings", {{"planar_water", water_mirror}});
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Lakes and seas show what stands over them, sharp, off screen too.\n"
                                  "The world is drawn a second time for it, at the size below.");
            }
            if (r.planar_water) {
                static float water_scale_drag = -1.0f;
                float water_scale = water_scale_drag > 0.0f ? water_scale_drag : r.planar_water_scale;
                if (ImGui::SliderFloat("Water mirror size", &water_scale, 0.25f, 1.0f, "%.2f")) {
                    water_scale_drag = std::clamp(water_scale, 0.25f, 1.0f);
                }
                if (ImGui::IsItemDeactivatedAfterEdit() && water_scale_drag > 0.0f) {
                    run("set_render_settings", {{"planar_water_scale", water_scale_drag}});
                }
                if (!ImGui::IsItemActive()) {
                    water_scale_drag = -1.0f;
                }
                float water_distance = r.planar_water_distance;
                if (ImGui::SliderFloat("Water mirror distance", &water_distance, 5.0f, 1000.0f, "%.0f m")) {
                    run("set_render_settings", {{"planar_water_distance", std::clamp(water_distance, 5.0f, 1000.0f)}});
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Water further from the camera than this shows no image\n(for a sea: the camera's height over it).");
                }
                float water_far = r.planar_water_far;
                if (ImGui::SliderFloat("Water mirror sees", &water_far, 0.0f, 2000.0f, "%.0f m")) {
                    run("set_render_settings", {{"planar_water_far", std::clamp(water_far, 0.0f, 2000.0f)}});
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("How far water's image reaches. 0: no limit, dearer.");
                }
            }
        }
        bool glass_on = r.glass;
        if (ImGui::Checkbox("See-through glass", &glass_on)) {
            run("set_render_settings", {{"glass", glass_on}});
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Glass materials are seen through. Off: drawn solid.");
        }
        bool air_light = r.air_light;
        if (ImGui::Checkbox("Light shafts and lamps in fog", &air_light)) {
            run("set_render_settings", {{"air_light", air_light}});
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("The sun cuts shafts through fog and dust where shadows fall,\n"
                              "and lamps light the fog round them. Needs a weather.");
        }
        if (r.air_light) {
            float air_distance = r.air_light_distance;
            if (ImGui::SliderFloat("Shafts reach", &air_distance, 50.0f, 2000.0f, "%.0f m")) {
                run("set_render_settings", {{"air_light_distance", std::clamp(air_distance, 50.0f, 2000.0f)}});
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("How far from the camera shafts and lamps in fog are worked out.\nShorter: finer near the camera.");
            }
            float dust = r.air_dust * 10000.0f;
            if (ImGui::SliderFloat("Dust in the air", &dust, 0.0f, 100.0f, "%.1f")) {
                run("set_render_settings", {{"air_dust", std::clamp(dust, 0.0f, 100.0f) / 10000.0f}});
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Dust shows shafts and the lamps' glow on a clear day too. 0: only fog does.\n"
                                  "(What it scatters in ten kilometres; 1 is a clear day.)");
            }
        }
        bool cover = r.weather_cover;
        if (ImGui::Checkbox("Roofs keep the weather out", &cover)) {
            run("set_render_settings", {{"weather_cover", cover}});
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Rain, snow, puddles and the haze of fog stay out of closed rooms.\nOff: they come in everywhere.");
        }
        bool characters = r.character_occlusion;
        if (ImGui::Checkbox("Characters shade the light round them", &characters)) {
            run("set_render_settings", {{"character_occlusion", characters}});
        }
        bool gi_characters = r.gi_characters;
        if (ImGui::Checkbox("Characters in the bounce light", &gi_characters)) {
            run("set_render_settings", {{"gi_characters", gi_characters}});
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Characters shade and tint the light bounced round them:\n"
                              "the ground in their shadow bounces none, a sunlit one\n"
                              "colours what is near. A giant dims what it stands over.");
        }
        bool skin = r.subsurface_scattering;
        if (ImGui::Checkbox("Skin light spreads under its surface", &skin)) {
            run("set_render_settings", {{"subsurface_scattering", skin}});
        }
        bool relief = r.skin_relief;
        if (ImGui::Checkbox("Skin relief near the camera", &relief)) {
            run("set_render_settings", {{"skin_relief", relief}});
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Animated characters' skin cut finer and pushed out by its\n"
                              "displacement map where it is close: a giant's outline and\n"
                              "pores keep their depth.");
        }
        bool water = r.water;
        if (ImGui::Checkbox("Water", &water)) {
            run("set_render_settings", {{"water", water}});
        }
        ImGui::SeparatorText("C# scripts");
        if (m_state.scripts_loaded.empty()) {
            ImGui::TextDisabled(m_state.dotnet_available ? "None loaded: Commands, load_scripts."
                                                         : ".NET 10 not found: see the log.");
        } else {
            ImGui::TextWrapped("%s", m_state.scripts_loaded.c_str());
            ImGui::Text("Running: %u", m_state.scripts_running);
            if (ImGui::Button("Reload")) {
                run("load_scripts", {{"path", m_state.scripts_loaded}});
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Loads the rebuilt .dll keeping the scripts' state (their fields; OnReload, not OnStart).");
            }
            ImGui::SameLine();
            if (ImGui::Button("Restart")) {
                run("load_scripts", {{"path", m_state.scripts_loaded}, {"fresh", true}});
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Loads the .dll again from the start (OnStop, then OnStart).");
            }
            ImGui::SameLine();
            if (ImGui::Button("Unload")) {
                run("unload_scripts");
            }
        }
        // The open world's mods' scripts (loaded with it; allowed by enable_mod).
        if (!m_state.mods_scripts_loaded.empty()) {
            ImGui::Text("Mods' scripts (%u running in all):", m_state.scripts_running);
            for (const std::string& mod : m_state.mods_scripts_loaded) {
                ImGui::BulletText("%s", mod.c_str());
            }
        }
    }
}

// The path pen's points and the line to the pointer, on the ground over the viewport.
void EditorPanels::draw_path_pen() {
    const PathDrawSettings& pen = m_state.path_draw;
    if (!pen.enabled) return;
    const ImGuiIO& io = ImGui::GetIO();
    if (io.DisplaySize.x <= 0.0f || io.DisplaySize.y <= 0.0f) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ViewProjector project(m_state.camera, io.DisplaySize.x, io.DisplaySize.y);
    const world::Terrain& t = m_state.scene.terrain;
    const ImU32 colour = pen.surface == world::PathSurface::road ? IM_COL32(240, 200, 90, 255) : IM_COL32(150, 220, 120, 255);
    const auto ground = [&](double x, double z) { return DVec3{x, t.height_at(x, z).value_or(0.0) + 0.1, z}; };
    std::optional<std::array<float, 2>> last;
    const auto line_to = [&](const DVec3& p) {
        const auto at = project(p);
        if (at && last) dl->AddLine(ImVec2((*last)[0], (*last)[1]), ImVec2((*at)[0], (*at)[1]), colour, 2.0f);
        if (at) dl->AddCircleFilled(ImVec2((*at)[0], (*at)[1]), 4.0f, colour);
        last = at;
    };
    for (const world::GroundPoint& p : pen.points) line_to(ground(p.x, p.z));
    if (pen.hover && ImGui::IsMousePosValid() && !io.WantCaptureMouse) line_to(*pen.hover);
}

} // namespace giant::editor
