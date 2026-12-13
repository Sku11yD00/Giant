// The Assets panel (editor UI plan, piece 3): the files under the working
// folder as tiles, like Unreal's Content Browser and Godot's FileSystem dock.
// Folders on the left, a search box and a kind filter on top, tiles (or a
// list) on the right, each coloured by its kind (AssetTypes). Double-click
// one to run its kind's command (a model: placed ahead of the camera; a
// world: opened); right-click for the same and to copy its path. What it
// shows is EditorState::asset_view (show_assets sets it too); the search runs
// on the scanner's worker (AssetScanner::ask) whenever the view or the list
// changes, never on the main thread, and only the rows in sight are drawn.
#pragma once

#include "../asset_index.h"
#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <array>
#include <string>
#include <unordered_set>
#include <vector>

namespace giant::editor {

class AssetBrowser {
public:
    AssetBrowser(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    // Inside the Assets panel's window.
    void draw();

private:
    void draw_bar(const AssetIndex& index);
    void draw_folders(const AssetIndex& index);
    void draw_tiles(const AssetAnswer& answer);
    void draw_list(const AssetAnswer& answer);
    void context_menu(const AssetEntry& entry, const AssetType& type);
    void use(const AssetEntry& entry, const AssetType& type);
    void show(const ai::Json& args);
    void run(const char* command, const ai::Json& args = ai::Json::object());

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    std::array<char, 256> m_search{};    // the box (show_assets' search is copied in when it differs)
    bool m_tiles = true;
    float m_tile_size = 5.5f;            // in font heights

    AssetQuery m_asked;                  // the newest search asked for
    u64 m_asked_version = ~u64{0};       // and the list it was asked of
    bool m_scanned = false;              // a first look asked for
    double m_next_look = 0.0;            // when to look at the files again (while open)

    // The folder tree's rows in sight (opened folders' children), redone when the list or an opening changes.
    std::unordered_set<std::string> m_open_folders{""};
    std::vector<u32> m_folder_rows;
    u64 m_rows_version = ~u64{0};
    bool m_rows_stale = true;
};

} // namespace giant::editor
