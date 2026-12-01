// Footfall commands: what the steps of something grown do to the world
// (footfall_state.h). View state, not undoable.
#include "editor_commands.h"
#include "footfall_state.h"

#include "giant/core/assert.h"

#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "footfall command could not be registered");
}

Json footfalls_json(const FootfallState& f) {
    const FootfallState::Settings& s = f.settings();
    Json recent = Json::array();
    for (const FootfallState::Footfall& fall : f.recent()) {
        recent.push_back({{"id", fall.entity},
                          {"at", Json::array({fall.at.x, fall.at.y, fall.at.z})},
                          {"yaw", radians_to_degrees(fall.yaw)},
                          {"size", fall.size},
                          {"foot", fall.left ? "left" : "right"},
                          {"serial", fall.serial},
                          {"printed", fall.printed},
                          {"tiles", fall.tiles},
                          {"loosened", fall.loosened},
                          {"felled", fall.felled}});
    }
    return {{"on", s.on},
            {"least_size", s.least_size},
            {"depth", s.depth},
            {"force", s.force},
            {"per_frame", s.per_frame},
            {"print_seconds", s.print_seconds},
            {"most_tiles", s.most_tiles},
            {"sound", s.sound},
            {"shake", s.shake},
            {"count", f.count()},
            {"worked", f.worked()},
            {"printed", f.printed()},
            {"waiting", f.waiting()},
            {"dropped", f.dropped()},
            {"recent", std::move(recent)}};
}

} // namespace

void register_footfall_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_footfalls",
         "What the steps of something grown (grow) do to the world while simulating. Each foot a character "
         "`least_size` times the scene's scale or more (default 3) puts down presses a footprint into the "
         "terrain (as dent_ground: as long and wide as its foot, `depth` metres deep for each time its size, "
         "default 0.012, so 1.2 m at a hundred times; under 2 cm, none), strikes what stands there (as "
         "impact: within 0.3 m for each time its size, with half its weight landing, times `force`, default "
         "1, 60 m at most: breakable kits' pieces come loose, trees snap, characters under it are dropped as "
         "ragdolls, never the one whose step it is, the people hear it) and, from 5 times, throws up dust. A "
         "foot is put down when its joint (LeftFoot, RightFoot) comes down and slows to a stop after being lifted, "
         "whatever moves it; a walker with no such joints (a plain shape) puts one down every 0.7 m for each "
         "time its size. `per_frame` (default 1, to 4) are worked a frame; up to 32 wait, more are dropped. "
         "A print is pressed only by a foot two of the terrain's spacings wide, at most one each "
         "`print_seconds` (default 0.5), not where one of the last 64 is (a stamp in place does not dig), "
         "and not once `most_tiles` terrain tiles are dented (default 256; 0: no prints); without a print "
         "the blow still lands. Each footfall worked is heard (get_audio's `footfalls`): a thud from where it "
         "landed, slower and lower by its size to the power -0.3 (an octave down at ten times; 0.3 at most), "
         "as loud as its blow (0.05 times its impulse to the power 0.4 at 1 m: 5 at ten times, 130 at a "
         "hundred), times `sound` (default 1; 0: silent), late by its distance over the speed of sound and "
         "echoed as any sound; 4 a frame at most. While playing it shakes the player's view up and down (never "
         "where it looks): 8 mm for each time its size to the power 0.75 where it lands, a quarter of that at "
         "eight of its sizes off, 25 cm at most, times `shake` (default 1; 0: none), 9 times a second, gone "
         "in a second. Nothing lands while the game is paused. `on` false: none. Only what is given "
         "changes. View state: not undoable, not saved. Returns get_footfalls.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}}},
                {"least_size", {{"type", "number"}, {"minimum", 1}, {"maximum", 1000}}},
                {"depth", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}, {"description", "Metres for each time its size."}}},
                {"force", {{"type", "number"}, {"minimum", 0}, {"maximum", 100}}},
                {"per_frame", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4}}},
                {"print_seconds", {{"type", "number"}, {"minimum", 0}, {"maximum", 60}}},
                {"most_tiles", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4096}}},
                {"sound", {{"type", "number"}, {"minimum", 0}, {"maximum", 10}, {"description", "Times as loud."}}},
                {"shake", {{"type", "number"}, {"minimum", 0}, {"maximum", 4}, {"description", "Times the view's shake."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.footfalls == nullptr) return CommandResult::failure("footfalls are not available");
             FootfallState::Settings s = state.footfalls->settings();
             if (args.contains("on")) s.on = args["on"].get<bool>();
             if (args.contains("least_size")) s.least_size = args["least_size"].get<float>();
             if (args.contains("depth")) s.depth = args["depth"].get<float>();
             if (args.contains("force")) s.force = args["force"].get<float>();
             if (args.contains("per_frame")) s.per_frame = args["per_frame"].get<u32>();
             if (args.contains("print_seconds")) s.print_seconds = args["print_seconds"].get<float>();
             if (args.contains("most_tiles")) s.most_tiles = args["most_tiles"].get<u32>();
             if (args.contains("sound")) s.sound = args["sound"].get<float>();
             if (args.contains("shake")) s.shake = args["shake"].get<float>();
             state.footfalls->set_settings(s);
             return CommandResult::success(footfalls_json(*state.footfalls));
         }});
    add(registry,
        {"get_footfalls",
         "The footfalls of what has grown (set_footfalls): the settings (`on`, `least_size`, `depth`, `force`, "
         "`per_frame`, `print_seconds`, `most_tiles`, `sound`, `shake`), how many feet were put down (`count`), `worked`, "
         "`printed` (footprints pressed), `waiting` their turn and `dropped`, "
         "and the last 16 worked (`recent`, oldest first): `id`, `at`, `yaw` (degrees, the way the foot "
         "points), `size`, `foot` (left or right), `serial`, and what it did: `printed`, `tiles` dented, kit pieces "
         "`loosened`, trees `felled`.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.footfalls == nullptr) return CommandResult::failure("footfalls are not available");
             return CommandResult::success(footfalls_json(*state.footfalls));
         }});
}

} // namespace giant::editor
