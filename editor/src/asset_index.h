// The asset browser's list of files (editor UI plan, piece 3): what kinds of
// asset there are (one list, AssetTypes: a new kind is one add() with its
// file endings, colour and what double-clicking it does), and the files
// under the working folder by folder, found on a worker of its own
// (AssetScanner) so a big folder never holds up a frame (rule 9). The main
// thread only swaps in a finished list (poll(), once a frame) and asks it
// questions (AssetIndex::query: by folder, words and kind).
//
// Paths are as entities and materials name files: relative to the working
// folder, with forward slashes. Folders nobody keeps assets in are not
// looked into: build trees, caches, saves, dot folders.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/types.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// What double-clicking a kind of asset does.
enum class AssetAction {
    none,     // nothing (shown only)
    place,    // a model: an entity drawing it, ahead of the camera
    open,     // a world: opened (open_world)
};

struct AssetType {
    std::string name;                    // "model": unique, what list_assets' `type` takes
    std::string label;                   // "Model"
    std::string badge;                   // "3D": shown on its tile until thumbnails come
    std::vector<std::string> extensions; // lower case with the dot (".glb"); empty: matched otherwise
    u32 color = 0xff808080;              // its tiles' colour (ImGui's ABGR)
    AssetAction action = AssetAction::none;
    std::string about;                   // one line for the tooltip and the AI
};

class AssetTypes {
public:
    // False (adding nothing) for a name or a file ending already taken.
    bool add(AssetType type);
    const std::vector<AssetType>& all() const { return m_types; }
    const AssetType* find(std::string_view name) const;
    // Its index in all() for a file's name (any case), or none.
    std::optional<u32> for_file(std::string_view file_name) const;

private:
    std::vector<AssetType> m_types;
};

// Models, textures, sounds, scripts, worlds (a folder holding world.json),
// data (.json).
AssetTypes default_asset_types();


struct AssetEntry {
    std::string path;   // "assets/trees/oak.glb" (a world: its folder)
    std::string name;   // "oak.glb"
    std::string key;    // the path in lower case: what search words are found in
    u32 folder = 0;     // index into AssetIndex::folders
    u32 type = 0;       // index into the scan's AssetTypes::all()
    u64 bytes = 0;
    i64 modified = 0;   // seconds (the file clock's), for sorting newest first
};

struct AssetFolder {
    std::string path;           // "" for the working folder itself, else "assets/trees"
    std::string name;           // "trees" ("" for the root)
    u32 parent = 0;             // (the root: itself)
    std::vector<u32> folders;   // sub-folders, by name
    u32 assets = 0;             // assets in it and under it
};

struct AssetQuery {
    std::string folder;         // "" the root
    bool below = true;          // its sub-folders' assets too
    std::string search;         // words, each in the name or path (any case); empty: all
    std::string type;           // a type's name; empty: any
    usize limit = 1000;
    usize offset = 0;
};

struct AssetIndex {
    std::filesystem::path root;
    std::vector<AssetType> types;     // as scanned with
    std::vector<AssetFolder> folders; // [0] the root; each folder before its sub-folders
    std::vector<AssetEntry> entries;  // by folder, then name
    bool truncated = false;           // stopped at k_max_assets
    double seconds = 0.0;             // how long the scan took

    std::optional<u32> find_folder(std::string_view path) const;
    // The same files, folders and sizes (a rescan that found nothing new is not swapped in).
    bool same_files(const AssetIndex& other) const;
    // The matching entries' indices (all of them; the caller pages), by folder then name.
    std::vector<u32> query(const AssetQuery& q) const;
};

constexpr usize k_max_assets = 200'000;

// Not looked into, by name (any case): where nobody keeps assets.
bool skipped_folder(std::string_view name);

// Walks `root` (the calling thread: AssetScanner runs it on its worker).
// `stop` set: returns early with what it has.
AssetIndex scan_assets(const std::filesystem::path& root, const AssetTypes& types,
                       const std::atomic<bool>* stop = nullptr);

// Scans on a worker of its own; the newest finished list is swapped in by poll().
class AssetScanner {
public:
    explicit AssetScanner(AssetTypes types);
    ~AssetScanner();
    AssetScanner(const AssetScanner&) = delete;
    AssetScanner& operator=(const AssetScanner&) = delete;

    // Starts a scan of `root` (one going on is let finish, then this one runs).
    void rescan(const std::filesystem::path& root);
    // Main thread, once a frame: swaps in a finished scan. True when it did.
    bool poll();
    bool scanning() const { return m_queued.load() > 0; }
    // The list now (empty before the first scan finishes). Changes only in poll().
    const AssetIndex& index() const { return *m_index; }
    // Counts the lists swapped in: views compare it to know when to redo a query.
    u64 version() const { return m_version; }
    const AssetTypes& types() const { return m_types; }
    // Blocks until no scan is queued or running (tests, and the asset commands' `wait`).
    void finish();

private:
    AssetTypes m_types;
    std::shared_ptr<const AssetIndex> m_index;
    u64 m_version = 0;
    std::mutex m_mutex;                       // guards m_done
    std::shared_ptr<const AssetIndex> m_done; // finished, not yet swapped in
    std::atomic<i64> m_queued{0};
    std::atomic<bool> m_stop{false};
    std::shared_ptr<const AssetIndex> m_last; // the worker's: the newest it published
    WaitGroup m_group;
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first, finishing what is queued
};

} // namespace giant::editor
