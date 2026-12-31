// The Assets panel (editor UI plan, piece 3): the files under the working
// folder as tiles, like Unreal's Content Browser and Godot's FileSystem dock.
// Folders on the left, a search box and a kind filter on top, tiles (or a
// list) on the right, each coloured by its kind (AssetTypes). Double-click
// one to run its kind's command (a model: placed ahead of the camera; a
// world: opened); right-click for the same and to copy its path. What it
// shows is EditorState::asset_view (show_assets sets it too); the search runs
// on the scanner's worker (AssetScanner::ask) whenever the view or the list
// changes, never on the main thread, and only the rows in sight are drawn.
// Drag one out into the viewport to drop it there (ViewportTools: a model
// stands where it lands, a texture paints the thing it lands on).
#pragma once

#include "../asset_index.h"
#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <imgui.h>

#include <array>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace giant::editor {

// An asset being dragged (ImGui's drag and drop payload of this type).
inline constexpr const char* k_asset_payload = "GIANT_ASSET";
struct AssetPayload {
    char path[1024]; // AssetEntry::path, ended by a 0
    char type[64];   // its AssetType::name
};

class AssetBrowser {
public:
    // `drawer`: drawn in the asset drawer (ui/quick_find.h): what it shows changes without opening the panel.
    AssetBrowser(ai::CommandRegistry& commands, EditorState& state, bool drawer = false)
        : m_commands(commands), m_state(state), m_in_drawer(drawer) {}

    // Inside the Assets panel's window.
    void draw();

private:
    void draw_bar(const AssetIndex& index, bool preview_fits);
    void draw_folders(const AssetIndex& index);
    void draw_tiles(const AssetAnswer& answer);
    void draw_list(const AssetAnswer& answer);
    void context_menu(const AssetEntry& entry, const AssetType& type);
    void folder_menu(const std::string& folder);
    // New folder, Show in Explorer, Look again: a folder row's menu and the empty space's.
    void here_menu_items(const std::string& folder);
    // The picked asset is among those shown now.
    bool selection_shown() const;
    // Accepts an asset dragged onto the last item (a folder row): moved there (rename_asset).
    void move_target(const std::string& folder);
    // The rename, new folder and tags boxes (popups of the panel's own).
    void draw_popups();
    void toggle_favorite(const std::string& path);
    // The preview pane: the picked asset big, what it is, and buttons for what can be done with it.
    void draw_preview(const AssetIndex& index);
    const AssetEntry* selected_entry(const AssetIndex& index);
    // The star in a tile's corner: where it is (the tile's top right) for a tile at `at`, `side` wide.
    static void star(ImDrawList* draw, float cx, float cy, float r, ImU32 fill, bool filled);
    // What a model's import left out, when it is read already and left anything out (else null).
    const std::vector<std::string>* import_notes(const std::string& path) const;
    // The last item is where it can be dragged from (with its picture beside the pointer).
    void drag_source(const AssetIndex& index, const AssetEntry& entry, const AssetType& type);
    void use(const AssetEntry& entry, const AssetType& type);
    void show(const ai::Json& args);
    void run(const char* command, const ai::Json& args = ai::Json::object());
    // The same, and its result (the rename and new folder boxes say why one was refused).
    ai::CommandResult try_run(const char* command, const ai::Json& args);

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    bool m_in_drawer = false;
    std::array<char, 256> m_search{};    // the box (show_assets' search is copied in when it differs)
    bool m_preview = true;               // the preview pane (when the panel is wide enough)
    std::string m_preview_path;          // the pick looked up, in the list of this version
    u64 m_preview_version = ~u64{0};
    std::optional<u32> m_preview_entry;
    // A picture file chosen in the system's dialog for an asset (it answers later, maybe on another
    // thread): set as its picture on the next frame.
    struct Chosen {
        std::mutex mutex;
        std::optional<std::pair<std::string, std::filesystem::path>> picked; // the asset, the file
    };
    std::shared_ptr<Chosen> m_chosen = std::make_shared<Chosen>();
    void choose_picture(const std::string& asset);
    void take_chosen_picture();

    AssetQuery m_asked;                  // the newest search asked for
    u64 m_asked_version = ~u64{0};       // and the list it was asked of
    bool m_scanned = false;              // a first look asked for
    double m_next_look = 0.0;            // when to look at the files again (while open)

    // The folder tree's rows in sight (opened folders' children), redone when the list or an opening changes.
    std::unordered_set<std::string> m_open_folders{""};
    std::vector<u32> m_folder_rows;
    // Each tag and how many assets carry it, counted again only when the notes change (a new snapshot), not
    // each frame: 50,000 tagged assets take milliseconds to count.
    std::shared_ptr<const AssetNotes> m_tags_of;
    std::vector<std::pair<std::string, usize>> m_tags;
    std::shared_ptr<const AssetNotes> m_asked_notes; // the notes the newest search was asked with
    // The popups: what they are for, and what is typed.
    std::string m_rename_path;       // the asset or folder renamed
    std::string m_new_folder_in;     // the folder a new one goes in
    std::string m_tags_path;         // the asset whose tags are edited
    std::array<char, 256> m_name{};  // the rename and new folder boxes
    std::array<char, 64> m_tag{};    // a tag to add
    bool m_open_rename = false, m_open_new_folder = false, m_open_tags = false;
    bool m_select_stem = false;      // the rename box picks the name's stem on its first frame
    std::string m_popup_error;       // why the rename or new folder was refused (the box stays open)
    u64 m_rows_version = ~u64{0};
    bool m_rows_stale = true;
};

} // namespace giant::editor
