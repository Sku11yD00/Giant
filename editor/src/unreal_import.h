// Bringing assets out of an Unreal project on this computer into the working folder, ready to place (File > Import from
// Unreal project, import_unreal): tools/unreal/giant_export.py runs the project's own Unreal Engine without a window, which
// writes the meshes (.glb), trees (.assembly) and textures (.png) picked. The project is only read.
//
// All of it on workers: the looks at the project's folders, and the export, which takes minutes. The export is another
// program (Python, then Unreal) the editor goes on beside; stopping it is asked by a file the script looks for, since
// killing the script would leave Unreal running.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/types.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// The .uproject files an EditorSettings.ini lists as opened lately, in its order, each once.
std::vector<std::string> unreal_projects_in(std::string_view ini);
// Those of every engine version used on this computer that are still there (reads a few small files; none elsewhere
// than on Windows).
std::vector<std::string> recent_unreal_projects();

// A folder of a project's Content with assets in it or under it.
struct UnrealFolder {
    std::string path; // as Unreal names it: "/Game/Pack/Meshes/"
    u32 assets = 0;   // .uasset files in it and under it
    u32 depth = 0;    // 0: Content itself ("/Game/"), 1: right under it
    bool operator==(const UnrealFolder&) const = default;
};
struct UnrealContent {
    std::string project; // the .uproject
    std::vector<UnrealFolder> folders; // each before those in it, by name
    bool cut_short = false;            // more than k_max_unreal_folders, or files past k_max_unreal_files
    std::string error;
};
inline constexpr usize k_max_unreal_folders = 20'000;
inline constexpr usize k_max_unreal_files = 1'000'000;
inline constexpr u32 k_unreal_depth = 4; // levels listed (their counts hold everything under them)
UnrealContent read_unreal_content(const std::string& project, const std::atomic<bool>* stop = nullptr);

// What an export left behind (export.json in its folder), or what went wrong.
struct UnrealReport {
    std::string folder;               // where, as assets name folders
    std::vector<std::string> files;   // what can be placed: a tree's .assembly, a mesh's .glb (not a tree's parts)
    u32 textures = 0;
    std::vector<std::string> problems; // what could not be brought along, by Unreal
    std::string error;                // nothing was exported: why ("" otherwise)
    bool stopped = false;
};
// Reads an export's folder (`path`, named `folder` as assets do).
UnrealReport read_unreal_export(const std::filesystem::path& path, const std::string& folder);
// The project a folder's export is of ("": none was made there), and whether two paths name one project. Two projects
// never share a folder: the exporter names files by their content path, so one's would replace the other's.
std::string unreal_export_of(const std::filesystem::path& path);
bool same_unreal_project(const std::string& a, const std::string& b);

class UnrealImport {
public:
    // `script`: giant_export.py (beside the editor in unreal/, or in the source tree).
    explicit UnrealImport(std::filesystem::path script);
    ~UnrealImport();
    UnrealImport(const UnrealImport&) = delete;
    UnrealImport& operator=(const UnrealImport&) = delete;

    // Starts bringing `paths` (content paths; a folder ends in "/") of `project` into `folder` under `root`. Why it
    // cannot, or "" (one at a time).
    std::string start(const std::string& project, const std::vector<std::string>& paths, const std::filesystem::path& root,
                      const std::string& folder, const std::string& engine = {});
    void stop(); // the one running, Unreal with it (it says `stopped`)
    bool running() const { return m_running.load(); }
    bool stopping() const { return m_running.load() && m_stop.load(); } // told to, and not ended yet
    double seconds() const; // since it started
    u32 files_written() const { return m_written.load(); } // so far: the files in its folder that are new or changed since its start
    u32 counts() const { return m_counts.load(); } // how often they were counted since its start (a test waits by it)
    void finish(); // blocks until none runs (tests, `wait`)
    // Main thread, once a frame: a finished one's report.
    std::optional<UnrealReport> poll();

    // Asks for the project's folders, anew each time (a worker looks); content() has them once there: null before, the
    // last look's while the same project is looked at again.
    void look_at(const std::string& project);
    std::shared_ptr<const UnrealContent> content() const;
    // The projects opened lately: looked for on a worker, then in projects() (nothing before the first look is done).
    void look_for_projects();
    std::optional<std::vector<std::string>> projects() const;

private:
    UnrealReport work(const std::string& project, const std::vector<std::string>& paths, const std::filesystem::path& root,
                      const std::string& folder, const std::string& engine);
    std::filesystem::path m_script;
    mutable std::mutex m_mutex;
    std::optional<UnrealReport> m_done;
    std::shared_ptr<const UnrealContent> m_content;
    std::string m_wanted; // the project last asked for
    bool m_looking_at = false;
    u64 m_look = 0; // the newest look's number: an older one's answer is dropped
    std::optional<std::vector<std::string>> m_projects;
    bool m_finding = false;
    std::atomic<bool> m_running{false}, m_stop{false}, m_leaving{false};
    std::atomic<u32> m_written{0}, m_counts{0};
    std::chrono::steady_clock::time_point m_started{};
    WaitGroup m_group;
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first
};

} // namespace giant::editor
