#include "asset_index.h"

#include "giant/core/text.h"

#include <algorithm>
#include <chrono>
#include <initializer_list>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace giant::editor {

namespace {

std::string_view extension_of(std::string_view name) {
    const usize dot = name.rfind('.');
    return dot == std::string_view::npos || dot == 0 ? std::string_view{} : name.substr(dot);
}

bool starts_with_folder(std::string_view path, std::string_view folder) {
    if (folder.empty()) return true;
    return path.size() > folder.size() && path.substr(0, folder.size()) == folder && path[folder.size()] == '/';
}

char lower_char(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// Whether `text` holds `word` (lower case already), any case.
bool holds(std::string_view text, std::string_view word) {
    if (word.size() > text.size()) return false;
    for (usize i = 0; i + word.size() <= text.size(); ++i) {
        usize j = 0;
        while (j < word.size() && lower_char(text[i + j]) == word[j]) ++j;
        if (j == word.size()) return true;
    }
    return false;
}

// Decrements a counter however a job ends.
struct Running {
    std::atomic<i64>& count;
    explicit Running(std::atomic<i64>& c) : count(c) {}
    ~Running() { count.fetch_sub(1); }
    Running(const Running&) = delete;
    Running& operator=(const Running&) = delete;
};

} // namespace

bool AssetTypes::add(AssetType type) {
    if (type.name.empty() || find(type.name) != nullptr) return false;
    for (std::string& e : type.extensions) {
        e = ascii_lower(e);
        if (e.size() < 2 || e[0] != '.') return false;
        for (const AssetType& t : m_types) {
            if (std::find(t.extensions.begin(), t.extensions.end(), e) != t.extensions.end()) return false;
        }
    }
    m_types.push_back(std::move(type));
    return true;
}

bool AssetAction::for_kind(std::string_view kind) const {
    return kinds.empty() || std::find(kinds.begin(), kinds.end(), kind) != kinds.end();
}

ai::Json action_args(const AssetAction& action, const std::string& path) {
    ai::Json out = action.args;
    const auto fill = [&path](auto& self, ai::Json& j) -> void {
        if (j.is_string()) {
            if (j.get<std::string>() == "{path}") j = path;
        } else if (j.is_structured()) {
            for (ai::Json& child : j) self(self, child);
        }
    };
    fill(fill, out);
    return out;
}

bool AssetTypes::add_action(AssetAction action) {
    if (action.label.empty() || action.command.empty() || !action.args.is_object()) return false;
    for (const AssetAction& a : m_actions) {
        if (a.label == action.label) return false;
    }
    m_actions.push_back(std::move(action));
    return true;
}

const AssetType* AssetTypes::find(std::string_view name) const {
    for (const AssetType& t : m_types) {
        if (t.name == name) return &t;
    }
    return nullptr;
}

std::optional<u32> AssetTypes::for_file(std::string_view file_name) const {
    const std::string ext = ascii_lower(extension_of(file_name));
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
    AssetType model{"model", "Model", "3D", {".glb", ".gltf", ".fbx"}, 0xffd08a3c,
                    "A 3D model (glTF or FBX): double-click to place it ahead of the camera.", "", "place_asset",
                    "Place ahead of the camera", nullptr, nullptr, false};
    model.args = [](const std::string& path, const DVec3& ahead) {
        return ai::Json{{"path", path}, {"position", ai::Json::array({ahead.x, ahead.y, ahead.z})}};
    };
    // Dropped: standing where the pointer meets the ground or a thing (its lowest point there).
    model.drop = [](const std::string& path, const AssetDrop& drop) {
        AssetUse use{"place_asset",
                     ai::Json{{"path", path}, {"position", ai::Json::array({drop.point.x, drop.point.y, drop.point.z})},
                              {"stand", true}},
                     drop.entity != 0 ? "Place on " + drop.entity_name : "Place here"};
        if (drop.in_air) {
            use.args.erase("stand");
            use.label = "Place in the air ahead (nothing under the pointer)";
            use.caution = true;
        }
        return use;
    };
    model.lands_on_grid = true;
    // A tree or plant in parts (an Unreal Nanite assembly exported): placed whole, as models are.
    AssetType assembly = model;
    assembly.name = "assembly";
    assembly.label = "Tree or plant";
    assembly.badge = "TREE";
    assembly.extensions = {".assembly"};
    assembly.color = 0xff4a9a3c;
    assembly.about = "A tree or plant made of parts (exported from Unreal): double-click to place it ahead of the camera.";
    types.add(std::move(model));
    types.add(std::move(assembly));
    AssetType texture{"texture", "Texture", "IMG", {".png", ".jpg", ".jpeg", ".tga", ".bmp", ".webp", ".dds"}, 0xff4fae5b,
                      "An image a material can use as a map: drag it onto a thing to paint it.", "", "", "", nullptr, nullptr, false};
    // Dropped on a thing: its map of the kind the file's name says (a colour map shows as painted).
    texture.drop = [](const std::string& path, const AssetDrop& drop) {
        if (drop.entity == 0) return AssetUse{"", {}, "Drop it onto a thing to paint it"};
        if (!drop.unpaintable.empty()) return AssetUse{"", {}, drop.unpaintable};
        const TextureMap guess = texture_map_for(std::string_view(path).substr(path.find_last_of('/') + 1));
        if (guess.map.empty()) {
            return AssetUse{"", {}, "Not a map a material takes (height, specular and gloss images are not)"};
        }
        const std::string map(guess.map);
        ai::Json args{{"id", drop.entity}, {"maps", {{map, path}}}};
        std::string what = map == "base_color" ? "colour" : map == "roughness_metal" ? "packed roughness-metal" : map == "emissive" ? "glow" : map;
        // The plain value the map multiplies, made 1 so it shows as painted.
        if (map == "base_color") args["base_color"] = ai::Json::array({1.0, 1.0, 1.0});
        if (map == "roughness" || map == "roughness_metal") args["roughness"] = 1.0;
        if (map == "metallic" || map == "roughness_metal") args["metallic"] = 1.0;
        if (map == "emissive" && !drop.glows) args["emissive"] = ai::Json::array({1.0, 1.0, 1.0}); // (one that glows keeps its brightness)
        if (map == "normal") args["maps"]["normal_green_down"] = guess.green_down; // (never kept from the last one)
        // A separate roughness or metal map is read only without a packed one: it takes that one's place.
        if ((map == "roughness" || map == "metallic") && drop.packed_map) {
            args["maps"]["roughness_metal"] = "";
            what += ", in place of its packed one";
        }
        std::string label = "Paint onto " + drop.entity_name + " (" + what + " map";
        label += drop.in_parts ? ", its main part)" : ")";
        return AssetUse{"set_entity", std::move(args), std::move(label)};
    };
    types.add(std::move(texture));
    types.add({"hdr", "HDR image", "HDR", {".hdr", ".exr"}, 0xff2f9fd8,
               "A high dynamic range picture (Radiance HDR or OpenEXR), as a sky's or a light's is.", "", "", "", nullptr, nullptr, false});
    types.add({"sound", "Sound", "SND", {".wav"}, 0xff3cb8e0, "A sound (WAV).", "", "", "", nullptr, nullptr, false});
    AssetType font{"font", "Font", "Aa", {".ttf", ".otf", ".ttc"}, 0xff8fb0d8, "A font: double-click to write the game's text in it (set_ui_font; by another name, a screen's titles).",
                   "", "set_ui_font", "Use for the game's text", nullptr, nullptr, false};
    font.args = [](const std::string& path, const DVec3&) { return ai::Json{{"path", path}}; };
    types.add(std::move(font));
    types.add({"script", "Script", "C#", {".cs"}, 0xffb05fa8, "A C# script.", "", "", "", nullptr, nullptr, false});
    AssetType world{"world", "World", "WLD", {}, 0xff3c6ee0, "A world (a folder holding world.json): double-click to open it.",
                    "world.json", "open_world", "Open this world", nullptr, nullptr, false};
    world.args = [](const std::string& path, const DVec3&) { return ai::Json{{"folder", path}}; };
    types.add(std::move(world));
    types.add({"data", "Data", "{}", {".json"}, 0xff8c8c8c, "A text data file (JSON).", "", "", "", nullptr, nullptr, false});
    return types;
}

std::filesystem::path asset_picture_file(const std::filesystem::path& root, const AssetEntry& entry) {
    const std::filesystem::path asset = root / path_from_utf8(entry.path);
    switch (entry.picture) {
    case AssetPicture::beside: return asset_picture_target(root, entry.path, false);
    case AssetPicture::own: return asset / path_from_utf8(std::string(k_folder_picture));
    case AssetPicture::snapshot: return asset / path_from_utf8(std::string(k_folder_snapshot));
    case AssetPicture::none: break;
    }
    return {};
}

std::filesystem::path asset_picture_target(const std::filesystem::path& root, const std::string& path, bool folder_asset) {
    if (folder_asset) return root / path_from_utf8(path) / path_from_utf8(std::string(k_folder_picture));
    return root / path_from_utf8(path + std::string(k_picture_suffix));
}

std::optional<AssetUse> asset_use(const AssetType& type, const std::string& path, const DVec3& ahead) {
    if (type.command.empty() || !type.args) return std::nullopt;
    return AssetUse{type.command, type.args(path, ahead), type.verb};
}

AssetUse asset_drop(const AssetType& type, const std::string& path, const AssetDrop& drop) {
    if (!type.drop) return {"", {}, type.label + " files are not dropped in the world"};
    return type.drop(path, drop);
}

TextureMap texture_map_for(std::string_view file_name) {
    std::string n = ascii_lower(file_name);
    if (const usize dot = n.find_last_of('.'); dot != std::string::npos) n.resize(dot);
    // The words, split at _ - . and spaces: "Rock_Wall_Nrm_4K" is rock, wall, nrm, 4k.
    std::vector<std::string> words;
    usize at = 0;
    while (at <= n.size()) {
        const usize end = std::min(n.find_first_of("_-. ", at), n.size());
        if (end > at) words.emplace_back(n.substr(at, end - at));
        at = end + 1;
    }
    // Sizes, numbers and variants say nothing of the map (_4k, _2048, _1001, _v2, _gl); DirectX does.
    bool directx = false;
    const auto noise = [&directx](const std::string& w) {
        if (w == "dx" || w == "directx") return directx = true;
        if (w == "gl" || w == "opengl" || w == "ogl") return true;
        const usize digits = static_cast<usize>(std::count_if(w.begin(), w.end(), [](char c) { return c >= '0' && c <= '9'; }));
        if (digits == w.size()) return true;                                                      // 02, 1001, 2048
        if (digits + 1 == w.size() && (w.back() == 'k' || w.front() == 'v' || w.front() == 'x')) return true; // 4k, v2, x2
        return false;
    };
    while (!words.empty() && noise(words.back())) words.pop_back();
    struct Word {
        std::string_view word;
        std::string_view map;
    };
    static constexpr Word k_words[] = {
        {"albedo", "base_color"}, {"basecolor", "base_color"}, {"basecolour", "base_color"}, {"color", "base_color"},
        {"colour", "base_color"}, {"col", "base_color"}, {"diffuse", "base_color"}, {"diff", "base_color"},
        {"d", "base_color"}, {"c", "base_color"},
        {"normal", "normal"}, {"normals", "normal"}, {"normalgl", "normal"}, {"normaldx", "normal"}, {"nrm", "normal"},
        {"nor", "normal"}, {"norm", "normal"}, {"n", "normal"},
        {"arm", "roughness_metal"}, {"orm", "roughness_metal"}, {"rma", "roughness_metal"},
        {"occlusionroughnessmetallic", "roughness_metal"}, {"metallicroughness", "roughness_metal"},
        {"roughnessmetallic", "roughness_metal"},
        {"roughness", "roughness"}, {"rgh", "roughness"}, {"r", "roughness"},
        {"metallic", "metallic"}, {"metalness", "metallic"}, {"mtl", "metallic"}, {"m", "metallic"},
        {"ao", "occlusion"}, {"occlusion", "occlusion"}, {"ambientocclusion", "occlusion"}, {"occ", "occlusion"},
        {"opacity", "opacity"}, {"alpha", "opacity"}, {"mask", "opacity"}, {"transparency", "opacity"},
        // Maps no material here takes.
        {"height", ""}, {"disp", ""}, {"displacement", ""}, {"bump", ""}, {"parallax", ""}, {"gloss", ""},
        {"glossiness", ""}, {"smoothness", ""}, {"metallicsmoothness", ""}, {"maskmap", ""}, {"specular", ""},
        {"spec", ""}, {"cavity", ""}, {"emissive", "emissive"}, {"emission", "emissive"}, {"emissivecolor", "emissive"}, {"emis", "emissive"}, {"emit", "emissive"}, {"selfillum", "emissive"}, {"translucency", ""}, {"sss", ""},
        {"curvature", ""}, {"id", ""},
    };
    // The last word decides (suffixes name maps: "metal_plate_diff" is a colour map, "metal_plate" a picture
    // of one). Its colour with its alpha in it ("wood_diffuse_alpha") is still the colour map.
    if (words.empty()) return {"base_color", false};
    const auto map_of = [](std::string_view w) -> std::optional<std::string_view> {
        for (const Word& k : k_words) {
            if (k.word == w) return k.map;
        }
        return std::nullopt;
    };
    const std::optional<std::string_view> last = map_of(words.back());
    if (!last) return {"base_color", false};
    if (*last == "opacity" && words.size() > 1 && map_of(words[words.size() - 2]) == std::optional<std::string_view>("base_color")) {
        return {"base_color", false};
    }
    return {*last, *last == "normal" && (directx || words.back() == "normaldx")};
}

bool skipped_folder(std::string_view name) {
    if (name.empty() || name[0] == '.') return true; // .git, .vs, .cache
    const std::string n = ascii_lower(name);
    static constexpr std::string_view k_skipped[] = {"build", "out", "giant_cache", "saves", "node_modules",
                                                      "bin", "obj", "_deps", "cmakefiles", "__pycache__"};
    return std::find(std::begin(k_skipped), std::end(k_skipped), n) != std::end(k_skipped) ||
           n.rfind("build-", 0) == 0 || n.rfind("cmake-build", 0) == 0;
}

AssetIndex scan_assets(const std::filesystem::path& root, const AssetTypes& types, AssetLimits limits,
                       const std::atomic<bool>* stop) {
    namespace fs = std::filesystem;
    const auto started = std::chrono::steady_clock::now();
    AssetIndex index;
    index.root = root;
    index.types = types.all();
    index.folders.push_back({"", "", 0, 0, {}, 0});
    const auto stopped = [stop] { return stop != nullptr && stop->load(std::memory_order_relaxed); };

    // Folder by folder, breadth first: each folder's sub-folders after it.
    std::vector<u32> pending{0};
    for (usize next = 0; next < pending.size() && !index.truncated; ++next) {
        if (stopped()) break;
        const u32 folder = pending[next];
        const std::string folder_path = index.folders[folder].path;
        const fs::path where = folder_path.empty() ? root : root / path_from_utf8(folder_path);
        std::error_code error;
        fs::directory_iterator it(where, fs::directory_options::skip_permission_denied, error);
        if (error) continue;
        struct Found {
            std::string name;
            bool folder = false;
            u64 bytes = 0;
            i64 modified = 0;
        };
        std::vector<Found> found;
        std::unordered_map<std::string, std::pair<i64, Found>> pictures; // assets' own pictures here, by the asset's name
        for (; it != fs::directory_iterator{}; it.increment(error)) {
            if (error || stopped()) break;
            const fs::directory_entry& e = *it;
            // Not through links or junctions: only a folder that is one itself (no loops).
            std::error_code status_error;
            const fs::file_type kind = e.symlink_status(status_error).type();
            if (status_error) continue;
            Found f;
            f.name = path_to_utf8(e.path().filename());
            if (kind == fs::file_type::directory) {
                f.folder = true;
            } else if (kind == fs::file_type::regular) {
                // (The ending as it is written, case and all: its asset's name is matched exactly too, so the
                // picture's path made from the asset's is the file's on every system.)
                const bool picture = f.name.size() > k_picture_suffix.size() && f.name.ends_with(k_picture_suffix);
                if (!picture && (!types.for_file(f.name) || f.name == "giant_assets.json")) continue; // (the browser's own notes)
                std::error_code size_error, time_error; // (the entry's own: read with the listing where the system gives them)
                const uintmax_t bytes = e.file_size(size_error);
                const fs::file_time_type when = e.last_write_time(time_error);
                f.bytes = size_error ? 0 : static_cast<u64>(bytes);
                f.modified = time_error ? 0 : std::chrono::duration_cast<std::chrono::seconds>(when.time_since_epoch()).count();
                if (picture) {
                    // Another asset's picture, not an asset itself (its time to the file clock's tick: one
                    // set again within the second is still a new picture), if that asset is here (below).
                    const i64 tick = time_error ? 1 : std::max<i64>(1, static_cast<i64>(when.time_since_epoch().count()));
                    std::string owner = f.name.substr(0, f.name.size() - k_picture_suffix.size()); // (before f is moved)
                    pictures.emplace(std::move(owner), std::pair{tick, std::move(f)});
                    continue;
                }
            } else {
                continue;
            }
            found.push_back(std::move(f));
        }
        // A picture whose asset is not here is a picture like any other (a texture someone named so).
        {
            std::unordered_set<std::string_view> files;
            for (const Found& f : found) {
                if (!f.folder) files.insert(f.name);
            }
            std::vector<Found> unclaimed;
            for (auto p = pictures.begin(); p != pictures.end();) {
                if (files.contains(p->first) || !types.for_file(p->second.second.name)) {
                    ++p;
                    continue;
                }
                unclaimed.push_back(std::move(p->second.second));
                p = pictures.erase(p);
            }
            for (Found& f : unclaimed) found.push_back(std::move(f));
        }
        std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.name < b.name; });
        for (Found& f : found) {
            std::string path = folder_path.empty() ? f.name : folder_path + "/" + f.name;
            const u32 name_at = static_cast<u32>(path.size() - f.name.size());
            if (f.folder) {
                if (skipped_folder(f.name)) continue;
                // The screenshot command's own output (editor_commands.cpp), right in the working folder.
                if (folder_path.empty() && (ascii_lower(f.name) == "screenshots" || ascii_lower(f.name) == "photos")) continue;
                // A folder holding a kind's marker file is one asset of that kind.
                std::optional<u32> marked;
                for (usize t = 0; t < index.types.size() && !marked; ++t) {
                    if (index.types[t].folder_marker.empty()) continue;
                    std::error_code marker_error;
                    if (fs::is_regular_file(where / path_from_utf8(f.name) / path_from_utf8(index.types[t].folder_marker), marker_error)) {
                        marked = static_cast<u32>(t);
                    }
                }
                if (marked) {
                    if (index.entries.size() >= limits.assets) {
                        index.truncated = true;
                        break;
                    }
                    AssetEntry entry{std::move(path), name_at, folder, *marked, 0, 0, AssetPicture::none, 0};
                    // Its own picture, else the snapshot saving it last made.
                    for (const auto& [file, kind] : {std::pair{k_folder_picture, AssetPicture::own}, std::pair{k_folder_snapshot, AssetPicture::snapshot}}) {
                        std::error_code picture_error;
                        const fs::file_time_type when = fs::last_write_time(where / path_from_utf8(f.name) / path_from_utf8(std::string(file)), picture_error);
                        if (picture_error) continue;
                        entry.picture = kind;
                        entry.picture_modified = std::max<i64>(1, static_cast<i64>(when.time_since_epoch().count()));
                        break;
                    }
                    index.entries.push_back(std::move(entry));
                    continue;
                }
                if (index.folders.size() >= limits.folders) {
                    index.truncated = true;
                    break;
                }
                const u32 id = static_cast<u32>(index.folders.size());
                index.folders.push_back({std::move(path), std::move(f.name), folder, index.folders[folder].depth + 1, {}, 0});
                index.folders[folder].folders.push_back(id);
                pending.push_back(id);
                continue;
            }
            if (index.entries.size() >= limits.assets) {
                index.truncated = true;
                break;
            }
            const auto picture = pictures.find(f.name);
            index.entries.push_back({std::move(path), name_at, folder, *types.for_file(f.name), f.bytes, f.modified,
                                     picture != pictures.end() ? AssetPicture::beside : AssetPicture::none,
                                     picture != pictures.end() ? picture->second.first : 0});
        }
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

std::optional<u32> AssetIndex::find_entry(std::string_view path) const {
    const usize slash = path.find_last_of('/');
    const std::string_view folder_path = slash == std::string_view::npos ? std::string_view() : path.substr(0, slash);
    const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const std::optional<u32> folder = find_folder(folder_path);
    if (!folder || name.empty()) return std::nullopt;
    // Entries are by folder, then by name within it (as scanned).
    const auto first = std::lower_bound(entries.begin(), entries.end(), *folder, [](const AssetEntry& e, u32 f) { return e.folder < f; });
    const auto last = std::upper_bound(first, entries.end(), *folder, [](u32 f, const AssetEntry& e) { return f < e.folder; });
    const auto at = std::lower_bound(first, last, name, [](const AssetEntry& e, std::string_view n) { return e.name() < n; });
    if (at == last || at->name() != name) return std::nullopt;
    return static_cast<u32>(at - entries.begin());
}

bool AssetIndex::same_files(const AssetIndex& other) const {
    if (root != other.root || entries.size() != other.entries.size() || folders.size() != other.folders.size() ||
        truncated != other.truncated) {
        return false;
    }
    for (usize i = 0; i < entries.size(); ++i) {
        const AssetEntry& a = entries[i];
        const AssetEntry& b = other.entries[i];
        if (a.path != b.path || a.bytes != b.bytes || a.modified != b.modified || a.type != b.type || a.picture != b.picture ||
            a.picture_modified != b.picture_modified) {
            return false;
        }
    }
    for (usize i = 0; i < folders.size(); ++i) {
        if (folders[i].path != other.folders[i].path) return false;
    }
    return true;
}

std::vector<u32> AssetIndex::query(const AssetQuery& q, const AssetNotes* notes) const {
    std::vector<std::string> words;
    {
        const std::string s = ascii_lower(q.search);
        usize at = 0;
        while (at < s.size()) {
            usize end = at;
            while (end < s.size() && s[end] != ' ' && s[end] != '\t') ++end;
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
    if ((q.favorites || !q.tag.empty()) && notes == nullptr) return {};
    static const std::vector<std::string> no_tags;
    std::vector<u32> out;
    for (usize i = 0; i < entries.size(); ++i) {
        const AssetEntry& e = entries[i];
        if (type && e.type != *type) continue;
        if (q.below ? !starts_with_folder(e.path, folder) : e.folder != *folder_id) continue;
        if (q.favorites && !notes->favorite(e.path)) continue;
        const std::vector<std::string>& tags = notes != nullptr ? notes->tags_of(e.path) : no_tags;
        if (!q.tag.empty() && std::find(tags.begin(), tags.end(), q.tag) == tags.end()) continue;
        bool all = true;
        for (const std::string& w : words) {
            const bool tag_only = w.size() > 1 && w[0] == '#';
            const std::string_view word = tag_only ? std::string_view(w).substr(1) : std::string_view(w);
            const bool in_tags = std::any_of(tags.begin(), tags.end(), [word](const std::string& t) { return t.find(word) != std::string::npos; });
            all = all && (in_tags || (!tag_only && holds(e.path, w)));
        }
        if (!all) continue;
        out.push_back(static_cast<u32>(i));
    }
    return out;
}

AssetScanner::AssetScanner(AssetTypes types, AssetLimits limits)
    : m_types(std::move(types)), m_limits(limits), m_index(std::make_shared<const AssetIndex>()),
      m_search_jobs(std::make_unique<JobSystem>(1)), m_jobs(std::make_unique<JobSystem>(1)) {}

AssetScanner::~AssetScanner() {
    m_stop.store(true);
    m_jobs->wait(m_scan_group);
    m_search_jobs->wait(m_search_group);
}

bool AssetScanner::add_type(AssetType type) { return !asked() && m_types.add(std::move(type)); }

void AssetScanner::rescan(const std::filesystem::path& root) {
    const u64 asked_for = m_requested.fetch_add(1) + 1;
    m_scans_running.fetch_add(1);
    m_jobs->submit(m_scan_group, [this, root, asked_for] {
        const Running running(m_scans_running);
        const std::lock_guard scan(m_scan_mutex);
        // Only the newest asked for runs (one asked later runs after this one).
        if (asked_for != m_requested.load() || m_stop.load()) return;
        try {
            auto done = std::make_shared<const AssetIndex>(scan_assets(root, m_types, m_limits, &m_stop));
            if (m_last == nullptr || !done->same_files(*m_last)) { // (nothing new: the browser keeps its list)
                m_last = done;
                const std::lock_guard lock(m_mutex);
                m_done = std::move(done);
            }
        } catch (const std::exception&) {
            // (A name the system cannot give as text, memory: no new list this time.)
        }
    });
}

void AssetScanner::finish() {
    m_jobs->wait(m_scan_group);
    (void)poll();
}

void AssetScanner::ask(const AssetQuery& query, std::shared_ptr<const AssetNotes> notes) {
    const u64 asked_for = m_asked.fetch_add(1) + 1;
    m_searches_running.fetch_add(1);
    std::shared_ptr<const AssetIndex> index = m_index;
    m_search_jobs->submit(m_search_group, [this, query, index = std::move(index), notes = std::move(notes), asked_for] {
        const Running running(m_searches_running);
        if (asked_for != m_asked.load() || m_stop.load()) return; // a newer search is queued
        try {
            auto answer = std::make_shared<AssetAnswer>();
            answer->query = query;
            answer->index = index;
            answer->notes = notes;
            answer->found = index->query(query, notes.get());
            const std::lock_guard lock(m_mutex);
            m_answered = std::move(answer);
        } catch (const std::exception&) {
        }
    });
}

bool AssetScanner::poll() {
    std::shared_ptr<const AssetIndex> done;
    std::shared_ptr<const AssetAnswer> answered;
    {
        const std::lock_guard lock(m_mutex);
        done = std::exchange(m_done, nullptr);
        answered = std::exchange(m_answered, nullptr);
    }
    const bool came = done != nullptr || answered != nullptr;
    if (done != nullptr) {
        // The old list is freed on a worker: 200,000 paths take a while to free.
        std::shared_ptr<const AssetIndex> old = std::exchange(m_index, std::move(done));
        m_search_jobs->submit(m_search_group, [old = std::move(old)]() mutable { old.reset(); });
        ++m_version;
    }
    if (answered != nullptr) {
        std::shared_ptr<const AssetAnswer> old = std::exchange(m_answer, std::move(answered));
        m_search_jobs->submit(m_search_group, [old = std::move(old)]() mutable { old.reset(); });
    }
    return came;
}

} // namespace giant::editor
