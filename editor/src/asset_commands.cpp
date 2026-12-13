// The asset browser's commands (rule 7): what kinds of asset there are, the
// assets under a folder (by words and kind), and a fresh look at the files.
// Double-clicking one runs its kind's command (a model: create_entity; a
// world: open_world); show_assets sets what the Assets panel shows.
#include "asset_index.h"
#include "editor_commands.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <filesystem>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "asset command could not be registered");
}

} // namespace

void register_asset_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"list_asset_types",
         "The kinds of asset the browser knows: name (what list_assets' type takes), label, file endings, and the "
         "command double-clicking one runs (empty: none; create_entity places a model, open_world opens a world).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.assets == nullptr) return CommandResult::failure("no asset browser here");
             Json types = Json::array();
             for (const AssetType& t : state.assets->types().all()) {
                 types.push_back({{"name", t.name},
                                  {"label", t.label},
                                  {"extensions", t.extensions},
                                  {"command", t.command},
                                  {"about", t.about}});
             }
             return CommandResult::success({{"types", std::move(types)}});
         }});

    add(registry,
        {"list_assets",
         "The asset files under the working folder (paths as entities and materials name them), from the browser's "
         "last look (rescan_assets looks again): those in `folder` (default the working folder itself) and, unless "
         "below is false, its sub-folders; whose path holds every word of `search`; of kind `type`. Returns the "
         "folder's sub-folders, the total found and one page of assets (offset, limit).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"folder", {{"type", "string"}, {"maxLength", 1024}}},
                {"below", {{"type", "boolean"}}},
                {"search", {{"type", "string"}, {"maxLength", 256}}},
                {"type", {{"type", "string"}, {"maxLength", 64}}},
                {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", 10000000}}},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 5000}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.assets == nullptr) return CommandResult::failure("no asset browser here");
             if (!state.assets->asked()) { // (no look at the files yet: one starts, rescan_assets waits for it)
                 std::error_code error;
                 const std::filesystem::path root = std::filesystem::current_path(error);
                 if (!error) state.assets->rescan(root);
             }
             const AssetIndex& index = state.assets->index();
             AssetQuery q;
             q.folder = args.value("folder", std::string{});
             q.below = args.value("below", true);
             q.search = args.value("search", std::string{});
             q.type = args.value("type", std::string{});
             if (!q.type.empty() && state.assets->types().find(q.type) == nullptr) {
                 return CommandResult::failure("no asset type '" + q.type + "'; list_asset_types lists them");
             }
             const std::optional<u32> folder = index.find_folder(q.folder);
             if (!folder && !index.folders.empty()) {
                 return CommandResult::failure("no folder '" + q.folder + "' among the assets");
             }
             const std::vector<u32> found = index.query(q);
             const usize offset = args.value("offset", usize{0});
             const usize limit = args.value("limit", usize{200});
             Json assets = Json::array();
             for (usize i = offset; i < found.size() && i < offset + limit; ++i) {
                 const AssetEntry& e = index.entries[found[i]];
                 assets.push_back({{"path", e.path}, {"name", std::string(e.name())}, {"type", index.types[e.type].name}, {"bytes", e.bytes}});
             }
             Json folders = Json::array();
             if (folder) {
                 for (const u32 f : index.folders[*folder].folders) {
                     folders.push_back({{"path", index.folders[f].path}, {"assets", index.folders[f].assets}});
                 }
             }
             return CommandResult::success({{"total", found.size()},
                                            {"assets", std::move(assets)},
                                            {"folders", std::move(folders)},
                                            {"scanning", state.assets->scanning()},
                                            {"scanned", state.assets->version() > 0},
                                            {"truncated", index.truncated}});
         }});

    add(registry,
        {"rescan_assets",
         "Looks at the files under the working folder again (on a worker; the browser shows the new list when it is "
         "done). wait: returns once it is (the editor pauses meanwhile: for scripts and tests).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"wait", {{"type", "boolean"}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.assets == nullptr) return CommandResult::failure("no asset browser here");
             std::error_code error;
             const std::filesystem::path root = std::filesystem::current_path(error);
             if (error) return CommandResult::failure("the working folder cannot be read: " + error.message());
             state.assets->rescan(root);
             if (args.value("wait", false)) state.assets->finish();
             const AssetIndex& index = state.assets->index();
             return CommandResult::success({{"scanning", state.assets->scanning()},
                                            {"assets", index.entries.size()},
                                            {"folders", index.folders.size()}});
         }});

    add(registry,
        {"show_assets",
         "Sets what the Assets panel shows and opens it: a folder (\"\" the working folder), sub-folders' assets too "
         "or not, search words, a kind (list_asset_types; \"\" any), and the asset picked there (its path). Fields "
         "left out stay as they are. View state: not undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"folder", {{"type", "string"}, {"maxLength", 1024}}},
                {"below", {{"type", "boolean"}}},
                {"search", {{"type", "string"}, {"maxLength", 255}}},
                {"type", {{"type", "string"}, {"maxLength", 64}}},
                {"select", {{"type", "string"}, {"maxLength", 1024}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.assets == nullptr) return CommandResult::failure("no asset browser here");
             AssetView view = state.asset_view;
             if (args.contains("folder")) {
                 view.query.folder = args["folder"].get<std::string>();
                 while (!view.query.folder.empty() && view.query.folder.back() == '/') view.query.folder.pop_back();
                 if (state.assets->version() > 0 && !state.assets->index().find_folder(view.query.folder)) {
                     return CommandResult::failure("no folder '" + view.query.folder + "' among the assets");
                 }
             }
             if (args.contains("type")) {
                 view.query.type = args["type"].get<std::string>();
                 if (!view.query.type.empty() && state.assets->types().find(view.query.type) == nullptr) {
                     return CommandResult::failure("no asset type '" + view.query.type + "'; list_asset_types lists them");
                 }
             }
             if (args.contains("below")) view.query.below = args["below"].get<bool>();
             if (args.contains("search")) view.query.search = args["search"].get<std::string>();
             if (args.contains("select")) view.selected = args["select"].get<std::string>();
             state.asset_view = std::move(view);
             (void)state.layout.set_open("Assets", true);
             return CommandResult::success({{"folder", state.asset_view.query.folder},
                                            {"below", state.asset_view.query.below},
                                            {"search", state.asset_view.query.search},
                                            {"type", state.asset_view.query.type},
                                            {"selected", state.asset_view.selected}});
         }});
}

} // namespace giant::editor
