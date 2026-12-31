#include "asset_files.h"

#include "asset_index.h"
#include "asset_notes.h"

#include "giant/ai/commands.h"
#include "giant/core/text.h"
#include "giant/core/thread_time.h"
#include "giant/geometry/assembly.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>
#include <system_error>

namespace giant::editor {

namespace fs = std::filesystem;

namespace {

usize rename_one(std::string& path, const std::string& from, const std::string& to) {
    std::optional<std::string> r = renamed_path(path, from, to);
    if (!r) return 0;
    path = std::move(*r);
    return 1;
}

// Whether a look names it (read only: an entity is copied and sent again only when it does).
bool names_in(const world::MaterialMaps& m, const std::string& from) {
    for (const std::string* p : {&m.base_color, &m.normal, &m.roughness_metal, &m.occlusion, &m.roughness, &m.metallic, &m.opacity, &m.emissive, &m.through,
                                 &m.shade.gradient, &m.shade.kinds, &m.shade.hollows, &m.shade.overlay, &m.normal_second}) {
        if (renamed_path(*p, from, from)) return true;
    }
    return false;
}
bool names_in(const world::Material& m, const std::string& from) {
    return names_in(m.maps, from) || (m.skin && (renamed_path(m.skin->detail_normal, from, from) || renamed_path(m.skin->displacement, from, from) ||
                                            renamed_path(m.skin->transmission_map, from, from) ||
                                            renamed_path(m.skin->detail_mask, from, from) || renamed_path(m.skin->spread_mask, from, from) ||
                                            renamed_path(m.skin->shine.mask, from, from) || renamed_path(m.skin->shine.cavity_map, from, from) ||
                                            std::any_of(m.skin->shine.areas.begin(), m.skin->shine.areas.end(), [&from](const world::SkinShineArea& a) {
                                                return renamed_path(a.mask, from, from).has_value();
                                            }))) ||
           (m.hair_cards && (renamed_path(m.hair_cards->flow_map, from, from) || renamed_path(m.hair_cards->root_map, from, from) ||
                             renamed_path(m.hair_cards->id_map, from, from) || renamed_path(m.hair_cards->shine_mask, from, from)));
}
bool names_in(const world::Entity& e, const std::string& from) {
    if (renamed_path(e.mesh, from, from) || renamed_path(e.hair.file, from, from) || names_in(e.material, from)) return true;
    return std::any_of(e.parts.begin(), e.parts.end(), [&from](const world::PartLook& p) { return names_in(p.material, from); });
}

usize rename_maps(world::MaterialMaps& m, const std::string& from, const std::string& to) {
    usize n = 0;
    for (std::string* p : {&m.base_color, &m.normal, &m.roughness_metal, &m.occlusion, &m.roughness, &m.metallic, &m.opacity, &m.emissive, &m.through,
                           &m.shade.gradient, &m.shade.kinds, &m.shade.hollows, &m.shade.overlay, &m.normal_second}) {
        n += rename_one(*p, from, to);
    }
    return n;
}

usize rename_material(world::Material& m, const std::string& from, const std::string& to) {
    usize n = rename_maps(m.maps, from, to);
    if (m.skin) {
        n += rename_one(m.skin->detail_normal, from, to);
        n += rename_one(m.skin->displacement, from, to);
        n += rename_one(m.skin->transmission_map, from, to);
        n += rename_one(m.skin->detail_mask, from, to);
        n += rename_one(m.skin->spread_mask, from, to);
        n += rename_one(m.skin->shine.mask, from, to);
        n += rename_one(m.skin->shine.cavity_map, from, to);
        for (world::SkinShineArea& a : m.skin->shine.areas) n += rename_one(a.mask, from, to);
    }
    if (m.hair_cards) {
        for (std::string* p : {&m.hair_cards->flow_map, &m.hair_cards->root_map, &m.hair_cards->id_map, &m.hair_cards->shine_mask}) n += rename_one(*p, from, to);
    }
    return n;
}

usize rename_parts(std::vector<world::PartLook>& parts, const std::string& from, const std::string& to) {
    usize n = 0;
    for (world::PartLook& p : parts) n += rename_material(p.material, from, to);
    return n;
}

} // namespace

usize rename_asset_paths(world::Scene& scene, const std::string& from, const std::string& to) {
    if (from.empty() || from == to) return 0;
    usize n = 0;
    std::vector<world::EntityId> ids;
    ids.reserve(scene.entities().size());
    for (const world::Entity& e : scene.entities()) ids.push_back(e.id);
    for (const world::EntityId id : ids) {
        // Only those that name it are copied and modified (a modified entity is sent to the renderer again).
        if (!names_in(*scene.find(id), from)) continue;
        world::Entity copy = *scene.find(id);
        usize here = rename_one(copy.mesh, from, to);
        here += rename_material(copy.material, from, to);
        here += rename_parts(copy.parts, from, to);
        here += rename_one(copy.hair.file, from, to);
        if (here == 0) continue;
        *scene.modify(id) = std::move(copy);
        n += here;
    }
    for (world::Kit& k : scene.kits) {
        world::each_piece(k, [&](world::KitPiece& p) {
            n += rename_one(p.mesh, from, to);
            n += rename_material(p.material, from, to);
        });
    }
    for (world::Prefab& prefab : scene.prefabs) {
        for (world::Entity& part : prefab.parts) {
            n += rename_one(part.mesh, from, to);
            n += rename_material(part.material, from, to);
            n += rename_parts(part.parts, from, to);
            n += rename_one(part.hair.file, from, to);
        }
    }
    for (world::ScatterLayer& layer : scene.scatter) {
        for (world::ScatterItem& item : layer.items) {
            n += rename_one(item.mesh, from, to);
            n += rename_material(item.material, from, to);
        }
    }
    for (world::PersonLook& look : scene.person_looks) {
        n += rename_one(look.mesh, from, to);
        n += rename_material(look.material, from, to);
        n += rename_parts(look.parts, from, to);
        n += rename_one(look.hair.file, from, to);
    }
    std::vector<world::CharacterAnimations> animations = scene.character_animations();
    usize in_animations = 0;
    for (world::CharacterAnimations& c : animations) {
        in_animations += rename_one(c.mesh, from, to);
        for (std::string& f : c.files) in_animations += rename_one(f, from, to);
    }
    if (in_animations > 0) scene.set_character_animations(std::move(animations));
    n += in_animations;
    for (world::UiFont& font : scene.ui_fonts) n += rename_one(font.path, from, to);
    for (world::RecipeStep& step : scene.recipe.steps) n += rename_one(step.file, from, to); // height maps
    for (world::TerrainLayer& layer : scene.terrain.material.layers) {
        n += rename_maps(layer.maps, from, to);
        n += rename_one(layer.relief_map, from, to);
    }
    return n;
}

fs::path free_path(const fs::path& wanted) {
    std::error_code ec;
    if (!fs::exists(wanted, ec)) return wanted;
    const fs::path folder = wanted.parent_path();
    const std::string stem = path_to_utf8(wanted.stem());
    const std::string ext = path_to_utf8(wanted.extension());
    for (int i = 2; i < 10'000; ++i) {
        const fs::path p = folder / path_from_utf8(stem + " (" + std::to_string(i) + ")" + ext);
        if (!fs::exists(p, ec)) return p;
    }
    return folder / path_from_utf8(stem + " (copy)" + ext);
}

namespace {

// `p` under `root` (both made absolute and plain): its relative UTF-8 path with forward slashes, or none.
} // namespace

std::optional<std::string> path_under(const fs::path& p, const fs::path& root) {
    std::error_code ec;
    const fs::path a = fs::weakly_canonical(p, ec);
    if (ec) return std::nullopt;
    const fs::path r = fs::weakly_canonical(root, ec);
    if (ec) return std::nullopt;
    const fs::path rel = a.lexically_relative(r);
    if (rel.empty() || *rel.begin() == "..") return std::nullopt;
    if (rel == ".") return std::string();
    std::string s = path_to_utf8(rel);
    for (char& c : s) c = c == '\\' ? '/' : c;
    return s;
}

namespace {

std::optional<std::string> under(const fs::path& p, const fs::path& root) { return path_under(p, root); }

struct Copier {
    const fs::path& root;
    ImportLimits limits;
    const std::atomic<bool>* stop;
    std::atomic<usize>* progress; // files copied so far (may be null)
    ImportReport report;
    usize files = 0;
    u64 bytes = 0;
    std::unordered_set<std::string> brought; // the files copied, by where they came from

    bool stopped() {
        if (stop != nullptr && stop->load()) report.stopped = true;
        if (files >= limits.files || bytes >= limits.bytes) report.stopped = true;
        return report.stopped;
    }

    // One file to `to` (written beside, then renamed).
    bool file(const fs::path& from, const fs::path& to) {
        if (stopped()) return false;
        std::error_code ec;
        const u64 size = fs::file_size(from, ec);
        if (ec) {
            report.failed.push_back(path_to_utf8(from) + ": " + ec.message());
            return false;
        }
        if (bytes + size > limits.bytes) {
            report.stopped = true;
            return false;
        }
        fs::create_directories(to.parent_path(), ec);
        fs::path part = to;
        part += ".giant-part";
        fs::copy_file(from, part, fs::copy_options::overwrite_existing, ec);
        // (Taken meanwhile, or the same name in another case on Windows: beside it, never over it.)
        fs::path into = to;
        if (!ec && fs::exists(into)) into = free_path(into);
        if (!ec) fs::rename(part, into, ec);
        if (ec) {
            fs::remove(part, ec);
            report.failed.push_back(path_to_utf8(from) + ": " + ec.message());
            return false;
        }
        ++files;
        bytes += size;
        brought.insert(path_to_utf8(from.lexically_normal()));
        if (progress != nullptr) progress->fetch_add(1);
        if (const auto rel = under(into, root)) report.copied.push_back(*rel);
        return true;
    }

    // A file named relative to `from`, beside its copy `to` (when not there already). False when it is not one of
    // its folder's, or was not copied.
    bool beside(const std::string& name, const fs::path& from, const fs::path& to) {
        if (name.empty() || name.find("..") != std::string::npos || name[0] == '/') return false;
        const fs::path rel = path_from_utf8(name);
        if (rel.has_root_name() || rel.has_root_directory()) return false; // ("\\x.bin" on Windows: a drive's root)
        const fs::path src = from.parent_path() / rel;
        const fs::path dst = to.parent_path() / rel;
        std::error_code ec;
        if (!under(dst, to.parent_path()) || !under(src, from.parent_path())) return false;
        if (!fs::is_regular_file(src, ec)) return false;
        if (fs::exists(dst, ec)) {
            // (Said, not hidden: what is there is what will be drawn.)
            if (!brought.contains(path_to_utf8(src.lexically_normal())) && fs::file_size(src, ec) != fs::file_size(dst, ec)) {
                report.failed.push_back(path_to_utf8(src) + ": another file of that name is there already, and is used in its place");
            }
            return false;
        }
        return file(src, dst);
    }

    // What a file copied names and cannot do without: a glTF's buffers and images, an assembly's parts.
    void own_files(const fs::path& from, const fs::path& to) {
        const std::string ending = ascii_lower(path_to_utf8(from.extension()));
        if (ending == ".gltf" || ending == ".glb") gltf_files(from, to, ending == ".glb");
        if (ending == ".assembly") assembly_files(from, to);
    }

    void assembly_files(const fs::path& from, const fs::path& to) {
        std::ifstream in(from, std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        const geometry::AssemblyFileResult read = geometry::parse_assembly_file(text.str());
        if (!read.error.empty()) return; // (said when it is placed)
        for (const geometry::AssemblyFilePart& part : read.file.parts) {
            if (stopped()) return;
            const fs::path rel = path_from_utf8(part.mesh);
            if (beside(part.mesh, from, to)) own_files(from.parent_path() / rel, to.parent_path() / rel);
        }
    }

    // A glTF's own files, named relative to it, beside its copy (when not there already).
    void gltf_files(const fs::path& from, const fs::path& to, bool binary) {
        std::ifstream in(from, std::ios::binary);
        std::stringstream text;
        if (binary) {
            // (.glb: 12 bytes of header, then its JSON's length and kind, then the JSON.)
            unsigned char head[20] = {};
            if (!in.read(reinterpret_cast<char*>(head), sizeof head) || std::memcmp(head, "glTF", 4) != 0) return;
            const usize size = usize{head[12]} | usize{head[13]} << 8 | usize{head[14]} << 16 | usize{head[15]} << 24;
            std::error_code ec;
            if (size > fs::file_size(from, ec) || ec) return;
            std::string json(size, '\0');
            if (!in.read(json.data(), static_cast<std::streamsize>(size))) return;
            text << json;
        } else {
            text << in.rdbuf();
        }
        const ai::Json json = ai::Json::parse(text.str(), nullptr, false);
        if (json.is_discarded() || !json.is_object()) return;
        for (const char* list : {"buffers", "images"}) {
            if (!json.contains(list) || !json[list].is_array()) continue;
            for (const ai::Json& item : json[list]) {
                if (!item.is_object() || !item.contains("uri") || !item["uri"].is_string()) continue;
                const std::string uri = item["uri"].get<std::string>();
                if (uri.rfind("data:", 0) == 0 || uri.find("://") != std::string::npos) continue; // inside the file, or on the web
                // (Percent-escaped spaces, as exporters write them.)
                std::string plain;
                for (usize i = 0; i < uri.size(); ++i) {
                    if (uri[i] == '%' && i + 2 < uri.size() && uri.compare(i, 3, "%20") == 0) {
                        plain.push_back(' ');
                        i += 2;
                    } else {
                        plain.push_back(uri[i]);
                    }
                }
                (void)beside(plain, from, to);
            }
        }
    }

    void folder(const fs::path& from, const fs::path& to) {
        std::error_code ec;
        fs::create_directories(to, ec);
        for (fs::directory_iterator it(from, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (stopped()) return;
            const fs::file_status st = it->symlink_status(ec);
            if (ec || fs::is_symlink(st)) continue; // links are not followed
            const fs::path name = it->path().filename();
            if (fs::is_directory(st)) {
                if (!skipped_folder(path_to_utf8(name))) folder(it->path(), to / name);
            } else if (fs::is_regular_file(st)) {
                file(it->path(), to / name);
            }
        }
    }
};

} // namespace

ImportReport import_files(const std::vector<fs::path>& files, const fs::path& root, const std::string& folder,
                          ImportLimits limits, const std::atomic<bool>* stop, std::atomic<usize>* progress) {
    Copier copier{root, limits, stop, progress, {}, 0, 0, {}};
    copier.report.folder = folder;
    const fs::path into = folder.empty() ? root : root / path_from_utf8(folder);
    // Trees first: the parts one brings are then not copied again beside it when they were picked with it.
    const auto is_tree = [](const fs::path& p) { return ascii_lower(path_to_utf8(p.extension())) == ".assembly"; };
    std::vector<fs::path> order = files;
    std::stable_partition(order.begin(), order.end(), is_tree);
    for (const fs::path& source : order) {
        if (copier.stopped()) break;
        if (copier.brought.contains(path_to_utf8(source.lexically_normal()))) continue;
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(source, ec);
        if (ec || !fs::exists(st)) {
            copier.report.failed.push_back(path_to_utf8(source) + ": not found");
            continue;
        }
        if (const auto here = under(source, root)) {
            copier.report.already.push_back(*here);
            continue;
        }
        // A folder holding the working folder (or where it goes) would be copied into its own copy, again and again.
        if (fs::is_directory(st) && (under(root, source) || under(into, source))) {
            copier.report.failed.push_back(path_to_utf8(source) + ": holds the working folder, so it cannot be copied into it");
            continue;
        }
        // (A tree's parts have the same names in each export of it: a folder of its own keeps them together.)
        const fs::path to = is_tree(source) && fs::is_regular_file(st) ? free_path(into / source.stem()) / source.filename()
                                                                      : free_path(into / source.filename());
        if (fs::is_directory(st)) {
            copier.folder(source, to);
        } else if (fs::is_regular_file(st)) {
            if (copier.file(source, to)) copier.own_files(source, to);
        } else {
            copier.report.failed.push_back(path_to_utf8(source) + ": not a file or folder");
        }
    }
    return copier.report;
}

AssetImporter::AssetImporter() : m_jobs(std::make_unique<JobSystem>(1, JobSystem::Pace::deferred)) {}

AssetImporter::~AssetImporter() {
    m_stop.store(true);
    m_jobs->wait(m_group);
}

void AssetImporter::import(std::vector<fs::path> files, fs::path root, std::string folder) {
    m_running.fetch_add(1);
    m_jobs->submit(m_group, [this, files = std::move(files), root = std::move(root), folder = std::move(folder)] {
        ImportReport report;
        try {
            m_progress.store(0);
            report = import_files(files, root, folder, {}, &m_stop, &m_progress);
        } catch (const std::exception& e) {
            report.failed.push_back(std::string("import: ") + e.what());
        }
        {
            const std::lock_guard lock(m_mutex);
            m_done.push_back(std::move(report));
        }
        m_running.fetch_sub(1);
    });
}

void AssetImporter::finish() { m_jobs->wait(m_group); }

std::optional<ImportReport> AssetImporter::poll() {
    const std::lock_guard lock(m_mutex);
    if (m_done.empty()) return std::nullopt;
    ImportReport r = std::move(m_done.front());
    m_done.erase(m_done.begin());
    return r;
}

} // namespace giant::editor
