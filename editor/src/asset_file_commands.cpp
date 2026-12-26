// The asset browser's file work and notes (editor UI plan, piece 6), rule 7:
// import_assets (copies files in from outside the working folder, on a
// worker), rename_asset (renames or moves an asset on disk; the open world's
// references follow it; undoable), make_asset_folder, reveal_asset (shows
// it in Explorer), set_asset_favorite and tag_assets (undoable, kept in
// giant_assets.json), list_asset_tags, set_asset_picture (an asset's own picture
// for its tile: from a picture file or the view; undoable), and the world
// snapshot saving writes.
#include "asset_files.h"
#include "asset_notes.h"
#include "asset_thumbnails.h"
#include "editor_commands.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/core/png.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/platform/window.h"
#include "giant/texture/texture.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace giant::editor {

namespace {

namespace fs = std::filesystem;
using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "asset file command could not be registered");
}

std::optional<fs::path> working_folder() {
    std::error_code ec;
    fs::path root = fs::current_path(ec);
    if (ec) return std::nullopt;
    return root;
}

// CON, PRN, AUX, NUL, COM1-9 and LPT1-9 (with any ending): Windows will not make a file of that name.
bool reserved_name(std::string_view part) {
    const std::string stem = ascii_lower(part.substr(0, std::min(part.find('.'), part.size())));
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return true;
    return stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '1' && stem[3] <= '9';
}

// The editor's own files (its cache, notes and layout), whatever the case of their names.
bool editor_own(const std::string& p) {
    const std::string top = ascii_lower(p.substr(0, std::min(p.find('/'), p.size())));
    return top == "giant_cache" || top == "giant_assets.json" || top.starts_with("giant_assets.json.") || top == "giant_editor_layout.ini";
}

// The editor's own files and the open world's folder: renaming them under the editor would break it.
std::string kept_path(const EditorState& state, const fs::path& root, const std::string& p) {
    if (editor_own(p)) return "'" + p + "' is the editor's own; it cannot be renamed or moved here";
    if (state.world != nullptr && state.world->is_open()) {
        std::error_code ec;
        const fs::path world = fs::weakly_canonical(state.world->folder(), ec);
        const fs::path here = fs::weakly_canonical(root / path_from_utf8(p), ec);
        // The world's folder, anything in it, or a folder holding it.
        if (!ec && (path_under(here, world).has_value() || path_under(world, here).has_value())) return "'" + p + "' holds the open world; save it elsewhere or close it first";
    }
    return {};
}

// What is wrong with an asset path as assets name them (relative, forward slashes, inside the working
// folder), or "".
std::string bad_asset_path(const std::string& p) {
    if (p.empty()) return "an empty path";
    if (p.size() > 1023) return "a path too long";
    if (p.front() == '/' || p.find('\\') != std::string::npos || p.find(':') != std::string::npos) {
        return "'" + p + "' is not a path from the working folder (forward slashes, no drive)";
    }
    usize at = 0;
    while (at <= p.size()) {
        const usize end = std::min(p.find('/', at), p.size());
        const std::string_view part = std::string_view(p).substr(at, end - at);
        if (part.empty() || part == "." || part == "..") return "'" + p + "' has an empty, . or .. part";
        if (part.back() == ' ' || part.back() == '.') return "'" + p + "': a name may not end in a space or a dot";
        if (reserved_name(part)) return "'" + p + "': " + std::string(part) + " is a name Windows keeps for devices";
        for (const char c : part) {
            if (c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*' || static_cast<unsigned char>(c) < 32) {
                return "'" + p + "' has a character Windows refuses in a name";
            }
        }
        at = end + 1;
    }
    return {};
}

// The notes changed: a new snapshot (searches running keep the old), kept on disk.
void set_notes(EditorState& state, AssetNotes notes) {
    state.asset_notes = std::make_shared<const AssetNotes>(std::move(notes));
    if (const std::optional<fs::path> root = working_folder()) {
        std::string error;
        if (!save_asset_notes(*state.asset_notes, asset_notes_file(*root), &error)) log_warning("editor", "asset notes: " + error);
    }
}

void look_again(EditorState& state) {
    if (state.assets == nullptr) return;
    if (const std::optional<fs::path> root = working_folder()) state.assets->rescan(*root);
}

Json report_json(const ImportReport& r) {
    return {{"copied", r.copied}, {"already_here", r.already}, {"failed", r.failed}, {"stopped", r.stopped}};
}

// A finished copy: said in the log, the list looked at again, the first file copied picked in the panel.
void finish_import(EditorState& state, const ImportReport& r) {
    if (!r.copied.empty()) {
        log_info("editor", "imported " + std::to_string(r.copied.size()) + " file" + (r.copied.size() == 1 ? "" : "s") + " into " +
                               (r.folder.empty() ? std::string("the working folder") : r.folder) + " (" + r.copied.front() +
                               (r.copied.size() > 1 ? ", ..." : "") + ")");
        // Shown where they went, whatever the panel was filtering by (a search would hide them).
        AssetQuery shown;
        shown.folder = r.folder;
        state.asset_view.query = shown;
        // (An exported tree's folder: the tree, not one of its parts.)
        const auto tree = std::find_if(r.copied.begin(), r.copied.end(), [](const std::string& p) { return p.ends_with(".assembly"); });
        state.asset_view.selected = tree != r.copied.end() ? *tree : r.copied.front();
    } else if (!r.already.empty()) {
        state.asset_view.query = AssetQuery{};
        state.asset_view.selected = r.already.front(); // already here: shown, not copied
    }
    for (const std::string& f : r.failed) log_warning("editor", "import: " + f);
    if (r.stopped) log_warning("editor", "import: stopped at a limit (20,000 files or 16 GB at once)");
    look_again(state);
}

// Which file or folder a path held when it was renamed: undo and redo move it back only if it is still that
// one (a file of the same name made since is left alone). Renaming keeps a file's size and time.
struct FileStamp {
    bool folder = false;
    uintmax_t size = 0;
    fs::file_time_type time{};
    bool operator==(const FileStamp&) const = default;
};

std::optional<FileStamp> stamp_of(const fs::path& p) {
    std::error_code ec;
    const fs::file_status st = fs::status(p, ec);
    if (ec || !fs::exists(st)) return std::nullopt;
    FileStamp s;
    s.folder = fs::is_directory(st);
    if (!s.folder) {
        s.size = fs::file_size(p, ec);
        if (ec) return std::nullopt;
        s.time = fs::last_write_time(p, ec);
        if (ec) return std::nullopt;
    }
    return s;
}

// Renames on disk, and everything the open world and the notes name with it (when the world is still the
// one it was done in). `expect`: what must be at `from` (undo, redo). False (and why) if it is not, or the
// disk would not. `references`: how many the open world's names changed.
bool move_asset(EditorState& state, u64 generation, const std::string& from, const std::string& to, const std::optional<FileStamp>& expect,
                usize* references, std::string* why) {
    const std::optional<fs::path> root = working_folder();
    if (!root) {
        *why = "the working folder cannot be read";
        return false;
    }
    std::error_code ec;
    const fs::path src = *root / path_from_utf8(from);
    const fs::path dst = *root / path_from_utf8(to);
    // Links followed: both must still be in the working folder (a linked folder could lead anywhere).
    if (const std::optional<std::string> at = path_under(src, *root); !at || ascii_lower(*at) != ascii_lower(from)) {
        *why = "'" + from + "' is not in the working folder (a link leads out of it)";
        return false;
    }
    if (!path_under(dst.parent_path(), *root).has_value()) {
        *why = "'" + to + "' would not be in the working folder (a link leads out of it)";
        return false;
    }
    const std::optional<FileStamp> was = stamp_of(src);
    if (!was) {
        *why = "'" + from + "' is not there";
        return false;
    }
    if (expect && !(*was == *expect)) {
        *why = "'" + from + "' has changed since (another file of that name?); left as it is";
        return false;
    }
    // "Rock.glb" to "rock.glb" on Windows: the same file answers to both names, so it goes through a
    // name of its own first.
    const bool case_only = ascii_lower(from) == ascii_lower(to);
    if (!case_only && fs::exists(dst, ec)) {
        *why = "'" + to + "' is there already";
        return false;
    }
    // The folders made for it, removed again if the rename fails.
    std::vector<fs::path> made;
    for (fs::path up = dst.parent_path(); !up.empty() && up != *root && !fs::exists(up, ec); up = up.parent_path()) made.push_back(up);
    fs::create_directories(dst.parent_path(), ec);
    if (case_only) {
        fs::path step = src;
        step += ".giant-rename";
        fs::rename(src, step, ec);
        if (!ec) {
            fs::rename(step, dst, ec);
            if (ec) {
                std::error_code back;
                fs::rename(step, src, back);
            }
        }
    } else {
        fs::rename(src, dst, ec);
    }
    if (ec) {
        *why = "could not rename: " + ec.message();
        for (const fs::path& d : made) { // deepest first
            std::error_code e;
            fs::remove(d, e); // (only if empty)
        }
        return false;
    }
    // A file's own picture beside it goes with it (a folder's is inside it already), over any picture
    // left at the new name with no asset of its own; a change of case only through a name of its own.
    if (std::error_code pe; fs::is_regular_file(dst, pe)) {
        const fs::path picture = asset_picture_target(*root, from, false);
        const fs::path moved = asset_picture_target(*root, to, false);
        if (fs::is_regular_file(picture, pe)) {
            if (case_only) {
                fs::path step = picture;
                step += ".giant-rename";
                fs::rename(picture, step, pe);
                if (!pe) fs::rename(step, moved, pe);
            } else {
                fs::remove(moved, pe);
                fs::rename(picture, moved, pe);
            }
            if (pe) log_warning("editor", "rename: its picture stayed at " + path_to_utf8(picture) + ": " + pe.message());
        }
    }
    *references = state.scene_generation == generation ? rename_asset_paths(state.scene, from, to) : 0;
    AssetNotes notes = *state.asset_notes;
    notes.rename(from, to);
    if (!(notes == *state.asset_notes)) set_notes(state, std::move(notes));
    const auto follow = [&from, &to](std::string& p) {
        if (const std::optional<std::string> r = renamed_path(p, from, to)) p = *r;
    };
    follow(state.asset_view.selected);
    follow(state.asset_view.query.folder);
    look_again(state);
    return true;
}

std::vector<std::string> string_list(const Json& args, const char* key) {
    std::vector<std::string> out;
    if (args.contains(key)) {
        for (const Json& s : args[key]) out.push_back(s.get<std::string>());
    }
    return out;
}

Json path_list(usize max) {
    return {{"type", "array"}, {"minItems", 1}, {"maxItems", max}, {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}}};
}

// A picture fitted into k_asset_picture_side (its shape kept, clear margins), as PNG bytes; empty: none.
std::string fitted_png(u32 width, u32 height, const std::vector<u8>& rgba) {
    const Thumbnail fitted = shrink_image(width, height, rgba, k_asset_picture_side);
    if (fitted.rgba.empty()) return {};
    return encode_png_rgba(fitted.side, fitted.side, fitted.rgba);
}

// Writes bytes whole (beside, then renamed over: a picture half written is never read). False: not written.
bool write_whole(const fs::path& path, std::string_view bytes) {
    fs::path part = path;
    part += ".part";
    {
        std::ofstream out(part, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) {
            out.close();
            std::error_code e;
            fs::remove(part, e);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(part, path, ec);
    if (ec) fs::remove(part, ec);
    return !ec;
}

// The view as it looks now, without the editor's panels; empty: none can be taken here.
std::vector<u8> take_view(EditorState& state, u32& width, u32& height) {
    if (!state.render_screenshot || state.window == nullptr) return {};
    width = state.window->pixel_width();
    height = state.window->pixel_height();
    if (width == 0 || height == 0) return {};
    const bool was_only = std::exchange(state.picture_only, true);
    const bool was_ui = std::exchange(state.picture_ui, false);
    std::vector<u8> pixels = state.render_screenshot();
    state.picture_only = was_only;
    state.picture_ui = was_ui;
    if (pixels.size() != static_cast<usize>(width) * height * 4) return {};
    return pixels;
}

// A picture file (any image a texture reads, DDS, HDR or EXR) as RGBA8; empty with the reason.
std::vector<u8> read_picture(const fs::path& file, u32& width, u32& height, std::string& why) {
    const std::optional<std::vector<u8>> bytes = read_binary_file(file);
    if (!bytes) {
        why = "could not read " + path_to_utf8(file);
        return {};
    }
    texture::Image image;
    if (texture::is_hdr_image(*bytes)) {
        texture::HdrImage hdr;
        if (!texture::decode_hdr_image(*bytes, hdr, why)) return {};
        image = texture::tone_map_preview(hdr);
    } else if (!texture::decode_image(*bytes, image, why)) {
        return {};
    }
    width = image.width;
    height = image.height;
    return std::move(image.rgba);
}

// An asset's picture set to `bytes` (none: taken away), the asset list looked at again.
bool put_picture(EditorState& state, const fs::path& target, const std::optional<std::string>& bytes) {
    std::error_code ec;
    bool ok = true;
    if (bytes) {
        ok = write_whole(target, *bytes);
    } else {
        fs::remove(target, ec);
        ok = !ec;
    }
    look_again(state);
    return ok;
}

} // namespace

std::string write_world_snapshot(EditorState& state, const fs::path& folder) {
    std::error_code ec;
    if (fs::exists(folder / path_from_utf8(std::string(k_folder_picture)), ec)) return "the world has a picture of its own";
    u32 width = 0, height = 0;
    std::vector<u8> view = take_view(state, width, height);
    if (view.empty()) return "no view to take a picture of here";
    const fs::path file = folder / path_from_utf8(std::string(k_folder_snapshot));
    if (state.photo_writer != nullptr) {
        // Shrunk, encoded and written on the picture writer's thread (the frame does not wait on a
        // full window's texels); the asset list looks again once it is there (take_imports).
        state.photo_writer->write_fitted(file, width, height, std::move(view), k_asset_picture_side);
        return {};
    }
    const std::string png = fitted_png(width, height, view);
    if (png.empty() || !write_whole(file, png)) return "the snapshot could not be written";
    look_again(state);
    return {};
}

void take_imports(EditorState& state) {
    if (state.photo_writer != nullptr && state.photo_writer->take_fitted_written()) look_again(state); // (a world's snapshot)
    if (state.importer == nullptr) return;
    while (const std::optional<ImportReport> r = state.importer->poll()) finish_import(state, *r);
}

void register_asset_file_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"import_assets",
         "Copies files or folders from anywhere (absolute paths, as dropped from Explorer) into a folder of the working "
         "folder (default the one the Assets panel shows), on a worker: the editor goes on meanwhile and the panel "
         "shows them when done (the first one picked). Names taken get \" (2)\". A glTF's own .bin and images, and a .assembly's parts (in a folder of its "
         "own), come with it. Files already under the working folder are not copied. wait true returns what was copied. Not "
         "undoable (the files are new; rename or delete them in Explorer).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"files"}},
              {"properties",
               {{"files", {{"type", "array"}, {"minItems", 1}, {"maxItems", 1000}, {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", 4096}}}}},
                {"folder", {{"type", "string"}, {"maxLength", 1023}}},
                {"wait", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.importer == nullptr) return CommandResult::failure("files cannot be imported in this editor");
             const std::optional<fs::path> root = working_folder();
             if (!root) return CommandResult::failure("the working folder cannot be read");
             const std::string folder = args.value("folder", state.asset_view.query.folder);
             if (!folder.empty()) {
                 if (std::string bad = bad_asset_path(folder); !bad.empty()) return CommandResult::failure(bad);
             }
             std::vector<fs::path> files;
             for (const std::string& f : string_list(args, "files")) {
                 fs::path p = path_from_utf8(f);
                 if (!p.is_absolute()) return CommandResult::failure("'" + f + "' is not an absolute path");
                 files.push_back(std::move(p));
             }
             const usize count = files.size();
             state.importer->import(std::move(files), *root, folder);
             if (!args.value("wait", false)) return CommandResult::success({{"importing", count}, {"folder", folder}});
             state.importer->finish();
             Json out{{"folder", folder}};
             Json reports = Json::array();
             while (const std::optional<ImportReport> r = state.importer->poll()) {
                 finish_import(state, *r);
                 reports.push_back(report_json(*r));
             }
             out["reports"] = std::move(reports);
             if (state.assets != nullptr) state.assets->finish();
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"rename_asset",
         "Renames or moves an asset (a file, or a folder and all in it) under the working folder: path and to as "
         "assets name them (\"assets/rock.glb\" to \"assets/stones/boulder.glb\"; a name given without the file's "
         "ending keeps it). The open world's references (meshes, maps, animations) and the asset's favourite and "
         "tags follow it. Undoable. Worlds not open, and cells of the open world not loaded now, still name the "
         "old path. The editor's own files (giant_cache, giant_assets.json) and the open world's folder stay put.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path", "to"}},
              {"properties", {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}},
                              {"to", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string from = args["path"].get<std::string>();
             std::string to = args["to"].get<std::string>();
             if (std::string bad = bad_asset_path(from); !bad.empty()) return CommandResult::failure(bad);
             if (std::string bad = bad_asset_path(to); !bad.empty()) return CommandResult::failure(bad);
             const std::optional<fs::path> root = working_folder();
             if (!root) return CommandResult::failure("the working folder cannot be read");
             std::error_code ec;
             const fs::path src = *root / path_from_utf8(from);
             // "boulder" for "rock.glb": "boulder.glb".
             if (fs::is_regular_file(src, ec) && path_from_utf8(to).extension().empty()) to += path_to_utf8(src.extension());
             if (to == from) return CommandResult::failure("it has that name already");
             if (std::string bad = bad_asset_path(to); !bad.empty()) return CommandResult::failure(bad);
             if (to.size() > from.size() && to.compare(0, from.size(), from) == 0 && to[from.size()] == '/') {
                 return CommandResult::failure("a folder cannot go inside itself");
             }
             for (const std::string& p : {from, to}) {
                 if (std::string kept = kept_path(state, *root, p); !kept.empty()) return CommandResult::failure(kept);
             }
             const u64 generation = state.scene_generation;
             const std::optional<FileStamp> stamp = stamp_of(src);
             usize names = 0;
             std::string why;
             if (!move_asset(state, generation, from, to, std::nullopt, &names, &why)) return CommandResult::failure(why);
             context.record({[&state, generation, from, to, stamp] {
                                 usize n = 0;
                                 std::string why_not;
                                 if (!move_asset(state, generation, to, from, stamp, &n, &why_not)) log_warning("editor", "undo rename: " + why_not);
                             },
                             [&state, generation, from, to, stamp] {
                                 usize n = 0;
                                 std::string why_not;
                                 if (!move_asset(state, generation, from, to, stamp, &n, &why_not)) log_warning("editor", "redo rename: " + why_not);
                             }});
             return CommandResult::success({{"path", to}, {"references", names}});
         }});

    add(registry,
        {"make_asset_folder",
         "Makes a folder under the working folder (path as assets name them; its parents too). Undoable (an empty "
         "folder made is removed again).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties", {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string path = args["path"].get<std::string>();
             if (std::string bad = bad_asset_path(path); !bad.empty()) return CommandResult::failure(bad);
             const std::optional<fs::path> root = working_folder();
             if (!root) return CommandResult::failure("the working folder cannot be read");
             if (std::string kept = kept_path(state, *root, path); !kept.empty()) return CommandResult::failure(kept);
             const fs::path dir = *root / path_from_utf8(path);
             if (!path_under(dir.parent_path(), *root).has_value()) return CommandResult::failure("'" + path + "' would not be in the working folder");
             std::error_code ec;
             if (fs::exists(dir, ec)) return CommandResult::failure("'" + path + "' is there already");
             fs::create_directories(dir, ec);
             if (ec) return CommandResult::failure("could not make it: " + ec.message());
             look_again(state);
             context.record({[&state, dir] {
                                 std::error_code e;
                                 if (fs::is_empty(dir, e)) fs::remove(dir, e);
                                 look_again(state);
                             },
                             [&state, dir] {
                                 std::error_code e;
                                 fs::create_directories(dir, e);
                                 look_again(state);
                             }});
             return CommandResult::success({{"path", path}});
         }});

    add(registry,
        {"reveal_asset",
         "Opens the folder holding an asset (or the folder itself) in the system's file manager (Explorer).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties", {{"path", {{"type", "string"}, {"maxLength", 1023}}}}}},
         false,
         [](const Json& args, CommandContext&) {
             const std::string path = args["path"].get<std::string>();
             if (!path.empty()) {
                 if (std::string bad = bad_asset_path(path); !bad.empty()) return CommandResult::failure(bad);
             }
             const std::optional<fs::path> root = working_folder();
             if (!root) return CommandResult::failure("the working folder cannot be read");
             fs::path p = path.empty() ? *root : *root / path_from_utf8(path);
             std::error_code ec;
             if (!fs::exists(p, ec)) return CommandResult::failure("'" + path + "' is not there");
             if (!fs::is_directory(p, ec)) p = p.parent_path();
             if (!platform::open_in_file_manager(p)) return CommandResult::failure("the file manager could not be opened");
             return CommandResult::success({{"folder", path_to_utf8(p)}});
         }});

    add(registry,
        {"set_asset_favorite",
         "Marks assets as favourites (or with favorite false, not): the Assets panel's star and its Favourites list. "
         "Kept in giant_assets.json in the working folder. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"paths"}},
              {"properties", {{"paths", path_list(1000)}, {"favorite", {{"type", "boolean"}, {"description", "Default true."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const bool on = args.value("favorite", true);
             AssetNotes notes = *state.asset_notes;
             for (const std::string& p : string_list(args, "paths")) {
                 if (std::string bad = bad_asset_path(p); !bad.empty()) return CommandResult::failure(bad);
                 if (on) {
                     notes.favorites.insert(p);
                 } else {
                     notes.favorites.erase(p);
                 }
             }
             if (notes.favorites.size() > AssetNotes::k_max_favorites) return CommandResult::failure("too many favourites");
             if (notes == *state.asset_notes) return CommandResult::success({{"favorites", notes.favorites.size()}});
             std::shared_ptr<const AssetNotes> before = state.asset_notes;
             set_notes(state, notes);
             std::shared_ptr<const AssetNotes> after = state.asset_notes;
             context.record({[&state, before] { set_notes(state, *before); }, [&state, after] { set_notes(state, *after); }});
             return CommandResult::success({{"favorites", after->favorites.size()}});
         }});

    add(registry,
        {"tag_assets",
         "Adds and removes tags on assets (words like rock, forest, hero: lower case, spaces become -, at most 16 an "
         "asset). Search the Assets panel with \"#rock\" or show_assets tag. Kept in giant_assets.json. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"paths"}},
              {"properties",
               {{"paths", path_list(1000)},
                {"add", {{"type", "array"}, {"maxItems", 16}, {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}}},
                {"remove", {{"type", "array"}, {"maxItems", 64}, {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<std::string> add_tags;
             for (const std::string& t : string_list(args, "add")) {
                 const std::string c = clean_tag(t);
                 if (c.empty()) return CommandResult::failure("'" + t + "' has nothing a tag can keep (letters, digits, - and _)");
                 add_tags.push_back(c);
             }
             std::vector<std::string> remove_tags;
             for (const std::string& t : string_list(args, "remove")) remove_tags.push_back(clean_tag(t));
             AssetNotes notes = *state.asset_notes;
             for (const std::string& p : string_list(args, "paths")) {
                 if (std::string bad = bad_asset_path(p); !bad.empty()) return CommandResult::failure(bad);
                 std::vector<std::string> list = notes.tags_of(p);
                 std::erase_if(list, [&remove_tags](const std::string& t) {
                     return std::find(remove_tags.begin(), remove_tags.end(), t) != remove_tags.end();
                 });
                 list.insert(list.end(), add_tags.begin(), add_tags.end());
                 std::sort(list.begin(), list.end());
                 list.erase(std::unique(list.begin(), list.end()), list.end());
                 if (list.size() > AssetNotes::k_max_tags_each) return CommandResult::failure("'" + p + "' would have over 16 tags");
                 if (list.empty()) {
                     notes.tags.erase(p);
                 } else {
                     notes.tags[p] = std::move(list);
                 }
             }
             if (notes.tags.size() > AssetNotes::k_max_tagged) return CommandResult::failure("too many tagged assets");
             if (notes == *state.asset_notes) return CommandResult::success({{"changed", false}});
             std::shared_ptr<const AssetNotes> before = state.asset_notes;
             set_notes(state, notes);
             std::shared_ptr<const AssetNotes> after = state.asset_notes;
             context.record({[&state, before] { set_notes(state, *before); }, [&state, after] { set_notes(state, *after); }});
             return CommandResult::success({{"changed", true}});
         }});

    add(registry,
        {"set_asset_picture",
         "Gives an asset a picture of its own, shown on its tile in the Assets panel in place of the one drawn "
         "from it (any kind of asset: a script, a data file, a sound, a world). `path`: the asset, as assets name "
         "them. One of: `from`, a picture file (PNG, JPEG, TGA, BMP, DDS, HDR or EXR; a path from the working "
         "folder, or a full one); `view: true`, the view as it looks now without the editor's panels; or `clear: "
         "true`, its picture taken away (its own one again). The picture is fitted into 256 x 256 and kept beside "
         "the asset as <its name>.picture.png (a world's: picture.png in its folder), which moves with it when it is "
         "renamed. Undoable. Returns `picture` (the picture file, from the working folder).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}},
                {"from", {{"type", "string"}, {"minLength", 1}, {"maxLength", 4096}}},
                {"view", {{"type", "boolean"}}},
                {"clear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::string path = args["path"].get<std::string>();
             if (std::string bad = bad_asset_path(path); !bad.empty()) return CommandResult::failure(bad);
             if (editor_own(path)) return CommandResult::failure("'" + path + "' is the editor's own, not an asset");
             // The asset's name as the list has it (on Windows "Oak.glb" opens "oak.glb": its picture is named
             // after the file as it is, or the list would never match the two).
             if (state.assets != nullptr) {
                 const std::string lower = ascii_lower(path);
                 for (const AssetEntry& e : state.assets->index().entries) {
                     if (e.path.size() == path.size() && ascii_lower(e.path) == lower) {
                         path = e.path;
                         break;
                     }
                 }
             }
             const bool view = args.value("view", false);
             const bool clear = args.value("clear", false);
             if (static_cast<int>(args.contains("from")) + static_cast<int>(view) + static_cast<int>(clear) != 1) {
                 return CommandResult::failure("give one of from, view: true or clear: true");
             }
             const std::optional<fs::path> root = working_folder();
             if (!root) return CommandResult::failure("the working folder cannot be read");
             const fs::path asset = *root / path_from_utf8(path);
             if (!path_under(asset, *root).has_value()) return CommandResult::failure("'" + path + "' is not in the working folder");
             std::error_code ec;
             bool folder_asset = false;
             if (fs::is_directory(asset, ec)) {
                 // Only a folder that is one asset (a world), not a folder of them.
                 if (state.assets != nullptr) {
                     for (const AssetType& t : state.assets->types().all()) {
                         if (!t.folder_marker.empty() && fs::is_regular_file(asset / path_from_utf8(t.folder_marker), ec)) folder_asset = true;
                     }
                 }
                 if (!folder_asset) return CommandResult::failure("'" + path + "' is a folder, not an asset");
             } else if (!fs::is_regular_file(asset, ec)) {
                 return CommandResult::failure("'" + path + "' is not there");
             }
             const fs::path target = asset_picture_target(*root, path, folder_asset);
             std::optional<std::string> next;
             if (!clear) {
                 u32 width = 0, height = 0;
                 std::vector<u8> rgba;
                 std::string why;
                 if (view) {
                     rgba = take_view(state, width, height);
                     if (rgba.empty()) return CommandResult::failure("there is no view to take a picture of here");
                 } else {
                     const fs::path given = path_from_utf8(args["from"].get<std::string>());
                     rgba = read_picture(given.is_absolute() ? given : *root / given, width, height, why);
                     if (rgba.empty()) return CommandResult::failure(why.empty() ? "the picture could not be read" : why);
                 }
                 std::string png = fitted_png(width, height, rgba);
                 if (png.empty()) return CommandResult::failure("the picture could not be made");
                 next = std::move(png);
             } else if (!fs::exists(target, ec)) {
                 return CommandResult::failure("'" + path + "' has no picture of its own");
             }
             std::optional<std::string> before;
             if (fs::exists(target, ec)) {
                 const std::optional<std::vector<u8>> old = read_binary_file(target);
                 if (!old) return CommandResult::failure("its picture there now could not be read");
                 before = std::string(old->begin(), old->end());
             }
             if (!put_picture(state, target, next)) return CommandResult::failure("could not write " + path_to_utf8(target));
             context.record({[&state, target, before] { (void)put_picture(state, target, before); },
                             [&state, target, next] { (void)put_picture(state, target, next); }});
             std::optional<std::string> shown = path_under(target, *root);
             return CommandResult::success({{"picture", shown ? *shown : path_to_utf8(target)}, {"cleared", clear}});
         }});

    add(registry,
        {"list_asset_tags",
         "Every tag on assets, with how many assets have it, and how many favourites there are.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             Json tags = Json::array();
             for (const auto& [tag, count] : state.asset_notes->all_tags()) tags.push_back({{"tag", tag}, {"assets", count}});
             return CommandResult::success({{"tags", std::move(tags)}, {"favorites", state.asset_notes->favorites.size()}});
         }});
}

} // namespace giant::editor
