// The editor's window: the menu bar, the toolbar, the status bar and the
// panels (outliner, details, lighting, weather, terrain, scatter, water, effects,
// people, chat, commands, log, engine), each registered once in
// EditorState::layout (editor_layout.h) and drawn from there. Every change
// goes through a command (AGENTS.md rule 7), so what a person does here is
// what the AI can do over MCP, and both share one undo history. Which panels
// are open, the layout and the UI's size are view state.
#pragma once

#include "dock_layout.h"
#include "../chat.h"
#include "../editor_commands.h"
#include "../people_list.h"
#include "../steady_passes.h"
#include "scatter_graph_panel.h"
#include "scatter_panel.h"
#include "destruction_panel.h"
#include "timeline_panel.h"
#include "leak_panel.h"
#include "profiler_panel.h"
#include "weather_panel.h"
#include "building_panel.h"
#include "asset_browser.h"
#include "quick_find.h"
#include "cards.h"
#include "command_form.h"
#include "file_menu.h"
#include "viewport_tools.h"

#include "giant/ai/commands.h"
#include "giant/core/log_history.h"

#include "giant/world/ground_recipe.h"

#include <array>
#include <map>
#include <string>
#include <vector>

namespace giant::editor {

struct FrameInfo {
    float frame_ms = 0.0f;
    float ui_ms = 0.0f; // the panels' part of the last frame (FramePhase::ui)
    u32 ui_draw_calls = 0;
};

class EditorPanels {
public:
    EditorPanels(ai::CommandRegistry& commands, EditorState& state, const LogHistory& log);

    // Builds this frame's UI. Call between ImGuiLayer::begin_frame and
    // end_frame.
    void draw(const FrameInfo& frame);
    // The window is asked to close: true when there is work not saved, and the question about it is put up
    // (the answer closes the editor, or not).
    bool ask_to_close();

private:
    void draw_menu_bar();
    void draw_toolbar();    // undo, redo, save, + Add, play, simulate, the layout
    void draw_add_menu();   // the toolbar's + Add (EditorLayout::placeables, the kits, a model file)
    bool in_world() const;  // the scene is the open world's
    bool work_unsaved();    // closing now would lose something
    void draw_save_as();    // saving with no world open: a folder to make one in
    void draw_status_bar(); // what is picked, how many things, saved or not, the frame's numbers
    void draw_rail();       // the side rail: a button for every panel, by its Window-menu group
    void draw_find_box(float room_end); // the menu bar's Find anything (Ctrl+P), in its middle
    void draw_play_ring(float min_x, float min_y, float max_x, float max_y); // the viewport's edge lit while playing or simulating
    bool unsaved();         // the open world changed since it was opened or saved
    void save();            // Ctrl+S: the open world, or asks for a folder to make one
    u64 layout_signature() const; // changes when what is kept of the layout changes
    void draw_outliner();
    // create_entity (or `command`, taking a position and returning an id) 5 m in front of the camera, selected.
    void create_ahead(ai::Json args, const std::string& command = {});
    void draw_properties();
    void draw_lighting();
    void draw_look(); // the tone mapper and its look, changed live
    void draw_clock();
    void draw_terrain_brush(); // the viewport brush's settings (EditorState::brush)
    void draw_terrain_layers(); // the ground's layers (set_terrain_layers)
    void draw_ground_recipe();  // the ground recipe's steps (set_ground_recipe)
    void draw_path_pen();       // the path pen's points over the viewport
    void draw_water();         // all water: moving water, sea and surf, waterfalls (water_panel.cpp)
    void draw_effects();       // effects running, and buttons playing each once
    void draw_people();        // the People panel: list, filter, follow one, what it does and why
    void draw_chat();          // the Chat panel: the conversation with Claude, and a box to write in
    void draw_log();
    void draw_picture();  // the Picture panel: the look, then the sections added to it (panel_sections.h)
    void draw_sections(const std::string& panel); // the sections added to a panel, under its own content
    void draw_test_menu(); // the toolbar's Test menu (EditorState::tests)
    void draw_engine(const FrameInfo& frame);
    void draw_questions();            // what a command asked the person, one at a time: theirs to answer, here alone
    bool question_ready(const std::string& key, double seconds);
    void draw_mods_scripts_request(); // whether a mod's scripts may run (EditorState::mods_scripts_request)
    void draw_scripts_request();      // whether a script file may be loaded (EditorState::scripts_request)
    void draw_chat_request(const ChatGate::Request& request); // whether Claude may run a command that changes something
    // Keeps the docked places in proportion to the window and the text (ui/dock_layout.h). `kept`: what a
    // layout from before that was made for, on its first frame.
    void follow_window(unsigned int dockspace_id, const DockFrame& kept);
    void build_default_layout(unsigned int dockspace_id);
    void dock_new_panel(const PanelSpec& panel); // one the saved layout does not know: in its place, not over the viewport
    // Runs a command from the UI; failures are logged for the person to see.
    void run(const char* command, const ai::Json& args = ai::Json::object(), u64 merge_group = 0);
    // One merge group per continuous edit of the current widget.
    u64 edit_group() const;

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    const LogHistory& m_log;

    ViewportTools m_viewport; // click to pick, the handles, the viewport's keys
    ScatterGraphPanel m_scatter_graph; // the Scatter graph panel, its preview and the scatter brush's circle
    ScatterPanel m_scatter;            // the Scatter panel (after the graph panel, which it opens)
    TimelinePanel m_timeline;          // the Timeline panel: a cutscene's keys and events, its playhead
    DestructionPanel m_destruction;    // the Destruction panel: how much breaking makes, in this world and on this PC
    AssetBrowser m_assets;    // the Assets panel
    QuickFind m_quick;        // Ctrl+P's find box and Ctrl+Space's asset drawer
    bool m_bar_words = true;  // Play and Simulate say so beside their icons (while the toolbar has the room)
    LeakPanel m_leaks;        // the Leak finder panel, and File > Snapshots
    ProfilerPanel m_profiler; // the Profiler panel: frames as bars, hitches caught
    WeatherPanel m_weather;   // the Weather panel: presets, the weather's groups, its zones
    BuildingPanel m_building; // the Building panel: building sets and new buildings; the Building piece card
    std::vector<std::string> m_front_tabs; // a fresh layout's front tab in each place, chosen once docked
    u64 m_front_tabs_until = 0;            // (given up after a few frames)
    struct ShownTab {
        std::string name;
        u64 until = 0;           // given up after this frame
        u32 frames_in_front = 0; // in a row
    };
    std::vector<ShownTab> m_shown_tabs; // panels show_panel or show_assets showed, brought to the front
    u64 m_frame_number = 0;
    // show_scatter_graph's last request seen, and the frames left to bring its panel forward in.
    u64 m_scatter_graph_asked = 0;
    u32 m_scatter_graph_focus = 0;
    FrameInfo m_frame; // this frame's (the Engine panel and the status bar show it)
    std::vector<ShownPass> m_gpu_rows; // the Engine panel's GPU pass rows (steady_passes)
    u64 m_gpu_rows_frame = 0;
    bool m_show_demo = false;
    bool m_layout_built = false;
    DockFollower m_dock_follower; // sizes the docked places anew when the window or the UI's size changes
    u64 m_kept_signature = 0;
    bool m_save_as = false;
    std::string m_save_as_error; // why the folder given would not do
    bool m_save_as_up = false;   // its popup was up in the last frame
    bool m_left_unsaved = false; // the open world had work not saved when last the scene was its own
    std::array<char, 1024> m_world_folder{}; // "Save as a new world"'s folder
    std::array<char, 128> m_outliner_filter{}; // the Outliner's search
    std::vector<world::EntityId> m_outliner_rows; // the entities it finds
    double m_outliner_rows_at = -1.0;             // when (ImGui's clock)
    std::string m_outliner_rows_filter;        // what they were found for
    usize m_outliner_rows_of = 0;
    u64 m_outliner_rows_scene = 0;
    u64 m_outliner_rows_changes = 0;
    // A search looked through a slice a frame (100,000 names take milliseconds): found so far, and where.
    std::vector<world::EntityId> m_outliner_finding;
    usize m_outliner_find_at = 0;
    bool m_outliner_searching = false;
    // What the status bar's "Unsaved changes" is counted from: the commands' changes as the world was
    // last opened or saved.
    u64 m_world_session = 0;
    u64 m_world_saves = 0;
    u64 m_changes_at_save = 0;
    CommandsPanel m_commands_panel;
    FileMenu m_file_menu;
    std::map<std::string, Cards> m_section_cards; // each panel's added sections (panel_sections.h)
    Cards m_details_cards; // the Details panel's cards and its Find a setting box
    std::string m_frame_numbers; // the status bar's numbers, made again twice a second (steady to read)
    double m_frame_numbers_at = -1.0;

    // The ground recipe's number being dragged (the ground is made again when it is let go, not
    // each frame: a step may lie everywhere), and the file typed for a new import step.
    int m_recipe_step = -1;
    std::string m_recipe_key;
    float m_recipe_value = 0.0f;
    int m_road_color_step = -1; // the path step whose road colour is being picked (-1: none)
    Vec3 m_road_color{};
    int m_road_color_frame = 0;
    float m_recipe_from = 0.0f; // what the number was when taken hold of (another since: not this step's)
    int m_recipe_frame = 0; // the last frame its widget was held
    std::array<char, 512> m_recipe_file{};
    std::array<char, 1024> m_scan_folder{}; // "+ From a scan's folder"
    ai::Json m_recipe_waiting; // steps given while their ground was still loading (an open world): given again until taken
    u64 m_recipe_waiting_scene = 0;      // the scene they were given for (scene_generation)
    world::GroundRecipe m_recipe_waiting_on; // the recipe they were made from: changed since, they are dropped

    int m_log_level = 1; // index into trace, info, warning, error
    bool m_log_follow = true;
    u64 m_log_hidden_before = 0; // "Clear" hides lines up to this sequence
    std::array<char, 128> m_log_filter_buffer{}; // ImGui edits this in place
    std::string m_log_filter;
    // The lines shown, made again only when a line arrives or the level, filter or Clear changes (not each
    // frame: 2,000 lines copied and searched a frame cost more than the rest of the panel).
    std::vector<StoredLogRecord> m_log_all;
    std::vector<u32> m_log_shown; // indices into m_log_all
    u64 m_log_seen = ~u64{0};
    int m_log_seen_level = -1;
    u64 m_log_seen_hidden = ~u64{0};
    std::string m_log_seen_filter;
    std::array<char, 1024> m_import_path{}; // the "Add mesh" field

    PeopleList m_people_list;                       // the People panel's (filter and those shown)
    std::array<char, 96> m_people_filter_buffer{};  // ImGui edits this in place
    world::PersonId m_person_shown = 0;             // the one whose state is shown (0: none)
    u64 m_person_scene = 0;                         // the scene that one is of
    std::string m_person_why;                       // person_why of that one, made anew a few times a second
    int m_person_why_frame = -1;                    // the frame it was made
    int m_people_frame = -1;                        // the frame the list was last updated

    ChatView m_chat;                          // the Chat panel's copy of the conversation
    std::array<char, 4096> m_chat_input{};    // ImGui edits this in place
    std::string m_chat_error;                 // why the last message could not be sent
    bool m_chat_details = false;              // show what each tool was given and gave back
    bool m_chat_to_end = true;                // scroll to the newest line at the next draw
    bool m_chat_grew = false;                 // the conversation grew since it was last drawn (followed down from its end)
    bool m_chat_focus = false;                // put the keyboard back in the box at the next draw

    u32 m_edit_epoch = 1; // bumped whenever no widget is being edited
    // The question shown now (draw_questions; empty: none), and since when: its yes can be pressed a moment later.
    std::string m_question;
    double m_question_at = 0.0;
    static constexpr double k_scripts_ask_seconds = 1.5;
    // (Shorter for Claude's changes: there may be many, and each is one the person asked for.)
    static constexpr double k_change_ask_seconds = 0.5;
    // The height of the arguments shown in Claude's question, measured once for each (ChatGate::Request::serial).
    u64 m_change_measured = 0;
    float m_change_height = 0.0f;
};

} // namespace giant::editor
