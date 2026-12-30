// Bringing assets in from an Unreal project (unreal_import.h), rule 7: list_unreal_projects, list_unreal_folders,
// import_unreal, unreal_import_status, stop_unreal_import, show_unreal_import. The editor side of File > Import from Unreal project
// (ui/unreal_popup.h) and of an AI doing the same.
#include "asset_files.h"
#include "asset_index.h"
#include "editor_commands.h"
#include "play_state.h"
#include "unreal_import.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace giant::editor {
namespace {

namespace fs = std::filesystem;
using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

Json report_json(const UnrealReport& r) {
    Json out{{"folder", r.folder}, {"files", r.files}, {"textures", r.textures}, {"stopped", r.stopped}};
    if (!r.problems.empty()) out["problems"] = r.problems;
    if (!r.error.empty()) out["error"] = r.error;
    return out;
}

const Json k_project_schema{{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}};

} // namespace

std::string unreal_folder_for(const std::string& project) {
    std::string name = path_to_utf8(path_from_utf8(project).stem());
    for (char& c : name) {
        const bool plain = static_cast<unsigned char>(c) >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!plain) c = '_';
    }
    const std::string folder = "assets/unreal/" + (name.empty() ? std::string("project") : name);
    // (Its own folder even when another project has the same name.)
    for (int n = 1; n < 1000; ++n) {
        std::string mine = n == 1 ? folder : folder + "_" + std::to_string(n);
        const std::string of = unreal_export_of(path_from_utf8(mine));
        if (of.empty() || same_unreal_project(of, project)) return mine;
    }
    return folder + "_more";
}

void take_unreal_import(EditorState& state) {
    if (state.unreal == nullptr) return;
    std::optional<UnrealReport> r = state.unreal->poll();
    if (!r) return;
    if (!r->error.empty()) {
        log_warning("editor", "import from Unreal: " + r->error);
    } else if (r->stopped) {
        log_info("editor", "import from Unreal: stopped (what was written stays in " + r->folder + ", without its materials)");
    }
    for (const std::string& p : r->problems) log_warning("editor", "import from Unreal: " + p);
    ImportReport shown; // shown in the Assets panel as files brought in from Explorer are
    shown.folder = r->folder;
    shown.copied = r->files;
    show_imported(state, shown);
    if (shown.copied.empty() && r->textures > 0 && r->error.empty()) {
        AssetQuery query;
        query.folder = r->folder;
        state.asset_view.query = query;
    }
    state.unreal_report = std::make_shared<const UnrealReport>(std::move(*r));
}

void register_unreal_commands(ai::CommandRegistry& registry, EditorState& state) {
    const auto add = [&registry](ai::CommandDesc desc, std::function<CommandResult(const Json&, CommandContext&)> run) {
        desc.run = std::move(run);
        const bool added = registry.add(std::move(desc));
        GIANT_ASSERT(added, "Unreal import command could not be registered");
    };
    const char* const none_here = "assets cannot be brought from Unreal in this editor";
    const auto playing = [&state] { return state.play != nullptr && state.play->playing(); };

    add({"list_unreal_projects",
         "The Unreal projects opened lately on this computer (.uproject files), from every Unreal version's own settings. "
         "looking true: they are being looked for, ask again.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, true, {}},
        [&state, none_here](const Json&, CommandContext&) {
            if (state.unreal == nullptr) return CommandResult::failure(none_here);
            const std::optional<std::vector<std::string>> known = state.unreal->projects();
            state.unreal->look_for_projects(); // (anew, for the next time)
            if (!known) return CommandResult::success({{"looking", true}});
            return CommandResult::success({{"projects", *known}});
        });

    add({"list_unreal_folders",
         "The folders of an Unreal project's Content that hold assets, as import_unreal takes them (\"/Game/Pack/Meshes/\"), four "
         "levels deep, each with how many assets of any kind are in it and under it. looking true: a worker is still reading them, ask "
         "again. again true reads them anew. The project is only read.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"project"}}, {"properties", {{"project", k_project_schema}, {"again", {{"type", "boolean"}}}}}}, true, {}},
        [&state, none_here, playing](const Json& args, CommandContext&) {
            if (state.unreal == nullptr) return CommandResult::failure(none_here);
            if (playing()) return CommandResult::failure("playing: an Unreal project is looked at while editing (play off first)");
            const std::string project = args["project"].get<std::string>();
            const std::shared_ptr<const UnrealContent> known = state.unreal->content();
            if (known == nullptr || known->project != project || args.value("again", false)) {
                state.unreal->look_at(project);
                return CommandResult::success({{"looking", true}});
            }
            const UnrealContent& content = *known;
            if (!content.error.empty() && content.folders.empty()) return CommandResult::failure(content.error);
            Json folders = Json::array();
            for (const UnrealFolder& f : content.folders) folders.push_back({{"path", f.path}, {"assets", f.assets}});
            Json out{{"folders", std::move(folders)}, {"cut_short", content.cut_short}};
            if (!content.error.empty()) out["error"] = content.error;
            return CommandResult::success(std::move(out));
        });

    add({"import_unreal",
         "Brings meshes, trees, materials and textures out of an Unreal project on this computer, ready to place: runs the project's "
         "own Unreal Engine without a window, which writes them into folder (default assets/unreal/<project>). paths: content paths, "
         "a folder ending in \"/\" for all under it (\"/Game/Pack/Meshes/\") or one asset (\"/Game/Pack/Meshes/SM_Rock\"). Takes "
         "minutes; the editor goes on meanwhile (unreal_import_status, stop_unreal_import) and the Assets panel shows them when done. "
         "Bringing the same again writes over the files of before. The project is only read, never saved. Needs Unreal and Python "
         "installed; engine names Unreal's folder when it is not found. wait true returns what was written, the editor standing still "
         "until then (for scripts). Not undoable (new files).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"project", "paths"}},
              {"properties",
               {{"project", k_project_schema},
                {"paths", {{"type", "array"}, {"minItems", 1}, {"maxItems", 200}, {"items", {{"type", "string"}, {"minLength", 2}, {"maxLength", 1023}}}}},
                {"folder", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}},
                {"engine", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}},
                {"wait", {{"type", "boolean"}}}}}},
         false, {}},
        [&state, none_here, playing](const Json& args, CommandContext&) {
            if (state.unreal == nullptr) return CommandResult::failure(none_here);
            if (playing()) return CommandResult::failure("playing: assets are brought from Unreal while editing (play off first)");
            const std::string project = args["project"].get<std::string>();
            const std::string folder = args.value("folder", unreal_folder_for(project));
            if (std::string bad = bad_asset_path(folder); !bad.empty()) return CommandResult::failure(bad);
            if (const std::string of = unreal_export_of(path_from_utf8(folder)); !of.empty() && !same_unreal_project(of, project)) {
                return CommandResult::failure("'" + folder + "' holds what came from " + of + ": name another folder");
            }
            std::error_code ec;
            const fs::path root = fs::current_path(ec);
            if (ec) return CommandResult::failure("the working folder cannot be read");
            // (The command line Windows takes holds 32,767 letters.)
            usize letters = 0;
            for (const Json& p : args["paths"]) letters += p.get_ref<const std::string&>().size() + 3;
            if (letters > 24'000) return CommandResult::failure("too many paths at once: pick the folders above them");
            if (std::string why = state.unreal->start(project, args["paths"].get<std::vector<std::string>>(), root, folder, args.value("engine", std::string()));
                !why.empty()) {
                return CommandResult::failure(why);
            }
            state.unreal_report = nullptr;
            if (!args.value("wait", false)) return CommandResult::success({{"importing", true}, {"folder", folder}});
            state.unreal->finish();
            take_unreal_import(state);
            if (state.assets != nullptr) state.assets->finish();
            if (state.unreal_report == nullptr) return CommandResult::failure("the import left no report");
            if (!state.unreal_report->error.empty()) return CommandResult::failure(state.unreal_report->error);
            return CommandResult::success(report_json(*state.unreal_report));
        });

    add({"unreal_import_status",
         "How the import from Unreal stands: running, seconds and files written so far; or the last one's report (files that can be "
         "placed, textures, problems).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, true, {}},
        [&state, none_here](const Json&, CommandContext&) {
            if (state.unreal == nullptr) return CommandResult::failure(none_here);
            const bool running = state.unreal->running();
            Json out{{"running", running}};
            if (running) {
                out["stopping"] = state.unreal->stopping();
                out["seconds"] = std::floor(state.unreal->seconds());
                out["files_written"] = state.unreal->files_written();
            } else if (state.unreal_report != nullptr) {
                out["report"] = report_json(*state.unreal_report);
            }
            return CommandResult::success(std::move(out));
        });

    add({"show_unreal_import", "Opens File > Import from Unreal project, the window that picks a project and what to bring in. View state: not undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, false, {}},
        [&state, none_here, playing](const Json&, CommandContext&) {
            if (state.unreal == nullptr) return CommandResult::failure(none_here);
            if (playing()) return CommandResult::failure("playing: assets are brought from Unreal while editing (play off first)");
            state.show_unreal_import = true;
            return CommandResult::success({{"open", true}});
        });

    add({"stop_unreal_import", "Stops the import from Unreal that is running, Unreal with it. What was written stays, without its materials.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, false, {}},
        [&state, none_here](const Json&, CommandContext&) {
            if (state.unreal == nullptr) return CommandResult::failure(none_here);
            if (!state.unreal->running()) return CommandResult::failure("no import from Unreal is running");
            state.unreal->stop();
            return CommandResult::success({{"stopping", true}});
        });
}

} // namespace giant::editor
