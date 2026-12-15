// The asset browser's file work (editor UI plan, piece 6): bringing files
// in from Explorer (dropped on the editor's window, or import_assets), and
// renaming or moving assets so the open world follows them.
//
// Copies run on a worker of their own (AssetImporter), never the main
// thread: a folder of 4K textures takes seconds (rule 9). A file already
// under the working folder is not copied; a glTF's own files (its .bin and
// images, named relative to it) come with it.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

// Every file the scene names (meshes, material maps, skin maps, hair,
// characters' animation files, the ground's maps) that is `from` or under it
// as a folder, renamed to `to` (and under it). Returns how many it renamed.
usize rename_asset_paths(world::Scene& scene, const std::string& from, const std::string& to);

// "name (2).ext" beside `wanted` when it is taken, else `wanted`.
std::filesystem::path free_path(const std::filesystem::path& wanted);

struct ImportLimits {
    usize files = 20'000;
    u64 bytes = 16ull << 30; // 16 GB
};

// `p` under `root` (both made plain and absolute, links followed): its path from root with forward slashes
// ("" for root itself), or none when it is not under it.
std::optional<std::string> path_under(const std::filesystem::path& p, const std::filesystem::path& root);

struct ImportReport {
    std::string folder;                  // where they were copied (as assets name folders)
    std::vector<std::string> copied;     // paths under the working folder, as assets name them
    std::vector<std::string> already;    // dropped files already under the working folder (not copied)
    std::vector<std::string> failed;     // "file: why"
    bool stopped = false;                // a limit was met
};

// Copies `files` (absolute; files or folders) into `folder` (relative to `root`, which exists).
ImportReport import_files(const std::vector<std::filesystem::path>& files, const std::filesystem::path& root,
                          const std::string& folder, ImportLimits limits = {}, const std::atomic<bool>* stop = nullptr,
                          std::atomic<usize>* progress = nullptr);

class AssetImporter {
public:
    AssetImporter();
    ~AssetImporter();
    AssetImporter(const AssetImporter&) = delete;
    AssetImporter& operator=(const AssetImporter&) = delete;

    // Queues a copy (on the worker, in order).
    void import(std::vector<std::filesystem::path> files, std::filesystem::path root, std::string folder);
    bool busy() const { return m_running.load() > 0; }
    // Files the copy now running has copied (for the panel's "Copying..." line).
    usize copied_so_far() const { return m_progress.load(); }
    // Blocks until every copy queued so far is done (scripts and tests).
    void finish();
    // Main thread, once a frame: a finished copy's report, oldest first.
    std::optional<ImportReport> poll();

private:
    std::mutex m_mutex;
    std::vector<ImportReport> m_done;
    std::atomic<i64> m_running{0};
    std::atomic<usize> m_progress{0};
    std::atomic<bool> m_stop{false};
    WaitGroup m_group;
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first
};

} // namespace giant::editor
