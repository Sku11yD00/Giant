// The asset browser's commands (rule 7): what kinds of asset there are, the
// assets under a folder (by words and kind), and a fresh look at the files.
// Placing a model is create_entity with its path; opening a world is
// open_world: the browser runs those.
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

const char* action_name(AssetAction a) {
    switch (a) {
    case AssetAction::none: return "none";
    case AssetAction::place: return "place";
    case AssetAction::open: return "open";
    }
    return "none";
}

} // namespace

void register_asset_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"list_asset_types",
         "The kinds of asset the browser knows: name (what list_assets' type takes), label, file endings, and what "
         "double-clicking one does (place: create_entity with its mesh; open: open_world).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.assets == nullptr) return CommandResult::failure("no asset browser here");
             Json types = Json::array();
             for (const AssetType& t : state.assets->types().all()) {
                 types.push_back({{"name", t.name},
                                  {"label", t.label},
                                  {"extensions", t.extensions},
                                  {"action", action_name(t.action)},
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
                 assets.push_back({{"path", e.path}, {"name", e.name}, {"type", index.types[e.type].name}, {"bytes", e.bytes}});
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
             if (args.value("wait", false)) {
                 state.assets->finish();
                 state.assets->poll();
             }
             const AssetIndex& index = state.assets->index();
             return CommandResult::success({{"scanning", state.assets->scanning()},
                                            {"assets", index.entries.size()},
                                            {"folders", index.folders.size()}});
         }});
}

} // namespace giant::editor
