#include "asset_index.h"

#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>

namespace giant::editor {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string_view extension_of(std::string_view name) {
    const usize dot = name.rfind('.');
    return dot == std::string_view::npos || dot == 0 ? std::string_view{} : name.substr(dot);
}

bool starts_with_folder(std::string_view path, std::string_view folder) {
    if (folder.empty()) return true;
    return path.size() > folder.size() && path.substr(0, folder.size()) == folder && path[folder.size()] == '/';
}

} // namespace

bool AssetTypes::add(AssetType type) {
    if (type.name.empty() || find(type.name) != nullptr) return false;
    for (std::string& e : type.extensions) {
        e = lower(e);
        if (e.empty() || e[0] != '.') return false;
        for (const AssetType& t : m_types) {
            if (std::find(t.extensions.begin(), t.extensions.end(), e) != t.extensions.end()) return false;
        }
    }
    m_types.push_back(std::move(type));
    return true;
}

const AssetType* AssetTypes::find(std::string_view name) const {
    for (const AssetType& t : m_types) {
        if (t.name == name) return &t;
    }
    return nullptr;
}

std::optional<u32> AssetTypes::for_file(std::string_view file_name) const {
    const std::string ext = lower(extension_of(file_name));
    if (ext.empty()) return std::nullopt;
    for (usize i = 0; i < m_types.size(); ++i) {
        const auto& e = m_types[i].extensions;
        if (std::find(e.begin(), e.end(), ext) != e.end()) return static_cast<u32>(i);
    }
    return std::nullopt;
}

AssetTypes default_asset_types() {
    AssetTypes types;
    // (Colours: ImGui's ABGR, 0xAABBGGRR.)
    types.add({"model", "Model", "3D", {".glb", ".gltf", ".fbx"}, 0xffd08a3c, AssetAction::place,
               "A 3D model (glTF or FBX): double-click to place it ahead of the camera."});
    types.add({"texture", "Texture", "IMG", {".png", ".jpg", ".jpeg", ".tga", ".bmp"}, 0xff4fae5b, AssetAction::none,
               "An image a material can use as a map."});
    types.add({"sound", "Sound", "SND", {".wav"}, 0xff3cb8e0, AssetAction::none, "A sound (WAV)."});
    types.add({"script", "Script", "C#", {".cs"}, 0xffb05fa8, AssetAction::none, "A C# script."});
    types.add({"world", "World", "WLD", {}, 0xff3c6ee0, AssetAction::open,
               "A world (a folder holding world.json): double-click to open it."});
    types.add({"data", "Data", "{}", {".json"}, 0xff8c8c8c, AssetAction::none, "A text data file (JSON)."});
    return types;
}

bool skipped_folder(std::string_view name) {
    if (name.empty() || name[0] == '.') return true; // .git, .vs, .cache
    const std::string n = lower(name);
    static constexpr std::string_view k_skipped[] = {"build", "out", "giant_cache", "saves", "node_modules",
                                                      "bin", "obj", "_deps", "cmakefiles", "__pycache__"};
    return std::find(std::begin(k_skipped), std::end(k_skipped), n) != std::end(k_skipped) ||
           n.rfind("build-", 0) == 0 || n.rfind("cmake-build", 0) == 0;
}

AssetIndex scan_assets(const std::filesystem::path& root, const AssetTypes& types, const std::atomic<bool>* stop) {
    namespace fs = std::filesystem;
    const auto started = std::chrono::steady_clock::now();
    AssetIndex index;
    index.root = root;
    index.types = types.all();
    index.folders.push_back({"", "", 0, {}, 0});
    const std::optional<u32> world_type = [&]() -> std::optional<u32> {
        for (usize i = 0; i < index.types.size(); ++i) {
            if (index.types[i].name == "world") return static_cast<u32>(i);
        }
        return std::nullopt;
    }();

    // Folder by folder, breadth first: each folder's sub-folders after it.
    std::vector<u32> pending{0};
    for (usize next = 0; next < pending.size(); ++next) {
        if (stop != nullptr && stop->load(std::memory_order_relaxed)) break;
        const u32 folder = pending[next];
        const std::string folder_path = index.folders[folder].path;
        std::error_code error;
        fs::directory_iterator it(folder_path.empty() ? root : root / fs::path(folder_path), fs::directory_options::skip_permission_denied, error);
        if (error) continue;
        std::vector<std::pair<std::string, bool>> found; // name, is a folder
        for (; it != fs::directory_iterator{}; it.increment(error)) {
            if (error) break;
            const fs::directory_entry& e = *it;
            std::error_code type_error;
            const bool is_folder = e.is_directory(type_error) && !e.is_symlink(type_error);
            if (!is_folder && !e.is_regular_file(type_error)) continue;
            found.emplace_back(e.path().filename().generic_string(), is_folder);
        }
        std::sort(found.begin(), found.end());
        for (const auto& [name, is_folder] : found) {
            const std::string path = folder_path.empty() ? name : folder_path + "/" + name;
            if (is_folder) {
                if (skipped_folder(name)) continue;
                std::error_code world_error;
                if (world_type && fs::is_regular_file(root / fs::path(path) / "world.json", world_error)) {
                    // A world is one asset, not a folder to look in.
                    index.entries.push_back({path, name, lower(path), folder, *world_type, 0, 0});
                    continue;
                }
                const u32 id = static_cast<u32>(index.folders.size());
                index.folders.push_back({path, name, folder, {}, 0});
                index.folders[folder].folders.push_back(id);
                pending.push_back(id);
                continue;
            }
            const std::optional<u32> type = types.for_file(name);
            if (!type) continue;
            if (index.entries.size() >= k_max_assets) {
                index.truncated = true;
                break;
            }
            std::error_code size_error;
            const fs::path full = root / fs::path(path);
            const uintmax_t bytes = fs::file_size(full, size_error);
            const fs::file_time_type when = fs::last_write_time(full, size_error);
            const i64 seconds = size_error ? 0 : std::chrono::duration_cast<std::chrono::seconds>(when.time_since_epoch()).count();
            index.entries.push_back({path, name, lower(path), folder, *type, size_error ? 0 : static_cast<u64>(bytes), seconds});
        }
        if (index.truncated) break;
    }
    // Entries by folder (breadth-first order), then name; counts up the tree.
    std::stable_sort(index.entries.begin(), index.entries.end(),
                     [](const AssetEntry& a, const AssetEntry& b) { return a.folder < b.folder; });
    for (const AssetEntry& e : index.entries) ++index.folders[e.folder].assets;
    for (usize f = index.folders.size(); f-- > 1;) index.folders[index.folders[f].parent].assets += index.folders[f].assets;
    index.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return index;
}

std::optional<u32> AssetIndex::find_folder(std::string_view path) const {
    while (!path.empty() && path.back() == '/') path.remove_suffix(1);
    for (usize i = 0; i < folders.size(); ++i) {
        if (folders[i].path == path) return static_cast<u32>(i);
    }
    return std::nullopt;
}

bool AssetIndex::same_files(const AssetIndex& other) const {
    if (root != other.root || entries.size() != other.entries.size() || folders.size() != other.folders.size() ||
        truncated != other.truncated) {
        return false;
    }
    for (usize i = 0; i < entries.size(); ++i) {
        const AssetEntry& a = entries[i];
        const AssetEntry& b = other.entries[i];
        if (a.path != b.path || a.bytes != b.bytes || a.modified != b.modified || a.type != b.type) return false;
    }
    for (usize i = 0; i < folders.size(); ++i) {
        if (folders[i].path != other.folders[i].path) return false;
    }
    return true;
}

std::vector<u32> AssetIndex::query(const AssetQuery& q) const {
    std::vector<std::string> words;
    {
        const std::string s = lower(q.search);
        usize at = 0;
        while (at < s.size()) {
            const usize end = std::min(s.find(' ', at), s.size());
            if (end > at) words.push_back(s.substr(at, end - at));
            at = end + 1;
        }
    }
    std::optional<u32> type;
    if (!q.type.empty()) {
        for (usize i = 0; i < types.size(); ++i) {
            if (types[i].name == q.type) type = static_cast<u32>(i);
        }
        if (!type) return {};
    }
    std::string folder = q.folder;
    while (!folder.empty() && folder.back() == '/') folder.pop_back();
    const std::optional<u32> folder_id = find_folder(folder);
    if (!folder_id) return {};
    std::vector<u32> out;
    for (usize i = 0; i < entries.size(); ++i) {
        const AssetEntry& e = entries[i];
        if (type && e.type != *type) continue;
        if (q.below ? !starts_with_folder(e.path, folder) : e.folder != *folder_id) continue;
        bool all = true;
        for (const std::string& w : words) all = all && e.key.find(w) != std::string::npos;
        if (!all) continue;
        out.push_back(static_cast<u32>(i));
    }
    return out;
}

AssetScanner::AssetScanner(AssetTypes types)
    : m_types(std::move(types)), m_index(std::make_shared<const AssetIndex>()), m_jobs(std::make_unique<JobSystem>(1)) {}

AssetScanner::~AssetScanner() {
    m_stop.store(true);
    m_jobs->wait(m_group);
}

void AssetScanner::rescan(const std::filesystem::path& root) {
    m_queued.fetch_add(1);
    m_jobs->submit(m_group, [this, root] {
        // (One worker: scans run in order. A later one queued makes this one moot.)
        if (m_queued.load() == 1 && !m_stop.load()) {
            auto done = std::make_shared<const AssetIndex>(scan_assets(root, m_types, &m_stop));
            if (m_last == nullptr || !done->same_files(*m_last)) { // (nothing new: the browser keeps its list)
                m_last = done;
                const std::lock_guard lock(m_mutex);
                m_done = std::move(done);
            }
        }
        m_queued.fetch_sub(1);
    });
}

bool AssetScanner::poll() {
    std::shared_ptr<const AssetIndex> done;
    {
        const std::lock_guard lock(m_mutex);
        done = std::move(m_done);
        m_done.reset();
    }
    if (done == nullptr) return false;
    // The old list is freed on the worker: 200,000 paths take a while to free.
    std::shared_ptr<const AssetIndex> old = std::exchange(m_index, std::move(done));
    m_jobs->submit(m_group, [old = std::move(old)]() mutable { old.reset(); });
    ++m_version;
    return true;
}

void AssetScanner::finish() { m_jobs->wait(m_group); }

} // namespace giant::editor
