// What the user notes about assets (editor UI plan, piece 6): favourites
// and tags, kept as text in giant_assets.json in the working folder (rule 8)
// so they travel with the project and merge in version control. Set by the
// set_asset_favorite and tag_assets commands (undoable); the Assets panel
// shows favourites first-class (a star on each tile, "Favourites" above the
// folders) and searches tags ("#rock"). Searches run on a worker, so the
// notes are shared as an unchanging snapshot: a change makes a new one.
#pragma once

#include "giant/ai/commands.h"
#include "giant/core/types.h"

#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct AssetNotes {
    std::set<std::string> favorites;                       // asset paths
    std::map<std::string, std::vector<std::string>> tags;  // asset path: its tags, sorted, each once

    static constexpr usize k_max_favorites = 10'000;
    static constexpr usize k_max_tagged = 100'000;
    static constexpr usize k_max_tags_each = 16;
    static constexpr usize k_max_tag_bytes = 32;

    bool favorite(const std::string& path) const { return favorites.contains(path); }
    // Its tags (none: empty).
    const std::vector<std::string>& tags_of(const std::string& path) const;
    // Every tag with how many assets have it, by name.
    std::vector<std::pair<std::string, usize>> all_tags() const;
    // An asset (or every asset under a folder) renamed: its notes follow it.
    void rename(const std::string& from, const std::string& to);

    ai::Json to_json() const;
    // What is wrong (and nothing changed), or "".
    std::string read_json(const ai::Json& json);
    bool operator==(const AssetNotes&) const = default;
};

// `path` renamed when `from` became `to`: itself, a path under it as a folder ("from/x"), or a file inside
// it ("from#image2"); none when it is none of those ("from_other" is not under "from").
std::optional<std::string> renamed_path(const std::string& path, const std::string& from, const std::string& to);

// A tag as kept: lower case, spaces as '-', letters, digits, '-' and '_'
// only, at most k_max_tag_bytes ("Big Rocks" is "big-rocks"); "" if nothing is left.
std::string clean_tag(std::string_view tag);

// The notes' file in a working folder.
std::filesystem::path asset_notes_file(const std::filesystem::path& root);
// Reads them (no file: none, not an error). `error` says what was wrong with one that was there.
AssetNotes load_asset_notes(const std::filesystem::path& file, std::string* error = nullptr);
// Writes them beside and renames (a crash never leaves half a file). False (and `error`) if it could not.
bool save_asset_notes(const AssetNotes& notes, const std::filesystem::path& file, std::string* error = nullptr);

} // namespace giant::editor
