// The asset browser's list of files (editor UI plan, piece 3): what kinds of
// asset there are (one list, AssetTypes: a new kind is one add() with its
// file endings, colour and the command double-clicking it runs), and the
// files under the working folder by folder, found on a worker of the
// scanner's own (AssetScanner) so a big folder never holds up a frame (rule
// 9). Searches over the list run on another worker of its own (ask(), the
// answer swapped in by poll()). The main thread only swaps in finished work,
// once a frame.
//
// Paths are as entities and materials name files: UTF-8, relative to the
// working folder, with forward slashes. Folders nobody keeps assets in are
// not looked into: build trees, caches, saves, dot folders.
#pragma once

#include "asset_notes.h"

#include "giant/ai/commands.h"
#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/core/types.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// What double-clicking, or dropping, an asset does: this command with these
// arguments. `label` says it beside the pointer while one is dragged over the
// viewport ("Place here", "Paint onto Crate"); with no command, it says why
// it cannot be dropped there.
struct AssetUse {
    std::string command;
    ai::Json args;
    std::string label;
    bool caution = false; // it can be done, but likely not what was meant (nothing under the pointer)
};

// Where an asset dragged over the viewport would land: the first thing (or
// the ground) under the pointer.
struct AssetDrop {
    DVec3 point;             // where the pointer's ray meets it
    u64 entity = 0;          // the entity it meets (0: the ground, or nothing near)
    bool in_air = false;     // nothing under the pointer: a point ahead of the camera
    std::string entity_name; // its name, or its shape's
    // Why its look cannot be painted (a person, a kit, a mesh with no uvs...); "" when it can.
    std::string unpaintable;
    bool packed_map = false; // it has a packed roughness-metal map (separate ones are read only without it)
    bool in_parts = false;   // a mesh drawn in parts: maps given to it go on its main part
    bool glows = false;      // it glows already (its brightness is kept when it takes a glow map)
};

struct AssetType {
    std::string name;                    // "model": unique, what list_assets' `type` takes
    std::string label;                   // "Model"
    std::string badge;                   // "3D": shown on its tile until thumbnails come
    std::vector<std::string> extensions; // lower case with the dot (".glb")
    u32 color = 0xff808080;              // its tiles' colour (ImGui's ABGR)
    std::string about;                   // one line for the tooltip and the AI
    // A folder holding this file is one asset of this kind (a world: "world.json"), not a folder to look in.
    std::string folder_marker;
    // Double-clicking one runs this command (none: nothing) with these
    // arguments, from its path and the point ahead of the camera; `verb`
    // names it in its right-click menu. An "id" in the result is selected.
    std::string command;
    std::string verb;
    std::function<ai::Json(const std::string& path, const DVec3& ahead)> args;
    // Dropping one in the viewport (dragged from the browser): what it does
    // there (none: it is not dropped in the world, and the pointer says so).
    std::function<AssetUse(const std::string& path, const AssetDrop& drop)> drop;
    // A drop places a new thing: while the viewport snaps, where it lands is on the grid (a texture painted
    // onto a thing is not moved off what the pointer is over).
    bool lands_on_grid = false;
};

// A command on the Assets panel's right-click menu, for assets of some kinds: a tool or plugin adds its own
// with one add_action (before the scanner is made). Each string "{path}" in args becomes the asset's path.
struct AssetAction {
    std::string label;              // "Make a collision mesh": its menu item, unique
    std::string command;            // a registered command
    ai::Json args = ai::Json::object();
    std::vector<std::string> kinds; // AssetType names it is for; empty: every kind
    bool for_kind(std::string_view kind) const;
};

// `args` with each string "{path}" in it (at any depth) replaced by `path`.
ai::Json action_args(const AssetAction& action, const std::string& path);

class AssetTypes {
public:
    // False (adding nothing) for a name or a file ending already taken.
    bool add(AssetType type);
    // False (adding nothing) for no label or command, or a label taken.
    bool add_action(AssetAction action);
    const std::vector<AssetAction>& actions() const { return m_actions; }
    const std::vector<AssetType>& all() const { return m_types; }
    const AssetType* find(std::string_view name) const;
    // Its index in all() for a file's name (any case), or none.
    std::optional<u32> for_file(std::string_view file_name) const;

private:
    std::vector<AssetType> m_types;
    std::vector<AssetAction> m_actions;
};

// Models and trees (placed: place_asset), textures, sounds, scripts, worlds (opened:
// open_world), data (.json).
AssetTypes default_asset_types();

// An asset's own picture, shown on its tile in place of the one drawn from it: a PNG beside a file
// asset named as it with ".picture.png" after ("oak.glb.picture.png", never listed as an asset itself);
// in a folder asset (a world), its "picture.png", else the "snapshot.png" saving it last wrote.
enum class AssetPicture : u8 { none, beside, own, snapshot };
inline constexpr std::string_view k_picture_suffix = ".picture.png";
inline constexpr std::string_view k_folder_picture = "picture.png";
inline constexpr std::string_view k_folder_snapshot = "snapshot.png";

struct AssetEntry {
    std::string path;   // "assets/trees/oak.glb" (a world: its folder)
    u32 name_at = 0;    // where its name starts in path
    u32 folder = 0;     // index into AssetIndex::folders
    u32 type = 0;       // index into AssetIndex::types
    u64 bytes = 0;
    i64 modified = 0;   // seconds (the file clock's)
    AssetPicture picture = AssetPicture::none;
    i64 picture_modified = 0; // its picture's time, in the file clock's ticks (a new picture: a new thumbnail)

    std::string_view name() const { return std::string_view(path).substr(name_at); }
};

// The asset's own picture's file (empty: none), from the folder its path is from.
std::filesystem::path asset_picture_file(const std::filesystem::path& root, const AssetEntry& entry);
// Where an asset's own picture goes when one is given: beside a file, in a folder asset.
std::filesystem::path asset_picture_target(const std::filesystem::path& root, const std::string& path, bool folder_asset);

struct AssetFolder {
    std::string path;           // "" for the working folder itself, else "assets/trees"
    std::string name;           // "trees" ("" for the root)
    u32 parent = 0;             // (the root: itself)
    u32 depth = 0;
    std::vector<u32> folders;   // sub-folders, by name
    u32 assets = 0;             // assets in it and under it
};

struct AssetQuery {
    std::string folder;         // "" the root
    bool below = true;          // its sub-folders' assets too
    std::string search;         // words, each in the path (any case); empty: all
    std::string type;           // a type's name; empty: any
    bool favorites = false;     // only favourites (AssetNotes)
    std::string tag;            // only those with this tag; empty: any
    bool operator==(const AssetQuery&) const = default;
};

// What the Assets panel shows (view state, like the camera: show_assets sets it).
struct AssetView {
    AssetQuery query;
    std::string selected;       // an asset's path
    bool tiles = true;          // tiles with pictures, or a list
    float tile_size = 5.5f;     // the tiles' side, in font heights (k_tile_smallest to k_tile_largest)
    static constexpr float k_tile_smallest = 3.5f;
    static constexpr float k_tile_largest = 12.0f;
};

struct AssetIndex {
    std::filesystem::path root;
    std::vector<AssetType> types;     // as scanned with
    std::vector<AssetFolder> folders; // [0] the root; each folder before its sub-folders
    std::vector<AssetEntry> entries;  // by folder, then name
    bool truncated = false;           // stopped at a limit
    double seconds = 0.0;             // how long the scan took

    std::optional<u32> find_folder(std::string_view path) const;
    // The entry with this path (its folder found, then a binary search in it), or none.
    std::optional<u32> find_entry(std::string_view path) const;
    // The same files, folders and sizes (a rescan that found nothing new is not swapped in).
    bool same_files(const AssetIndex& other) const;
    // The matching entries' indices (all of them; the caller pages), by folder then name. A search word
    // matches a path or a tag ("#rock": a tag only); favorites and tag read `notes` (none: nothing has any).
    std::vector<u32> query(const AssetQuery& q, const AssetNotes* notes = nullptr) const;
};

struct AssetLimits {
    usize assets = 200'000;
    usize folders = 50'000;
};

// Not looked into, by name (any case): where nobody keeps assets.
bool skipped_folder(std::string_view name);

// Walks `root` (the calling thread: AssetScanner runs it on its worker).
// `stop` set: returns early with what it has.
AssetIndex scan_assets(const std::filesystem::path& root, const AssetTypes& types, AssetLimits limits = {},
                       const std::atomic<bool>* stop = nullptr);

// The command (and its arguments) double-clicking an asset runs, or none.
std::optional<AssetUse> asset_use(const AssetType& type, const std::string& path, const DVec3& ahead);
// What dropping it there does (the label says why not, with no command).
AssetUse asset_drop(const AssetType& type, const std::string& path, const AssetDrop& drop);
// Which of a material's maps (maps_schema) an image is for, by its file
// name's words read from the end (sizes and variants like _4k, _1001, _gl
// skipped; the first known word decides): "base_color" (_albedo, _diff, or
// none known), "normal" (_nrm, _nor; green_down for DirectX ones: _dx),
// "roughness_metal" (packed: _arm, _orm), "roughness", "metallic",
// "occlusion" (_ao), "opacity" (_alpha, _mask), or "" for maps no material
// takes (height, displacement, specular, gloss...).
struct TextureMap {
    std::string_view map;
    bool green_down = false;
};
TextureMap texture_map_for(std::string_view file_name);

// A search's result, with the list it indexes (kept alive by it).
struct AssetAnswer {
    AssetQuery query;
    std::shared_ptr<const AssetIndex> index;
    std::shared_ptr<const AssetNotes> notes; // what it was searched with
    std::vector<u32> found;
};

// Scans on a worker of its own, searches on another; poll() swaps in what finished.
class AssetScanner {
public:
    explicit AssetScanner(AssetTypes types, AssetLimits limits = {});
    ~AssetScanner();
    AssetScanner(const AssetScanner&) = delete;
    AssetScanner& operator=(const AssetScanner&) = delete;

    // Adds a kind of asset; false once the first scan was asked for (or as AssetTypes::add).
    bool add_type(AssetType type);
    const AssetTypes& types() const { return m_types; }

    // Asks for a scan of `root` (only the newest asked for runs; a scan going on finishes first).
    void rescan(const std::filesystem::path& root);
    bool asked() const { return m_requested.load() > 0; }
    bool scanning() const { return m_scans_running.load() > 0; }
    // Blocks until every scan asked for so far is done and swapped in (scripts and tests).
    void finish();

    // Asks for a search of the list now, with these notes (only the newest asked for runs).
    void ask(const AssetQuery& query, std::shared_ptr<const AssetNotes> notes = {});
    bool searching() const { return m_searches_running.load() > 0; }

    // Main thread, once a frame: swaps in a finished scan and search. True when either came.
    bool poll();
    // The list now (empty before the first scan finishes). Changes only in poll().
    const AssetIndex& index() const { return *m_index; }
    // Counts the lists swapped in: views compare it to know when to search again.
    u64 version() const { return m_version; }
    // The newest search's result swapped in (null before one).
    const AssetAnswer* answer() const { return m_answer.get(); }

private:
    AssetTypes m_types;
    AssetLimits m_limits;
    std::shared_ptr<const AssetIndex> m_index;
    u64 m_version = 0;
    std::shared_ptr<const AssetAnswer> m_answer;

    std::mutex m_mutex;                          // guards m_done and m_answered
    std::shared_ptr<const AssetIndex> m_done;    // finished, not yet swapped in
    std::shared_ptr<const AssetAnswer> m_answered;
    std::mutex m_scan_mutex;                     // one scan at a time (a waiting thread may run one too)
    std::shared_ptr<const AssetIndex> m_last;    // the newest scan published (m_scan_mutex)
    std::atomic<u64> m_requested{0};
    std::atomic<u64> m_asked{0};
    std::atomic<i64> m_scans_running{0};
    std::atomic<i64> m_searches_running{0};
    std::atomic<bool> m_stop{false};
    WaitGroup m_scan_group;
    WaitGroup m_search_group;
    std::unique_ptr<JobSystem> m_search_jobs;
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first, finishing what is queued
};

} // namespace giant::editor
