// Navigation commands: where people can walk (nav_state.h) and the way
// from one place to another over it. View state, not undoable.
#include "editor_commands.h"
#include "nav_state.h"
#include "play_state.h"
#include "walker_state.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "nav command could not be registered");
}

Json point_schema(const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

DVec3 point_of(const Json& p) { return {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()}; }
Json dvec(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }

} // namespace

namespace {

Json link_json(EditorState& state, const world::NavLink& l) {
    Json one{{"name", l.name},
             {"from", dvec(l.from)},
             {"to", dvec(l.to)},
             {"both_ways", l.both_ways},
             {"together", l.together},
             {"clip", l.clip},
             {"kind", world::to_string(l.kind)},
             {"cost", l.cost},
             {"enabled", l.enabled},
             {"length", std::hypot(l.to.x - l.from.x, l.to.z - l.from.z)}};
    // Whether each end stands on walkable ground, where the map is built there (null: not built).
    if (state.nav != nullptr) {
        const auto stands = [&](const DVec3& p) -> Json {
            const nav::NavMap::Sample s = state.nav->map().at(p.x, p.z, p.y);
            if (!s.built) return nullptr;
            return s.walkable;
        };
        one["stands"] = Json{{"from", stands(l.from)}, {"to", stands(l.to)}};
    }
    return one;
}

Json links_report(EditorState& state, const Json& args = Json::object()) {
    const usize limit = args.value("limit", usize{100});
    const usize offset = args.value("offset", usize{0});
    const std::string only = args.value("name", std::string());
    Json links = Json::array();
    usize shown = 0;
    for (usize i = 0; i < state.scene.nav_links.size(); ++i) {
        const world::NavLink& l = state.scene.nav_links[i];
        if (!only.empty()) {
            if (l.name == only) links.push_back(link_json(state, l));
            continue;
        }
        if (i < offset || shown >= limit) continue;
        links.push_back(link_json(state, l));
        ++shown;
    }
    Json out{{"links", std::move(links)}, {"count", state.scene.nav_links.size()}, {"most", world::k_max_nav_links}};
    if (state.walkers != nullptr) out["crossed"] = state.walkers->crossed();
    return out;
}

void put_links(EditorState& state, CommandContext& context, std::vector<world::NavLink> to) {
    std::vector<world::NavLink> before = state.scene.nav_links;
    state.scene.nav_links = to;
    if (state.nav != nullptr) state.nav->follow_links(state.scene);
    context.record(whole_change(
        state, "nav links",
        [&state, before = std::move(before)] {
            state.scene.nav_links = before;
            if (state.nav != nullptr) state.nav->follow_links(state.scene);
        },
        [&state, to = std::move(to)] {
            state.scene.nav_links = to;
            if (state.nav != nullptr) state.nav->follow_links(state.scene);
        }));
}

// One link put at `index` in place of the one there (`before`; none: added there) or taken out
// (`after` none); the undo history keeps that link alone, not the list.
void put_link(EditorState& state, CommandContext& context, usize index, std::optional<world::NavLink> before,
              std::optional<world::NavLink> after) {
    if (state.play != nullptr && state.play->playing()) {
        // (A bridge a script raises and lowers each second: the list once is enough to put all of it back.)
        std::vector<world::NavLink> list = state.scene.nav_links;
        const auto at = list.begin() + static_cast<std::ptrdiff_t>(std::min(index, list.size()));
        if (before && after) *at = *std::move(after);
        else if (after) list.insert(at, *std::move(after));
        else if (before) list.erase(at);
        put_links(state, context, std::move(list));
        return;
    }
    const auto apply = [&state, index](const std::optional<world::NavLink>& from, const std::optional<world::NavLink>& to) {
        std::vector<world::NavLink>& links = state.scene.nav_links;
        if (index > links.size()) return;
        const auto at = links.begin() + static_cast<std::ptrdiff_t>(index);
        if (from && to && index < links.size()) links[index] = *to;
        else if (!from && to) links.insert(at, *to);
        else if (from && !to && index < links.size()) links.erase(at);
        if (state.nav != nullptr) state.nav->follow_links(state.scene);
    };
    apply(before, after);
    context.record(again_change(
        state, [apply, before, after] { apply(after, before); }, [apply, before, after] { apply(before, after); }));
}

Json nav_view_json(const NavLinkView& v) {
    return {{"links", v.links}, {"distance", v.distance}, {"max_links", v.max_links}, {"drawn", v.drawn}, {"lines", v.lines}};
}

Json link_name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}; }

} // namespace

void register_nav_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_nav_link",
         "Makes or changes a nav link, by `name`: a way for walkers the ground does not give, from `from` to `to` "
         "([x, y, z] world metres: where one stands at each end; the ground's own height there is what the walkers "
         "use, the y given is not), 1 to 64 m apart over the ground. `kind` says how a walker crosses: jump (default: "
         "a hop in an arc, over a gap or up onto a ledge), drop (a step off and a fall: down a ledge; taken upwards, "
         "with `both_ways`, it is climbed), climb (straight along it at half its walking pace: a ladder, a rope). "
         "`both_ways` (default false: taken from `from` only). `together` (default false): walkers cross one at a "
         "time, whichever way each goes, the rest waiting their turn at its ends (a ladder, a plank, a rope); true: "
         "any number at once (a wide gap a crowd leaps). `clip` (default \"\"): the clip a walker's "
         "character plays while it crosses, by name in its own file; \"\": the clip named as the way it crosses "
         "(jump, drop or climb: a drop taken upwards is a climb) if its file has one. A jump or a drop plays it once, "
         "fitted to the crossing's time; a climb plays it round (a clip named here goes round on a climb link, either "
         "way). A character whose file has no such clip, or that is not animated now, is moved as it stands; one "
         "whose animation a command plays, or whose pose a ragdoll holds, keeps that (get_walker `crossing.clip` "
         "tells). Its own animation shows again after; morphs held by set_morphs stay held. `cost` (0 to 10000, default 0): metres counted on top "
         "of its length, so walkers take it only where the way round is that much longer. `enabled` false: as if it "
         "were not there (a drawbridge up). Paths (find_path, walk_to, followers) take a link as they take a step, "
         "short ways and long; each end must be on walkable ground to be used (get_nav_links `stands`). With links a "
         "way found may be a little longer than the shortest there is. People on their routes between places walk "
         "the roads, not the links. Walkers on a way already found keep it. A walker crossing is moved along the "
         "link whatever stands in between (walls do not stop it), then walks on; it waits up to 3 s for one walking "
         "where it would land; a giant that strides does not use links. At most 4096 links. Fields left out of a "
         "change stay; a new link needs `from` and `to`. Saved with the scene or world. Undoable. Returns the link "
         "as get_nav_links shows it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", link_name_schema()},
                {"from", point_schema("World metres [x, y, z].")},
                {"to", point_schema("World metres [x, y, z].")},
                {"kind", {{"type", "string"}, {"enum", {"jump", "drop", "climb"}}}},
                {"both_ways", {{"type", "boolean"}}},
                {"together", {{"type", "boolean"}}},
                {"clip", {{"type", "string"}, {"maxLength", world::k_max_name_bytes}}},
                {"cost", {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_nav_link_cost}}},
                {"enabled", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             const std::vector<world::NavLink>& have = state.scene.nav_links;
             const auto at = std::find_if(have.begin(), have.end(), [&](const world::NavLink& o) { return o.name == name; });
             const usize index = static_cast<usize>(at - have.begin());
             std::optional<world::NavLink> before;
             world::NavLink l;
             if (at == have.end()) {
                 if (!args.contains("from") || !args.contains("to")) return CommandResult::failure("a new link needs `from` and `to`");
                 if (have.size() >= world::k_max_nav_links) {
                     return CommandResult::failure("there are " + std::to_string(world::k_max_nav_links) + " links already (the most): remove one");
                 }
                 l.name = name;
             } else {
                 before = *at;
                 l = *at;
             }
             if (args.contains("from")) l.from = point_of(args["from"]);
             if (args.contains("to")) l.to = point_of(args["to"]);
             if (args.contains("kind")) l.kind = *world::nav_link_kind_from_string(args["kind"].get<std::string>());
             if (args.contains("both_ways")) l.both_ways = args["both_ways"].get<bool>();
             if (args.contains("together")) l.together = args["together"].get<bool>();
             if (args.contains("clip")) l.clip = args["clip"].get<std::string>();
             if (args.contains("cost")) l.cost = args["cost"].get<float>();
             if (args.contains("enabled")) l.enabled = args["enabled"].get<bool>();
             if (std::string problem = world::nav_link_problem(l); !problem.empty()) return CommandResult::failure(std::move(problem));
             const world::NavLink made = l;
             if (!before || !(*before == l)) put_link(state, context, index, std::move(before), std::move(l));
             return CommandResult::success(link_json(state, made));
         }});
    add(registry,
        {"remove_nav_link",
         "Takes a nav link away (set_nav_link) by `name`, or every link with `all` true. Undoable. Returns "
         "get_nav_links's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"name", link_name_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (args.value("all", false)) {
                 if (args.contains("name")) return CommandResult::failure("give `name` or `all`, not both");
                 if (!state.scene.nav_links.empty()) put_links(state, context, {});
             } else {
                 if (!args.contains("name")) return CommandResult::failure("give the link's `name` (or `all` true)");
                 const std::string name = args["name"].get<std::string>();
                 const std::vector<world::NavLink>& have = state.scene.nav_links;
                 const auto at = std::find_if(have.begin(), have.end(), [&](const world::NavLink& o) { return o.name == name; });
                 if (at == have.end()) return CommandResult::failure("there is no link '" + name + "'");
                 const usize index = static_cast<usize>(at - have.begin());
                 world::NavLink before = *at;
                 put_link(state, context, index, std::move(before), std::nullopt);
             }
             return CommandResult::success(links_report(state));
         }});
    add(registry,
        {"get_nav_links",
         "The nav links (set_nav_link), in the order they were made: each one's from, to, kind, both_ways, cost, "
         "enabled, `length` (metres over the ground) and `stands` {from, to}: whether that end is on walkable ground "
         "(null: the map is not built there yet; find_path there builds it). `name`: that link only; else `limit` "
         "(default 100) from `offset`. With them `count`, `most` and `crossed` (links walkers have crossed since the "
         "editor started).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", link_name_schema()},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", world::k_max_nav_links}}},
                {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_nav_links}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("name")) {
                 const std::string name = args["name"].get<std::string>();
                 if (std::none_of(state.scene.nav_links.begin(), state.scene.nav_links.end(),
                                  [&](const world::NavLink& l) { return l.name == name; })) {
                     return CommandResult::failure("there is no link '" + name + "'");
                 }
             }
             return CommandResult::success(links_report(state, args));
         }});
    add(registry,
        {"find_path",
         "The way a person walks from `from` to `to` (world metres; heights are ignored: each end stands "
         "on the walkable ground within 2 m of it). Walkable ground is where the slope is at most 40 "
         "degrees, with 1.8 m head room, kept 0.35 m from what stands in the way (fixed cubes, spheres, "
         "planes, meshes, kit pieces, scatter tree trunks); steps up to 0.4 m are walked up. The tiles it "
         "needs (64 m cells) are built now, at most `max_tiles` (default 64). Returns `state` (found, "
         "failed with a `reason`, or missing: it needed more tiles than it may build, `missing` the cell), "
         "`path` (corners [x, y, z] where one stands, start to end), `length` (metres along it), `stale` "
         "(true: it crosses a tile older than the scene there that it could not build again within "
         "max_tiles), `nodes` (samples looked at) and `tiles_built`. A way of 128 m or more is searched "
         "over the tiles' coarse maps first (8 m blocks of ground one can walk through), then over the "
         "samples along that way only (`long`: true, `regions`: the blocks' regions looked at), so a way "
         "across kilometres is found in the time a short one takes, as long as the tiles it crosses may be "
         "built (a 2 km way crosses about 100: raise `max_tiles`). Where the way takes a nav link "
         "(set_nav_link), `links` lists each: {corner: the path corner at its far end (the one before is "
         "where it is taken from), name}. Hidden fixed bodies stand in the way "
         "(they collide); scatter trees count only where the scatter is placed (near the camera).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"from", "to"})},
              {"properties",
               {{"from", point_schema("World metres [x, y, z].")},
                {"to", point_schema("World metres [x, y, z].")},
                {"max_tiles", {{"type", "integer"}, {"minimum", 0}, {"maximum", 512},
                               {"description", "Tiles it may build now (default 64)."}}}}}},
         false, // follows the scene's latest edits first (view state)
         [&state](const Json& args, CommandContext&) {
             if (state.nav == nullptr) return CommandResult::failure("navigation is not available");
             state.nav->follow(state.scene, state.scene.untaken_changes());
             const u32 max_tiles = args.contains("max_tiles") ? args["max_tiles"].get<u32>() : 64u;
             u32 built = 0;
             bool stale = false;
             const std::unique_ptr<nav::PathSearch> search = state.nav->find_path_now(
                 state.scene, point_of(args["from"]), point_of(args["to"]), max_tiles, &built, &stale);
             Json out = {{"state", nav::to_string(search->state())},
                         {"nodes", search->nodes()},
                         {"long", search->long_trip()},
                         {"regions", search->coarse_nodes()},
                         {"tiles_built", built}};
             if (search->state() == nav::SearchState::found) {
                 Json path = Json::array();
                 for (const DVec3& p : search->path()) path.push_back(dvec(p));
                 out["path"] = std::move(path);
                 Json links = Json::array();
                 for (usize k = 0; k < search->path_links().size(); ++k) {
                     const u32 id = search->path_links()[k];
                     if (id == nav::k_no_link) continue;
                     links.push_back(Json{{"corner", k}, {"name", id < state.scene.nav_links.size() ? state.scene.nav_links[id].name : std::string()}});
                 }
                 if (!links.empty()) out["links"] = std::move(links);
                 out["length"] = search->length();
                 out["stale"] = stale;
             } else if (search->state() == nav::SearchState::failed) {
                 out["reason"] = search->reason();
             } else if (search->state() == nav::SearchState::missing) {
                 out["missing"] = Json::array({search->missing_tile().x, search->missing_tile().z});
             }
             return CommandResult::success(std::move(out));
         }});
    add(registry,
        {"set_nav_view",
         "How nav links are drawn in the editor's viewport: `links` (default true) draws each link the way a walker "
         "crosses it from `from` (a jump's arc, a drop's walk off the edge and fall, a climb's straight line) with an arrow head where "
         "it lands (both ends when taken both ways), a tick at each end and, within 40 m, its name; yellow jumps, "
         "orange drops, blue climbs, grey when switched off. `distance` (1 to 5000 m, default 150): how far from "
         "the camera (to a link's nearest end or its middle) links are drawn, fading over the last third. `max_links` (0 to 4096, default 512): drawn at "
         "most. Never drawn while playing. View state: not saved, not undoable. Fields left out stay. Returns "
         "what get_nav_view does.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"links", {{"type", "boolean"}}},
                {"distance", {{"type", "number"}, {"minimum", 1}, {"maximum", NavLinkView::k_max_distance}}},
                {"max_links", {{"type", "integer"}, {"minimum", 0}, {"maximum", NavLinkView::k_max_links}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             NavLinkView& v = state.nav_view;
             if (args.contains("links")) v.links = args["links"].get<bool>();
             if (args.contains("distance")) v.distance = args["distance"].get<float>();
             if (args.contains("max_links")) v.max_links = args["max_links"].get<u32>();
             return CommandResult::success(nav_view_json(v));
         }});
    add(registry,
        {"get_nav_view",
         "How nav links are drawn in the editor's viewport (set_nav_view): `links`, `distance`, `max_links`, and "
         "what the last frame drew: `drawn` links in `lines` lines (0 while playing, or with no window).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(nav_view_json(state.nav_view)); }});
    add(registry,
        {"get_nav",
         "The walkable map: tiles built (64 m cells, 128 x 128 samples 0.5 m apart), being built, stale "
         "(waiting to be built again after what they were built from changed), built ever, searches "
         "running (`searches_waiting`: of them, those waiting for a tile to be built), and the settings (max_slope_degrees, step_height, clearance, agent_radius, wade_depth: "
         "water that deep over the ground is swum at five times the cost of walking, so paths go round "
         "it where they can; shallower is waded). With "
         "`point` (world metres [x, y, z]): its tile built now if it is not (or is stale), and whether "
         "one can stand there (`walkable`; `deep`: by swimming), the height one stands at (`height`, null: no ground) and how "
         "many of the tile's samples are walkable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"point", point_schema("World metres [x, y, z].")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.nav == nullptr) return CommandResult::failure("navigation is not available");
             NavState& nav = *state.nav;
             nav.follow(state.scene, state.scene.untaken_changes());
             const nav::NavSettings& s = nav.settings();
             Json out = {{"tiles", nav.map().size()},
                         {"building", nav.building()},
                         {"stale", nav.stale()},
                         {"tiles_built", nav.tiles_built()},
                         {"searches", nav.searches()},
                         {"searches_waiting", nav.searches_waiting()},
                         {"settings",
                          {{"max_slope_degrees", s.max_slope_degrees},
                           {"step_height", s.step_height},
                           {"clearance", s.clearance},
                           {"agent_radius", s.agent_radius},
                           {"wade_depth", s.wade_depth}}}};
             if (args.contains("point")) {
                 const DVec3 p = point_of(args["point"]);
                 const world::CellCoord cell = world::cell_of(p);
                 const nav::NavTile* tile = nav.tile_now(state.scene, cell);
                 const nav::NavMap::Sample at = nav.map().at(p.x, p.z, p.y);
                 out["point"] = {{"cell", Json::array({cell.x, cell.z})},
                                 {"walkable", at.walkable},
                                 {"deep", at.deep},
                                 {"floors", tile != nullptr ? tile->floors.size() : usize{0}},
                                 {"height", std::isfinite(at.height) ? Json(at.height) : Json(nullptr)},
                                 {"tile_walkable", tile != nullptr ? tile->walkable_count : 0}};
             }
             return CommandResult::success(std::move(out));
         }});
}

} // namespace giant::editor
