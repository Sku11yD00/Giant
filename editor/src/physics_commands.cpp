// Physics commands: simulating the scene's bodies (a play button: view
// state, not undoable), walking it as the player (play mode) and asking the
// physics world what is where.
#include "explosives.h"
#include "break_effects.h"
#include "fire_state.h"
#include "smoke_state.h"
#include "editor_commands.h"
#include "road_bake.h"
#include "scatter_placer.h"
#include "audio_state.h"
#include "game_menus.h"
#include "game_saves.h"
#include "mesh_collision.h"
#include "physics_state.h"
#include "wet_characters.h"
#include "hit_targets.h"
#include "lakes_filling.h"
#include "mesh_library.h"
#include "people_senses.h"
#include "play_state.h"
#include "river_below.h"
#include "walker_state.h"
#include "water_wake.h"
#include "world_streaming.h"
#include "rope_state.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_set>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "physics command could not be registered");
}

Json triple(double limit, const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", -limit}, {"maximum", limit}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

// A game's damage shown: the world's kept damage is not what the bodies and trees show, so not kept or cleared now.
constexpr const char* k_game_shown =
    "a game's damage is shown over the world's (a game save loaded): keeping or clearing it now would mix "
    "the two; stop the game first";

// A game's damage or ground shown (or a loaded game's ground waiting for its tile).
bool game_shown(const EditorState& state) {
    return !state.scene.game_damage().empty() ||
           (state.physics != nullptr && !state.physics->game_ground().ours_tiles(state.scene.terrain).empty()) ||
           (state.saves != nullptr && state.saves->ground_waiting() > 0);
}

// The scene's kept damage (and the game's, shown over it), and what of it is applied now.
Json kept_json(const world::Scene& scene, const sim::ScenePhysicsStats& s, const sim::ForestStats& f) {
    const auto totals = [](const world::Damage& layer) {
        usize cells = 0, kits = 0, pieces = 0, trees = 0;
        for (const auto& [c, d] : layer) {
            cells += d.empty() ? 0u : 1u;
            kits += d.kits.size();
            for (const world::KeptKit& k : d.kits) pieces += k.pieces.size();
            trees += d.trees.size();
        }
        return Json{{"cells", cells}, {"kits", kits}, {"pieces", pieces}, {"trees", trees}};
    };
    Json out = totals(scene.damage());
    out["game"] = totals(scene.game_damage());
    out["pieces_down"] = s.kept_pieces;
    out["trees_down"] = f.kept;
    return out;
}

// What is wet (WetThings), the wettest first (64 at most).
Json wet_json(const PhysicsState& p, const WetCharacters* own) {
    std::vector<const WetThings::Wet*> list;
    for (const auto& [key, w] : p.wet().things()) list.push_back(&w);
    std::sort(list.begin(), list.end(), [](const WetThings::Wet* a, const WetThings::Wet* b) {
        if (a->amount != b->amount) return a->amount > b->amount;
        if (a->line != b->line) return a->line > b->line;
        return a->body != b->body ? a->body < b->body : a->character < b->character;
    });
    Json things = Json::array();
    for (usize i = 0; i < list.size() && i < 64; ++i) {
        const WetThings::Wet& w = *list[i];
        const bool character = w.character != sim::k_no_character;
        // (A walker's entity is its character body's user; the player's is 0.)
        const u64 entity = character ? p.world().user(p.world().character_body(w.character)) : p.entity_of(w.body);
        things.push_back({{"entity", entity},
                          {"body", w.body},
                          {"character", character},
                          {"player", character && entity == 0},
                          {"line", w.line},
                          {"amount", w.amount},
                          {"in_water", w.in_water}});
    }
    // The characters, each wet by itself (WetCharacters).
    Json characters = Json::array();
    if (own != nullptr) {
        for (const auto& [id, w] : own->all(p.wet().dry_seconds)) {
            if (characters.size() >= 64) break;
            characters.push_back({{"entity", id}, {"line", w.line}, {"since", w.since}, {"in_water", w.in_water}, {"rain", w.rain},
                                  {"rain_since", w.rain_since}, {"snow", w.snow}, {"frost", w.frost}});
        }
    }
    return {{"count", p.wet().size()},
            {"in_water", p.wet().in_water()},
            {"dry_seconds", p.wet().dry_seconds},
            {"drips", p.drips().on},
            {"dripping", p.drips().dripping()},
            {"drops", p.drips().drops()},
            {"marks", p.drips().marks()},
            {"things", things},
            {"characters", characters}};
}

Json marks_json(const PhysicsState& p) {
    const DamageMarks& m = p.marks();
    const std::array<u32, DamageMarks::k_kinds> n = m.count();
    Json out{{"on", m.settings.on}, {"most", m.settings.most}, {"count", m.size()}};
    for (usize k = 0; k < n.size(); ++k) out[to_string(static_cast<DamageMarks::Kind>(k))] = n[k];
    return out;
}

// The shapes made for meshes to collide with.
Json mesh_shapes_json(const PhysicsState& p, const sim::ScenePhysicsStats& s) {
    if (p.mesh_shapes() == nullptr) return nullptr;
    const MeshCollision::Stats m = p.mesh_shapes()->stats();
    return {{"meshes", m.meshes},       {"shapes", m.shapes},   {"triangles", m.triangles}, {"waiting", m.waiting},
            {"entities_waiting", s.meshes_waiting}, {"failed", m.failed}, {"seconds", m.seconds},     {"longest", m.longest}};
}

Json physics_json(const EditorState& state) {
    const PhysicsState& p = *state.physics;
    const sim::PhysicsStats w = p.world().stats();
    const sim::ScenePhysicsStats s = p.bodies().stats();
    const sim::ForestStats f = p.forest().stats();
    const sim::DustStats d = p.dust().stats();
    return {{"simulating", p.simulating()},
            {"clock", state.simulate_clock && p.simulating()},
            {"bodies", w.bodies},
            {"active", w.active},
            {"steps", w.steps},
            {"dropped_steps", w.dropped},
            {"last_step_ms", w.last_step_ms},
            {"fallen", w.fallen},
            {"fall_floor", p.world().fall_floor() ? Json(*p.world().fall_floor()) : Json(nullptr)},
            {"entity_bodies", s.entity_bodies},
            {"dynamic_bodies", s.dynamic_bodies},
            {"driven", p.driven()},
            {"ground_tiles", s.tile_bodies},
            {"not_colliding", s.not_colliding},
            {"mesh_shapes", mesh_shapes_json(p, s)},
            {"refused", s.refused},
            {"waiting", s.waiting},
            {"ground_waiting", s.tiles_waiting},
            {"ground_leaving", s.tiles_leaving},
            {"moved", s.posed},
            {"broken_kits", s.broken_kits},
            {"joined", s.joined},
            {"loose_pieces", s.loose_pieces},
            {"held", s.firm},
            {"rubble", s.rubble},
            {"rubble_flying", s.flying},
            {"struck_waiting", s.struck},
            {"straining", s.straining},
            {"joints_gave", s.bonds_gave},
            {"chunks", s.chunks},
            {"bends", s.bends},
            {"bends_torn", s.bends_torn},
            {"strikers", p.world().strikers()},
            {"blows", {{"footfall", p.blow_count(PhysicsState::BlowKind::footfall)},
                       {"limb", p.blow_count(PhysicsState::BlowKind::limb)}}},
            {"trees", {{"trunks", f.trunks},
                       {"waiting", f.waiting},
                       {"falling", f.falling},
                       {"spin", f.spin},
                       {"spin_peak", f.spin_peak},
                       {"fallen", f.fallen},
                       {"chopped", f.chopped},
                       {"snapped", f.snapped},
                       {"logs", f.logs},
                       {"broken", f.broken},
                       {"unbroken", f.unbroken},
                       {"regrown", f.regrown},
                       {"laid", f.laid},
                       {"refused", f.refused},
                       {"queued", f.queued},
                       {"tipping", f.tipping},
                       {"shrugged", f.shrugged}}},
            {"ground",
             {{"dents", p.ground().dents()}, {"tiles", p.ground().tiles()}, {"game", p.game_ground().tiles()},
              {"away", p.ground().away_tiles() + p.game_ground().away_tiles()}}},
            {"kept", kept_json(state.scene, s, f)},
            {"dust", {{"puffs", d.puffs}, {"emitted", d.emitted}, {"merged", d.merged}, {"dropped", d.dropped},
                      {"events_dropped", d.events_dropped}}},
            {"moving_water", moving_water_json(state)},
            {"wet", wet_json(p, state.wet_characters)},
            {"marks", marks_json(p)}};
}

// Where a command aims from and which way: as given, else the camera's. False: a zero direction.
bool aimed(const EditorState& state, const Json& args, DVec3& origin, Vec3& direction) {
    origin = state.camera.position;
    direction = rotate(quat_from_euler({state.camera.pitch_degrees, state.camera.yaw_degrees, 0.0f}), Vec3{0.0f, 0.0f, -1.0f});
    if (args.contains("origin")) {
        const Json& o = args["origin"];
        origin = {o[0].get<double>(), o[1].get<double>(), o[2].get<double>()};
    }
    if (args.contains("direction")) {
        const Json& d = args["direction"];
        const double dx = d[0].get<double>(), dy = d[1].get<double>(), dz = d[2].get<double>();
        const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(length > 1e-9)) return false;
        direction = {static_cast<float>(dx / length), static_cast<float>(dy / length), static_cast<float>(dz / length)};
    }
    return true;
}

// Steps a command runs between frames: what hangs from ropes is held back in them too (those tied since the
// last frame as well), their other ends where they were last drawn.
void hold_ropes(EditorState& state) {
    if (state.ropes == nullptr) return;
    state.ropes->catch_up(state.scene, state.scene.untaken_changes());
    const RopeState::Poses* const poses[] = {&state.physics->poses()};
    state.ropes->follow_ties(state.scene, poses, true);
    state.physics->world().set_tethers(state.ropes->tethers(state.scene, state.physics->bodies()));
}

CommandResult no_physics() { return CommandResult::failure("physics is not available"); }

Json vec(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }
Json vec(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }

Explosives::Power power_of(const Json& args) {
    Explosives::Power p;
    p.kilograms = args.value("kilograms", 1.0f);
    if (args.contains("radius")) p.radius = args["radius"].get<float>();
    if (args.contains("impulse")) p.impulse = args["impulse"].get<float>();
    return p;
}

Json charge_json(const Explosives::Charge& c) {
    return {{"id", c.id},
            {"position", vec(c.at)},
            {"kilograms", c.power.kilograms},
            {"radius", Explosives::radius_of(c.power)},
            {"impulse", Explosives::impulse_of(c.power)},
            {"fuse", std::isfinite(c.fuse) ? Json(c.fuse) : Json(nullptr)},
            {"on", c.on != 0 ? Json(c.on) : Json(nullptr)},
            {"piece", c.piece ? Json(*c.piece) : Json(nullptr)}};
}
Json charges_json(const Explosives& e) {
    Json out = Json::array();
    for (const Explosives::Charge& c : e.charges()) out.push_back(charge_json(c));
    return out;
}

Json shot_hit_json(const PhysicsState::ShotHit& s) {
    const sim::BulletHit& h = s.hit;
    Json out{{"bullet", h.bullet},
             {"outcome", sim::to_string(h.outcome)},
             {"entity", s.entity},
             {"surface", world::to_string(h.surface)},
             {"point", vec(h.point)},
             {"normal", vec(h.normal)},
             {"speed_in", h.speed_in},
             {"speed_out", h.speed_out},
             {"energy", h.energy},
             {"thickness", h.thickness},
             {"distance", h.distance}};
    if (s.piece) out["piece"] = *s.piece;
    if (s.tree) out["tree"] = true;
    if (s.character) out["character"] = true;
    if (h.character || !s.bone.empty()) {
        // A skinned character's bone capsule, or a ragdoll's bone: which bone, in which zone.
        out["zone"] = s.zone.empty() ? Json(nullptr) : Json(s.zone);
        out["bone"] = s.bone;
    }
    if (h.outcome != sim::HitOutcome::stopped) out["exit"] = vec(h.exit);
    if (s.loosened > 0) out["loosened"] = s.loosened;
    return out;
}

// Characters' hit shapes brought in line with the scene now (a command's
// answer: an entity just made or moved is met where it is).
void catch_up_hits(EditorState& state) {
    if (state.hits == nullptr || state.animation == nullptr || state.meshes == nullptr) return;
    state.animation->follow_now(state.scene, *state.meshes, state.scene.untaken_changes());
    state.hits->update(state.scene, *state.meshes, *state.animation, state.growth);
}

Json zone_map_json(const sim::HitZoneMap& map) {
    Json out = Json::array();
    for (const sim::HitZoneRule& r : map.rules) out.push_back({{"zone", r.zone}, {"match", r.match}});
    return out;
}

Json surfaces_json(const sim::BallisticsSettings& settings) {
    Json out = Json::object();
    for (usize i = 0; i < world::k_surface_count; ++i) {
        const sim::SurfaceBallistics& b = settings.surfaces[i];
        out[world::to_string(static_cast<world::Surface>(i))] = {
            {"resistance", b.resistance}, {"ricochet_degrees", b.ricochet_degrees}, {"ricochet_keep", b.ricochet_keep}};
    }
    return out;
}

Json ballistics_json(const EditorState& state, usize hits) {
    const PhysicsState& p = *state.physics;
    const sim::Ballistics& b = p.ballistics();
    const sim::BallisticsStats s = b.stats();
    Json flying = Json::array();
    for (const sim::BulletState& bullet : b.bullets()) {
        if (flying.size() >= 64) break;
        flying.push_back({{"bullet", bullet.id},
                          {"position", vec(bullet.position)},
                          {"velocity", vec(bullet.velocity)},
                          {"distance", bullet.distance},
                          {"seconds", bullet.seconds}});
    }
    Json recent = Json::array();
    const auto& kept = p.recent_hits();
    for (usize i = kept.size() - std::min(hits, kept.size()); i < kept.size(); ++i) recent.push_back(shot_hit_json(kept[i]));
    return {{"simulating", p.simulating()},
            {"flying", s.flying},
            {"fired", s.fired},
            {"refused", s.refused},
            {"hits", s.hits},
            {"rays", s.rays},
            {"last_step_ms", s.last_step_ms},
            {"bullets", std::move(flying)},
            {"recent_hits", std::move(recent)},
            {"drag", b.settings().drag},
            {"blow_per_joule", p.blow_per_joule},
            {"surfaces", surfaces_json(b.settings())}};
}

Json player_start_json(const EditorState& state) {
    const std::optional<world::PlayerStart>& start = state.scene.player_start;
    Json out{{"set", start.has_value()}};
    if (!start) return out;
    out["position"] = vec(start->position);
    out["yaw"] = start->yaw_degrees;
    const std::optional<double> ground = state.scene.terrain.height_at(start->position.x, start->position.z);
    out["ground"] = ground ? Json(*ground) : Json(nullptr);
    return out;
}

Json player_json(const EditorState& state) {
    const PlayState& play = *state.play;
    Json out{{"playing", play.playing()},
             {"view", play.view_now() == PlayState::View::third ? "third" : "first"},
             {"view_distance", play.view_distance()},
             {"figure", play.figure()}};
    const std::optional<sim::CharacterState> s = play.player();
    if (!s) return out;
    // (A building of many placements is one body: which of them, by a look at it.)
    const auto met = [&](sim::BodyId body, const Vec3& way) {
        const world::EntityId id = state.physics->entity_of(body);
        if (id != 0 || body == sim::k_no_body) return id;
        sim::PhysicsWorld::RayFilter only;
        only.body = body;
        const auto hit = state.physics->world().raycast(s->position + DVec3{0.0, 0.5, 0.0}, way, 2.0, only);
        return hit ? state.physics->bodies().owner_of(body, hit->part).entity : world::EntityId{0};
    };
    const world::EntityId ground = met(s->ground, {0.0f, -1.0f, 0.0f});
    out["position"] = vec(s->position);
    out["eye"] = vec(play.eyes());
    out["camera"] = vec(state.camera.position);
    out["view_back"] = play.view_back();
    out["velocity"] = vec(s->velocity);
    out["on_ground"] = s->on_ground;
    out["sliding"] = s->on_steep;
    // What it stands on: an entity's id, 0 for the ground, null for nothing.
    out["standing_on"] = s->ground == sim::k_no_body ? Json(nullptr) : Json(ground);
    out["yaw"] = play.yaw();
    out["pitch"] = play.pitch();
    out["climbing"] = s->climbing;
    out["mantling"] = s->mantling;
    // The wall climbed: an entity's id, 0 for something else (the ground, a tree), null for none.
    out["wall"] = s->climbing && s->wall != sim::k_no_body ? Json(met(s->wall, s->wall_normal * -1.0f))
                                                            : Json(nullptr);
    // Level, out of it toward the player: forward climbs against it, right goes along it.
    out["wall_normal"] = s->climbing ? Json::array({s->wall_normal.x, s->wall_normal.y, s->wall_normal.z}) : Json(nullptr);
    const std::optional<world::EntityId> carrier = play.carried_by();
    out["carried_by"] = carrier ? Json(*carrier) : (s->carrier != sim::k_no_body ? Json(0) : Json(nullptr));
    out["input"] = {{"forward", play.input().forward},
                    {"right", play.input().right},
                    {"sprint", play.input().sprint},
                    {"climb", play.input().climb},
                    {"up", play.input().up}};
    out["waiting_for_ground"] = play.waiting_for_ground();
    out["swimming"] = s->swimming;
    out["water_depth"] = s->water_depth; // over its feet
    return out;
}

CommandResult no_play() { return CommandResult::failure("play is not available"); }
CommandResult not_playing() { return CommandResult::failure("not playing (play on first)"); }

} // namespace

Json moving_water_json(const EditorState& state) {
    if (state.water_wake == nullptr) return nullptr;
    const WaterWake& w = *state.water_wake;
    const WaterWake::Outflow* out = w.outflow();
    Json river = nullptr; // the river run dry below a hole (RiverBelow), while it is
    if (state.river_below != nullptr && state.river_below->running()) {
        river = {{"name", state.river_below->river()},
                 {"flow_below", state.river_below->flow_below()},
                 {"flow_at_end", state.river_below->flow_at_end()}};
    }
    return {{"awake", w.awake()},
            {"wakes", w.wakes()},
            {"still_seconds", w.awake() ? w.still_for() : 0.0},
            {"mud", w.awake() ? w.mud() : 0.0f},
            {"running", out != nullptr ? Json(out->running) : Json(nullptr)},
            {"river_below", std::move(river)},
            {"slumped", w.slumped()},
            {"slumps", w.slumps()},
            {"carved", w.carved()},
            {"carves", w.carves()},
            {"lakes_left", w.left()},
            {"dents_outside", w.dents_outside()},
            {"filling", state.lakes_filling != nullptr ? state.lakes_filling->filling() : usize{0}},
            {"raises", state.lakes_filling != nullptr ? state.lakes_filling->writes() : u64{0}}};
}


void follow_destruction(EditorState& state) {
    const world::Destruction& d = state.scene.destruction;
    if (state.break_effects != nullptr) {
        BreakEffects::Settings& s = state.break_effects->settings;
        s.dust = d.dust;
        s.chips = d.chips;
        s.sound = d.sound;
        s.shake = d.shake;
    }
    if (state.smoke != nullptr) state.smoke->settings.amount = d.smoke;
    if (state.fire != nullptr) {
        state.fire->settings.on = d.fire;
        state.fire->settings.spread = d.fire_spread;
    }
    if (state.physics != nullptr) {
        DamageMarks& marks = state.physics->marks();
        if (marks.settings.on != d.marks || marks.settings.most != d.most_marks) marks.set_settings({d.marks, d.most_marks});
    }
}

namespace {

// The scene's amounts changed, one undo step (nothing if they are as they were).
void change_destruction(EditorState& state, CommandContext& context, const world::Destruction& after) {
    const world::Destruction before = state.scene.destruction;
    if (!(after == before)) {
        const auto put = [&state](const world::Destruction& d) {
            state.scene.destruction = d;
            follow_destruction(state);
        };
        state.scene.destruction = after;
        context.record(scene_change(state, [put, before] { put(before); }, [put, after] { put(after); }));
    }
    follow_destruction(state);
}

} // namespace

void register_physics_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"simulate",
         "Starts or stops simulating the scene's physics, like a play button. While on, dynamic entities "
         "(body \"dynamic\") fall, collide and come to rest on everything else that collides (fixed "
         "entities, kits, the ground). They are drawn where they move to, but the scene keeps where they "
         "were put (get_entity gives both: `simulated` is where it is now), so undo and saving are not "
         "touched; edits made meanwhile are followed (a moved entity is put there and falls from there). "
         "Stopping draws every one where the scene has it again (and stops play). `clock` (with `on` true; default "
         "false): the scene's clock moves on while simulating, at its `speed`, as it does in play, so the people's "
         "day passes while watched from the editor's camera; without it the time of day stands still unless playing. "
         "Asked for each time: stopping forgets it, and a game save does not keep it (a loaded game that simulates "
         "again runs the clock only if this editor's simulating was last started with it). The clock moves by the "
         "real time of each frame, bodies and people by the simulation's steps (at most four a frame): under 15 "
         "frames a second the day runs ahead of them. "
         "View state, not undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"on"}},
              {"properties", {{"on", {{"type", "boolean"}}},
                              {"clock", {{"type", "boolean"}, {"description", "With on true: the clock moves on while simulating. Default false."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.physics == nullptr) return no_physics();
             const bool on = args["on"].get<bool>();
             const bool clock = args.value("clock", false);
             if (clock && !on) return CommandResult::failure("clock: only with on true (the clock moves on while simulating)");
             if (on && !state.physics->simulating()) (void)shatter_glass_by_default(state, &context);
             state.simulate_clock = clock; // (stopped, or started without it: the time of day stands still again)
             // Off while playing: play stops too (it needs the simulation).
             if (!on && state.play != nullptr && state.play->playing()) state.play->stop(state.camera);
             state.physics->set_simulating(on);
             if (!on) state.physics->restore_ground(state.scene); // now: what follows in this batch sees it
             return CommandResult::success(physics_json(state));
         }});

    add(registry,
        {"step_physics",
         "While simulating, moves time on by `seconds` now, in fixed 1/60 s steps (rounded to the nearest "
         "step, at least one), whatever the frame rate: for checking where things come to rest. Returns "
         "get_physics's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"seconds"}},
              {"properties",
               {{"seconds",
                 {{"type", "number"}, {"minimum", 0}, {"maximum", 60}, {"description", "Up to a minute."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             const double seconds = args["seconds"].get<double>();
             const u32 steps = std::max(1u, static_cast<u32>(std::lround(seconds / sim::PhysicsWorld::k_step_seconds)));
             state.physics->flush(state.scene);
             const bool charges = state.explosives != nullptr && !state.explosives->charges().empty();
             const bool burns = state.fire != nullptr && state.fire->burning() > 0;
             const bool smokes = state.smoke != nullptr && state.smoke->smoke().stats().clouds > 0;
             if (!charges && !burns && !smokes) {
                 hold_ropes(state);
                 state.physics->run_steps(steps);
             } else {
                 // (Fuses and fires burn the while, and what goes off goes off then.)
                 constexpr u32 k_together = 6;
                 for (u32 left = steps; left > 0;) {
                     const u32 now = std::min(left, k_together);
                     hold_ropes(state);
                     state.physics->run_steps(now);
                     const double went = now * sim::PhysicsWorld::k_step_seconds;
                     if (state.explosives != nullptr) state.explosives->update(state, went);
                     if (state.fire != nullptr) state.fire->step(state, went);
                     if (state.smoke != nullptr) state.smoke->step(state, went);
                     left -= now;
                 }
             }
             Json out = physics_json(state);
             out["stepped"] = steps;
             return CommandResult::success(out);
         }});

    add(registry,
        {"get_physics",
         "Reports the physics: whether simulating, how many bodies (entities, dynamic ones, ground tiles; "
         "entities that do not collide, such as decals and a bush's leaves, or the world refused), what is "
         "still `waiting` to be made (the bodies follow the scene a share each frame; ground tiles' shapes "
         "are made in the background), how many entities simulating has `moved`, steps run and the last "
         "step's CPU milliseconds; `fallen`: bodies that fell out of the world, under `fall_floor` (200 m under "
         "the lowest ground or water there was), and were let lie there asleep; `wet`: what went in the water and is wet a while after (drawn darker and "
         "glossier up to how far it went in: `line` 0 to 1 of its height, `amount` 1 in the water drying to "
         "0 over `dry_seconds` of play; `count`, `in_water`, `drips` (on; set_wet_things), how many are `dripping`, lots of `drops` let go, wet `marks` on the ground, and `things` the wettest first, 64 at most, each its "
         "`entity` (0: none, as for a loose piece of a kit or a tree's trunk, or the player), `body` (0: a "
         "character), whether a `character` and the `player` (not drawn wet: it has no body to see)); `strikers`: "
         "bodies that strike what is fixed as they move into it (a giant's limbs); `blows`: since the "
         "simulation began, `footfall` (impact) and `limb` blows (a kick, a limb pushing into a wall); `marks`: "
         "the `cracks`, `dent`, `web` (glass) and `gouge` (wood) marks blows have left (set_damage_marks); "
         "`straining`: broken kits being weighed, which may give further; `joints_gave`: joints between their "
         "pieces that gave under what they carried; `chunks`: loose bodies of several pieces still joined; "
         "`joined`: placements that touch and break as one building (set_kit_breakable's `joins`).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             return CommandResult::success(physics_json(state));
         }});

    add(registry,
        {"raycast",
         "Casts a ray through what collides (entities with a body, kits, the ground, the player) and returns "
         "the first hit: the entity (0 for the ground; `player` true for the player; `tree` {cell, point, fallen} "
         "for a scatter tree's trunk), the point, the surface normal and the distance; hit false "
         "when nothing is within max_distance. Finishes any bodies still waiting first (in a big world "
         "just opened, that can take a moment).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"origin", "direction"}},
              {"properties",
               {{"origin", triple(1e8, "World metres.")},
                {"direction", triple(1e6, "Need not be unit length; not zero.")},
                {"max_distance",
                 {{"type", "number"}, {"minimum", 0}, {"maximum", 1e6}, {"description", "Metres. Default 10000."}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             const Json& o = args["origin"];
             const Json& d = args["direction"];
             const DVec3 origin{o[0].get<double>(), o[1].get<double>(), o[2].get<double>()};
             const double dx = d[0].get<double>();
             const double dy = d[1].get<double>();
             const double dz = d[2].get<double>();
             const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
             if (!(length > 1e-9)) return CommandResult::failure("direction is zero");
             const Vec3 direction{static_cast<float>(dx / length), static_cast<float>(dy / length),
                                  static_cast<float>(dz / length)};
             state.physics->flush(state.scene);
             const auto hit = state.physics->world().raycast(origin, direction, args.value("max_distance", 10000.0));
             if (!hit) return CommandResult::success(Json{{"hit", false}});
             const world::EntityId owner = state.physics->bodies().owner_of(hit->body, hit->part).entity;
             Json out{{"hit", true},
                      {"entity", owner != 0 ? owner : state.physics->entity_of(hit->body)}, // (a walker's or a ragdoll's too; the player: 0)
                      {"point", vec(hit->point)},
                      {"normal", vec(hit->normal)},
                      {"distance", hit->distance},
                      {"surface", world::to_string(state.physics->surface_of(*hit))}};
             if (state.play != nullptr && state.play->playing() && hit->body == state.play->player_body()) {
                 out["player"] = true;
             }
             if (const auto tree = state.physics->forest().tree_of(hit->body)) {
                 out["tree"] = {{"cell", {tree->cell.x, tree->cell.z}}, {"point", tree->point}, {"fallen", tree->fallen}};
             }
             return CommandResult::success(out);
         }});

    add(registry,
        {"chop_tree",
         "While simulating, an axe's blow along a ray from `origin` along `direction` (left out: from the "
         "camera, the way it looks): if the first thing within `reach` metres (default 3) is a scatter "
         "tree's trunk (an item with `tree`, at least 23 cm through), `damage` (default 25) comes off its "
         "health (375 for a trunk half a metre through, by its cross-section) and its notch deepens, cut "
         "1.1 m up its trunk (by its scale) and opening toward where the first blow came from, in 12 "
         "stages. The blow that takes the last of it fells the tree toward its notch: its stump stays, "
         "the rest falls as a body. A tree whose wood is an assembly with a trunk (`@assembly/...` or an "
         "`.assembly` file) is drawn notched and as stump and top; any other tree falls whole. Blows on "
         "such a tree's fallen top cut it into logs once it has taken 75: up to 6 logs 2 m long, as thick "
         "as the trunk was, that roll as bodies. Five minutes after it fell a chopped tree stands again "
         "whole. Stopping the simulation heals every notch and stands every tree up. Returns `hit`, `tree` "
         "(the blow counted), and for a tree `cell`, `point`, `stage`, `health` left, `felled` and `logged`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"origin", triple(1e8, "World metres. Default: the camera.")},
                {"direction", triple(1e6, "Need not be unit length; not zero. Default: the way the camera looks.")},
                {"reach", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1000}, {"description", "Metres. Default 3."}}},
                {"damage", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1e6}, {"description", "Default 25."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             DVec3 origin = state.camera.position;
             Vec3 direction = rotate(quat_from_euler({state.camera.pitch_degrees, state.camera.yaw_degrees, 0.0f}),
                                     Vec3{0.0f, 0.0f, -1.0f});
             if (args.contains("origin")) {
                 const Json& o = args["origin"];
                 origin = {o[0].get<double>(), o[1].get<double>(), o[2].get<double>()};
             }
             if (args.contains("direction")) {
                 const Json& d = args["direction"];
                 const double dx = d[0].get<double>(), dy = d[1].get<double>(), dz = d[2].get<double>();
                 const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
                 if (!(length > 1e-9)) return CommandResult::failure("direction is zero");
                 direction = {static_cast<float>(dx / length), static_cast<float>(dy / length), static_cast<float>(dz / length)};
             }
             state.physics->flush(state.scene);
             const PhysicsState::ChopHit hit =
                 state.physics->chop(origin, direction, args.value("reach", 3.0f), args.value("damage", 25.0f));
             Json out{{"hit", hit.hit}, {"tree", hit.tree}};
             if (hit.hit) out["at"] = vec(hit.point);
             if (hit.tree) {
                 out["cell"] = {hit.cell.x, hit.cell.z};
                 out["point"] = hit.tree_point;
                 out["stage"] = hit.chop.stage;
                 out["health"] = hit.chop.health;
                 out["felled"] = hit.chop.felled;
                 out["logged"] = hit.chop.logged;
             }
             return CommandResult::success(out);
         }});

    add(registry,
        {"swing",
         "While simulating, a sledgehammer (or any tool, by its `impulse`) swung from `origin` along `direction`: the first "
         "thing within `reach` metres takes `impulse` (N s, default 500: a panel of the usual strength in three). A breakable "
         "kit's piece wears by it and is thrown the way of the swing when it gives, with what it held up falling; one "
         "already down comes apart; a loose thing is pushed. It is marked, chips fly and it is heard by its material. A tree "
         "trunk only takes the knock (chop_tree fells it). While playing, the player is passed. Returns `hit` and for a hit `at`, "
         "`normal`, `surface`, `entity`, `piece` and `loosened` (pieces).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"origin", triple(1e8, "World metres. Default: the camera.")},
                {"direction", triple(1e6, "Need not be unit length; not zero. Default: the way the camera looks.")},
                {"reach", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1000}, {"description", "Metres. Default 2.5."}}},
                {"impulse", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1e9}, {"description", "N s. Default 500."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             DVec3 origin;
             Vec3 direction;
             if (!aimed(state, args, origin, direction)) return CommandResult::failure("direction is zero");
             state.physics->flush(state.scene);
             const sim::BodyId own = state.play != nullptr && state.play->playing() ? state.play->player_body() : sim::k_no_body;
             const PhysicsState::Swing hit = state.physics->swing(origin, direction, args.value("reach", 2.5f), args.value("impulse", 500.0f), own);
             Json out{{"hit", hit.hit}};
             if (hit.hit) {
                 out["at"] = vec(hit.point);
                 out["normal"] = vec(hit.normal);
                 out["surface"] = world::to_string(hit.surface);
                 out["entity"] = hit.entity;
                 out["piece"] = hit.piece ? Json(*hit.piece) : Json(nullptr);
                 out["loosened"] = hit.loosened;
             }
             return CommandResult::success(out);
         }});

    const Json kilograms{{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", Explosives::k_most_kilograms}, {"description", "Of TNT. Default 1."}};
    const Json blast_radius{{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1000}, {"description", "Metres. Default 3 times the cube root of the kilograms."}};
    const Json blast_impulse{{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1e9}, {"description", "N s in its middle. Default 12000 times the square of that root."}};
    add(registry,
        {"explode",
         "While simulating, an explosion at `position` of `kilograms` of TNT: breaks breakable kits within its `radius` by its "
         "`impulse` (less toward the edge), throws what is loose, fells trees, digs a crater in open ground it lies on, sets "
         "off charges near it, flashes, smokes, is heard and shakes a player near. A pillar blown out can bring a building "
         "down. Returns `radius`, `impulse`, `loosened` (pieces), `felled` (trees) and `set_off` (charges).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"position"}},
              {"properties", {{"position", triple(1e8, "World metres.")}, {"kilograms", kilograms}, {"radius", blast_radius}, {"impulse", blast_impulse}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr || state.explosives == nullptr) return no_physics();
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             const Json& p = args["position"];
             state.physics->flush(state.scene);
             if (state.audio != nullptr) state.audio->update(state.camera, 0.0); // (heard from here)
             const std::optional<Explosives::Blast> b =
                 state.explosives->explode(state, power_of(args), {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()});
             if (!b) return CommandResult::failure("nothing to go off with these numbers");
             return CommandResult::success({{"radius", b->radius}, {"impulse", b->impulse}, {"loosened", b->loosened}, {"felled", b->felled}, {"set_off", b->set_off}});
         }});

    add(registry,
        {"plant_explosive",
         "While simulating, puts down a charge (`kilograms`, `radius`, `impulse`: as explode): at `position`, or on the first "
         "thing within `reach` metres of `origin` along `direction` (default: the camera's), or on an entity (`on`: where it is, "
         "or at `position`, then on a kit's nearest piece; on a thrown dynamic entity: a grenade). It goes with what it is on, "
         "a kit's piece falling included; when that goes to pieces it falls to what is under it. "
         "`fuse`: seconds until it goes off; none: when told (detonate). 256 at once; stopping the simulation takes them away. "
         "Returns the charge.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"position", triple(1e8, "World metres.")},
                {"origin", triple(1e8, "World metres. Default: the camera.")},
                {"direction", triple(1e6, "Need not be unit length; not zero. Default: the way the camera looks.")},
                {"reach", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1000}, {"description", "Metres. Default 3."}}},
                {"on", {{"type", "integer"}, {"minimum", 1}, {"description", "An entity's id."}}},
                {"fuse", {{"type", "number"}, {"minimum", 0}, {"maximum", 86400}, {"description", "Seconds."}}},
                {"kilograms", kilograms},
                {"radius", blast_radius},
                {"impulse", blast_impulse}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr || state.explosives == nullptr) return no_physics();
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             state.physics->flush(state.scene);
             DVec3 at{};
             world::EntityId on = 0;
             std::optional<u32> piece;
             if (args.contains("position")) {
                 const Json& p = args["position"];
                 at = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             }
             if (args.contains("on")) {
                 on = args["on"].get<world::EntityId>();
                 const auto frame = DamageMarks::frame(state.scene, state.physics->bodies(), on, std::nullopt);
                 if (!frame) return CommandResult::failure("no entity " + std::to_string(on));
                 if (!args.contains("position")) at = frame->position;
                 piece = DamageMarks::nearest_piece(state.scene, state.physics->bodies(), on, at);
             } else if (!args.contains("position")) {
                 DVec3 origin;
                 Vec3 direction;
                 if (!aimed(state, args, origin, direction)) return CommandResult::failure("direction is zero");
                 const PhysicsState::Aim met = state.physics->aim(origin, direction, args.value("reach", 3.0f),
                                                                  state.play != nullptr && state.play->playing() ? state.play->player_body() : sim::k_no_body);
                 if (!met.hit) return CommandResult::failure("nothing within reach to put it on");
                 at = met.point + DVec3{met.normal.x, met.normal.y, met.normal.z} * 0.05;
                 on = met.entity;
                 piece = met.piece;
             }
             const std::optional<u32> id = state.explosives->plant(state, power_of(args), at, on, piece, args.value("fuse", Explosives::k_no_fuse));
             if (!id) return CommandResult::failure("too many charges (256 at once), or bad numbers");
             return CommandResult::success(charge_json(state.explosives->charges().back()));
         }});

    add(registry,
        {"detonate",
         "Sets off the charges `ids` (default: all; plant_explosive), four a frame, the first placed first; `disarm` true: takes them "
         "away instead. Returns `count` and the `charges` there are.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"ids", {{"type", "array"}, {"maxItems", Explosives::k_most_charges}, {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4294967295.0}}}}},
                {"disarm", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.explosives == nullptr) return no_physics();
             std::vector<u32> ids;
             state.explosives->notice(state);
             if (args.contains("ids")) {
                 ids = args["ids"].get<std::vector<u32>>();
                 if (ids.empty()) return CommandResult::success({{"count", 0}, {"charges", charges_json(*state.explosives)}}); // (none named, not all)
             }
             const usize count = args.value("disarm", false) ? state.explosives->disarm(ids) : state.explosives->detonate(ids);
             return CommandResult::success({{"count", count}, {"charges", charges_json(*state.explosives)}});
         }});

    add(registry,
        {"get_explosives", "The `charges` planted (`id`, `position`, `kilograms`, `fuse`: seconds left or null, `on`: the entity or null, `piece`), and `blasts` so far.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, true,
         [&state](const Json&, CommandContext&) {
             if (state.explosives == nullptr) return no_physics();
             state.explosives->notice(state);
             return CommandResult::success({{"charges", charges_json(*state.explosives)}, {"blasts", state.explosives->blasts()}});
         }});

    add(registry,
        {"impact",
         "While simulating, a blow at `point`: the pieces of breakable kits (set_kit_breakable) within "
         "`radius` metres take `impulse` (N s, about mass times speed; less toward the edge), and those it "
         "is enough for come loose, pushed away, with whatever they held up. A footstep, an explosion, a "
         "wrecking ball. Scatter trees (items with `tree`) whose trunk is within reach and takes at least its "
         "strength topple away from the point (far past it a tree whose wood is an assembly snaps in two and leaves a "
         "splintered stump: the item's `snap`). Within 600 m of the camera loose pieces fall as "
         "bodies (4096 at most, pieces still joined one); past that, and small ones once many are awake, they fly to where they "
         "lie and heap up with no body; farther off they lie there at once, and "
         "trees with no trunk body (beyond about 400 m) are laid down where they fall. What comes down throws "
         "up dust, and what stands round it is marked (set_damage_marks). Stopping the simulation puts every piece back, stands every tree up and clears the dust. Returns `loosened` (pieces), `felled` (trees) and get_physics.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"point", "radius", "impulse"}},
              {"properties",
               {{"point", triple(1e8, "World metres.")},
                {"radius", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1000}, {"description", "Metres."}}},
                {"impulse", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1e9}, {"description", "N s."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             const Json& p = args["point"];
             state.physics->flush(state.scene);
             const PhysicsState::Impact hit =
                 state.physics->impact({p[0].get<double>(), p[1].get<double>(), p[2].get<double>()},
                                       args["radius"].get<float>(), args["impulse"].get<float>());
             Json out = physics_json(state);
             out["loosened"] = hit.loosened;
             out["felled"] = hit.felled;
             return CommandResult::success(out);
         }});

    add(registry,
        {"fire",
         "Fires a bullet from `origin` along `direction` at `speed` m/s (default 880, a rifle; a pistol is "
         "about 360) weighing `mass` kg (default 0.008). It falls and slows as it flies (drag), and what it "
         "meets is made of a surface (set_entity's `surface`: wood, metal, concrete...; the ground is dirt, "
         "trees wood, characters flesh): it goes through what its energy takes it through (each surface "
         "takes so many joules a metre: get_ballistics; `penetration` 2 goes through twice as much, armour "
         "piercing), glances off hard surfaces struck at a shallow angle, or stops (the terrain always stops it). What it meets is pushed "
         "(dynamic bodies), and a breakable kit's piece shot enough (the energy left in it, times "
         "blow_per_joule, adding up to the kit's strength) is shot out with what it held up. While playing, "
         "the player is not hit by its own shots. Needs simulating: the bullet flies with the steps (its "
         "hits show in get_ballistics); `resolve` flies it to its end now and returns its `hits` in order "
         "(each: outcome stopped, passed or ricochet; entity, piece, surface, point, speeds in and out, the "
         "energy left there, thickness gone through, distance flown). Not simulating, `resolve` only "
         "reports (nothing is pushed or broken). With audio, `heard`: the report from the muzzle, a "
         "supersonic round's crack where its shock cone sweeps over the camera, and the `range` its flight "
         "was taken to.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"origin", "direction"}},
              {"properties",
               {{"origin", triple(1e8, "World metres.")},
                {"direction", triple(1e6, "Need not be unit length; not zero.")},
                {"speed", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 5000}, {"description", "m/s. Default 880."}}},
                {"mass", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 100}, {"x-start", 0.008}, {"description", "Kilograms. Default 0.008."}}},
                {"penetration",
                 {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 100}, {"description", "Default 1."}}},
                {"resolve", {{"type", "boolean"}, {"description", "Fly it to its end now. Default false."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             const bool resolve = args.value("resolve", false);
             if (!resolve && !state.physics->simulating()) {
                 return CommandResult::failure("not simulating (simulate on first, or resolve the shot)");
             }
             const Json& o = args["origin"];
             const Json& d = args["direction"];
             const double dx = d[0].get<double>();
             const double dy = d[1].get<double>();
             const double dz = d[2].get<double>();
             const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
             if (!(length > 1e-9)) return CommandResult::failure("direction is zero");
             const double speed = args.value("speed", 880.0);
             const float mass = args.value("mass", 0.008f);
             const float penetration = args.value("penetration", 1.0f);
             if (!(static_cast<float>(speed) >= 1e-3f) || !(mass >= 1e-9f) || !(penetration >= 1e-6f)) {
                 return CommandResult::failure("speed, mass and penetration must be above 0");
             }
             sim::Shot shot;
             shot.origin = {o[0].get<double>(), o[1].get<double>(), o[2].get<double>()};
             shot.velocity = {static_cast<float>(dx / length * speed), static_cast<float>(dy / length * speed),
                              static_cast<float>(dz / length * speed)};
             shot.mass = mass;
             shot.penetration = penetration;
             if (state.play != nullptr && state.play->playing()) shot.ignore = state.play->player_body();
             if (resolve) {
                 // The world exactly as it is now (bodies still waiting made at once).
                 state.physics->flush(state.scene);
                 catch_up_hits(state);
                 Json hits = Json::array();
                 if (state.audio != nullptr) state.audio->update(state.camera, 0.0); // its knocks heard from here
                 const std::vector<PhysicsState::ShotHit> met = state.physics->resolve(shot);
                 std::optional<double> range; // where it stopped or glanced off: its crack ends there
                 for (const PhysicsState::ShotHit& h : met) {
                     hits.push_back(shot_hit_json(h));
                     if (!range && h.hit.outcome != sim::HitOutcome::passed) range = h.hit.distance;
                 }
                 // Nothing stopped it: it flew on through whatever it passed, as far as it stays fast.
                 if (!range) range = std::numeric_limits<double>::infinity();
                 if (state.senses != nullptr) { // (the people hear its report too)
                     sync_senses(state);
                     state.senses->noise(shot.origin, AudioState::shot_loudness(shot.mass, giant::length(shot.velocity)), PeopleSenses::Kind::shot);
                 }
                 Json heard = hear_shot(state, shot.origin, shot.velocity, shot.mass, range);
                 Json out{{"hits", std::move(hits)}, {"simulating", state.physics->simulating()}};
                 if (!heard.is_null()) out["heard"] = std::move(heard);
                 return CommandResult::success(std::move(out));
             }
             const sim::BulletId id = state.physics->fire(shot);
             if (id == sim::k_no_bullet) return CommandResult::failure("too many bullets flying");
             Json out{{"bullet", id}};
             if (state.audio != nullptr) state.physics->flush(state.scene); // its crack meets what it will
             if (state.senses != nullptr) {
                 sync_senses(state);
                 state.senses->noise(shot.origin, AudioState::shot_loudness(shot.mass, giant::length(shot.velocity)), PeopleSenses::Kind::shot);
             }
             Json heard = hear_shot(state, shot.origin, shot.velocity, shot.mass);
             if (!heard.is_null()) out["heard"] = std::move(heard);
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"get_ballistics",
         "Reports the bullets: how many are flying (up to 64 listed: position, velocity, distance flown, "
         "seconds), fired and refused in all, `hits` (the count, in all), the latest `recent_hits` (`hits` "
         "argument: how many, default 16, at most 256; as fire's), the "
         "drag, blow_per_joule and each surface's `resistance` (joules a metre), `ricochet_degrees` (glances "
         "off under this angle to the surface; 0 never) and `ricochet_keep` (the share of speed kept).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"hits", {{"type", "integer"}, {"minimum", 0}, {"maximum", 256}, {"description", "Default 16."}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             return CommandResult::success(ballistics_json(state, args.value("hits", 16u)));
         }});

    add(registry,
        {"set_wet_things",
         "What comes out of the water: `dry_seconds` it takes to dry (default 90, 1 to 3600), and `drips` whether it drips "
         "and leaves wet footprints and patches on the ground (default true; false takes them away). By themselves for "
         "every character and body. View state, not saved or undoable. With no arguments: as it is. Returns get_physics's `wet`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"dry_seconds", {{"type", "number"}, {"minimum", 1}, {"maximum", 3600}}}, {"drips", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             state.physics->wet().dry_seconds = args.value("dry_seconds", state.physics->wet().dry_seconds);
             state.physics->drips().on = args.value("drips", state.physics->drips().on);
             if (!state.physics->drips().on) state.physics->drips().clear();
             return CommandResult::success(wet_json(*state.physics, state.wet_characters));
         }});

    add(registry,
        {"wet_character",
         "Makes a character (an animated entity) wet, snowed on or dry at once, as a bucket of water, a bath or a cutscene would: "
         "`water` metres up from where it stands, at its own size (1 is a person's waist; a giant's too), `rain` 0 to 1 (soaked all "
         "over, what faces up first), `snow` and `frost` 0 to 1. What is not given stays; `dry` true first takes all of it away. It "
         "dries by itself (set_wet_things). Waded water, rain and snow do the same by themselves. View state, not undoable; kept by a "
         "game's save. Returns get_physics's `wet`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"entity"}},
              {"properties",
               {{"entity", {{"type", "integer"}, {"minimum", 1}}},
                {"water", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000}}},
                {"rain", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"snow", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"frost", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"dry", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             if (state.wet_characters == nullptr) return CommandResult::failure("nothing is kept wet here");
             const world::EntityId id = args["entity"].get<u64>();
             const WetCharacters::Wet* was = state.wet_characters->find(id);
             if (was == nullptr)
                 return CommandResult::failure("entity " + std::to_string(id) + " is no character drawn with a pose of its own now");
             WetCharacters::Wet w = args.value("dry", false) ? WetCharacters::Wet{} : *was;
             if (args.contains("water")) {
                 w.line = args["water"].get<float>();
                 w.since = 0.0f;
             }
             if (args.contains("rain")) {
                 w.rain = args["rain"].get<float>();
                 w.rain_since = 0.0f;
             }
             w.snow = args.value("snow", w.snow);
             w.frost = args.value("frost", w.frost);
             if (args.contains("water") || args.value("dry", false)) {
                 state.wet_characters->set(id, w);
             } else {
                 state.wet_characters->set_weather(id, w); // (what water touched stays where it ran)
             }
             return CommandResult::success(wet_json(*state.physics, state.wet_characters));
         }});

    add(registry,
        {"set_damage_marks",
         "The marks blows leave on what they do not break, by themselves and by what is hit (its material's "
         "`surface`): cracks round a chipped hollow in concrete, stone, brick and plaster, a dent in metal, a web of "
         "cracks in glass, a gouge along the grain in wood; none on flesh, dirt or foliage. `on` (default true; false "
         "takes them all away), `most` kept at once (default 2048, times what the destruction level says; the oldest make way), `clear` true: takes those "
         "there are away. They go when simulating stops. `on` and `most` are the world's: saved with it, undoable. Returns get_physics's `marks`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}}},
                {"most", {{"type", "integer"}, {"minimum", 0}, {"maximum", DamageMarks::k_most_marks}}},
                {"clear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.physics == nullptr) return no_physics();
             world::Destruction d = state.scene.destruction;
             d.marks = args.value("on", d.marks);
             d.most_marks = args.value("most", d.most_marks);
             if (args.value("clear", false)) state.physics->marks().clear();
             change_destruction(state, context, d);
             return CommandResult::success(marks_json(*state.physics));
         }});

    add(registry,
        {"set_destruction_quality",
         "How much destruction there is at once, for the PC the game runs on. `level`: \"low\", \"medium\", \"high\" (as "
         "built, for an RTX 3060 PC), \"ultra\" (more, for a strong one), or \"auto\" (default: the graphics level's). "
         "Only amounts change: what breaks and which building falls is the same at every level. Each amount can be set by "
         "itself over the level's, null giving it back: `max_loose` pieces falling or lying as bodies, `max_awake` moving "
         "before small ones fly as rubble instead, `max_flying` small rubble in the air, `max_bends` pieces hanging bent, "
         "`simulate_radius` metres from the camera within which pieces fall as bodies. With no arguments: as it is. View "
         "state, not saved or undoable. Returns `level`, `auto`, the amounts in force, and `effects` and `marks` (times the "
         "dust and chips drawn a frame, and set_damage_marks's `most`).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"level", {{"type", "string"}, {"enum", {"auto", "low", "medium", "high", "ultra"}}}},
                {"max_loose", {{"type", {"integer", "null"}}, {"minimum", 0}, {"maximum", DestructionQuality::k_most_loose}}},
                {"max_awake", {{"type", {"integer", "null"}}, {"minimum", 0}, {"maximum", DestructionQuality::k_most_awake}}},
                {"max_flying", {{"type", {"integer", "null"}}, {"minimum", 0}, {"maximum", DestructionQuality::k_most_flying}}},
                {"max_bends", {{"type", {"integer", "null"}}, {"minimum", 0}, {"maximum", DestructionQuality::k_most_bends}}},
                {"simulate_radius",
                 {{"type", {"number", "null"}}, {"minimum", DestructionQuality::k_least_radius}, {"maximum", DestructionQuality::k_most_radius}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             DestructionQuality q = state.physics->destruction();
             if (const auto it = args.find("level"); it != args.end()) q.chosen = destruction_level_from_string(it->get<std::string>()); // (auto: none)
             const auto count = [&args](const char* name, std::optional<u32>& to) {
                 if (const auto it = args.find(name); it != args.end()) to = it->is_null() ? std::nullopt : std::optional<u32>(it->get<u32>());
             };
             count("max_loose", q.max_loose);
             count("max_awake", q.max_awake);
             count("max_flying", q.max_flying);
             count("max_bends", q.max_bends);
             if (const auto it = args.find("simulate_radius"); it != args.end()) {
                 q.simulate_radius = it->is_null() ? std::nullopt : std::optional<double>(it->get<double>());
             }
             state.physics->set_destruction(q);
             const DestructionAmounts a = q.amounts();
             return CommandResult::success(Json{{"level", to_string(q.level())}, {"auto", !q.chosen.has_value()}, {"max_loose", a.max_loose}, {"max_awake", a.max_awake},
                                                {"max_flying", a.max_flying}, {"max_bends", a.max_bends}, {"simulate_radius", a.simulate_radius},
                                                {"effects", a.effects}, {"marks", a.marks}});
         }});

    add(registry,
        {"set_break_effects",
         "How breaking things look and sound, by themselves and by what they are made of: dust and chips out of the "
         "seams that open (grey off concrete, red off brick, white off plaster, splinters, glass shards, sparks), a "
         "sound for each (crumble, snap, shatter, clang; creak as a joint gives, thud as a piece lands, lower the "
         "bigger) and a shake for a player near a heavy one. `dust`, `chips`, `sound`, `shake`: times that (default 1, 0 "
         "none, 4 at most). `sounds`: other sounds by surface (\"brick\") or by surface and what happens "
         "(\"brick/torn\", \"brick/gave\", \"brick/landed\"), each a sound's name (load_sound); \"\" puts the made one "
         "back. One building's own amount: set_kit_breakable's `break_effects`. The looks are particle looks "
         "(break_dust, brick_dust, plaster_dust, debris_chips, brick_chips, plaster_chips, splinters, glass_shards): "
         "set_particle_look of that name changes them. `glass_shatters` (default true): plain boxes of glass, mirrors too, "
         "and a breakable kit's own boxes of glass shatter into shards when struck with nothing asked for first: as "
         "simulating or play starts, each such box that stands still and collides becomes a placement of a kit of its "
         "shards (as make_breakable makes it; one undo step) and each such kit piece gets its shards; false: they stay "
         "as they are till made breakable. Left: what moves, is hidden, a prefab's part, under 10 cm or over 60 m, a slab "
         "over 20 m each way. One that is to stay whole: set_kit_breakable false on its kit once it is cut. "
         "With no arguments: as it is. The four amounts and `glass_shatters` are the world's (saved with "
         "it, undoable; a script's change too, as set_weather's), `sounds` this run's. "
         "Returns the settings and `told`, `drawn`, `heard` and `shakes` (events so far).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"dust", {{"type", "number"}, {"minimum", 0}, {"maximum", BreakEffects::k_most}}},
                {"chips", {{"type", "number"}, {"minimum", 0}, {"maximum", BreakEffects::k_most}}},
                {"sound", {{"type", "number"}, {"minimum", 0}, {"maximum", BreakEffects::k_most}}},
                {"shake", {{"type", "number"}, {"minimum", 0}, {"maximum", BreakEffects::k_most}}},
                {"glass_shatters", {{"type", "boolean"}}},
                {"sounds", {{"type", "object"}, {"additionalProperties", {{"type", "string"}, {"maxLength", world::k_max_name_bytes}}}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.break_effects == nullptr) return CommandResult::failure("breaking has no effects here");
             world::Destruction d = state.scene.destruction;
             d.dust = args.value("dust", d.dust);
             d.chips = args.value("chips", d.chips);
             d.sound = args.value("sound", d.sound);
             d.shake = args.value("shake", d.shake);
             d.glass_shatters = args.value("glass_shatters", d.glass_shatters);
             BreakEffects::Settings s = state.break_effects->settings;
             if (const auto it = args.find("sounds"); it != args.end()) {
                 for (const auto& [of, name] : it->items()) {
                     const usize slash = of.find('/');
                     const std::string what = slash == std::string::npos ? "" : of.substr(slash + 1);
                     if (!world::surface_from_string(of.substr(0, slash)) ||
                         (slash != std::string::npos && what != "torn" && what != "gave" && what != "landed")) {
                         return CommandResult::failure("sounds." + of + ": must be a surface, or a surface and /torn, /gave or /landed");
                     }
                     const std::string sound = name.get<std::string>();
                     if (sound.empty()) {
                         s.sounds.erase(of);
                         continue;
                     }
                     if (state.audio != nullptr && !state.audio->find(sound)) {
                         return CommandResult::failure("sounds." + of + ": no sound named \"" + sound + "\"; get_audio lists them");
                     }
                     s.sounds[of] = sound;
                 }
                 if (s.sounds.size() > BreakEffects::k_most_sounds) return CommandResult::failure("sounds: at most 64");
             }
             state.break_effects->settings.sounds = s.sounds;
             change_destruction(state, context, d);
             const BreakEffects::Counts& c = state.break_effects->counts();
             Json sounds = Json::object();
             for (const auto& [of, name] : s.sounds) sounds[of] = name;
             return CommandResult::success({{"dust", d.dust}, {"chips", d.chips}, {"sound", d.sound}, {"shake", d.shake},
                                            {"glass_shatters", d.glass_shatters}, {"sounds", std::move(sounds)}, {"told", c.told}, {"drawn", c.drawn}, {"heard", c.heard},
                                            {"shakes", c.shakes}});
         }});

    add(registry,
        {"add_smoke",
         "While simulating, smoke (or `kind` \"dust\") at `position`: `volume` cubic metres of it, at once or given off over "
         "`seconds`. It fills the room it is in, gathers under the ceiling (dust lies), goes out of open doors, windows and any "
         "hole broken later, and blows off with the wind outside. Explosions and collapses make their own by themselves. At "
         "once, it joins its kind already there. Returns its `id`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"position"}},
              {"properties",
               {{"position", triple(1e8, "World metres.")},
                {"volume", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", SmokeState::k_most_volume}, {"description", "Cubic metres. Default 30."}}},
                {"seconds", {{"type", "number"}, {"minimum", 0}, {"maximum", SmokeState::k_most_seconds}, {"description", "Default 0: at once."}}},
                {"kind", {{"type", "string"}, {"enum", {"smoke", "dust"}}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr || state.smoke == nullptr) return no_physics();
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             const Json& p = args["position"];
             state.physics->flush(state.scene);
             const sim::SmokeId id = state.smoke->puff(state, args.value("kind", "smoke") == "dust" ? SmokeState::Kind::dust : SmokeState::Kind::smoke,
                                                       {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()}, args.value("volume", 30.0f),
                                                       args.value("seconds", 0.0f));
             if (id == 0) return CommandResult::failure("no smoke with these numbers");
             return CommandResult::success({{"id", id}});
         }});

    add(registry,
        {"get_smoke",
         "The smoke and dust in the air: `clouds`, `cells` they fill, `amount` (cubic metres at full thickness), `drawn` (puffs "
         "the last frame) and set_smoke's `share`. With `from`: `density` there (1: thick); with `to` too: `between`, how much "
         "of it lies between the two (metres of thick smoke; past 3 or so one does not see through).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"from", triple(1e8, "World metres.")}, {"to", triple(1e8, "World metres. With `from`.")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.smoke == nullptr) return no_physics();
             if (args.contains("to") && !args.contains("from")) return CommandResult::failure("to: needs from");
             const sim::Smoke& s = state.smoke->smoke();
             const sim::Smoke::Stats st = s.stats();
             Json out{{"clouds", st.clouds}, {"cells", st.cells}, {"amount", st.amount}, {"drawn", state.smoke->drawn()}, {"share", state.smoke->settings.amount}};
             const auto point = [&args](const char* name) {
                 const Json& p = args[name];
                 return DVec3{p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             };
             if (args.contains("from")) out["density"] = s.density(point("from"));
             if (args.contains("to")) out["between"] = s.between(point("from"), point("to"));
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"set_smoke",
         "How much smoke and dust explosions and collapses leave by themselves: `share`, times that (default 1, 0 none, 4 at "
         "most). `clear`: true takes away what is in the air. One building's dust: set_kit_breakable's `break_effects`. The "
         "looks are particle looks (room_smoke, room_dust). `share` is the world's: saved with it, undoable. Returns `share`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"share", {{"type", "number"}, {"minimum", 0}, {"maximum", SmokeState::k_most}}}, {"clear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.smoke == nullptr) return no_physics();
             world::Destruction d = state.scene.destruction;
             d.smoke = args.value("share", d.smoke);
             change_destruction(state, context, d);
             if (args.value("clear", false)) state.smoke->clear();
             return CommandResult::success({{"share", state.smoke->settings.amount}});
         }});

    add(registry,
        {"ignite",
         "While simulating, sets alight what burns (made of wood or foliage; plasterboard hardly): an `entity` (a kit's `piece`), or all "
         "within `radius` metres of `position`, or (`reach`) of where the camera looks. Fire spreads by itself to what touches it, up soonest and down the wind outside, and "
         "across small gaps; it smokes (the smoke fills the house), blackens, and a breakable kit's piece burnt through crumbles, so "
         "a wooden house comes down. Scattered trees and plants do not burn yet. Explosions set fires by themselves. Rain puts out what the sky is over. Returns `lit`: how many.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"entity", {{"type", "integer"}, {"minimum", 1}}},
                {"piece", {{"type", "integer"}, {"minimum", 0}, {"description", "Of a kit's placement, with `entity`."}}},
                {"position", triple(1e8, "World metres.")},
                {"reach", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1000}, {"description", "Metres: in place of entity and position, the first thing the camera looks at within it."}}},
                {"radius", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1000}, {"description", "Metres. Default 0.5."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr || state.fire == nullptr) return no_physics();
             if (static_cast<int>(args.contains("entity")) + static_cast<int>(args.contains("position")) + static_cast<int>(args.contains("reach")) != 1) {
                 return CommandResult::failure("one of entity, position or reach is needed");
             }
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             state.physics->flush(state.scene);
             if (!args.contains("entity")) {
                 DVec3 at;
                 if (args.contains("position")) {
                     const Json& p = args["position"];
                     at = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
                 } else {
                     DVec3 origin;
                     Vec3 direction;
                     if (!aimed(state, args, origin, direction)) return CommandResult::failure("direction is zero");
                     const PhysicsState::Aim met = state.physics->aim(origin, direction, args["reach"].get<float>(),
                                                                      state.play != nullptr && state.play->playing() ? state.play->player_body() : sim::k_no_body);
                     if (!met.hit) return CommandResult::failure("nothing within reach to set alight");
                     at = met.point;
                 }
                 // (Heat enough for all of it but the very edge.)
                 const usize lit = state.fire->heat(state, at, args.value("radius", 0.5f), 1000.0f);
                 if (lit == 0) return CommandResult::failure(state.fire->full(state) ? "as much burns as may at once (set_destruction_quality)" : "nothing there takes light");
                 return CommandResult::success({{"lit", lit}});
             }
             const world::EntityId id = args["entity"].get<world::EntityId>();
             const world::Entity* e = state.scene.find_here(id);
             if (e == nullptr) return CommandResult::failure("no entity " + std::to_string(id));
             if (e->shape == world::Shape::kit && !args.contains("piece")) return CommandResult::failure("a kit's: say which piece, or a position");
             const std::optional<u32> piece = args.contains("piece") ? std::optional<u32>(args["piece"].get<u32>()) : std::nullopt;
             if (!state.fire->ignite(state, id, piece)) return CommandResult::failure(state.fire->full(state) ? "as much burns as may at once (set_destruction_quality)" : "it does not take light (not of wood or foliage, burnt or burning already, or gone)");
             return CommandResult::success({{"lit", 1}});
         }});

    add(registry,
        {"extinguish",
         "Puts out what burns within `radius` metres of `position` (none given: all of it), wet for a while. Returns `out`: how many.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"position", triple(1e8, "World metres.")}, {"radius", {{"type", "number"}, {"minimum", 0}, {"maximum", 1e6}, {"description", "Metres. Default 3."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.fire == nullptr) return no_physics();
             if (args.contains("radius") && !args.contains("position")) return CommandResult::failure("radius: needs position");
             if (!args.contains("position")) return CommandResult::success({{"out", state.fire->extinguish(state, {}, 1.0e12)}});
             const Json& p = args["position"];
             return CommandResult::success({{"out", state.fire->extinguish(state, {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()}, args.value("radius", 3.0))}});
         }});

    add(registry,
        {"set_fire",
         "How fire goes: `on` (default true; false: explosions set none), `spread` (times how fast it goes from one thing to the "
         "next, default 1, 0 not at all, 10 at most). One building's own: set_kit_breakable's `burns`. With no arguments: as it "
         "is. The world's: saved with it, undoable. Returns both and `burning`, `burnt` (burnt out, this run) and `burning_at`: up to 32 of "
         "what burns (`entity`, `piece`, `position`, `left`: seconds).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"on", {{"type", "boolean"}}}, {"spread", {{"type", "number"}, {"minimum", 0}, {"maximum", FireState::k_most}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.fire == nullptr) return no_physics();
             FireState& f = *state.fire;
             world::Destruction d = state.scene.destruction;
             d.fire = args.value("on", d.fire);
             d.fire_spread = args.value("spread", d.fire_spread);
             change_destruction(state, context, d);
             Json at = Json::array();
             for (const FireState::Spot& s : f.spots()) {
                 if (!s.lit) continue;
                 if (at.size() == 32) break;
                 at.push_back({{"entity", s.entity}, {"piece", s.piece == FireState::k_no_piece ? Json() : Json(s.piece)}, {"position", {s.at.x, s.at.y, s.at.z}}, {"left", s.fuel}});
             }
             return CommandResult::success({{"on", f.settings.on}, {"spread", f.settings.spread}, {"burning", f.burning()}, {"burnt", f.burnt()}, {"burning_at", std::move(at)}});
         }});

    add(registry,
        {"set_ballistics",
         "Tunes the bullets (view state, as the simulation: not saved or undoable; the editor starts with "
         "the defaults): `drag` (1/m, slowing of drag times speed squared; default 0.0007), `blow_per_joule` "
         "(N s of wear on a kit piece each joule left in it; default 0.1: a 3000 J rifle round stopped in a piece wears it by 300 N s, a fifth of the default strength) and `surfaces`, by name, each with "
         "any of resistance (joules a metre, > 0), ricochet_degrees (0 to 90) and ricochet_keep (0 to 1). "
         "Returns get_ballistics (with no recent hits).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"drag", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"blow_per_joule", {{"type", "number"}, {"minimum", 0}, {"maximum", 1e6}}},
                {"surfaces",
                 {{"type", "object"},
                  {"additionalProperties",
                   {{"type", "object"},
                    {"additionalProperties", false},
                    {"properties",
                     {{"resistance", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 1e9}}},
                      {"ricochet_degrees", {{"type", "number"}, {"minimum", 0}, {"maximum", 90}}},
                      {"ricochet_keep", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}}}}}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             sim::BallisticsSettings settings = state.physics->ballistics().settings();
             if (const auto it = args.find("surfaces"); it != args.end()) {
                 for (const auto& [name, values] : it->items()) {
                     const std::optional<world::Surface> surface = world::surface_from_string(name);
                     if (!surface) return CommandResult::failure("surfaces." + name + ": no such surface");
                     if (!values.is_object()) return CommandResult::failure("surfaces." + name + ": must be an object");
                     sim::SurfaceBallistics& b = settings.surfaces[static_cast<usize>(*surface)];
                     for (const auto& [key, value] : values.items()) {
                         const std::string at = "surfaces." + name + "." + key;
                         float* field = key == "resistance"         ? &b.resistance
                                        : key == "ricochet_degrees" ? &b.ricochet_degrees
                                        : key == "ricochet_keep"    ? &b.ricochet_keep
                                                                    : nullptr;
                         if (field == nullptr) return CommandResult::failure(at + ": is not a known argument");
                         if (!value.is_number()) return CommandResult::failure(at + ": must be a number");
                         const double v = value.get<double>();
                         const double hi = key == "resistance" ? 1e9 : key == "ricochet_degrees" ? 90.0 : 1.0;
                         if (!(v >= 0.0 && v <= hi) || (key == "resistance" && !(v > 0.0))) {
                             return CommandResult::failure(at + ": out of range");
                         }
                         *field = static_cast<float>(v);
                     }
                 }
             }
             settings.drag = args.value("drag", settings.drag);
             state.physics->ballistics().settings() = settings;
             state.physics->blow_per_joule = args.value("blow_per_joule", state.physics->blow_per_joule);
             return CommandResult::success(ballistics_json(state, 0));
         }});

    add(registry,
        {"get_hit_zones",
         "What bullets meet on a skinned character (an entity drawing a skinned glTF file): a capsule "
         "round each bone, fitted to the vertices the bone moves most when the file is imported, posed as "
         "the entity is drawn (its animation, or the rest pose) and named by zone from its file's zone map "
         "(the first rule with a word the bone's name holds, ignoring case; default rules: head, neck, arm, "
         "leg, torso for the usual rigs). Returns `zones` (the map), `default` (whether it is the default) "
         "and `capsules` (bone, zone or null, a, b, radius in world metres). A shot (fire) reports the "
         "`zone` and `bone` it met; capsules are flesh.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id"}},
              {"properties", {{"id", {{"type", "integer"}, {"minimum", 1}}}}}},
        false, // brings the animation in line first, as get_animation
         [&state](const Json& args, CommandContext&) {
             if (state.hits == nullptr) return CommandResult::failure("hit shapes are not available");
             const world::EntityId id = args["id"].get<world::EntityId>();
             const world::Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity " + std::to_string(id));
             catch_up_hits(state);
             const sim::HitCharacter* c = state.hits->shapes().find(id);
             if (c == nullptr) {
                 return CommandResult::failure("entity " + std::to_string(id) +
                                               " has no hit shapes (not a visible skinned mesh, or not loaded yet)");
             }
             Json capsules = Json::array();
             for (const sim::HitCapsule& h : c->capsules) {
                 const std::string zone = state.hits->zone_name(id, h.zone);
                 capsules.push_back({{"bone", state.hits->bone_name(id, h.bone)},
                                     {"zone", zone.empty() ? Json(nullptr) : Json(zone)},
                                     {"a", vec(h.a)},
                                     {"b", vec(h.b)},
                                     {"radius", h.radius}});
             }
             const sim::HitZoneMap& map = state.hits->zones(e->mesh);
             return CommandResult::success(Json{{"id", id},
                                                {"zones", zone_map_json(map)},
                                                {"default", map == sim::default_hit_zones()},
                                                {"capsules", std::move(capsules)}});
         }});

    add(registry,
        {"set_hit_zones",
         "Names the hit zones of a skinned file's characters (every entity drawing `mesh`): `zones` is a "
         "list of rules in order, each a `zone` name and the words (`match`) a bone's name may hold, "
         "ignoring case; the first rule that matches names the bone, and a bone no rule matches is in no "
         "zone. `reset` true goes back to the default rules. View state: not saved or undoable (the "
         "editor starts with the defaults). Returns the map.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"mesh"}},
              {"properties",
               {{"mesh", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}},
                {"reset", {{"type", "boolean"}}},
                {"zones",
                 {{"type", "array"},
                  {"maxItems", 256},
                  {"items",
                   {{"type", "object"},
                    {"additionalProperties", false},
                    {"required", {"zone", "match"}},
                    {"properties",
                     {{"zone", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                      {"match",
                       {{"type", "array"},
                        {"minItems", 1},
                        {"maxItems", 64},
                        {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", 128}}}}}}}}}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.hits == nullptr) return CommandResult::failure("hit shapes are not available");
             const std::string mesh = MeshLibrary::normalize(args["mesh"].get<std::string>());
             if (args.value("reset", false)) {
                 if (args.contains("zones")) return CommandResult::failure("give zones or reset, not both");
                 state.hits->reset_zones(mesh);
             } else {
                 if (!args.contains("zones")) return CommandResult::failure("zones (or reset) is needed");
                 sim::HitZoneMap map;
                 for (const Json& r : args["zones"]) {
                     sim::HitZoneRule rule;
                     rule.zone = r["zone"].get<std::string>();
                     for (const Json& w : r["match"]) rule.match.push_back(w.get<std::string>());
                     map.rules.push_back(std::move(rule));
                 }
                 state.hits->set_zones(mesh, std::move(map));
             }
             return CommandResult::success(Json{{"mesh", mesh}, {"zones", zone_map_json(state.hits->zones(mesh))}});
         }});

    add(registry,
        {"keep_damage",
         "Makes what simulating broke part of the world, undoably: every broken building's pieces stay down "
         "where they are drawn (falling ones stop where they are), every felled tree stays down where it "
         "lies (one still falling: where it will), and every dent becomes the ground itself. Kept damage is saved in each cell's file (and in "
         "scene files), streams with its cell, and shows whether simulating or not; stopping the "
         "simulation leaves it. A building moved, resized or given another kit afterwards stands whole "
         "again, and a tree placed anew (another model, size or place) stands. clear_damage takes it "
         "away. Returns `cells` (changed), `tiles` (dents kept), `tiles_out_not_kept` (dented tiles streamed out with "
         "their cells, far off: they stay dents, kept aside, until stopping), the totals kept (`kits`, `pieces`, "
         "`trees`), `mods_kits_not_kept` (broken placements of a kit a mod brought: their damage is not "
         "kept, the world's files hold nothing of a mod's pieces), `baked_crushed` (a trail's or road's baked "
         "things and wear decals a stomp crushed this run, taken out of its baked stretches: `items`, "
         "`decals`) and get_physics.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         false,
         [&state](const Json&, CommandContext& context) {
             if (state.physics == nullptr) return no_physics();
             if (game_shown(state)) return CommandResult::failure(k_game_shown);
             auto kept = std::make_shared<PhysicsState::KeptDamage>(state.physics->keep_damage(
                 state.scene, state.world != nullptr ? std::span<const world::Kit>(state.world->mods_laid().kits) : std::span<const world::Kit>()));
             // Baked trail and road things a stomp crushed this run go with the damage kept (live,
             // the scatter leaves them out and the wear clears them: kept, they stay gone).
             Crushed crushed;
             std::shared_ptr<const world::GroundRecipe> recipe_was, recipe_is;
             if (state.scatter != nullptr || state.road_wear != nullptr) {
                 world::GroundRecipe after = state.scene.recipe;
                 const ScatterPlacer* scatter = state.scatter;
                 crushed = crush_baked(after, scatter != nullptr ? scatter->crusher_list() : std::span<const ScatterPlacer::Crusher>(),
                                       state.road_wear != nullptr ? state.road_wear->dents() : std::span<const PhysicsState::DentMark>(),
                                       scatter != nullptr ? scatter->layers() : std::span<const world::ScatterLayer>(),
                                       scatter != nullptr ? scatter->crush_depth : 0.25f);
                 if (crushed.items + crushed.decals > 0) {
                     recipe_was = std::make_shared<const world::GroundRecipe>(state.scene.recipe);
                     recipe_is = std::make_shared<const world::GroundRecipe>(std::move(after));
                     state.scene.recipe = *recipe_is;
                 }
             }
             if (!kept->before.empty() || !kept->after.empty() || !kept->ground.empty() || recipe_is) {
                 const auto put = [&state, kept, recipe_was, recipe_is](bool after) {
                     if (recipe_is) state.scene.recipe = after ? *recipe_is : *recipe_was;
                     std::unordered_set<world::CellCoord, world::CellCoordHash> cells;
                     for (const auto& [c, d] : kept->before) cells.insert(c);
                     for (const auto& [c, d] : kept->after) cells.insert(c);
                     const world::Damage& to = after ? kept->after : kept->before;
                     for (const world::CellCoord c : cells) {
                         const auto it = to.find(c);
                         // (Held when empty: the cell may have streamed out since, its file holding the other side.)
                         state.scene.set_damage(c, it != to.end() ? it->second : world::CellDamage{}, true);
                     }
                     for (const world::GroundDamage::Kept& g : kept->ground) {
                         state.scene.terrain.restore(g.cell, after ? g.after : g.before,
                                                     after ? g.after_version : g.before_version);
                     }
                 };
                 context.record(scene_change(state, [put] { put(false); }, [put] { put(true); }));
             }
             std::unordered_set<world::CellCoord, world::CellCoordHash> cells;
             for (const auto& [c, d] : kept->before) cells.insert(c);
             for (const auto& [c, d] : kept->after) cells.insert(c);
             Json out = physics_json(state);
             out["cells"] = cells.size();
             out["tiles"] = kept->ground.size();
             // (Dented tiles out with their cells, far off: not kept, they stay dents until stopping.)
             out["tiles_out_not_kept"] = state.physics->ground().kept_out();
             out["kits"] = kept->kits;
             out["pieces"] = kept->pieces;
             out["trees"] = kept->trees;
             out["mods_kits_not_kept"] = kept->kits_not_kept;
             out["baked_crushed"] = {{"items", crushed.items}, {"decals", crushed.decals}};
             return CommandResult::success(out);
         }});

    add(registry,
        {"clear_damage",
         "Takes away the kept damage (keep_damage) of every loaded cell, undoably: broken buildings stand "
         "whole and felled trees stand again (kept craters are the ground now: undo keep_damage, or "
         "sculpt, to take them away). What simulating breaks since is not touched. Returns `cells` "
         "(cleared) and get_physics.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         false,
         [&state](const Json&, CommandContext& context) {
             if (state.physics == nullptr) return no_physics();
             if (game_shown(state)) return CommandResult::failure(k_game_shown);
             world::Damage had = state.scene.damage();
             std::erase_if(had, [](const auto& d) { return d.second.empty(); });
             auto before = std::make_shared<const world::Damage>(std::move(had));
             for (const auto& [c, d] : *before) state.scene.set_damage(c, {}, true);
             if (!before->empty()) {
                 context.record(scene_change(
                     state,
                     [&state, before] {
                         for (const auto& [c, d] : *before) state.scene.set_damage(c, d, true);
                     },
                     [&state, before] {
                         for (const auto& [c, d] : *before) state.scene.set_damage(c, {}, true);
                     }));
             }
             Json out = physics_json(state);
             out["cells"] = before->size();
             return CommandResult::success(out);
         }});

    add(registry,
        {"dent_ground",
         "While simulating, presses a dent into the terrain at `point` (x and z; y is not used): a crater, "
         "a bowl `radius` metres across its middle and `depth` metres deep at the centre with a rim "
         "thrown up round it (`rim`: its height as a share of depth, out to 1.5 radius; default 0.25), or, "
         "with `stretch` over 1, a footprint `stretch` times as long as wide along `yaw` (degrees from "
         "+x toward +z); radius times stretch at most 200. Terrain edits while dented are made to the ground "
         "as authored (a tile edited loses its dents). The ground follows everywhere (drawing, bodies, scatter); a round crater throws "
         "up dust. View state: stopping the simulation puts the ground back exactly, and saving saves it "
         "as it was. Only tiles that exist are dented. Returns `tiles` (changed) and get_physics.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"point", "radius", "depth"}},
              {"properties",
               {{"point", triple(1e8, "World metres.")},
                {"radius", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 200}, {"description", "Metres."}}},
                {"depth", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 100}, {"description", "Metres."}}},
                {"rim", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"stretch", {{"type", "number"}, {"minimum", 1}, {"maximum", 8}}},
                {"yaw", {{"type", "number"}, {"minimum", -360}, {"maximum", 360}, {"description", "Degrees."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr) return no_physics();
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             const Json& p = args["point"];
             world::Dent dent;
             dent.radius = args["radius"].get<double>();
             dent.depth = args["depth"].get<float>();
             dent.rim = args.value("rim", 0.25f);
             dent.stretch = args.value("stretch", 1.0f);
             dent.yaw = degrees_to_radians(args.value("yaw", 0.0f));
             if (dent.radius * static_cast<double>(dent.stretch) > 200.0) {
                 return CommandResult::failure("a dent reaches 200 m at most: radius times stretch");
             }
             const usize tiles =
                 state.physics->dent(state.scene, dent, {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()});
             Json out = physics_json(state);
             out["tiles"] = tiles;
             return CommandResult::success(out);
         }});

    add(registry,
        {"play",
         "Starts or stops play mode: walking the scene as the player, a 1.8 m capsule that walks up steps "
         "(0.4 m), stops at walls, slides off slopes over 50 degrees, jumps (about 1.3 m), pushes dynamic "
         "entities and climbs walls it walks into (W up, S down, A/D along, onto the top; Space pushes off). "
         "Starting puts it on what is under the camera, looking where the camera looks, turns "
         "simulating on and puts the camera at its eyes; in the viewport the mouse looks, W A S D walk, "
         "Shift runs, Space jumps, Esc stops. Stopping takes it away, puts the camera back and simulating "
         "back as it was. A new scene stops it. View state, not undoable. Returns get_player's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"on"}},
              {"properties", {{"on", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.physics == nullptr || state.play == nullptr) return no_play();
             if (args["on"].get<bool>()) {
                 state.follow.person = 0; // the camera is the player's eyes from here (follow_person)
                 if (!state.physics->simulating()) (void)shatter_glass_by_default(state, &context);
                 if (!state.play->start(state.scene, state.camera, state.scene_generation)) {
                     return CommandResult::failure("the player could not be put there");
                 }
                 // (Every animation held to look at a pose, step_animation: a game begins with them moving.)
                 if (state.animation != nullptr) state.animation->set_paused(false);
             } else {
                 state.play->stop(state.camera);
             }
             return CommandResult::success(player_json(state));
         }});

    add(registry,
        {"set_player_start",
         "Sets where a game played in this world begins: a new game's player is put on what is under "
         "`position` ([x, y, z]: where its eyes would be, so a point over the place; one under the ground "
         "with no floor under it counts as on the ground), looking along `yaw` (degrees, as the camera's: 0 "
         "down -z, 90 down -x). Left out, they are the view's now (while playing, the player's eyes), so "
         "stand where a game should begin and call it. `clear` true takes the start away: a new game then "
         "begins under the view the program opened with. Saved with the scene or world. As a game "
         "opens, its main menu stands over the view from the start. Undoable. Returns get_player_start's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"position",
                 {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                {"yaw", {{"type", "number"}, {"minimum", -720}, {"maximum", 720}}},
                {"clear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::optional<world::PlayerStart> to;
             if (!args.value("clear", false)) {
                 world::PlayerStart s;
                 // (The player's eyes while playing, wherever a third-person camera stands.)
                 s.position = state.play != nullptr && state.play->playing() ? state.play->eyes() : state.camera.position;
                 if (args.contains("position")) {
                     const Json& p = args["position"];
                     s.position = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
                 }
                 // (Within what a scene's text may hold.)
                 if (!std::isfinite(s.position.x) || !std::isfinite(s.position.y) || !std::isfinite(s.position.z) ||
                     std::abs(s.position.x) > k_world_reach || std::abs(s.position.y) > k_world_reach || std::abs(s.position.z) > k_world_reach) {
                     return CommandResult::failure("position is no place (numbers within 100,000 km)");
                 }
                 const float yaw = args.value("yaw", state.camera.yaw_degrees);
                 if (!std::isfinite(yaw)) return CommandResult::failure("yaw is no number");
                 s.yaw_degrees = std::remainder(yaw, 360.0f);
                 to = s;
             } else if (args.contains("position") || args.contains("yaw")) {
                 return CommandResult::failure("clear takes the start away: give it alone, or a position and yaw without it");
             }
             const std::optional<world::PlayerStart> before = state.scene.player_start;
             const auto put = [&state](const std::optional<world::PlayerStart>& start) { state.scene.player_start = start; };
             put(to);
             context.record(scene_change(state, [put, before] { put(before); }, [put, to] { put(to); }));
             return CommandResult::success(player_start_json(state));
         }});

    add(registry,
        {"get_player_start",
         "Where a game played in this world begins (set_player_start): `set`, and when set `position` and "
         "`yaw`, and `ground`: the height of the terrain there (null: none known, as where a world's cells "
         "are not loaded).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(player_start_json(state)); }});

    add(registry,
        {"set_player_input",
         "While playing, tells the player what to do, as the keys would (held until changed; a key pressed "
         "takes over again): `forward` and `right` from -1 to 1 along where it looks (W/S and D/A), "
         "`sprint` (Shift: 8 m/s, else 4), `climb` (default true: walked into a wall too steep to walk it "
         "climbs, forward up, back down, right/left along it, at 2 m/s, and pulls itself up onto the top; "
         "false lets go), `jump` true jumps once (as soon as it is on the ground; on a wall it pushes off), "
         "`up` from -1 to 1 swimming (Space up to the surface, C down: in water swim_depth 1.3 m deep over its "
         "feet it swims at 1.6 m/s, carried by a river; shallower it wades, slower the deeper; let be it floats "
         "up), `yaw` and "
         "`pitch` where it looks (degrees, as the camera's: yaw 0 looks down -z, 90 down -x). Leave out what "
         "stays. Time moves with the frames, or with step_player. Returns get_player's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"forward", {{"type", "number"}, {"minimum", -1}, {"maximum", 1}}},
                {"right", {{"type", "number"}, {"minimum", -1}, {"maximum", 1}}},
                {"sprint", {{"type", "boolean"}}},
                {"climb", {{"type", "boolean"}}},
                {"up", {{"type", "number"}, {"minimum", -1}, {"maximum", 1}}},
                {"jump", {{"type", "boolean"}}},
                {"yaw", {{"type", "number"}, {"minimum", -720}, {"maximum", 720}}},
                {"pitch", {{"type", "number"}, {"minimum", -89}, {"maximum", 89}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr || state.play == nullptr) return no_play();
             if (!state.play->playing()) return not_playing();
             PlayerInput in = state.play->input();
             in.forward = args.value("forward", in.forward);
             in.right = args.value("right", in.right);
             in.sprint = args.value("sprint", in.sprint);
             in.climb = args.value("climb", in.climb);
             in.up = args.value("up", in.up);
             state.play->set_input(in);
             state.play->look(args.value("yaw", state.play->yaw()), args.value("pitch", state.play->pitch()));
             if (args.value("jump", false)) state.play->jump();
             state.play->after_step(state.camera, 0.0); // the camera looks the new way at once
             return CommandResult::success(player_json(state));
         }});

    add(registry,
        {"travel_player",
         "While playing, fast travel: puts the player on what is under `position` ([x, y, z]: where its eyes "
         "would be, so give a point over the place; one under the ground with no floor under it is taken "
         "as on the ground, and with nothing under it at all the eyes are there), standing still, off any "
         "wall or carrier, looking the way it did or along `yaw`. The place may be far off, its ground not "
         "read yet (get_terrain has no height there): the player is held at the point (waiting_for_ground) "
         "until the world round it is in, then put down. Run as a game, the loading screen stands meanwhile "
         "(the ground, the plants, the voxel world and its light, as before a new game) and play goes on once "
         "it is in: get_menu's `loading` says how far along; refused while a menu or that screen is up. Else "
         "a travel of over 64 m brings the world in with the same shares of each frame until it is in "
         "(get_engine_info's `arriving`), no screen over it. Input set by set_player_input goes on. "
         "Returns get_player's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"position"}},
              {"properties",
               {{"position",
                 {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                {"yaw", {{"type", "number"}, {"minimum", -720}, {"maximum", 720}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr || state.play == nullptr) return no_play();
             if (!state.play->playing()) return not_playing();
             if (state.menus != nullptr && state.menus->menu() != GameMenus::Menu::none) {
                 return CommandResult::failure("a menu or the loading screen is up: travel once play goes on");
             }
             const Json& p = args["position"];
             const DVec3 to{p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             if (!std::isfinite(to.x) || !std::isfinite(to.y) || !std::isfinite(to.z) || std::abs(to.x) > k_world_reach ||
                 std::abs(to.y) > k_world_reach || std::abs(to.z) > k_world_reach) {
                 return CommandResult::failure("position is no place (numbers within 100,000 km)");
             }
             state.play->look(args.value("yaw", state.play->yaw()), state.play->pitch());
             if (!state.play->travel(state.scene, state.camera, to)) {
                 return CommandResult::failure("the player could not be put there");
             }
             if (state.menus != nullptr) state.menus->player_travelled();
             return CommandResult::success(player_json(state));
         }});

    add(registry,
        {"set_player_view",
         "How the player's view is while playing: `view` \"first\" (through its eyes), \"third\" (from "
         "`distance` metres behind the eyes along where it looks and half a metre up, 1 to 300, 4 unless "
         "set: what shows how small the player is beside what has grown) or \"toggle\" (the other one: for "
         "a key, bind_key). `zoom` multiplies the distance it has (0.1 to 10: 1.5 on one key and 0.67 on "
         "another step back and in). The camera glides between the views; in third it stops short of the "
         "ground, walls and whatever carries the player (her hand, her shoulder), never through them, and "
         "is never lower than the player's knees. The player walks and looks the same in both. `figure` is "
         "the entity drawn as the player's body (0: none; body \"none\", a mesh's feet at its origin and its "
         "front its +z; not a decal, cloth, rope or one that walks): it stands where the player does, facing where it looks, while the camera is back "
         "far enough to see it, and is out of sight otherwise; one with matched clips (set_animation) walks "
         "and runs as the player does. Set before or while playing and kept through play stopped and begun; "
         "another scene has no figure; not saved (a game sets it, by a key or a script). View state, not "
         "undoable. Returns get_player's report (`view`, `view_distance`, `figure`, and while playing `eye`, "
         "`camera` and `view_back`: metres of its boom the camera is out by now).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"view", {{"type", "string"}, {"enum", {"first", "third", "toggle"}}}},
                {"distance", {{"type", "number"}, {"minimum", 1}, {"maximum", 300}}},
                {"zoom", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 10}}},
                {"figure", {{"type", "integer"}, {"minimum", 0}, {"maximum", 9007199254740991.0}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.play == nullptr) return CommandResult::failure("play is not available here");
             PlayState& play = *state.play;
             if (args.contains("figure")) {
                 const world::EntityId id = args["figure"].get<world::EntityId>();
                 if (id != 0) {
                     const world::Entity* e = state.scene.find(id);
                     if (e == nullptr) return CommandResult::failure("no entity " + std::to_string(id));
                     if (e->shape == world::Shape::decal || world::hangs(e->shape)) {
                         return CommandResult::failure("a decal, cloth or rope cannot be the player's figure");
                     }
                     if (e->body != world::BodyKind::none) {
                         return CommandResult::failure("entity " + std::to_string(id) +
                                                       " has a body (set body \"none\" first: it would stand in the player's way)");
                     }
                     if (state.walkers != nullptr && state.walkers->find(id) != nullptr) {
                         return CommandResult::failure("entity " + std::to_string(id) + " walks (stop_walker first)");
                     }
                 }
                 play.set_figure(id, state.scene.identity());
             }
             if (args.contains("distance")) play.set_view_distance(args["distance"].get<float>());
             if (args.contains("zoom")) play.set_view_distance(play.view_distance() * args["zoom"].get<float>());
             if (args.contains("view")) {
                 const std::string view = args["view"].get<std::string>();
                 const bool third = view == "toggle" ? play.view_now() != PlayState::View::third : view == "third";
                 play.set_view(third ? PlayState::View::third : PlayState::View::first);
             }
             return CommandResult::success(player_json(state));
         }});

    add(registry,
        {"step_player",
         "While playing, moves time on by `seconds` now, in fixed 1/60 s steps (at least one), with the "
         "player doing what it was told: for checking where it gets to. Returns get_player's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"seconds"}},
              {"properties",
               {{"seconds",
                 {{"type", "number"}, {"minimum", 0}, {"maximum", 60}, {"description", "Up to a minute."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr || state.play == nullptr) return no_play();
             if (!state.play->playing()) return not_playing();
             const double seconds = args["seconds"].get<double>();
             const u32 steps = std::max(1u, static_cast<u32>(std::lround(seconds / sim::PhysicsWorld::k_step_seconds)));
             state.physics->flush(state.scene);
             hold_ropes(state);
             u32 stepped = 0;
             for (; stepped < steps; ++stepped) {
                 if (!state.play->before_step(state.scene, state.camera, state.scene_generation,
                                              sim::PhysicsWorld::k_step_seconds)) {
                     break; // play stopped (a new scene)
                 }
                 state.physics->run_steps(1);
                 state.play->after_step(state.camera, sim::PhysicsWorld::k_step_seconds);
                 if (state.walkers != nullptr) state.play->place_figure(state.scene, *state.walkers);
             }
             Json out = player_json(state);
             out["stepped"] = stepped;
             return CommandResult::success(out);
         }});

    add(registry,
        {"carry_player",
         "While playing, `entity` (one with a body: a crate, a platform; later a giant's hand) carries the "
         "player: held where it is against it, it goes wherever the entity goes (simulated, or moved), its "
         "input left aside, until `release` true lets it go (it falls on as it was carried) or the body "
         "goes (the entity removed, or changed so its body is made again). View state, not undoable. "
         "Returns get_player's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"entity", {{"type", "integer"}, {"minimum", 1}}}, {"release", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.physics == nullptr || state.play == nullptr) return no_play();
             if (!state.play->playing()) return not_playing();
             const bool release = args.value("release", false);
             if (release == args.contains("entity")) {
                 return CommandResult::failure("give `entity` to carry the player, or `release` true");
             }
             if (release) {
                 state.play->release();
             } else {
                 state.physics->flush(state.scene); // its body in line with the scene
                 const world::EntityId entity = args["entity"].get<world::EntityId>();
                 if (state.play->placing()) {
                     return CommandResult::failure("the player is still being put down (step until "
                                                   "waiting_for_ground is false)");
                 }
                 if (!state.play->carry(entity)) {
                     return CommandResult::failure("entity " + std::to_string(entity) + " has no body to carry the player");
                 }
             }
             return CommandResult::success(player_json(state));
         }});

    add(registry,
        {"get_player",
         "Reports play mode: whether playing and, while it is, the player's feet (`position`), `eye` (the "
         "camera), `velocity`, `on_ground`, `sliding` (on a slope too steep), `standing_on` (an entity's id, "
         "0 the ground, null nothing), `climbing` (on a wall: `wall` its entity, 0 something else, and `wall_normal`, level "
         "and out of it: while the view faces it within 75 degrees, forward climbs it and right goes along it), "
         "`mantling` (pulling itself up onto a ledge), `carried_by` (carry_player: the entity, 0 a body that "
         "is no entity's (or one just removed), null none), "
         "`yaw`, `pitch`, its `input`, `waiting_for_ground` (held still while the ground under it is "
         "still being made), `swimming` and `water_depth` (of the water over its feet, 0 none).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.physics == nullptr || state.play == nullptr) return no_play();
             return CommandResult::success(player_json(state));
         }});
}

} // namespace giant::editor
