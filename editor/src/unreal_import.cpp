#include "unreal_import.h"

#include "giant/ai/json.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/platform/process.h"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <utility>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace giant::editor {
namespace {

namespace fs = std::filesystem;
using ai::Json;

constexpr std::string_view k_export_record = "export.json";
constexpr std::string_view k_project_mark = "unreal_project.txt"; // in an export's folder: the project it is of

int own_process_id() {
#if defined(_WIN32)
    return _getpid();
#else
    return static_cast<int>(getpid());
#endif
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return s;
}

// A settings file's text as UTF-8: Unreal writes UTF-16 once a path in it has letters outside ASCII.
std::string ini_text(const std::string& bytes) {
    const auto at = [&](usize i) { return static_cast<u32>(static_cast<u8>(bytes[i])); };
    if (bytes.size() < 2 || at(0) != 0xff || at(1) != 0xfe) return bytes;
    std::u16string wide;
    for (usize i = 2; i + 1 < bytes.size(); i += 2) wide.push_back(static_cast<char16_t>(at(i) | at(i + 1) << 8));
    try {
        return path_to_utf8(fs::path(wide));
    } catch (const std::exception&) {
        return {}; // (half a letter: not a file Unreal wrote)
    }
}

std::string string_of(const Json& j, const char* key) {
    const auto it = j.is_object() ? j.find(key) : j.end();
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

Json json_file(const fs::path& path, usize most) {
    const std::optional<std::string> text = read_text_file(path, most);
    if (!text) return {};
    return Json::parse(*text, nullptr, false);
}

// The parts a tree's file places ("part <n> <file> ..."): not things to place by themselves.
void add_parts(const fs::path& assembly, std::set<std::string>& parts) {
    const std::optional<std::string> text = read_text_file(assembly, 512u << 20);
    if (!text) return;
    std::istringstream lines(*text);
    for (std::string line; std::getline(lines, line);) {
        if (!line.starts_with("part ")) continue;
        std::istringstream words(line);
        std::string word, number, file;
        if (words >> word >> number >> file) parts.insert(std::move(file));
    }
}

// The pythons to try, in order: the ones on the PATH, then each installed Unreal's own.
std::vector<fs::path> pythons() {
    std::vector<fs::path> out;
    for (const char* name : {"python3", "python", "py"}) {
        if (fs::path p = platform::find_on_path(name); !p.empty()) out.push_back(std::move(p));
    }
    const fs::path data = environment_path("PROGRAMDATA");
    if (data.empty()) return out;
    const Json installed = json_file(data / "Epic" / "UnrealEngineLauncher" / "LauncherInstalled.dat", 16u << 20);
    const auto list = installed.is_object() ? installed.find("InstallationList") : installed.end();
    if (list == installed.end() || !list->is_array()) return out;
    for (const Json& item : *list) {
        if (!string_of(item, "AppName").starts_with("UE_")) continue;
        fs::path p = path_from_utf8(string_of(item, "InstallLocation")) / "Engine" / "Binaries" / "ThirdParty" / "Python3" / "Win64" / "python.exe";
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) out.push_back(std::move(p));
    }
    return out;
}

// The first that runs (Windows keeps a python.exe that only opens its shop).
fs::path working_python(const std::atomic<bool>* stop) {
    const std::vector<std::string> args{"-I", "-c", "import sys; sys.exit(0 if sys.version_info >= (3, 6) else 1)"};
    for (const fs::path& p : pythons()) {
        const platform::ProcessResult r = platform::run_process(p, args, {}, stop);
        if (r.started && !r.stopped && r.exit_code == 0) return p;
        if (stop->load()) return {};
    }
    return {};
}

std::string last_line(const fs::path& log) {
    const std::string text = read_text_file(log, 64u << 20).value_or("");
    usize end = text.size();
    while (end > 0) {
        const usize start = text.rfind('\n', end - 1);
        const usize from = start == std::string::npos ? 0 : start + 1;
        std::string line = text.substr(from, end - from);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) return line;
        if (start == std::string::npos) break;
        end = start;
    }
    return {};
}

} // namespace

std::vector<std::string> unreal_projects_in(std::string_view ini) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    usize at = 0;
    while (at < ini.size()) {
        const usize end = std::min(ini.find('\n', at), ini.size());
        std::string_view line = ini.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.front() == '+') line.remove_prefix(1);
        if (!line.starts_with("RecentlyOpenedProjectFiles=")) continue;
        line.remove_prefix(line.find('=') + 1);
        // Unreal 5: (ProjectName="D:/P/P.uproject",LastOpenTime=...); 4: the path by itself.
        const usize stop = line.rfind(".uproject");
        if (stop == std::string_view::npos) continue;
        const usize quote = line.rfind('"', stop);
        const usize from = quote == std::string_view::npos ? 0 : quote + 1;
        std::string path(line.substr(from, stop + 9 - from));
        std::replace(path.begin(), path.end(), '\\', '/');
        if (seen.insert(lower(path)).second) out.push_back(std::move(path));
    }
    return out;
}

std::vector<std::string> recent_unreal_projects() {
    std::vector<std::string> out;
    const fs::path local = environment_path("LOCALAPPDATA");
    if (local.empty()) return out;
    std::error_code ec;
    // Each engine version's settings, the one written last first.
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    for (fs::directory_iterator it(local / "UnrealEngine", ec), end; !ec && it != end; it.increment(ec)) {
        for (const char* platform : {"WindowsEditor", "Windows"}) {
            fs::path file = it->path() / "Saved" / "Config" / platform / "EditorSettings.ini";
            std::error_code none;
            const fs::file_time_type time = fs::last_write_time(file, none);
            if (!none) files.emplace_back(time, std::move(file));
        }
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::set<std::string> seen;
    for (const auto& [time, file] : files) {
        for (std::string& project : unreal_projects_in(ini_text(read_text_file(file, 16u << 20).value_or("")))) {
            std::error_code none;
            if (fs::is_regular_file(path_from_utf8(project), none) && seen.insert(lower(project)).second) out.push_back(std::move(project));
        }
    }
    return out;
}

UnrealContent read_unreal_content(const std::string& project, const std::atomic<bool>* stop) {
    UnrealContent out;
    out.project = project;
    const fs::path file = path_from_utf8(project);
    std::error_code ec;
    if (lower(path_to_utf8(file.extension())) != ".uproject" || !fs::is_regular_file(file, ec)) {
        out.error = "no .uproject file there";
        return out;
    }
    const fs::path content = file.parent_path() / "Content";
    if (!fs::is_directory(content, ec)) {
        out.error = "the project has no Content folder";
        return out;
    }
    std::map<std::string, u32> counts; // by "/Game/A/B/"
    usize files = 0;
    // (Links are not followed: no going round in circles.)
    fs::recursive_directory_iterator it(content, fs::directory_options::skip_permission_denied, ec);
    std::vector<std::string> above; // the names of the folders it is in, below Content
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        if (stop != nullptr && stop->load()) break;
        above.resize(std::min(above.size(), static_cast<usize>(it.depth())));
        std::error_code none;
        if (it->is_directory(none)) {
            const std::string name = path_to_utf8(it->path().filename());
            // (Unreal's own: a world's things and collections, nothing to bring.)
            if (name.starts_with("__External") || (it.depth() == 0 && name == "Collections")) {
                it.disable_recursion_pending();
                continue;
            }
            above.push_back(name);
            continue;
        }
        if (++files > k_max_unreal_files) {
            out.cut_short = true;
            break;
        }
        if (lower(path_to_utf8(it->path().extension())) != ".uasset") continue;
        std::string folder = "/Game/";
        ++counts[folder];
        for (usize i = 0; i < above.size() && i < k_unreal_depth; ++i) {
            folder += above[i] + "/";
            ++counts[folder];
        }
    }
    if (ec) out.error = "its Content folder could not be read to the end: " + ec.message();
    // ("/" sorts after a space or a dash: by the parts of the names instead, so a folder comes before what is in it.)
    std::vector<std::pair<std::vector<std::string>, UnrealFolder>> rows;
    for (const auto& [path, assets] : counts) {
        std::vector<std::string> parts;
        std::istringstream names(path.substr(6));
        for (std::string part; std::getline(names, part, '/');) parts.push_back(lower(part));
        const u32 depth = static_cast<u32>(parts.size());
        rows.push_back({std::move(parts), UnrealFolder{path, assets, depth}});
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (rows.size() > k_max_unreal_folders) {
        rows.resize(k_max_unreal_folders);
        out.cut_short = true;
    }
    for (auto& [parts, folder] : rows) out.folders.push_back(std::move(folder));
    return out;
}

UnrealReport read_unreal_export(const fs::path& path, const std::string& folder) {
    UnrealReport out;
    out.folder = folder;
    const Json record = json_file(path / path_from_utf8(std::string(k_export_record)), 512u << 20);
    if (!record.is_object()) {
        out.error = "the export left no list of what it wrote";
        return out;
    }
    const auto list = [&](const char* key) {
        const auto it = record.find(key);
        return it != record.end() && it->is_array() ? *it : Json::array();
    };
    std::vector<std::string> files;
    std::set<std::string> parts;
    for (const Json& mesh : list("meshes")) {
        const auto ok = mesh.is_object() ? mesh.find("ok") : mesh.end();
        if (ok == mesh.end() || !ok->is_boolean() || !ok->get<bool>()) continue;
        const auto tree = mesh.find("assembly");
        std::string file = tree != mesh.end() ? string_of(*tree, "file") : std::string();
        if (!file.empty()) {
            add_parts(path / path_from_utf8(file), parts);
            parts.insert(string_of(mesh, "file")); // (its wood)
        } else {
            file = string_of(mesh, "file");
        }
        if (!file.empty()) files.push_back(std::move(file));
    }
    const std::string before = folder.empty() ? std::string() : folder + "/";
    for (const std::string& file : files) {
        if (!parts.contains(file)) out.files.push_back(before + file);
    }
    for (const Json& t : list("textures")) {
        const auto ok = t.is_object() ? t.find("ok") : t.end();
        if (ok != t.end() && ok->is_boolean() && ok->get<bool>()) ++out.textures;
    }
    for (const Json& e : list("errors")) {
        if (e.is_string()) out.problems.push_back(e.get<std::string>());
    }
    const auto done = record.find("done");
    if (done == record.end() || !done->is_boolean() || !done->get<bool>()) {
        out.problems.push_back("Unreal ended before it was done: some of it is missing (import it again)");
    }
    return out;
}

std::string unreal_export_of(const fs::path& path) {
    std::string project = read_text_file(path / path_from_utf8(std::string(k_project_mark)), 4096).value_or("");
    while (!project.empty() && (project.back() == '\n' || project.back() == '\r')) project.pop_back();
    return project;
}

bool same_unreal_project(const std::string& a, const std::string& b) {
    const auto plain = [](std::string s) {
        std::replace(s.begin(), s.end(), '\\', '/');
        return lower(std::move(s));
    };
    return plain(a) == plain(b);
}

UnrealImport::UnrealImport(fs::path script) : m_script(std::move(script)), m_jobs(std::make_unique<JobSystem>(2, JobSystem::Pace::deferred)) {}

UnrealImport::~UnrealImport() {
    m_leaving.store(true);
    m_stop.store(true);
    m_jobs->wait(m_group);
}

std::string UnrealImport::start(const std::string& project, const std::vector<std::string>& paths, const fs::path& root,
                                const std::string& folder, const std::string& engine) {
    if (m_running.load()) return "an import from Unreal is running already (stop it, or wait for it)";
    std::error_code ec;
    if (!fs::is_regular_file(m_script, ec)) return "the exporter is not beside the editor (unreal/giant_export.py): " + path_to_utf8(m_script);
    if (lower(path_to_utf8(path_from_utf8(project).extension())) != ".uproject" || !fs::is_regular_file(path_from_utf8(project), ec)) {
        return "'" + project + "' is not a .uproject file on this computer";
    }
    if (paths.empty()) return "nothing picked to bring";
    for (const std::string& p : paths) {
        if (!p.starts_with('/') || p.find(';') != std::string::npos) return "'" + p + "' is not a content path (such as /Game/Pack/Meshes/)";
    }
    {
        const std::lock_guard lock(m_mutex);
        m_done.reset(); // (a report nobody took)
        m_started = std::chrono::steady_clock::now();
    }
    m_stop.store(false);
    m_written.store(0);
    m_counts.store(0);
    m_running.store(true);
    m_jobs->submit(m_group, [this, project, paths, root, folder, engine] {
        UnrealReport report;
        try {
            report = work(project, paths, root, folder, engine);
        } catch (const std::exception& e) {
            report.error = e.what();
        }
        report.folder = folder;
        {
            const std::lock_guard lock(m_mutex);
            m_done = std::move(report);
        }
        m_running.store(false);
    });
    return {};
}

UnrealReport UnrealImport::work(const std::string& project, const std::vector<std::string>& paths, const fs::path& root,
                                const std::string& folder, const std::string& engine) {
    UnrealReport report;
    const fs::path out = root / path_from_utf8(folder);
    const fs::path own = root / "giant_cache" / "unreal_import";
    const fs::path stop_file = own / "stop";
    const fs::path log = own / "log.txt";
    fs::create_directories(out);
    fs::create_directories(own);
    fs::remove(stop_file);
    (void)write_text_file(out / path_from_utf8(std::string(k_project_mark)), project + "\n");
    const fs::path python = working_python(&m_stop);
    if (m_stop.load()) {
        report.stopped = true;
        return report;
    }
    if (python.empty()) {
        report.error = "Python is needed for this and was not found: install it from python.org (tick \"Add python.exe to PATH\"), then start the editor again";
        return report;
    }
    std::vector<std::string> args{"-I", "-B", "-X", "utf8", path_to_utf8(m_script), project};
    args.insert(args.end(), paths.begin(), paths.end());
    // (A day: a big pack takes long, and it can be stopped.)
    for (const std::string& a : {std::string("--out"), path_to_utf8(out), std::string("--stop-file"), path_to_utf8(stop_file), std::string("--owner"), std::to_string(own_process_id()), std::string("--timeout"), std::string("86400")}) args.push_back(a);
    if (!engine.empty()) args.insert(args.end(), {"--engine", engine});

    // What lies there already, so only what this export writes is counted: not the mark above, nor files of an import
    // a moment ago. (By name and time, not by the clock: a file system's times are coarse and a file written again counts.)
    std::unordered_map<fs::path::string_type, fs::file_time_type> before; // (names as the file system gives them)
    {
        std::error_code ec;
        for (fs::directory_iterator it(out, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code none;
            const fs::file_time_type time = it->last_write_time(none);
            if (!none) before.emplace(it->path().filename().native(), time);
        }
    }
    platform::Process process;
    if (std::string error = process.start(python, args, log); !error.empty()) {
        report.error = "Python could not be started: " + error;
        return report;
    }
    // Beside it: the files counted as they come, and a stop passed on.
    std::atomic<bool> ended{false};
    std::thread beside([&] {
        using clock = std::chrono::steady_clock;
        clock::time_point count_at = clock::now(), kill_at = clock::time_point::max();
        while (!ended.load()) {
            if (m_stop.load()) {
                if (kill_at == clock::time_point::max()) kill_at = clock::now() + std::chrono::seconds(15);
                std::error_code none;
                if (!fs::exists(stop_file, none)) (void)write_text_file(stop_file, "stop\n"); // (again until it is there)
            }
            if (clock::now() >= kill_at) process.kill(); // (it did not listen)
            if (clock::now() >= count_at) {
                u32 n = 0;
                std::error_code ec;
                for (fs::directory_iterator it(out, ec), end; !ec && it != end && !ended.load(); it.increment(ec)) {
                    std::error_code none;
                    const fs::file_time_type time = it->last_write_time(none);
                    if (none || it->path().filename() == k_export_record) continue;
                    const auto was = before.find(it->path().filename().native());
                    if (was == before.end() || was->second != time) ++n;
                }
                m_written.store(n);
                m_counts.fetch_add(1);
                count_at = clock::now() + std::chrono::seconds(2);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });
    const platform::ProcessResult result = process.wait();
    ended.store(true);
    beside.join();
    std::error_code ec;
    fs::remove(stop_file, ec);
    if (m_stop.load() && result.exit_code != 0) { // (0: it was done already)
        report.stopped = true;
        return report;
    }
    if (result.exit_code != 0) {
        const std::string said = last_line(log);
        report.error = (said.empty() ? "the export failed" : said) + " (all it said: giant_cache/unreal_import/log.txt)";
        return report;
    }
    return read_unreal_export(out, folder);
}

void UnrealImport::stop() { m_stop.store(true); }

double UnrealImport::seconds() const {
    const std::lock_guard lock(m_mutex);
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_started).count();
}

void UnrealImport::finish() { m_jobs->wait(m_group); }

std::optional<UnrealReport> UnrealImport::poll() {
    const std::lock_guard lock(m_mutex);
    return std::exchange(m_done, std::nullopt);
}

void UnrealImport::look_at(const std::string& project) {
    u64 look = 0;
    {
        const std::lock_guard lock(m_mutex);
        if (m_looking_at && m_wanted == project) return;
        if (m_wanted != project) m_content = nullptr; // (looked at again: the old list stands until the new one is there)
        m_wanted = project;
        m_looking_at = true;
        look = ++m_look;
    }
    m_jobs->submit(m_group, [this, project, look] {
        {
            const std::lock_guard lock(m_mutex);
            if (m_look != look) return; // another was asked for since
        }
        UnrealContent found;
        try {
            found = read_unreal_content(project, &m_leaving);
        } catch (const std::exception& e) {
            found.project = project;
            found.error = e.what();
        }
        const std::lock_guard lock(m_mutex);
        if (m_look != look) return;
        m_content = std::make_shared<const UnrealContent>(std::move(found));
        m_looking_at = false;
    });
}

std::shared_ptr<const UnrealContent> UnrealImport::content() const {
    const std::lock_guard lock(m_mutex);
    return m_content;
}

void UnrealImport::look_for_projects() {
    {
        const std::lock_guard lock(m_mutex);
        if (m_finding) return;
        m_finding = true;
    }
    m_jobs->submit(m_group, [this] {
        std::vector<std::string> found;
        try {
            found = recent_unreal_projects();
        } catch (const std::exception& e) {
            log_warning("editor", std::string("Unreal projects: ") + e.what());
        }
        const std::lock_guard lock(m_mutex);
        m_projects = std::move(found);
        m_finding = false;
    });
}

std::optional<std::vector<std::string>> UnrealImport::projects() const {
    const std::lock_guard lock(m_mutex);
    return m_projects;
}

} // namespace giant::editor
