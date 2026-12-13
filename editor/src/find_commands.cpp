// Find anything and the asset drawer (editor UI plan, piece 7), rule 7:
// find_anything (what Ctrl+P's box finds for some words, and what choosing
// each does), show_find_anything (opens the box),
// show_asset_drawer (Ctrl+Space: the Assets panel over the viewport's foot).
#include "editor_commands.h"
#include "find_anything.h"

#include "giant/core/assert.h"

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "find command could not be registered");
}

FindHit with_ahead(FindHit h, const EditorState& state) {
    for (FindStep& s : h.steps) s.args = fill_ahead(s.args, state);
    return h;
}

Json hit_json(const FindHit& h) {
    Json steps = Json::array();
    for (const FindStep& s : h.steps) steps.push_back({{"command", s.command}, {"args", s.args}});
    return {{"kind", h.kind}, {"label", h.label}, {"detail", h.detail}, {"score", h.score}, {"steps", std::move(steps)}};
}

} // namespace

void register_find_commands(ai::CommandRegistry& registry, EditorState& state) {
    add_default_find_sources(state.find_sources, registry, state);

    add(registry,
        {"find_anything",
         "What the editor's find box (Ctrl+P) finds for some words: things in the scene, assets, panels, layouts, "
         "what the Add menu places and commands, best first, each with the commands choosing it in the box runs, in "
         "order (steps; \"{id}\" in a step's args is the id the step before returned). Words match by their letters "
         "in order (\"rkbig\" finds rock_big.glb). Changes nothing.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"text"}},
              {"properties",
               {{"text", {{"type", "string"}, {"minLength", 1}, {"maxLength", 255}}},
                {"max", {{"type", "integer"}, {"minimum", 1}, {"maximum", static_cast<int>(FindAnything::k_max_hits)}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             FindAnything find;
             find.search(args["text"].get<std::string>());
             while (!find.step(state.find_sources, 1.0)) {
             }
             const usize max = args.value("max", usize{20});
             Json hits = Json::array();
             for (usize i = 0; i < find.hits().size() && i < max; ++i) {
                 // (a point ahead of the camera as it is now, so the steps can be run as they are)
                 hits.push_back(hit_json(with_ahead(find.hits()[i], state)));
             }
             return CommandResult::success({{"hits", std::move(hits)}});
         }});

    add(registry,
        {"show_find_anything",
         "Opens the editor's find box (Ctrl+P) with these words in it (default none). View state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"text", {{"type", "string"}, {"maxLength", 255}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             state.find_request = args.value("text", std::string());
             return CommandResult::success({{"open", true}});
         }});

    add(registry,
        {"show_asset_drawer",
         "Opens (or with open false, closes) the asset drawer (Ctrl+Space): the Assets panel sliding up over the foot "
         "of the viewport, as Unreal's content drawer; it closes again once the pointer clicks elsewhere or an asset "
         "is dropped in the world. View state.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"open", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const bool was = state.asset_drawer;
             state.asset_drawer = args.value("open", true);
             return CommandResult::success({{"open", state.asset_drawer}, {"was_open", was}});
         }});
}

} // namespace giant::editor
