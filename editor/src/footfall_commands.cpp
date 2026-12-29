// Footfall commands: what the steps of something grown do to the world
// (footfall_state.h). View state, not undoable.
#include "editor_commands.h"
#include "footfall_state.h"
#include "footprint_trail.h"
#include "play_state.h"

#include "giant/core/assert.h"

#include <cmath>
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

Json footfalls_json(const FootfallState& f, const PlayState* play) {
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
                          // (By its sole, shoes and all; else a person's oval times its size.)
                          {"shaped", fall.shaped},
                          {"sole", fall.sole != nullptr},
                          {"ground", {{"give", fall.ground.give}, {"rim", fall.ground.rim}, {"soften", fall.ground.soften}}},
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
            {"shaking", play != nullptr ? play->shaking() : 0.0f},
            {"count", f.count()},
            {"worked", f.worked()},
            {"printed", f.printed()},
            {"waiting", f.waiting()},
            {"dropped", f.dropped()},
            {"recent", std::move(recent)}};
}

Json footprints_json(const FootprintTrail& t) {
    const FootprintTrail::Settings& s = t.settings();
    Json newest = Json::array();
    const auto& prints = t.prints();
    for (usize k = prints.size() > 8 ? prints.size() - 8 : 0; k < prints.size(); ++k) {
        const render::Decal& d = prints[k];
        const Vec3 along = rotate(d.rotation, {1.0f, 0.0f, 0.0f});
        newest.push_back({{"at", Json::array({d.position.x, d.position.y, d.position.z})},
                          {"yaw", radians_to_degrees(std::atan2(along.x, along.z))},
                          {"length", d.size.x},
                          {"width", d.size.z},
                          {"depth", d.depth}});
    }
    return {{"on", s.on},
            {"depth", s.depth},
            {"reach", s.reach},
            {"most", s.most},
            {"most_now", t.most_now()},
            {"reach_now", t.reach_now()},
            {"prints", t.prints().size()},
            {"made", t.made()},
            {"dropped", t.dropped()},
            {"waiting", t.waiting()},
            {"pictures", t.pictures()},
            {"pictures_made", t.pictures_made()},
            {"tracked", t.tracked()},
            {"newest", std::move(newest)}};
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
         "foot is put down when its joint (LeftFoot, RightFoot, CC_Base_L_Foot...) comes down and slows to a stop after being lifted, "
         "whatever moves it; a walker with no such joints (a plain shape) puts one down every 0.7 m for each "
         "time its size. `per_frame` (default 1, to 4) are worked a frame; up to 32 wait, more are dropped. "
         "A print is pressed only by a foot two of the terrain's spacings wide, at most one each "
         "`print_seconds` (default 0.5), not where one of the last 64 is (a stamp in place does not dig), "
         "and not once `most_tiles` terrain tiles are dented (default 256; 0: no prints); without a print "
         "the blow still lands. Each footfall worked is heard (get_audio's `footfalls`): a thud from where it "
         "landed, slower and lower by its size to the power -0.2 (0.63 of the rate at ten times; 0.4 at "
         "most, from a hundred), as loud as its weight landing (0.05 times that impulse to the power 0.4 at "
         "1 m: 5 at ten times, 130 at a hundred, whatever `force` is), times `sound` (default 1; 0: silent), "
         "never over the sound's own level at the listener, late by its distance over the speed of sound and "
         "echoed as any sound; none from past 5 km. While playing it shakes the view of a player standing "
         "on the ground, up and down (never where it looks): 3 mm for each time its size to the power 0.75 "
         "where it lands, a quarter of that at four of its sizes off, none past 2 km, 6 cm at most, times `shake` (default "
         "1; 0: none, as a headset wants it), 5 times a second, down to a third each 0.35 s (`shaking`: "
         "metres left of it). Nothing lands while the game is paused. `on` false: none. Only what is given "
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
             return CommandResult::success(footfalls_json(*state.footfalls, state.play));
         }});
    add(registry,
        {"get_footfalls",
         "The footfalls of what has grown (set_footfalls): the settings (`on`, `least_size`, `depth`, `force`, "
         "`per_frame`, `print_seconds`, `most_tiles`, `sound`, `shake`), `shaking` (metres the player's view still rides by), how many feet were put down (`count`), `worked`, "
         "`printed` (footprints pressed), `waiting` their turn and `dropped`, "
         "and the last 16 worked (`recent`, oldest first): `id`, `at`, `yaw` (degrees, the way the foot "
         "points), `size`, `foot` (left or right), `serial`, `sole` (its file's foot sole was posed for it: the "
         "print takes the foot's or shoe's own shape), and what it did: `printed`, `shaped` (pressed by that sole; "
         "else a person's oval times its size), `ground` (how the ground there gave: `give` times dirt's depth, "
         "`rim` pushed up as a share of the depth, `soften` of its edge), `tiles` dented, kit pieces "
         "`loosened`, trees `felled`.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.footfalls == nullptr) return CommandResult::failure("footfalls are not available");
             return CommandResult::success(footfalls_json(*state.footfalls, state.play));
         }});
    add(registry,
        {"set_footprints",
         "Footprints too small for the terrain to hold (a person's, a character's, the player's), drawn near the camera "
         "while simulating: each a print sunk into the ground by parallax, shaped by the foot's own sole as it "
         "came down (bare toes, a flat sole, a heel's tip; the player's figure's own, else a shoe's), the ground "
         "keeping its own colour (a little darker where pressed; wet: darker and glossier; snow: bluer), "
         "`depth` metres deep for a person's foot on dirt (default 0.015; times the foot's length over 26 cm and "
         "the ground's give: snow 2.5, mud 1.6, sand 1.3, grass 0.7, gravel 0.4, rock 0.05; under 2 mm: none). "
         "Left by every animated character with foot joints within `reach` metres of the camera (default 30, 5 to "
         "150; drawn to there, fading over its last quarter) as its feet come down, unless the footfalls "
         "(set_footfalls) already press that foot into the terrain; and by the player within reach every 0.7 m "
         "walked. Drawn on the terrain alone (never on a road's mesh, a rock or a shoe standing in it); none where "
         "the sole is off the terrain, none while paused; those left past reach are dropped. `most` (default 512, to 4096; 0: none) are kept, the oldest go "
         "first. Playing at the Medium graphics level: half as many, within three quarters of reach; Low: a quarter, "
         "within half (`most_now`, `reach_now`). One picture a sole a depth (48 kept), one new a frame. `on` false: none. Only what is given "
         "changes. View state: not undoable, not saved; stopping the simulation clears them. Returns get_footprints.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}, {"description", "Off: nobody leaves small footprints."}}},
                {"depth", {{"type", "number"}, {"minimum", 0}, {"maximum", 0.5}, {"description", "Metres, a person's foot on dirt."}}},
                {"reach", {{"type", "number"}, {"minimum", 5}, {"maximum", 150}, {"description", "Metres from the camera within which prints are left and drawn; they fade over the last quarter."}}},
                {"most", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4096}, {"description", "How many prints are kept; the oldest go first. 0: none."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.footprints == nullptr) return CommandResult::failure("footprints are not available");
             FootprintTrail::Settings s = state.footprints->settings();
             if (args.contains("on")) s.on = args["on"].get<bool>();
             if (args.contains("depth")) s.depth = args["depth"].get<float>();
             if (args.contains("reach")) s.reach = args["reach"].get<float>();
             if (args.contains("most")) s.most = args["most"].get<u32>();
             state.footprints->set_settings(s);
             return CommandResult::success(footprints_json(*state.footprints));
         }});
    add(registry,
        {"get_footprints",
         "The small footprints drawn near the camera (set_footprints): the settings (`on`, `depth`, `reach`, "
         "`most`), how many are kept (`prints`), `made` ever, `dropped` (no picture to be had, or too many "
         "waiting), `waiting` for their picture, `pictures` kept and `pictures_made` ever, and the characters "
         "within reach followed (`tracked`), and the newest 8 (`newest`, oldest first: `at`, `yaw` degrees the way "
         "its toes point, its box's `length` and `width`, `depth`).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.footprints == nullptr) return CommandResult::failure("footprints are not available");
             return CommandResult::success(footprints_json(*state.footprints));
         }});
}

} // namespace giant::editor
