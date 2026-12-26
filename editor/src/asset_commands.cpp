// The asset browser's commands (rule 7): what kinds of asset there are, the
// assets under a folder (by words and kind), and a fresh look at the files.
// Double-clicking one runs its kind's command (a model: place_asset; a
// world: open_world); show_assets sets what the Assets panel shows;
// plan_asset_drop says what dropping one in the viewport would do.
#include "asset_index.h"
#include "editor_commands.h"
#include "viewport_pick.h"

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
         "command double-clicking one runs (empty: none; place_asset places a model or a tree, open_world opens a world), and "
         "whether one can be dropped in the viewport (drops; plan_asset_drop). actions: the commands tools added to "
         "the panel's right-click menu (\"{path}\" in args is the asset's path).",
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
                                  {"drops", static_cast<bool>(t.drop)},
                                  {"about", t.about}});
             }
             Json actions = Json::array();
             for (const AssetAction& a : state.assets->types().actions()) {
                 actions.push_back({{"label", a.label}, {"command", a.command}, {"args", a.args}, {"kinds", a.kinds}});
             }
             return CommandResult::success({{"types", std::move(types)}, {"actions", std::move(actions)}});
         }});

    add(registry,
        {"plan_asset_drop",
         "What dragging an asset from the Assets panel and letting go over the viewport would do, changing nothing: "
         "where it lands (the nearer of the first thing and the ground under a point of the view, x and y in the "
         "window's points from its top left, or along a ray: origin and direction; nothing met: in_air) and the "
         "command that does it with its arguments (run it to drop it: a model is place_asset standing there, a "
         "texture set_entity painting the thing as the map its file name says), or why it cannot (can false, label). "
         "type defaults to the kind its file ending says. While the viewport snaps (set_viewport_tool's snap), where "
         "it lands is put on the world grid (x and z; snap_position apart).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}},
                {"type", {{"type", "string"}, {"minLength", 1}, {"maxLength", 63}}},
                {"x", {{"type", "number"}, {"minimum", -100000}, {"maximum", 100000}}},
                {"y", {{"type", "number"}, {"minimum", -100000}, {"maximum", 100000}}},
                {"origin", {{"type", "array"}, {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}}, {"minItems", 3}, {"maxItems", 3}}},
                {"direction", {{"type", "array"}, {"items", {{"type", "number"}, {"minimum", -1e6}, {"maximum", 1e6}}}, {"minItems", 3}, {"maxItems", 3}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.assets == nullptr) return CommandResult::failure("no asset browser here");
             const std::string path = args["path"].get<std::string>();
             const AssetTypes& types = state.assets->types();
             const AssetType* type = nullptr;
             if (args.contains("type")) {
                 type = types.find(args["type"].get<std::string>());
                 if (type == nullptr) return CommandResult::failure("no asset type '" + args["type"].get<std::string>() + "'");
             } else if (const std::optional<u32> t = types.for_file(path.substr(path.find_last_of('/') + 1))) {
                 type = &types.all()[*t];
             } else {
                 return CommandResult::failure("no asset kind has this file ending: give type");
             }
             Ray ray;
             if (args.contains("origin") || args.contains("direction")) {
                 if (!args.contains("origin") || !args.contains("direction")) {
                     return CommandResult::failure("give origin and direction together");
                 }
                 const Json& o = args["origin"];
                 const Json& d = args["direction"];
                 const Vec3 dir = normalize_or_zero(Vec3{d[0].get<float>(), d[1].get<float>(), d[2].get<float>()});
                 if (dir == Vec3{}) return CommandResult::failure("direction is zero");
                 ray = {{o[0].get<double>(), o[1].get<double>(), o[2].get<double>()}, dir};
             } else if (args.contains("x") && args.contains("y")) {
                 if (state.window == nullptr || state.window->point_width() == 0 || state.window->point_height() == 0) {
                     return CommandResult::failure("no window: give origin and direction");
                 }
                 ray = {state.camera.position, camera_ray(state.camera, args["x"].get<float>(), args["y"].get<float>(),
                                                          static_cast<float>(state.window->point_width()),
                                                          static_cast<float>(state.window->point_height()))};
             } else {
                 return CommandResult::failure("give x and y, or origin and direction");
             }
             AssetDrop where;
             const double grid = state.tool.snap ? static_cast<double>(state.tool.snap_position) : 0.0;
             const AssetUse use = plan_asset_drop(state.scene, state.meshes, *type, path, ray, &where, grid);
             Json out{{"can", !use.command.empty()}, {"label", use.label}, {"caution", use.caution},
                      {"type", type->name}, {"point", Json::array({where.point.x, where.point.y, where.point.z})},
                      {"entity", where.entity}, {"in_air", where.in_air}};
             if (!use.command.empty()) {
                 out["command"] = use.command;
                 out["args"] = use.args;
             }
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"list_assets",
         "The asset files under the working folder (paths as entities and materials name them), from the browser's "
         "last look (rescan_assets looks again): those in `folder` (default the working folder itself) and, unless "
         "below is false, its sub-folders; whose path holds every word of `search`; of kind `type`. Returns the "
         "folder's sub-folders, the total found and one page of assets (offset, limit); `picture` on one whose tile "
         "shows a picture of its own (\"own\", set_asset_picture) or a world's snapshot from saving it (\"snapshot\").",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"folder", {{"type", "string"}, {"maxLength", 1024}}},
                {"below", {{"type", "boolean"}}},
                {"search", {{"type", "string"}, {"maxLength", 256}}},
                {"type", {{"type", "string"}, {"maxLength", 64}}},
                {"favorites", {{"type", "boolean"}, {"description", "Only favourites."}}},
                {"tag", {{"type", "string"}, {"maxLength", 32}, {"description", "Only those with this tag."}}},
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
             q.favorites = args.value("favorites", false);
             q.tag = clean_tag(args.value("tag", std::string{}));
             if (!q.type.empty() && state.assets->types().find(q.type) == nullptr) {
                 return CommandResult::failure("no asset type '" + q.type + "'; list_asset_types lists them");
             }
             const std::optional<u32> folder = index.find_folder(q.folder);
             if (!folder && !index.folders.empty()) {
                 return CommandResult::failure("no folder '" + q.folder + "' among the assets");
             }
             const AssetNotes* notes = state.asset_notes.get();
             const std::vector<u32> found = index.query(q, notes);
             const usize offset = args.value("offset", usize{0});
             const usize limit = args.value("limit", usize{200});
             Json assets = Json::array();
             for (usize i = offset; i < found.size() && i < offset + limit; ++i) {
                 const AssetEntry& e = index.entries[found[i]];
                 Json a{{"path", e.path}, {"name", std::string(e.name())}, {"type", index.types[e.type].name}, {"bytes", e.bytes}};
                 if (notes != nullptr && notes->favorite(e.path)) a["favorite"] = true;
                 if (notes != nullptr && !notes->tags_of(e.path).empty()) a["tags"] = notes->tags_of(e.path);
                 // Its tile's picture is its own (set_asset_picture) or a world's snapshot from saving it.
                 if (e.picture == AssetPicture::beside || e.picture == AssetPicture::own) a["picture"] = "own";
                 if (e.picture == AssetPicture::snapshot) a["picture"] = "snapshot";
                 assets.push_back(std::move(a));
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
         "or not, search words (\"#rock\": the tag rock), a kind (list_asset_types; \"\" any), favourites only, one tag "
         "(\"\" any), the asset picked there (its path), and tiles or a list and the tiles' size. Fields "
         "left out stay as they are. View state: not undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"folder", {{"type", "string"}, {"maxLength", 1024}}},
                {"below", {{"type", "boolean"}}},
                {"search", {{"type", "string"}, {"maxLength", 255}}},
                {"type", {{"type", "string"}, {"maxLength", 64}}},
                {"favorites", {{"type", "boolean"}}},
                {"tag", {{"type", "string"}, {"maxLength", 32}}},
                {"select", {{"type", "string"}, {"maxLength", 1024}}},
                {"tiles", {{"type", "boolean"}, {"description", "Tiles with pictures (true) or a list (false)."}}},
                {"tile_size", {{"type", "number"}, {"minimum", AssetView::k_tile_smallest}, {"maximum", AssetView::k_tile_largest},
                               {"description", "The tiles' side in font heights (the panel's Size slider, Ctrl and the mouse wheel)."}}},
                {"open_panel", {{"type", "boolean"}, {"description", "Default true; false leaves the panels as they are (the asset drawer)."}}}}}},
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
             if (args.contains("favorites")) view.query.favorites = args["favorites"].get<bool>();
             if (args.contains("tag")) view.query.tag = clean_tag(args["tag"].get<std::string>());
             if (args.contains("select")) view.selected = args["select"].get<std::string>();
             if (args.contains("tiles")) view.tiles = args["tiles"].get<bool>();
             if (args.contains("tile_size")) view.tile_size = args["tile_size"].get<float>();
             state.asset_view = std::move(view);
             if (args.value("open_panel", true)) (void)state.layout.show("Assets");
             return CommandResult::success({{"folder", state.asset_view.query.folder},
                                            {"below", state.asset_view.query.below},
                                            {"search", state.asset_view.query.search},
                                            {"type", state.asset_view.query.type},
                                            {"favorites", state.asset_view.query.favorites},
                                            {"tag", state.asset_view.query.tag},
                                            {"selected", state.asset_view.selected},
                                            {"tiles", state.asset_view.tiles},
                                            {"tile_size", state.asset_view.tile_size}});
         }});
}

} // namespace giant::editor
