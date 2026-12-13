// The Assets panel (editor UI plan, piece 3): the files under the working
// folder as tiles, like Unreal's Content Browser and Godot's FileSystem dock.
// Folders on the left, a search box and a kind filter on top, tiles (or a
// list) on the right, each coloured by its kind (AssetTypes). Double-click a
// model to place it ahead of the camera (create_entity), a world to open it
// (open_world); right-click for the same and to copy its path. What it shows
// comes from the AssetScanner's last look (a worker's): the panel only asks
// it questions, redone when the list, the folder, the words or the kind
// change, never every frame.
#pragma once

#include "../asset_index.h"
#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <array>
#include <string>
#include <vector>

namespace giant::editor {

class AssetBrowser {
public:
    AssetBrowser(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    // Inside the Assets panel's window.
    void draw();

    // Double-click's action on one asset (by the command it runs).
    void use(const AssetEntry& entry, const AssetType& type);

private:
    void draw_bar(const AssetIndex& index);
    void draw_folders(const AssetIndex& index, u32 folder);
    void draw_tiles(const AssetIndex& index);
    void draw_list(const AssetIndex& index);
    void context_menu(const AssetEntry& entry, const AssetType& type);
    void refresh(const AssetIndex& index);
    void run(const char* command, const ai::Json& args = ai::Json::object());

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    std::string m_folder;                // "" the working folder
    bool m_below = true;                 // sub-folders' assets too
    std::array<char, 256> m_search{};
    std::string m_type;                  // "" any
    bool m_tiles = true;
    float m_tile_size = 5.5f;            // in font heights
    std::string m_selected;              // its path

    // The query's result, kept until what it depends on changes.
    std::vector<u32> m_shown;
    u64 m_shown_version = ~u64{0};
    std::string m_shown_folder, m_shown_search, m_shown_type;
    bool m_shown_below = true;
    bool m_scanned = false;              // a first look asked for
    double m_next_look = 0.0;            // when to look at the files again (while open)
};

} // namespace giant::editor
