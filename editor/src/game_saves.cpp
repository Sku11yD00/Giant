// Game saves in the editor: gathered at once, written and read on a job,
// applied over frames.
#include "game_saves.h"
#include "editor_commands.h"
#include "audio_state.h"
#include "checkpoint_state.h"
#include "trigger_state.h"
#include "use_state.h"

#include "far_ground.h"

#include "people_state.h"

#include "physics_state.h"
#include "play_state.h"
#include "ragdoll_state.h"
#include "follower_state.h"
#include "hand_state.h"
#include "order_state.h"
#include "ride_state.h"
#include "growth_state.h"
#include "walker_state.h"
#include "camera_rigs.h"
#include "clock_state.h"
#include "weather_state.h"
#include "world_streaming.h"

#include "giant/ai/json.h"
#include "giant/world/people.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <cmath>
#include <ctime>
#include <set>

namespace giant::editor {

namespace fs = std::filesystem;
using ai::Json;

namespace {

save::CellKey key_of(world::CellCoord c) { return {c.x, c.z}; }

constexpr usize k_water_name_most = 256; // a water's name as a scene loads it (world::load_water)
// `list[at]` under a name no other in the list has (its own, or that with a number after it).
void free_name(std::vector<world::Water>& list, usize at) {
    const auto taken = [&](const std::string& name) {
        for (usize i = 0; i < list.size(); ++i) {
            if (i != at && list[i].name == name) return true;
        }
        return false;
    };
    if (!taken(list[at].name)) return;
    for (u32 n = 2; n < 1000; ++n) {
        std::string name = list[at].name + " " + std::to_string(n);
        if (!taken(name)) {
            list[at].name = std::move(name);
            return;
        }
    }
    list[at].name.clear(); // (dropped by the caller)
}

std::string camera_text(const EditorCamera& c, bool playing) {
    const Json j = {{"position", {c.position.x, c.position.y, c.position.z}},
                    {"yaw_degrees", c.yaw_degrees},
                    {"pitch_degrees", c.pitch_degrees},
                    {"vertical_fov_degrees", c.vertical_fov_degrees},
                    {"playing", playing}};
    return j.dump(1) + "\n";
}

std::string weather_text(const std::optional<world::Weather>& shown, const world::Ground& ground, double seconds,
                         std::span<const WeatherState::Zone> zones, bool zones_on) {
    Json j = Json::object();
    j["zones_on"] = zones_on;
    j["weather"] = shown ? Json::parse(world::save_weather(*shown)) : Json(nullptr);
    j["wetness"] = ground.wetness;
    j["snow_cover"] = ground.snow_cover;
    j["ice"] = ground.ice;
    j["sea_ice"] = ground.sea_ice;
    j["rinsed"] = ground.rinsed;
    j["spotted"] = ground.spotted;
    j["frost"] = ground.frost;
    j["seconds"] = seconds; // the weather's clock (a changing weather's spell, the storms' lives)
    if (!zones.empty()) { // the ground in each weather zone (the zones are the scene's)
        Json list = Json::array();
        for (const WeatherState::Zone& z : zones) {
            list.push_back({{"name", z.zone.name}, {"wetness", z.ground.wetness}, {"snow_cover", z.ground.snow_cover}, {"ice", z.ground.ice}});
        }
        j["zones"] = std::move(list);
    }
    return j.dump(1) + "\n";
}

bool finite_in(const Json& j, double lo, double hi, double& out) {
    if (!j.is_number() || j.is_boolean()) return false;
    out = j.get<double>();
    return std::isfinite(out) && out >= lo && out <= hi;
}

constexpr usize k_max_saved_poses = 65536;
constexpr usize k_max_reason = 256;

// A save's people as text (made on the job: there may be tens of thousands).
std::string people_text(const std::vector<GameSaves::SavedPerson>& people) {
    Json list = Json::array();
    for (const GameSaves::SavedPerson& s : people) {
        Json j = {{"id", s.id}};
        if (s.moved) j["at"] = Json::array({s.at.position.x, s.at.position.y, s.at.position.z, s.at.yaw});
        if (s.trip) {
            Json trip = {{"to", Json::array({s.to.x, s.to.y, s.to.z})}, {"speed", s.speed}, {"within", s.within}};
            if (!s.place.empty()) trip["place"] = s.place;
            j["trip"] = std::move(trip);
        }
        if (s.did && s.kept.said != 0) {
            Json did = {{"said", s.kept.said}, {"entry", s.kept.entry}};
            if (!s.kept.place.empty()) did["place"] = s.kept.place;
            if (s.kept.failed) did["failed"] = true;
            if (s.kept.own_trip) did["own_trip"] = true;
            if (s.kept.own) did["own"] = true;
            j["did"] = std::move(did);
        }
        if (s.did && !s.kept.behaviour.empty()) {
            Json in = {{"behaviour", s.kept.behaviour}, {"state", s.kept.state}, {"seconds", s.kept.in_state}};
            if (s.kept.settled) in["settled"] = true;
            j["in"] = std::move(in);
        }
        list.push_back(std::move(j));
    }
    return Json{{"people", std::move(list)}}.dump(1) + "\n";
}
constexpr float k_max_bone_speed = 1000.0f; // m/s and rad/s, each part (what the physics takes back)
constexpr double k_max_lying = 1e9;         // seconds
constexpr u32 k_max_joint = 65535;

// As the physics takes a bone's speed back (PhysicsWorld::place_ragdoll).
bool slow_enough(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && length(v) <= k_max_bone_speed;
}

bool sound_scale(const Vec3& v) {
    return std::fabs(v.x) >= 1e-3f && std::fabs(v.y) >= 1e-3f && std::fabs(v.z) >= 1e-3f && std::fabs(v.x) <= 1e3f &&
           std::fabs(v.y) <= 1e3f && std::fabs(v.z) <= 1e3f;
}

std::optional<WalkerState::Phase> phase_of(const Json& j) {
    if (!j.is_string()) return std::nullopt;
    for (const WalkerState::Phase p : {WalkerState::Phase::searching, WalkerState::Phase::walking,
                                       WalkerState::Phase::arrived, WalkerState::Phase::failed}) {
        if (j.get<std::string>() == WalkerState::to_string(p)) return p;
    }
    return std::nullopt;
}

Json vec_json(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }
Json quat_json(const Quat& q) { return Json::array({q.x, q.y, q.z, q.w}); }

bool read_vec(const Json& j, DVec3& out) {
    double v[3];
    if (!j.is_array() || j.size() != 3) return false;
    for (usize i = 0; i < 3; ++i)
        if (!finite_in(j[i], -1e8, 1e8, v[i])) return false;
    out = {v[0], v[1], v[2]};
    return true;
}

bool read_quat(const Json& j, Quat& out) {
    double v[4];
    if (!j.is_array() || j.size() != 4) return false;
    for (usize i = 0; i < 4; ++i)
        if (!finite_in(j[i], -1.01, 1.01, v[i])) return false;
    const double len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);
    if (std::fabs(len - 1.0) > 1e-3) return false;
    out = {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]), static_cast<float>(v[3])};
    return true;
}

bool read_vec3f(const Json& j, double limit, Vec3& out) {
    double v[3];
    if (!j.is_array() || j.size() != 3) return false;
    for (usize i = 0; i < 3; ++i)
        if (!finite_in(j[i], -limit, limit, v[i])) return false;
    out = {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])};
    return true;
}

Json camera_json(const EditorCamera& c) {
    return {{"position", {c.position.x, c.position.y, c.position.z}},
            {"yaw_degrees", c.yaw_degrees},
            {"pitch_degrees", c.pitch_degrees},
            {"vertical_fov_degrees", c.vertical_fov_degrees}};
}

bool read_camera(const Json& j, EditorCamera& c) {
    double v[3];
    DVec3 p;
    if (!j.is_object() || !j.contains("position") || !read_vec(j["position"], p) ||
        !finite_in(j.value("yaw_degrees", Json(0.0)), -1e6, 1e6, v[0]) ||
        !finite_in(j.value("pitch_degrees", Json(0.0)), -89.0, 89.0, v[1]) ||
        !finite_in(j.value("vertical_fov_degrees", Json(60.0)), 1.0, 170.0, v[2]))
        return false;
    c.position = p;
    c.yaw_degrees = static_cast<float>(v[0]);
    c.pitch_degrees = static_cast<float>(v[1]);
    c.vertical_fov_degrees = static_cast<float>(v[2]);
    return true;
}

// Only the keys named (a typo must not silently drop data).
bool only_keys(const Json& j, std::initializer_list<const char*> keys) {
    for (const auto& [k, v] : j.items()) {
        (void)v;
        if (std::none_of(keys.begin(), keys.end(), [&](const char* n) { return k == n; })) return false;
    }
    return true;
}

} // namespace

// What a save or load gathered (the main thread) and its job's result.
struct GameSaves::Sections {
    std::optional<EditorCamera> camera;
    bool playing = false;
    bool has_weather = false; // the section was there
    std::optional<world::Weather> weather;
    std::vector<world::Water> water; // the lakes play left
    world::Ground ground;
    std::optional<double> weather_seconds; // the weather's clock (older saves: none)
    std::optional<bool> zones_on; // the weather zones there, or not (older saves: as the scene has it)
    std::vector<std::pair<std::string, world::Ground>> zone_grounds; // by weather zone (older saves: none)
    std::optional<SavedPlayer> player;
    std::optional<std::pair<double, i32>> time; // the clock's hours and day
    bool has_bodies = false;
    bool simulating = false;
    std::vector<SavedPose> poses;
    std::vector<SavedWalker> walkers;
    std::vector<SavedRagdoll> ragdolls;
    std::vector<SavedPerson> people;
    struct Grown {
        world::EntityId entity = 0;
        GrowthState::Growth growth;
        std::optional<GrowthState::Seen> seen;
    };
    std::vector<Grown> growth;
    struct Following {
        world::EntityId entity = 0;
        world::EntityId leader = 0; // 0: the player
        FollowerState::Settings settings;
    };
    std::vector<Following> followers;
    std::vector<HandState::Saved> hands;
    std::optional<RideState::Saved> ride;
    std::map<std::string, bool> sounds_switched; // emitters a game turned on or off (play_sound_emitter)
    std::optional<Checkpoint> checkpoint;        // the checkpoint reached (set_checkpoint)
    u32 respawns = 0;
    std::vector<UseState::Kept> uses_kept;       // use points used, turned on or off, cooling
    std::vector<TriggerState::Kept> zones_kept;  // trigger zones fired, turned on or off, cooling
    Json values = Json::object();                // what the game remembers (set_game_values)
    std::map<world::EntityId, Changed> changed;  // what the game had changed in the level
};

struct GameSaves::Pending {
    bool load = false;
    bool autosave = false;
    bool remove = false; // a delete's
    std::string slot;
    fs::path path;
    std::string error;
    u64 generation = 0, session = 0; // the scene's and the world's when it began
    // A save's.
    save::Committed committed;
    std::shared_ptr<const std::map<save::CellKey, GameCell>> cells;
    // A load's.
    save::Manifest manifest;
    std::vector<std::pair<world::CellCoord, GameCell>> loaded;
    Sections sections;
};

// What a save's records depend on of the world: its kits (pieces) and scatter (tree points) and
// its ground's samples; not its lighting, weather, cells or next id, which every edit moves.
// The kits its mods laid over it are of it too (after its own: a placement builds a mod's pieces,
// so a save made with a mod's kit is not one of the world without it).
u64 GameSaves::world_identity(const WorldStreaming& world) {
    const world::WorldIndex& index = world.index();
    world::WorldIndex kept;
    kept.kits = index.kits;
    kept.kits.insert(kept.kits.end(), world.mods_laid().kits.begin(), world.mods_laid().kits.end());
    kept.scatter = index.scatter;
    kept.scatter_graphs = index.scatter_graphs;
    kept.terrain_samples = index.terrain_samples;
    return save::hash_text(world::save_world_index(kept));
}

GameSaves::GameSaves() = default;

GameSaves::~GameSaves() { m_jobs.wait(m_group); }

fs::path GameSaves::root(const EditorState& state) {
    if (state.world == nullptr || !state.world->active(state.scene_generation)) return {};
    return state.world->folder() / "saves";
}

bool GameSaves::busy() const { return m_in_flight || !m_applying.empty() || m_sections != nullptr; }

void GameSaves::wait() { m_jobs.wait(m_group); }

GameSaves::Base& GameSaves::base_for(const fs::path& slot_path) {
    return slot_path.filename() == k_autosave_slot ? m_auto_base : m_base;
}

std::string GameSaves::begin_save(EditorState& state, const std::string& slot) { return save_to(state, slot, false); }

std::string GameSaves::save_to(EditorState& state, const std::string& slot, bool autosave) {
    follow(state);
    if (busy()) return "a save or load is under way";
    if (!save::valid_name(slot)) return "a slot's name is 1 to 64 of lowercase letters, digits, '-' and '_'";
    const fs::path root_path = root(state);
    if (root_path.empty()) return "no world open (game saves are kept beside a world: open_world)";
    const auto gather_from = std::chrono::steady_clock::now();
    // What to keep, gathered now (copies only).
    world::Damage shown = state.physics != nullptr ? state.physics->game_damage_now(state.scene) : state.scene.game_damage();
    auto cells = std::make_shared<std::map<save::CellKey, GameCell>>();
    for (auto& [c, d] : shown) (*cells)[key_of(c)].damage = std::move(d);
    // The ground a game shows dented (its own and a simulation's), and a loaded game's still waiting for its tile.
    if (state.physics != nullptr) {
        for (auto& [c, h] : state.physics->ground_now(state.scene)) (*cells)[key_of(c)].ground = std::move(h);
    }
    // (Waiting wins: when its tile comes in the game's ground is pressed and the dents there go.)
    for (const auto& [k, h] : m_ground_waiting) (*cells)[k].ground = h;
    const bool playing = state.play != nullptr && state.play->playing();
    std::map<std::string, std::string> sections;
    // (The player's eyes while playing, wherever a third-person camera stands: a save with no
    // player in it yet begins under them.)
    EditorCamera eyes = state.camera;
    if (playing) {
        // (Where the player looks and its own field of view, not a camera rig's or its shake.)
        eyes.position = state.play->eyes();
        eyes.yaw_degrees = state.play->yaw();
        eyes.pitch_degrees = state.play->pitch();
        if (state.camera_rigs != nullptr && state.camera_rigs->view_fov()) eyes.vertical_fov_degrees = *state.camera_rigs->view_fov();
    }
    sections["camera"] = camera_text(eyes, playing);
    // The weather it is going to (a blend under way saved as where it ends), and the ground now.
    const std::optional<world::Weather>& target = weather() != nullptr ? *weather() : state.scene.weather;
    sections["weather"] = weather_text(target, state.weather != nullptr ? state.weather->scene_ground() : world::Ground{},
                                       state.weather != nullptr ? state.weather->time() : 0.0,
                                       state.weather != nullptr ? state.weather->zones() : std::span<const WeatherState::Zone>{},
                                       weather_zones_on(state.scene));
    // The lakes play left where the ground was struck (as they stand: one still filling is
    // saved as full as it is), with a loaded game's not left again yet.
    {
        // (Always written, as the people are: a slot saved over would keep its old lakes. A
        // lake left since with a waiting one's name takes a free one; no more than a scene holds,
        // no name longer than one loads.)
        std::vector<world::Water> left = m_water_waiting;
        const bool ours_out = state.physics == nullptr || !state.physics->simulating() || state.physics->runs() != m_water_run;
        if (ours_out) left.insert(left.end(), m_water_ours.begin(), m_water_ours.end());
        if (state.physics != nullptr) {
            const std::vector<world::Water>& now = state.physics->water_left();
            left.insert(left.end(), now.begin(), now.end());
        }
        for (usize i = 1; i < left.size(); ++i) free_name(left, i);
        std::erase_if(left, [](const world::Water& w) { return w.name.empty() || w.name.size() > k_water_name_most; });
        if (left.size() > world::k_max_waters) left.resize(world::k_max_waters);
        sections["water"] = world::save_water(left);
    }
    // The time of day play reached.
    if (state.clock != nullptr) {
        const world::Clock& c = state.clock->shown();
        sections["clock"] = Json{{"hours", c.hours}, {"day", c.day}}.dump(1) + "\n";
    }
    // What the game remembers, and what it changed in the level (its logic's commands; else the scripts would
    // have to do all of it again after a load).
    // (Always written, with nothing in them too: a slot saved over would keep its old ones.)
    sections["values"] = Json{{"values", playing ? state.logic.values : Json::object()}}.dump(1) + "\n";
    {
        std::vector<world::Entity> changed;
        Json taken = Json::array(), made = Json::array();
        for (const world::EntityId id : playing ? state.scene.ids_by_game() : std::vector<world::EntityId>{}) {
            if (m_changed_waiting.count(id) != 0) continue;
            if (const world::Entity* e = state.scene.find(id)) changed.push_back(*e);
            else taken.push_back(id);
            // (Not one a person made meanwhile: that is the level's own.)
            if (id >= world::k_made_entity_base && state.scene.made_by_game(id)) made.push_back(id);
        }
        for (const auto& [id, c] : m_changed_waiting) { // (a load's, still waiting for their cells)
            if (!playing) break;
            if (c.as) changed.push_back(*c.as);
            else taken.push_back(id);
        }
        sections["level"] = Json{{"changed", world::save_entities(changed)}, {"taken", std::move(taken)}, {"made", std::move(made)}}.dump(1) + "\n";
    }
    // The player as it is (put down: else a load puts it under the camera again, as play starting does).
    if (playing && state.play->placing() && state.play->pending_start()) {
        // Still being put down where a load had it: kept as that load had it.
        const SavedPlayer& at = *state.play->pending_start();
        Json p = {{"feet", vec_json(at.feet)},
                  {"velocity", Json::array({at.velocity.x, at.velocity.y, at.velocity.z})},
                  {"climbing", at.climbing ? Json::array({at.climbing->x, at.climbing->y, at.climbing->z}) : Json(nullptr)},
                  {"carried_by", at.carried_by ? Json(*at.carried_by) : Json(nullptr)},
                  {"returns_to", camera_json(at.returns_to)},
                  {"was_simulating", at.was_simulating}};
        sections["player"] = p.dump(1) + "\n";
    } else if (playing && !state.play->placing()) {
        if (const std::optional<sim::CharacterState> c = state.play->player()) {
            Json p = {{"feet", vec_json(c->position)},
                      {"velocity", Json::array({c->velocity.x, c->velocity.y, c->velocity.z})},
                      {"climbing", c->climbing && !c->mantling
                                       ? Json::array({c->wall_normal.x, c->wall_normal.y, c->wall_normal.z})
                                       : Json(nullptr)},
                      {"carried_by", Json(nullptr)},
                      {"returns_to", camera_json(state.play->returns_to())},
                      {"was_simulating", state.play->was_simulating()}};
            if (const std::optional<world::EntityId> by = state.play->carried_by()) p["carried_by"] = *by;
            const bool finite = std::isfinite(c->position.x) && std::isfinite(c->position.y) &&
                                std::isfinite(c->position.z) && std::fabs(c->position.y) <= 1e8 &&
                                std::fabs(c->position.x) <= 1e8 && std::fabs(c->position.z) <= 1e8 &&
                                std::isfinite(c->velocity.x) && std::isfinite(c->velocity.y) &&
                                std::isfinite(c->velocity.z);
            if (finite) sections["player"] = p.dump(1) + "\n";
        }
    }
    // Whether simulating, and the dynamic entities it moved (each with where the scene has it: one
    // moved in the world since is not this save's), those of a load not put back yet too.
    usize posed = 0;
    {
        Json poses = Json::array();
        const bool simulating = state.physics != nullptr && state.physics->simulating();
        const auto add = [&](world::EntityId id, const DVec3& p, const Quat& r, const DVec3& of_p, const Quat& of_r) {
            if (poses.size() >= k_max_saved_poses) return;
            // Only what a load reads back (a body fallen out of the world is not kept: it would refuse the save).
            const auto in = [](const DVec3& v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) <= 1e8 &&
                       std::fabs(v.y) <= 1e8 && std::fabs(v.z) <= 1e8;
            };
            const auto unit = [](const Quat& q) {
                return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
            };
            if (!in(p) || !in(of_p) || !unit(r) || !unit(of_r)) return;
            poses.push_back({{"entity", id},
                             {"position", vec_json(p)},
                             {"rotation", quat_json(r)},
                             {"of", {{"position", vec_json(of_p)}, {"rotation", quat_json(of_r)}}}});
        };
        if (simulating) {
            std::vector<world::EntityId> ids;
            for (const auto& [id, pose] : state.physics->bodies().poses()) ids.push_back(id);
            std::sort(ids.begin(), ids.end());
            for (const world::EntityId id : ids) {
                const world::Transform* placed = state.physics->bodies().placed(id);
                const world::Entity* e = state.scene.find(id);
                if (placed == nullptr || e == nullptr || !(e->transform == *placed)) continue; // stale
                // (Where its body is, not where it is drawn a step behind: loaded, it goes on from there.)
                const std::optional<world::Transform> body = state.physics->bodies().body_at(id);
                const world::Transform& pose = body ? *body : state.physics->bodies().poses().at(id);
                add(id, pose.position, pose.rotation, placed->position, placed->rotation);
            }
            for (const auto& [id, p] : m_poses_waiting) {
                if (state.physics->bodies().poses().count(id) == 0) add(id, p.position, p.rotation, p.of_position, p.of_rotation);
            }
        }
        posed = poses.size();
        sections["bodies"] = Json{{"simulating", simulating}, {"poses", std::move(poses)}}.dump(1) + "\n";
    }
    // The walkers (only while simulating: they walk with it), those of a load not walking again yet too.
    usize walking = 0;
    {
        Json walkers = Json::array();
        const auto in = [](const DVec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) <= 1e8 &&
                   std::fabs(v.y) <= 1e8 && std::fabs(v.z) <= 1e8;
        };
        const auto add = [&](const SavedWalker& w) {
            const WalkerState::Resume& r = w.resume;
            const Vec3& v = r.velocity;
            const Quat& q = w.of_rotation;
            const double len = std::sqrt(static_cast<double>(q.x) * q.x + static_cast<double>(q.y) * q.y +
                                         static_cast<double>(q.z) * q.z + static_cast<double>(q.w) * q.w);
            // Only what a load reads back (one fallen out of the world is not kept: it would refuse the save).
            if (walkers.size() >= WalkerState::k_max_walkers || !in(r.feet) || !in(r.target) || !in(w.of_position) ||
                !(std::fabs(r.yaw) <= 10.0f) || !(std::fabs(v.x) <= 1e4f) || !(std::fabs(v.y) <= 1e4f) ||
                !(std::fabs(v.z) <= 1e4f) || !(r.speed > 0.0f && r.speed <= 20.0f) || !(std::fabs(len - 1.0) <= 1e-3))
                return;
            walkers.push_back({{"entity", w.entity},
                               {"feet", vec_json(r.feet)},
                               {"yaw", r.yaw},
                               {"velocity", Json::array({v.x, v.y, v.z})},
                               {"target", vec_json(r.target)},
                               {"speed", r.speed},
                               {"phase", WalkerState::to_string(r.phase)},
                               {"reason", r.reason.substr(0, k_max_reason)},
                               {"of", {{"position", vec_json(w.of_position)}, {"rotation", quat_json(w.of_rotation)}}}});
            if (r.short_of != 0.0) walkers.back()["short_of"] = r.short_of;
        };
        if (state.physics != nullptr && state.physics->simulating() && state.walkers != nullptr) {
            std::vector<world::EntityId> ids;
            // (Of a run stopped since, not this game's: let go on the next step.)
            if (state.walkers->current(state.scene))
                for (const auto& [id, w] : state.walkers->walkers()) ids.push_back(id);
            std::sort(ids.begin(), ids.end());
            for (const world::EntityId id : ids) {
                const WalkerState::Walker& w = state.walkers->walkers().at(id);
                const world::Entity* e = state.scene.find(id);
                const std::optional<WalkerState::Standing> c = state.walkers->standing(id);
                if (e == nullptr || !c) continue; // (gone: let go, or its character made again, on the next step)
                if (e->person != 0) continue; // (a person's entity walking its trip: neither is the save's)
                SavedWalker saved;
                saved.entity = id;
                saved.resume = {c->feet, w.yaw, c->velocity, w.target, w.settings.speed, w.phase, w.reason, w.short_of};
                saved.of_position = e->transform.position;
                saved.of_rotation = e->transform.rotation;
                add(saved);
            }
            if (state.physics->runs() == m_walkers_run) {
                for (const auto& [id, w] : m_walkers_waiting) {
                    if (!std::binary_search(ids.begin(), ids.end(), id)) add(w);
                }
            }
        }
        walking = walkers.size();
        sections["walkers"] = Json{{"walkers", std::move(walkers)}}.dump(1) + "\n";
    }
    // What has grown (only while simulating: it goes back when that stops), each one's size and spurt.
    usize grown = 0;
    {
        Json growing = Json::array();
        if (state.physics != nullptr && state.physics->simulating() && state.growth != nullptr) {
            // (Stopped and started again since the last frame: what grew before is not this game's.)
            state.growth->follow(state.scene, true, state.physics->runs());
            for (const auto& [id, g] : state.growth->growing()) {
                Json one = {{"entity", id},
                            {"size", g.size},
                            {"from", g.from},
                            {"to", g.to},
                            {"seconds", g.seconds},
                            {"elapsed", g.elapsed},
                            {"linear", g.linear}};
                // (Where it is kept and from how far it is seen: so its cell comes in from afar after loading.)
                if (const GrowthState::Seen* seen = state.growth->seen_of(id); seen != nullptr && seen->metres > 0.0f) {
                    one["cell"] = Json::array({seen->cell.x, seen->cell.z});
                    one["seen"] = seen->metres;
                }
                growing.push_back(std::move(one));
            }
        }
        grown = growing.size();
        sections["growth"] = Json{{"growing", std::move(growing)}}.dump(1) + "\n";
    }
    // Who follows whom (only while simulating: they are let go when that stops).
    usize following = 0;
    {
        Json list = Json::array();
        if (state.physics != nullptr && state.physics->simulating() && state.followers != nullptr) {
            state.followers->current(state.scene, *state.physics);
            for (const FollowerState::Follower& f : state.followers->followers()) {
                list.push_back({{"entity", f.entity},
                                {"leader", f.leader},
                                {"distance", f.settings.distance},
                                {"speed", f.settings.speed},
                                {"run_speed", f.settings.run_speed},
                                {"run_from", f.settings.run_from},
                                {"back_off", f.settings.back_off}});
            }
        }
        following = list.size();
        sections["followers"] = Json{{"followers", std::move(list)}}.dump(1) + "\n";
    }
    // The checkpoint reached this play (set_checkpoint), and how often the player went back.
    // (Written when not playing too, as none: a slot saved over does not keep the last play's.)
    if (state.checkpoints != nullptr) {
        Json reached(nullptr);
        if (const std::optional<Checkpoint>& c = state.checkpoints->reached(); c && playing) {
            reached = {{"name", c->name}, {"position", vec_json(c->position)}, {"yaw", c->yaw_degrees}};
        }
        sections["checkpoint"] = Json{{"reached", std::move(reached)}, {"respawns", playing ? state.checkpoints->respawns() : 0u}}.dump(1) + "\n";
    }
    // What the play has used: the use points pressed and the trigger zones fired (one that works once stays
    // used), those enable_use and enable_trigger turned, and the cooldowns still running.
    // (Written when not playing too, as none: a slot saved over does not keep the last play's.)
    if (state.uses != nullptr || state.triggers != nullptr) {
        Json uses = Json::array(), zones = Json::array();
        if (playing && state.uses != nullptr) {
            for (const UseState::Kept& k : state.uses->kept()) {
                // (Only of points the scene has: a name it had once is not carried from save to save.)
                if (std::none_of(state.scene.uses.begin(), state.scene.uses.end(), [&](const world::UsePoint& u) { return u.name == k.name; })) continue;
                // (Within what a load takes back.)
                Json one{{"name", k.name}, {"fired", k.fired_once}, {"used", std::min(k.used, u64{1} << 53)}, {"quiet", std::min(k.quiet_for, 1.0e9)}};
                if (k.enabled) one["enabled"] = *k.enabled;
                uses.push_back(std::move(one));
            }
        }
        if (playing && state.triggers != nullptr) {
            for (const TriggerState::Kept& k : state.triggers->kept()) {
                if (std::none_of(state.scene.triggers.begin(), state.scene.triggers.end(), [&](const world::TriggerZone& z) { return z.name == k.name; })) continue;
                Json one{{"name", k.name}, {"fired", k.fired_once}, {"enters", std::min(k.enters, u64{1} << 53)}, {"exits", std::min(k.exits, u64{1} << 53)},
                         {"quiet", std::min(k.quiet_for, 1.0e9)}};
                if (k.enabled) one["enabled"] = *k.enabled;
                if (k.occupied) one["inside"] = true;
                zones.push_back(std::move(one));
            }
        }
        sections["used"] = Json{{"uses", std::move(uses)}, {"zones", std::move(zones)}}.dump(1) + "\n";
    }
    // The sound emitters the game turned on or off this play (play_sound_emitter).
    if (state.audio != nullptr) {
        Json switched = Json::object();
        state.audio->keep_emitter_overrides(state.scene); // (only those of emitters here: at most one each)
        for (const auto& [name, on] : state.audio->emitter_overrides()) switched[name] = on;
        sections["sounds"] = Json{{"switched", std::move(switched)}}.dump(1) + "\n";
    }
    // Who offers a hand or holds the player on one (only while simulating; one being taken back is not
    // kept; those of a load still waited for are).
    usize reaching = 0;
    bool riding = false;
    {
        Json list = Json::array();
        const auto around = hands_around(state);
        if (around && state.physics->simulating()) {
            state.hands->current(*around);
            for (const HandState::Saved& h : state.hands->saved()) {
                list.push_back({{"entity", h.entity},
                                {"hand", h.side == 0 ? "left" : "right"},
                                {"held", h.held},
                                {"carrying", h.carrying},
                                {"take", h.take},
                                {"withdraw", h.withdraw},
                                {"to", vec_json(h.to)},
                                {"seconds", h.seconds}});
            }
        }
        reaching = list.size();
        Json hands_section = Json{{"hands", std::move(list)}};
        // Who the player rides (with the hands: a shoulder is where a hand sets them).
        if (const auto rides = rides_around(state); rides && state.physics->simulating()) {
            state.rides->current(*rides);
            if (const auto r = state.rides->saved()) {
                hands_section["ride"] = {{"entity", r->entity}, {"shoulder", r->side == 0 ? "left" : "right"}, {"steer", r->steer}};
                riding = true;
            }
        }
        sections["hands"] = hands_section.dump(1) + "\n";
    }
    // The ragdolls (only while simulating: they lie in it), those of a load not lying again yet too.
    usize lying = 0;
    {
        Json ragdolls = Json::array();
        const auto in = [](const DVec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) <= 1e8 &&
                   std::fabs(v.y) <= 1e8 && std::fabs(v.z) <= 1e8;
        };
        const auto unit = [](const Quat& q) {
            const double len = std::sqrt(static_cast<double>(q.x) * q.x + static_cast<double>(q.y) * q.y +
                                         static_cast<double>(q.z) * q.z + static_cast<double>(q.w) * q.w);
            return std::fabs(len - 1.0) <= 1e-3;
        };
        const auto slow = [](const Vec3& v) { return slow_enough(v); };
        const auto sized = [](const Vec3& v) { return sound_scale(v); };
        const auto add = [&](const SavedRagdoll& g) {
            const RagdollState::Resume& r = g.resume;
            // Only what a load reads back (one fallen out of the world is not kept: it would refuse the save).
            if (ragdolls.size() >= RagdollState::k_max_ragdolls || r.bones.empty() || r.bones.size() != r.joints.size() ||
                r.bones.size() > sim::k_max_ragdoll_bones || !in(g.of_position) || !unit(g.of_rotation) || !sized(g.of_scale) ||
                !(r.lying >= 0.0 && r.lying <= k_max_lying))
                return;
            Json bones = Json::array();
            bool awake = false;
            for (usize b = 0; b < r.bones.size(); ++b) {
                const sim::BodyState& s = r.bones[b];
                Quat q = s.rotation;
                if (!unit(q)) q = normalize(q);
                if (r.joints[b] > k_max_joint || !in(s.position) || !unit(q) || !slow(s.linear_velocity) || !slow(s.angular_velocity))
                    return;
                awake = awake || s.active;
            }
            // Each bone a row of numbers (a field of the fallen is many): its joint, where, its turn, and for
            // one not asleep how it moves and spins.
            for (usize b = 0; b < r.bones.size(); ++b) {
                const sim::BodyState& s = r.bones[b];
                const Quat q = unit(s.rotation) ? s.rotation : normalize(s.rotation);
                Json row = Json::array({r.joints[b], s.position.x, s.position.y, s.position.z, q.x, q.y, q.z, q.w});
                if (awake) {
                    for (const float v : {s.linear_velocity.x, s.linear_velocity.y, s.linear_velocity.z, s.angular_velocity.x,
                                          s.angular_velocity.y, s.angular_velocity.z})
                        row.push_back(v);
                }
                bones.push_back(std::move(row));
            }
            ragdolls.push_back({{"entity", g.entity},
                                {"asleep", !awake},
                                {"lying", r.lying},
                                {"bones", std::move(bones)},
                                {"of",
                                 {{"position", vec_json(g.of_position)},
                                  {"rotation", quat_json(g.of_rotation)},
                                  {"scale", Json::array({g.of_scale.x, g.of_scale.y, g.of_scale.z})}}}});
        };
        if (state.physics != nullptr && state.physics->simulating() && state.ragdolls != nullptr) {
            std::vector<world::EntityId> ids;
            // (Of a run stopped since, not this game's: let go on the next step.)
            if (state.ragdolls->current(state.scene))
                for (const auto& [id, r] : state.ragdolls->ragdolls()) ids.push_back(id);
            std::sort(ids.begin(), ids.end());
            for (const world::EntityId id : ids) {
                const world::Entity* e = state.scene.find(id);
                std::optional<RagdollState::Resume> r = state.ragdolls->lies(state.scene, id);
                if (e == nullptr || !r) continue; // (gone: let go on the next step)
                if (e->person != 0) continue; // (a person's entity struck down: made again standing, not the save's)
                SavedRagdoll saved;
                saved.entity = id;
                saved.resume = std::move(*r);
                saved.of_position = e->transform.position;
                saved.of_rotation = e->transform.rotation;
                saved.of_scale = e->transform.scale;
                add(saved);
            }
            if (state.physics->runs() == m_ragdolls_run) {
                for (const auto& [id, g] : m_ragdolls_waiting) {
                    if (!std::binary_search(ids.begin(), ids.end(), id)) add(g);
                }
            }
        }
        lying = ragdolls.size();
        sections["ragdolls"] = Json{{"ragdolls", std::move(ragdolls)}}.dump(1) + "\n";
    }
    // The people (only while simulating: they travel by its clock): those not where the scene has
    // them, on a trip, or following a routine; those of a load not put back yet too.
    std::vector<SavedPerson> people;
    if (state.physics != nullptr && state.physics->simulating() && state.travel != nullptr) {
        const PeopleTravel::Clock clock = PeopleTravel::clock_of(*state.physics);
        state.travel->sync(state.scene, clock.run, clock.seconds);
        const auto in = [](const DVec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) <= 1e8 &&
                   std::fabs(v.y) <= 1e8 && std::fabs(v.z) <= 1e8;
        };
        // (Those waiting are in the order of their ids, as the scene's people are: taken as they come.)
        usize waiting = state.physics->runs() == m_people_run ? m_people_next : m_people_waiting.size();
        const auto& moved = state.travel->moved();
        if (state.routines != nullptr) state.routines->ready(state.scene, *state.travel);
        // (Those in a later state of their behaviour are written too: at most those behaving.)
        const usize behaving = state.routines != nullptr ? state.routines->stats().behaving : 0;
        people.reserve(std::min(state.scene.people.size(),
                                moved.size() + state.travel->stats().trips + (m_people_waiting.size() - waiting) + behaving));
        for (usize i = 0; i < state.scene.people.size(); ++i) {
            const world::Person& person = state.scene.people[i];
            while (waiting < m_people_waiting.size() && m_people_waiting[waiting].id < person.id) ++waiting;
            if (waiting < m_people_waiting.size() && m_people_waiting[waiting].id == person.id) {
                people.push_back(m_people_waiting[waiting]); // (not put back yet: as the save it came from had it)
                continue;
            }
            SavedPerson s;
            s.id = person.id;
            const PeopleTravel::Trip* trip = state.travel->trip(person.id);
            const bool going = trip != nullptr && trip->phase != PeopleTravel::Phase::failed;
            if (moved.contains(person.id) || (trip != nullptr && trip->phase == PeopleTravel::Phase::travelling)) {
                s.at = state.travel->where(person);
                s.moved = in(s.at.position) && std::fabs(s.at.yaw) <= 360.0f;
            }
            if (going && in(trip->to) && trip->speed >= 0.1 && trip->speed <= 100.0) {
                s.trip = true;
                s.to = trip->to;
                s.speed = trip->speed;
                s.within = std::clamp(trip->within, 0.0, PeopleTravel::k_join_within);
                s.place = trip->place;
            }
            // (One at home that is not going anywhere is not written: its routine looks at it afresh
            // and finds it where it should be, so a world of thousands at home saves nobody.)
            // (Nor one in the first state of its behaviour: a loaded game begins it there. One in a
            // later state, or doing what a state says, is written wherever it is.)
            const bool later = state.routines != nullptr && state.routines->in_later_state(state.scene, i);
            if ((s.moved || s.trip || later) && state.routines != nullptr &&
                state.routines->kept(state.scene, *state.travel, i, s.kept)) {
                s.did = true;
                // (Its routine's trip failed and the routine has not looked since: failed, to be tried again.)
                if (s.kept.own_trip && !s.trip) s.kept.failed = true;
                if (!s.trip) s.kept.own_trip = false;
            }
            // (A trip a state began, with what began it not kept, it left that state and was not looked
            // at since: not written as one sent by hand, which nothing would stop. A routine's is
            // written as ever.)
            if (s.trip && s.kept.own_trip && s.kept.said == 0 && s.kept.own) {
                s.trip = false;
                s.kept.own_trip = false;
            }
            if (s.moved || s.trip || s.did) people.push_back(std::move(s));
        }
    }
    const usize peopled = people.size();
    save::Meta meta;
    meta.world_name = state.world->folder().filename().string();
    meta.world_hash = world_identity(*state.world);
    meta.saved_unix = static_cast<i64>(std::time(nullptr));
    meta.play_seconds = m_play_seconds;
    // Against the base when saving to the slot it is of (only what changed), else whole.
    const fs::path path = root_path / slot;
    const Base& b = base_for(path);
    const bool same = b.manifest.generation != 0 && path == b.path && m_session == state.world->session();
    const save::Manifest base = same ? b.manifest : save::Manifest{};
    std::shared_ptr<const std::map<save::CellKey, GameCell>> was =
        same && b.cells != nullptr ? b.cells : std::make_shared<const std::map<save::CellKey, GameCell>>();
    const u64 generation = state.scene_generation, session = state.world->session();

    m_in_flight = true;
    m_status.doing = "saving";
    m_status.slot = slot;
    if (autosave) {
        m_status.autosave_error.clear();
    } else {
        m_status.error.clear();
    }
    m_status.bodies = posed;
    m_status.walkers = walking;
    m_status.grown = grown;
    m_status.followers = following;
    m_status.hands = reaching;
    m_status.riding = riding;
    m_status.ragdolls = lying;
    m_status.people = peopled;
    m_status.gather_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gather_from).count();
    m_autosaved_at = m_play_seconds;
    m_jobs.submit(m_group, [this, slot, path, base, meta, generation, session, autosave, sections = std::move(sections), people = std::move(people),
                            cells = std::shared_ptr<const std::map<save::CellKey, GameCell>>(std::move(cells)),
                            was = std::move(was)]() mutable {
        auto p = std::make_unique<Pending>();
        p->slot = slot;
        p->path = path;
        p->autosave = autosave;
        p->generation = generation;
        p->session = session;
        save::Changes changes;
        changes.sections = std::move(sections);
        changes.sections["people"] = people_text(people); // (with nobody too: the slot's last is not left to be loaded)
        for (const auto& [k, d] : *cells) {
            const auto it = was->find(k);
            if (it == was->end() || !(it->second == d))
                changes.cells[k] = world::save_cell_damage(d.damage, d.ground ? &*d.ground : nullptr);
        }
        for (const auto& [k, d] : *was) {
            if (cells->count(k) == 0) changes.cells[k] = std::nullopt;
        }
        p->committed = save::commit(path, base, changes, meta, &m_writers);
        p->error = p->committed.error;
        p->cells = std::move(cells);
        std::lock_guard lock(m_mutex);
        m_done = std::move(p);
    });
    return {};
}

std::string GameSaves::begin_load(EditorState& state, const std::string& slot, bool force) {
    follow(state);
    if (busy()) return "a save or load is under way";
    if (!save::valid_name(slot)) return "a slot's name is 1 to 64 of lowercase letters, digits, '-' and '_'";
    const fs::path root_path = root(state);
    if (root_path.empty()) return "no world open (game saves are kept beside a world: open_world)";
    const fs::path path = root_path / slot;
    const std::string world_name = state.world->folder().filename().string();
    const u64 world_hash = world_identity(*state.world);
    const u64 generation = state.scene_generation, session = state.world->session();
    m_in_flight = true;
    m_status.doing = "loading";
    m_status.slot = slot;
    m_status.error.clear();
    m_jobs.submit(m_group, [this, slot, path, force, world_name, world_hash, generation, session] {
        auto p = std::make_unique<Pending>();
        p->load = true;
        p->slot = slot;
        p->path = path;
        p->generation = generation;
        p->session = session;
        const auto fail = [&](std::string why) {
            p->error = std::move(why);
            std::lock_guard lock(m_mutex);
            m_done = std::move(p);
        };
        const save::Opened opened = save::open_slot(path);
        if (!opened.error.empty()) return fail(opened.error);
        const save::Manifest& m = opened.manifest;
        if (!force && (m.world_hash != world_hash || m.world_name != world_name))
            return fail("the save is of another world or another version of it ('" + m.world_name +
                        "'): force loads it anyway");
        for (const auto& [name, file] : m.sections) {
            const std::optional<std::string> text = save::read_chunk(path, file);
            if (!text) return fail("cannot read " + file);
            Json j = Json::parse(*text, nullptr, false);
            if (!j.is_object()) return fail(file + " is not a JSON object");
            if (name == "camera") {
                EditorCamera c;
                double v[6];
                const Json* pos = j.contains("position") ? &j["position"] : nullptr;
                if (pos == nullptr || !pos->is_array() || pos->size() != 3 || !finite_in((*pos)[0], -1e8, 1e8, v[0]) ||
                    !finite_in((*pos)[1], -1e8, 1e8, v[1]) || !finite_in((*pos)[2], -1e8, 1e8, v[2]) ||
                    !finite_in(j.value("yaw_degrees", Json(0.0)), -1e6, 1e6, v[3]) ||
                    !finite_in(j.value("pitch_degrees", Json(0.0)), -89.0, 89.0, v[4]) ||
                    !finite_in(j.value("vertical_fov_degrees", Json(60.0)), 1.0, 170.0, v[5]) ||
                    !j.value("playing", Json(false)).is_boolean())
                    return fail(file + ": a bad camera");
                c.position = {v[0], v[1], v[2]};
                c.yaw_degrees = static_cast<float>(v[3]);
                c.pitch_degrees = static_cast<float>(v[4]);
                c.vertical_fov_degrees = static_cast<float>(v[5]);
                p->sections.camera = c;
                p->sections.playing = j.value("playing", false);
            } else if (name == "weather") {
                double wet = 0.0, snow = 0.0, ice = 0.0, sea_ice = 0.0, rinsed = 0.0, spotted = 0.0, frost = 0.0;
                if (!finite_in(j.value("wetness", Json(0.0)), 0.0, 1.0, wet) ||
                    !finite_in(j.value("snow_cover", Json(0.0)), 0.0, 1.0, snow) ||
                    !finite_in(j.value("ice", Json(0.0)), 0.0, 1.0, ice) ||
                    !finite_in(j.value("sea_ice", Json(0.0)), 0.0, 1.0, sea_ice) ||
                    !finite_in(j.value("rinsed", Json(0.0)), 0.0, 1.0, rinsed) ||
                    !finite_in(j.value("spotted", Json(0.0)), 0.0, 1.0, spotted) ||
                    !finite_in(j.value("frost", Json(0.0)), 0.0, 1.0, frost))
                    return fail(file + ": a bad ground");
                p->sections.ground = {static_cast<float>(wet),    static_cast<float>(snow),    static_cast<float>(ice),
                                      static_cast<float>(sea_ice), static_cast<float>(rinsed), static_cast<float>(spotted),
                                      static_cast<float>(frost)};
                p->sections.has_weather = true;
                if (j.contains("seconds")) {
                    double clock = 0.0;
                    if (!finite_in(j["seconds"], 0.0, 1e9, clock)) return fail(file + ": a bad weather clock");
                    p->sections.weather_seconds = clock;
                }
                if (j.contains("zones_on")) {
                    if (!j["zones_on"].is_boolean()) return fail(file + ": bad weather zones");
                    p->sections.zones_on = j["zones_on"].get<bool>();
                }
                if (j.contains("zones")) {
                    const Json& list = j["zones"];
                    if (!list.is_array() || list.size() > world::k_max_weather_zones) return fail(file + ": bad weather zones");
                    for (const Json& one : list) {
                        if (!one.is_object() || !one.contains("name") || !one["name"].is_string() ||
                            !finite_in(one.value("wetness", Json(0.0)), 0.0, 1.0, wet) ||
                            !finite_in(one.value("snow_cover", Json(0.0)), 0.0, 1.0, snow) ||
                            !finite_in(one.value("ice", Json(0.0)), 0.0, 1.0, ice))
                            return fail(file + ": a bad weather zone");
                        p->sections.zone_grounds.emplace_back(
                            one["name"].get<std::string>(),
                            world::Ground{static_cast<float>(wet), static_cast<float>(snow), static_cast<float>(ice)});
                    }
                }
                if (j.contains("weather") && !j["weather"].is_null()) {
                    world::Weather w;
                    if (const auto e = world::load_weather(j["weather"].dump(), w)) return fail(file + ": " + e->message);
                    p->sections.weather = w;
                }
            } else if (name == "water") {
                if (const auto e = world::load_water(*text, p->sections.water)) return fail(file + ": " + e->message);
            } else if (name == "clock") {
                double hours = 0.0, day = 0.0;
                if (!only_keys(j, {"hours", "day"}) || !j.contains("hours") || !finite_in(j["hours"], 0.0, 24.0, hours) ||
                    !j.contains("day") || !j["day"].is_number_integer() || !finite_in(j["day"], 1.0, 365.0, day))
                    return fail(file + ": a bad clock");
                p->sections.time = std::pair<double, i32>{hours, static_cast<i32>(day)}; // (24: set_time wraps it)
            } else if (name == "player") {
                SavedPlayer s;
                const Json none(nullptr);
                const Json& climbing = j.contains("climbing") ? j["climbing"] : none;
                const Json& by = j.contains("carried_by") ? j["carried_by"] : none;
                if (!only_keys(j, {"feet", "velocity", "climbing", "carried_by", "returns_to", "was_simulating"}) ||
                    !j.contains("feet") || !read_vec(j["feet"], s.feet) || !j.contains("velocity") ||
                    !read_vec3f(j["velocity"], 1e4, s.velocity) || !j.contains("returns_to") ||
                    !read_camera(j["returns_to"], s.returns_to) || !j.value("was_simulating", Json(false)).is_boolean() ||
                    (!climbing.is_null() && !read_vec3f(climbing, 1.01, s.climbing.emplace())) ||
                    (!by.is_null() && (!by.is_number_unsigned() || by.get<u64>() == 0 ||
                                       by.get<u64>() > world::k_max_any_entity_id)))
                    return fail(file + ": a bad player");
                if (!by.is_null()) s.carried_by = by.get<u64>();
                s.was_simulating = j.value("was_simulating", false);
                p->sections.player = s;
            } else if (name == "bodies") {
                if (!only_keys(j, {"simulating", "poses"}) || !j.value("simulating", Json(false)).is_boolean() ||
                    !j.value("poses", Json::array()).is_array() || j.value("poses", Json::array()).size() > k_max_saved_poses)
                    return fail(file + ": bad bodies");
                p->sections.has_bodies = true;
                p->sections.simulating = j.value("simulating", false);
                for (const Json& e : j.value("poses", Json::array())) {
                    SavedPose pose;
                    const Json* of = e.is_object() && e.contains("of") ? &e["of"] : nullptr;
                    if (!e.is_object() || !only_keys(e, {"entity", "position", "rotation", "of"}) || of == nullptr ||
                        !of->is_object() || !only_keys(*of, {"position", "rotation"}) || !e.contains("entity") ||
                        !e["entity"].is_number_unsigned() || e["entity"].get<u64>() == 0 ||
                        e["entity"].get<u64>() > world::k_max_any_entity_id || !e.contains("position") ||
                        !read_vec(e["position"], pose.position) || !e.contains("rotation") ||
                        !read_quat(e["rotation"], pose.rotation) || !of->contains("position") ||
                        !read_vec((*of)["position"], pose.of_position) || !of->contains("rotation") ||
                        !read_quat((*of)["rotation"], pose.of_rotation))
                        return fail(file + ": a bad body");
                    pose.entity = e["entity"].get<u64>();
                    p->sections.poses.push_back(pose);
                }
            } else if (name == "walkers") {
                if (!only_keys(j, {"walkers"}) || !j.value("walkers", Json::array()).is_array() ||
                    j.value("walkers", Json::array()).size() > WalkerState::k_max_walkers)
                    return fail(file + ": bad walkers");
                std::set<world::EntityId> ids;
                for (const Json& e : j.value("walkers", Json::array())) {
                    SavedWalker w;
                    WalkerState::Resume& r = w.resume;
                    const Json* of = e.is_object() && e.contains("of") ? &e["of"] : nullptr;
                    double yaw = 0.0, speed = 0.0;
                    std::optional<WalkerState::Phase> phase;
                    if (!e.is_object() ||
                        !only_keys(e, {"entity", "feet", "yaw", "velocity", "target", "speed", "phase", "reason", "short_of", "of"}) ||
                        of == nullptr || !of->is_object() || !only_keys(*of, {"position", "rotation"}) ||
                        !e.contains("entity") || !e["entity"].is_number_unsigned() || e["entity"].get<u64>() == 0 ||
                        e["entity"].get<u64>() > world::k_max_any_entity_id || !e.contains("feet") ||
                        !read_vec(e["feet"], r.feet) || !e.contains("yaw") || !finite_in(e["yaw"], -10.0, 10.0, yaw) ||
                        !e.contains("velocity") || !read_vec3f(e["velocity"], 1e4, r.velocity) ||
                        !e.contains("target") || !read_vec(e["target"], r.target) || !e.contains("speed") ||
                        !finite_in(e["speed"], 0.0, 20.0, speed) || !(static_cast<float>(speed) > 0.0f) || !e.contains("phase") ||
                        !(phase = phase_of(e["phase"])) || !e.value("reason", Json("")).is_string() ||
                        e.value("reason", std::string()).size() > k_max_reason ||
                        (e.contains("short_of") && !finite_in(e["short_of"], -1e8, 1e8, r.short_of)) || !of->contains("position") ||
                        !read_vec((*of)["position"], w.of_position) || !of->contains("rotation") ||
                        !read_quat((*of)["rotation"], w.of_rotation))
                        return fail(file + ": a bad walker");
                    w.entity = e["entity"].get<u64>();
                    if (!ids.insert(w.entity).second) return fail(file + ": a walker twice");
                    r.yaw = static_cast<float>(yaw);
                    r.speed = static_cast<float>(speed);
                    r.phase = *phase;
                    r.reason = e.value("reason", std::string());
                    p->sections.walkers.push_back(std::move(w));
                }
            } else if (name == "ragdolls") {
                if (!only_keys(j, {"ragdolls"}) || !j.value("ragdolls", Json::array()).is_array() ||
                    j.value("ragdolls", Json::array()).size() > RagdollState::k_max_ragdolls)
                    return fail(file + ": bad ragdolls");
                std::set<world::EntityId> ids;
                for (const Json& e : j.value("ragdolls", Json::array())) {
                    SavedRagdoll g;
                    RagdollState::Resume& r = g.resume;
                    const Json* of = e.is_object() && e.contains("of") ? &e["of"] : nullptr;
                    const Json* bones = e.is_object() && e.contains("bones") ? &e["bones"] : nullptr;
                    if (!e.is_object() || !only_keys(e, {"entity", "asleep", "lying", "bones", "of"}) || of == nullptr ||
                        !of->is_object() || !only_keys(*of, {"position", "rotation", "scale"}) || !of->contains("scale") ||
                        !read_vec3f((*of)["scale"], 1e3, g.of_scale) || !sound_scale(g.of_scale) || !e.contains("entity") ||
                        !e["entity"].is_number_unsigned() || e["entity"].get<u64>() == 0 ||
                        e["entity"].get<u64>() > world::k_max_any_entity_id || !e.contains("asleep") || !e["asleep"].is_boolean() ||
                        !e.contains("lying") || !finite_in(e["lying"], 0.0, k_max_lying, r.lying) || bones == nullptr ||
                        !bones->is_array() || bones->empty() || bones->size() > sim::k_max_ragdoll_bones ||
                        !of->contains("position") || !read_vec((*of)["position"], g.of_position) || !of->contains("rotation") ||
                        !read_quat((*of)["rotation"], g.of_rotation))
                        return fail(file + ": a bad ragdoll");
                    const bool asleep = e["asleep"].get<bool>();
                    for (const Json& b : *bones) {
                        // A row: joint, place, turn, and for one awake its velocity and spin.
                        sim::BodyState s;
                        double v[13] = {};
                        const usize count = asleep ? 8 : 14;
                        bool good = b.is_array() && b.size() == count && b[0].is_number_unsigned() && b[0].get<u64>() <= k_max_joint;
                        for (usize k = 1; good && k < count; ++k) {
                            const double limit = k < 4 ? 1e8 : k < 8 ? 1.01 : static_cast<double>(k_max_bone_speed);
                            good = finite_in(b[k], -limit, limit, v[k - 1]);
                        }
                        if (!good || !read_quat(Json::array({v[3], v[4], v[5], v[6]}), s.rotation))
                            return fail(file + ": a bad ragdoll bone");
                        s.position = {v[0], v[1], v[2]};
                        s.linear_velocity = {static_cast<float>(v[7]), static_cast<float>(v[8]), static_cast<float>(v[9])};
                        s.angular_velocity = {static_cast<float>(v[10]), static_cast<float>(v[11]), static_cast<float>(v[12])};
                        if (!slow_enough(s.linear_velocity) || !slow_enough(s.angular_velocity))
                            return fail(file + ": a bad ragdoll bone");
                        s.active = !asleep;
                        r.joints.push_back(b[0].get<u32>());
                        r.bones.push_back(s);
                    }
                    g.entity = e["entity"].get<u64>();
                    if (!ids.insert(g.entity).second) return fail(file + ": a ragdoll twice");
                    p->sections.ragdolls.push_back(std::move(g));
                }
            } else if (name == "people") {
                if (!only_keys(j, {"people"}) || !j.value("people", Json::array()).is_array() ||
                    j.value("people", Json::array()).size() > world::k_max_people)
                    return fail(file + ": bad people");
                world::PersonId last = 0;
                for (const Json& e : j.value("people", Json::array())) {
                    SavedPerson s;
                    if (!e.is_object() || !only_keys(e, {"id", "at", "trip", "did", "in"}) || !e.contains("id") ||
                        !e["id"].is_number_unsigned() || e["id"].get<u64>() <= last || e["id"].get<u64>() > 0xffffffffull)
                        return fail(file + ": a bad person (each once, in the order of their ids)");
                    s.id = static_cast<world::PersonId>(e["id"].get<u64>());
                    last = s.id;
                    if (e.contains("at")) {
                        const Json& at = e["at"];
                        double v[4];
                        if (!at.is_array() || at.size() != 4 || !finite_in(at[0], -1e8, 1e8, v[0]) || !finite_in(at[1], -1e8, 1e8, v[1]) ||
                            !finite_in(at[2], -1e8, 1e8, v[2]) || !finite_in(at[3], -360.0, 360.0, v[3]))
                            return fail(file + ": a bad person's place");
                        s.moved = true;
                        s.at = {{v[0], v[1], v[2]}, static_cast<float>(v[3])};
                    }
                    if (e.contains("trip")) {
                        const Json& trip = e["trip"];
                        if (!trip.is_object() || !only_keys(trip, {"to", "speed", "within", "place"}) || !trip.contains("to") ||
                            !read_vec(trip["to"], s.to) || !trip.contains("speed") || !finite_in(trip["speed"], 0.1, 100.0, s.speed) ||
                            (trip.contains("within") && !finite_in(trip["within"], 0.0, PeopleTravel::k_join_within, s.within)) ||
                            !trip.value("place", Json("")).is_string() ||
                            trip.value("place", std::string()).size() > world::k_max_name_bytes)
                            return fail(file + ": a bad person's trip");
                        s.trip = true;
                        s.place = trip.value("place", std::string());
                    }
                    if (e.contains("did")) {
                        const Json& did = e["did"];
                        double said = 0.0, entry = 0.0;
                        if (!did.is_object() || !only_keys(did, {"said", "entry", "place", "failed", "own_trip", "own"}) ||
                            !did.contains("said") || !did["said"].is_number_unsigned() || !finite_in(did["said"], 1.0, 4294967295.0, said) ||
                            !did.contains("entry") || !did["entry"].is_number_unsigned() ||
                            !finite_in(did["entry"], 0.0, static_cast<double>(world::k_max_routine_entries + world::k_max_routine_alarms - 1), entry) ||
                            !did.value("place", Json("")).is_string() ||
                            did.value("place", std::string()).size() > world::k_max_name_bytes ||
                            !did.value("failed", Json(false)).is_boolean() || !did.value("own_trip", Json(false)).is_boolean() ||
                            !did.value("own", Json(false)).is_boolean() || (did.value("own", false) && !e.contains("in")))
                            return fail(file + ": a bad person's routine");
                        s.did = true;
                        s.kept.said = static_cast<u32>(said);
                        s.kept.entry = static_cast<u8>(entry);
                        s.kept.place = did.value("place", std::string());
                        s.kept.failed = did.value("failed", false);
                        s.kept.own_trip = s.trip && did.value("own_trip", false);
                        s.kept.own = did.value("own", false);
                    }
                    if (e.contains("in")) { // (the state of its behaviour it was in: older saves have none)
                        const Json& in = e["in"];
                        const auto named = [&in](const char* key) {
                            return in.contains(key) && in[key].is_string() && !in[key].get_ref<const std::string&>().empty() &&
                                   in[key].get_ref<const std::string&>().size() <= world::k_max_name_bytes;
                        };
                        if (!in.is_object() || !only_keys(in, {"behaviour", "state", "seconds", "settled"}) || !named("behaviour") ||
                            !named("state") || !in.contains("seconds") || !finite_in(in["seconds"], 0.0, 1e9, s.kept.in_state) ||
                            !in.value("settled", Json(false)).is_boolean())
                            return fail(file + ": a bad person's state");
                        s.did = true;
                        s.kept.behaviour = in["behaviour"].get<std::string>();
                        s.kept.state = in["state"].get<std::string>();
                        s.kept.settled = in.value("settled", false);
                    }
                    p->sections.people.push_back(std::move(s));
                }
            } else if (name == "growth") {
                if (!only_keys(j, {"growing"}) || !j.value("growing", Json::array()).is_array() ||
                    j.value("growing", Json::array()).size() > GrowthState::k_max_growing)
                    return fail(file + ": bad growth");
                std::set<world::EntityId> ids;
                for (const Json& e : j.value("growing", Json::array())) {
                    GrowthState::Growth g;
                    double size = 1.0;
                    double from = 1.0;
                    double to = 1.0;
                    const double least = static_cast<double>(GrowthState::k_least_size) * 0.999;
                    const double most = static_cast<double>(GrowthState::k_most_size) * 1.001;
                    if (!e.is_object() || !only_keys(e, {"entity", "size", "from", "to", "seconds", "elapsed", "linear", "cell", "seen"}) ||
                        !e.contains("entity") || !e["entity"].is_number_unsigned() || e["entity"].get<u64>() == 0 ||
                        e["entity"].get<u64>() > world::k_max_any_entity_id || !e.contains("size") ||
                        !finite_in(e["size"], least, most, size) || !e.contains("from") || !finite_in(e["from"], least, most, from) ||
                        !e.contains("to") || !finite_in(e["to"], least, most, to) || !e.contains("seconds") ||
                        !finite_in(e["seconds"], 0.0, GrowthState::k_most_seconds, g.seconds) || !e.contains("elapsed") ||
                        !finite_in(e["elapsed"], 0.0, GrowthState::k_most_seconds, g.elapsed) ||
                        !e.value("linear", Json(false)).is_boolean())
                        return fail(file + ": a bad growth");
                    if (!ids.insert(e["entity"].get<u64>()).second) return fail(file + ": one growing twice");
                    g.size = static_cast<float>(size);
                    g.from = static_cast<float>(from);
                    g.to = static_cast<float>(to);
                    g.linear = e.value("linear", false);
                    Sections::Grown grown{e["entity"].get<u64>(), g, std::nullopt};
                    if (e.contains("cell") || e.contains("seen")) {
                        double metres = 0.0;
                        const Json cell = e.value("cell", Json());
                        if (!cell.is_array() || cell.size() != 2 || !cell[0].is_number_integer() || !cell[1].is_number_integer() ||
                            (cell[0].is_number_unsigned() && cell[0].get<u64>() > u64{INT32_MAX}) ||
                            (cell[1].is_number_unsigned() && cell[1].get<u64>() > u64{INT32_MAX}) ||
                            cell[0].get<i64>() < INT32_MIN || cell[0].get<i64>() > INT32_MAX || cell[1].get<i64>() < INT32_MIN ||
                            cell[1].get<i64>() > INT32_MAX || !e.contains("seen") ||
                            !finite_in(e["seen"], 0.0, static_cast<double>(world::k_max_seen_far), metres))
                            return fail(file + ": a bad growth");
                        grown.seen = GrowthState::Seen{{static_cast<i32>(cell[0].get<i64>()), static_cast<i32>(cell[1].get<i64>())},
                                                       static_cast<float>(metres)};
                    }
                    p->sections.growth.push_back(grown);
                }
            } else if (name == "followers") {
                if (!only_keys(j, {"followers"}) || !j.value("followers", Json::array()).is_array() ||
                    j.value("followers", Json::array()).size() > FollowerState::k_max_followers)
                    return fail(file + ": bad followers");
                std::set<world::EntityId> ids;
                for (const Json& e : j.value("followers", Json::array())) {
                    double distance = 0.0, speed = 0.0, run_speed = 0.0, run_from = 0.0;
                    if (!e.is_object() || !only_keys(e, {"entity", "leader", "distance", "speed", "run_speed", "run_from", "back_off"}) ||
                        !e.contains("entity") || !e["entity"].is_number_unsigned() || e["entity"].get<u64>() == 0 ||
                        e["entity"].get<u64>() > world::k_max_any_entity_id || !e.contains("leader") ||
                        !e["leader"].is_number_unsigned() || e["leader"].get<u64>() > world::k_max_any_entity_id ||
                        e["leader"].get<u64>() == e["entity"].get<u64>() || !e.contains("distance") ||
                        !finite_in(e["distance"], 0.0, 100.0, distance) || !e.contains("speed") ||
                        !finite_in(e["speed"], 0.1, 20.0, speed) || !e.contains("run_speed") ||
                        !finite_in(e["run_speed"], 0.1, 20.0, run_speed) || !e.contains("run_from") ||
                        !finite_in(e["run_from"], 1.0, 100.0, run_from) || !e.value("back_off", Json(true)).is_boolean())
                        return fail(file + ": a bad follower");
                    if (!ids.insert(e["entity"].get<u64>()).second) return fail(file + ": one following twice");
                    Sections::Following f;
                    f.entity = e["entity"].get<u64>();
                    f.leader = e["leader"].get<u64>();
                    f.settings.distance = static_cast<float>(distance);
                    f.settings.speed = static_cast<float>(speed);
                    f.settings.run_speed = static_cast<float>(run_speed);
                    f.settings.run_from = static_cast<float>(run_from);
                    f.settings.back_off = e.value("back_off", true);
                    f.settings = FollowerState::within(f.settings);
                    p->sections.followers.push_back(f);
                }
            } else if (name == "values") {
                Json values = j.value("values", Json::object());
                if (!only_keys(j, {"values"})) return fail(file + ": bad values");
                if (const std::string bad = game_values_problem(values); !bad.empty()) return fail(file + ": " + bad);
                p->sections.values = std::move(values);
            } else if (name == "level") {
                const Json taken = j.value("taken", Json::array()), made = j.value("made", Json::array());
                if (!only_keys(j, {"changed", "taken", "made"}) || !taken.is_array() || !made.is_array() || !j.value("changed", Json("")).is_string())
                    return fail(file + ": a bad level");
                std::vector<world::Entity> changed;
                if (const auto bad = world::load_entities(j.value("changed", std::string()), changed)) return fail(file + ": " + bad->message);
                for (world::Entity& e : changed) {
                    const world::EntityId id = e.id;
                    p->sections.changed[id].as = std::move(e);
                }
                for (const Json& id : taken) {
                    if (!id.is_number_unsigned() || id.get<u64>() == 0 || id.get<u64>() > world::k_max_entity_id ||
                        !p->sections.changed.emplace(id.get<u64>(), Changed{}).second)
                        return fail(file + ": a bad level");
                }
                for (const Json& id : made) {
                    const auto it = id.is_number_unsigned() ? p->sections.changed.find(id.get<u64>()) : p->sections.changed.end();
                    // (A number of the level's own would have save_world take the level's thing for the game's.)
                    if (it == p->sections.changed.end() || !it->second.as) return fail(file + ": a bad level");
                    it->second.made = it->first >= world::k_made_entity_base;
                }
            } else if (name == "sounds") {
                const Json switched = j.value("switched", Json::object());
                if (!only_keys(j, {"switched"}) || !switched.is_object() || switched.size() > world::k_max_sound_emitters)
                    return fail(file + ": bad sounds");
                for (const auto& [emitter, on] : switched.items()) {
                    if (!on.is_boolean() || emitter.empty() || emitter.size() > world::k_max_name_bytes)
                        return fail(file + ": a bad switched sound emitter");
                    p->sections.sounds_switched[emitter] = on.get<bool>();
                }
            } else if (name == "used") {
                const Json uses = j.value("uses", Json::array()), zones = j.value("zones", Json::array());
                if (!only_keys(j, {"uses", "zones"}) || !uses.is_array() || !zones.is_array() || uses.size() > world::k_max_uses ||
                    zones.size() > world::k_max_triggers)
                    return fail(file + ": bad used points and zones");
                // (One entry of either: its name, whether it fired, its counts and what is left of its cooldown.)
                const auto read = [](const Json& e, bool zone, std::string& entry, bool& fired, std::optional<bool>& enabled, double counts[2],
                                     double& quiet, bool& inside) {
                    if (!e.is_object() || !e.contains("name") || !e["name"].is_string() || !e.contains("fired") || !e["fired"].is_boolean())
                        return false;
                    if (zone ? !only_keys(e, {"name", "fired", "enters", "exits", "quiet", "enabled", "inside"})
                             : !only_keys(e, {"name", "fired", "used", "quiet", "enabled"}))
                        return false;
                    entry = e["name"].get<std::string>();
                    if (entry.empty() || entry.size() > world::k_max_name_bytes) return false;
                    fired = e["fired"].get<bool>();
                    if (e.contains("enabled")) {
                        if (!e["enabled"].is_boolean()) return false;
                        enabled = e["enabled"].get<bool>();
                    }
                    inside = false;
                    if (e.contains("inside")) {
                        if (!e["inside"].is_boolean()) return false;
                        inside = e["inside"].get<bool>();
                    }
                    counts[0] = counts[1] = quiet = 0.0;
                    const char* keys[2] = {zone ? "enters" : "used", "exits"};
                    for (int k = 0; k < (zone ? 2 : 1); ++k) {
                        // (Whole and under 2^53: a count read back as it was written.)
                        if (e.contains(keys[k]) && (!e[keys[k]].is_number_unsigned() || !finite_in(e[keys[k]], 0.0, 9007199254740992.0, counts[k])))
                            return false;
                    }
                    return !e.contains("quiet") || finite_in(e["quiet"], 0.0, 1.0e9, quiet);
                };
                for (const Json& e : uses) {
                    UseState::Kept k;
                    double counts[2] = {};
                    bool inside = false;
                    if (!read(e, false, k.name, k.fired_once, k.enabled, counts, k.quiet_for, inside)) return fail(file + ": a bad used point");
                    k.used = static_cast<u64>(counts[0]);
                    p->sections.uses_kept.push_back(std::move(k));
                }
                for (const Json& e : zones) {
                    TriggerState::Kept k;
                    double counts[2] = {};
                    if (!read(e, true, k.name, k.fired_once, k.enabled, counts, k.quiet_for, k.occupied)) return fail(file + ": a bad fired zone");
                    k.enters = static_cast<u64>(counts[0]);
                    k.exits = static_cast<u64>(counts[1]);
                    p->sections.zones_kept.push_back(std::move(k));
                }
            } else if (name == "checkpoint") {
                const Json none(nullptr);
                const Json& reached = j.contains("reached") ? j["reached"] : none;
                double respawns = 0.0;
                if (!only_keys(j, {"reached", "respawns"}) || !j.contains("respawns") || !j["respawns"].is_number_unsigned() ||
                    !finite_in(j["respawns"], 0.0, 4294967295.0, respawns))
                    return fail(file + ": a bad checkpoint");
                p->sections.respawns = static_cast<u32>(respawns);
                if (!reached.is_null()) {
                    Checkpoint c;
                    double yaw = 0.0;
                    if (!reached.is_object() || !only_keys(reached, {"name", "position", "yaw"}) || !reached.contains("name") ||
                        !reached["name"].is_string() || reached["name"].get<std::string>().size() > world::k_max_name_bytes ||
                        !reached.contains("position") || !read_vec(reached["position"], c.position) || !reached.contains("yaw") ||
                        !finite_in(reached["yaw"], -180.0, 180.0, yaw))
                        return fail(file + ": a bad checkpoint");
                    c.name = reached["name"].get<std::string>();
                    c.yaw_degrees = static_cast<float>(yaw);
                    p->sections.checkpoint = std::move(c);
                }
            } else if (name == "hands") {
                if (!only_keys(j, {"hands", "ride"}) || !j.value("hands", Json::array()).is_array() ||
                    j.value("hands", Json::array()).size() > HandState::k_max_hands)
                    return fail(file + ": bad hands");
                std::set<world::EntityId> ids;
                for (const Json& e : j.value("hands", Json::array())) {
                    double seconds = 0.0;
                    HandState::Saved h;
                    if (!e.is_object() || !only_keys(e, {"entity", "hand", "held", "carrying", "take", "withdraw", "to", "seconds"}) ||
                        !e.contains("entity") || !e["entity"].is_number_unsigned() || e["entity"].get<u64>() == 0 ||
                        e["entity"].get<u64>() > world::k_max_any_entity_id || !e.contains("hand") ||
                        (e["hand"] != "left" && e["hand"] != "right") || !e.value("held", Json(false)).is_boolean() ||
                        !e.value("carrying", Json(false)).is_boolean() || !e.value("take", Json(false)).is_boolean() ||
                        !e.value("withdraw", Json(false)).is_boolean() || !e.contains("to") || !read_vec(e["to"], h.to) ||
                        !e.contains("seconds") ||
                        !finite_in(e["seconds"], static_cast<double>(HandState::k_least_seconds),
                                   static_cast<double>(HandState::k_most_seconds), seconds))
                        return fail(file + ": a bad hand");
                    if (!ids.insert(e["entity"].get<u64>()).second) return fail(file + ": one reaching twice");
                    h.entity = e["entity"].get<u64>();
                    h.side = e["hand"] == "left" ? 0 : 1;
                    h.held = e.value("held", false);
                    h.carrying = e.value("carrying", false);
                    h.take = e.value("take", false);
                    h.withdraw = e.value("withdraw", false);
                    h.seconds = static_cast<float>(seconds);
                    p->sections.hands.push_back(h);
                }
                if (j.contains("ride")) {
                    const Json& e = j["ride"];
                    if (!e.is_object() || !only_keys(e, {"entity", "shoulder", "steer"}) || !e.contains("entity") ||
                        !e["entity"].is_number_unsigned() || e["entity"].get<u64>() == 0 ||
                        e["entity"].get<u64>() > world::k_max_any_entity_id || !e.contains("shoulder") ||
                        (e["shoulder"] != "left" && e["shoulder"] != "right") || !e.value("steer", Json(true)).is_boolean())
                        return fail(file + ": a bad ride");
                    p->sections.ride = RideState::Saved{e["entity"].get<u64>(), e["shoulder"] == "left" ? 0u : 1u, e.value("steer", true)};
                }
            } // (another engine's sections: left)
        }
        auto cells = std::make_shared<std::map<save::CellKey, GameCell>>();
        p->loaded.reserve(m.cells.size());
        for (const auto& [k, file] : m.cells) {
            const std::optional<std::string> text = save::read_chunk(path, file);
            if (!text) return fail("cannot read " + file);
            GameCell d;
            if (const auto e = world::load_cell_damage(*text, {k.x, k.z}, d.damage, &d.ground))
                return fail(file + ": " + e->message);
            cells->emplace(k, d);
            p->loaded.emplace_back(world::CellCoord{k.x, k.z}, std::move(d));
        }
        p->manifest = m;
        p->cells = std::move(cells);
        std::lock_guard lock(m_mutex);
        m_done = std::move(p);
    });
    return {};
}

void GameSaves::forget_base() {
    m_base = {};
    m_auto_base = {};
    m_status.base_slot.clear();
}

void GameSaves::forget_base(const fs::path& slot) {
    Base& b = base_for(slot);
    if (b.path != slot) return;
    b = {};
    if (slot.filename().string() == m_status.base_slot) m_status.base_slot.clear();
}

void GameSaves::clear_ground(EditorState& state) {
    if (state.physics != nullptr) {
        std::vector<std::string> names;
        names.reserve(m_water_ours.size());
        for (const world::Water& w : m_water_ours) names.push_back(w.name);
        state.physics->take_left(state.scene, names, true);
    }
    m_water_waiting.clear();
    m_water_ours.clear();
    m_water_ground = 0;
    if (state.far_ground != nullptr) state.far_ground->clear_game_ground();
    if (state.physics != nullptr) state.physics->clear_game_ground(state.scene);
    m_ground_waiting.clear();
    m_waiting_from.reset();
    // (The lakes on it: with their craters. Before the game's ground goes, which says whose
    // tiles they lie on.)
}

void GameSaves::close(EditorState& state) {
    state.scene.clear_game_damage();
    clear_ground(state);
    m_poses_waiting.clear();
    m_poses_from.reset();
    m_carried_feet.reset();
    forget_walkers();
    forget_ragdolls();
    forget_people();
    drop_weather();
    drop_zones_on();
    if (state.clock != nullptr) state.clock->show(state.scene.clock); // the scene's time again
    m_applying.clear();
    m_sections.reset();
    m_generation = 0;
    forget_base();
    m_play_seconds = 0.0;
    m_autosaved_at = 0.0;
    if (state.checkpoints != nullptr) state.checkpoints->reset(); // nothing of the game closed
}

void GameSaves::drop_weather() {
    m_weather_on = false;
    m_weather.reset();
    m_scene_weather.reset();
}

std::string GameSaves::begin_delete(EditorState& state, const std::string& slot) {
    follow(state);
    if (busy()) return "a save or load is under way";
    if (!save::valid_name(slot)) return "a slot's name is 1 to 64 of lowercase letters, digits, '-' and '_'";
    const fs::path root_path = root(state);
    if (root_path.empty()) return "no world open";
    if (!fs::is_directory(root_path / slot)) return "no save '" + slot + "'";
    forget_base(root_path / slot); // the next save there is whole
    m_in_flight = true;
    m_status.doing = "deleting";
    m_status.slot = slot;
    m_status.error.clear();
    m_jobs.submit(m_group, [this, slot, root_path] {
        auto p = std::make_unique<Pending>();
        p->remove = true;
        p->slot = slot;
        if (!save::delete_slot(root_path, slot)) p->error = "cannot delete '" + slot + "'";
        std::lock_guard lock(m_mutex);
        m_done = std::move(p);
    });
    return {};
}

void GameSaves::take(EditorState& state) {
    std::unique_ptr<Pending> p;
    {
        std::lock_guard lock(m_mutex);
        p = std::move(m_done);
    }
    if (p == nullptr) return;
    m_in_flight = false;
    m_status.doing.clear();
    m_status.slot = p->slot;
    if (p->autosave) {
        m_status.autosave_error = p->error;
    } else {
        m_status.error = p->error;
    }
    if (p->remove) return;
    // Begun for this scene and this world session (else it is not this game's).
    const bool same = state.world != nullptr && state.world->active(state.scene_generation) &&
                      p->generation == state.scene_generation && p->session == state.world->session();
    if (!p->load) {
        if (!p->error.empty() || !same) {
            forget_base(p->path); // (what is on the disk is not known now: the next save there is whole)
            std::string& error = p->autosave ? m_status.autosave_error : m_status.error;
            if (p->error.empty()) error = "the world was closed or replaced while saving";
            else if (!same) error += " (and the world was closed or replaced)";
            if (!p->autosave) ++m_status.failures;
            return;
        }
        ++(p->autosave ? m_status.autosaves : m_status.saves);
        state.logic.happened("game.saved", p->slot);
        m_status.written = p->committed.written;
        m_status.removed = p->committed.removed;
        m_status.cells = p->cells->size();
        m_status.tiles = static_cast<usize>(
            std::count_if(p->cells->begin(), p->cells->end(), [](const auto& c) { return c.second.ground.has_value(); }));
        Base& b = base_for(p->path);
        b.manifest = p->committed.manifest;
        b.cells = std::move(p->cells);
        b.path = p->path;
        m_status.base_slot = p->slot;
        m_session = p->session;
        m_generation = p->generation;
        return;
    }
    if (!p->error.empty() || !same) {
        if (p->error.empty()) m_status.error = "the world was closed or replaced while loading";
        ++m_status.failures;
        return;
    }
    // What play and simulating broke since goes; the save's shows as the game's.
    if (state.play != nullptr && state.play->playing()) state.play->stop(state.camera);
    if (state.physics != nullptr) {
        state.physics->set_simulating(false);
        state.physics->restore_ground(state.scene);
    }
    state.scene.clear_game_damage();
    clear_ground(state);
    drop_weather();
    drop_zones_on();
    if (state.clock != nullptr) state.clock->show(state.scene.clock); // (a save without a time shows the scene's)
    m_poses_waiting.clear();
    m_changed_waiting.clear();
    m_poses_from.reset();
    m_carried_feet.reset();
    forget_walkers();
    forget_ragdolls();
    forget_people();
    if (state.walkers != nullptr) state.walkers->clear(); // (walking in the game being left)
    if (state.growth != nullptr) state.growth->clear();   // (grown in it)
    if (state.followers != nullptr) state.followers->clear();
    if (const auto around = hands_around(state)) state.hands->clear(*around); // (reaching in it)
    if (const auto around = rides_around(state)) state.rides->clear(*around); // (ridden in it)
    if (state.audio != nullptr) state.audio->clear_emitter_overrides(); // (switched in it)
    if (state.orders != nullptr) state.orders->clear(); // (told in it)
    if (state.camera_rigs != nullptr) state.camera_rigs->stop(); // (its view)
    if (state.triggers != nullptr) state.triggers->stop(); // (what its zones held, fired and were turned)
    if (state.uses != nullptr) state.uses->stop();         // (and its use points: used, cooling, turned)
    if (state.ragdolls != nullptr && state.meshes != nullptr) state.ragdolls->clear(state.scene, *state.meshes); // (lying in it)
    forget_base(); // (another game now: the other base is not of it)
    m_applying = std::move(p->loaded);
    m_sections = std::make_unique<Sections>(std::move(p->sections));
    m_status.doing = "applying";
    m_status.cells = m_applying.size();
    m_status.applied = 0;
    m_status.tiles = static_cast<usize>(
        std::count_if(m_applying.begin(), m_applying.end(), [](const auto& c) { return c.second.ground.has_value(); }));
    m_status.skipped = 0;
    Base& b = base_for(p->path);
    b.manifest = p->manifest;
    b.cells = std::move(p->cells);
    b.path = p->path;
    m_status.base_slot = p->slot;
    m_session = p->session;
    m_generation = p->generation;
    m_play_seconds = p->manifest.play_seconds;
    m_autosaved_at = m_play_seconds;
    m_status.bodies = m_sections->poses.size();
    m_status.bodies_applied = 0;
    m_status.bodies_skipped = 0;
    m_status.walkers = m_sections->walkers.size();
    m_status.grown = 0;
    m_status.followers = 0;
    m_status.hands = 0;
    m_status.riding = false;
    m_status.walkers_applied = 0;
    m_status.walkers_skipped = 0;
    m_status.ragdolls = m_sections->ragdolls.size();
    m_status.ragdolls_applied = 0;
    m_status.ragdolls_skipped = 0;
    m_status.people = m_sections->people.size();
    m_status.people_applied = 0;
    m_status.people_skipped = 0;
    m_play_generation = p->generation;
    m_play_session = p->session;
    ++m_status.loads;
}

void GameSaves::finish_load(EditorState& state) {
    Sections s = std::move(*m_sections);
    m_sections.reset();
    m_status.doing.clear();
    state.follow.person = 0; // a loaded game's view is its own (follow_person)
    if (s.camera) {
        // Where it was and where it looked (the fly speed stays the viewer's).
        state.camera.position = s.camera->position;
        state.camera.yaw_degrees = s.camera->yaw_degrees;
        state.camera.pitch_degrees = s.camera->pitch_degrees;
        state.camera.vertical_fov_degrees = s.camera->vertical_fov_degrees;
    }
    m_water_waiting = s.water;
    m_water_ground = 0;
    if (s.has_weather) {
        m_weather_on = true;
        m_weather = s.weather;
        m_scene_weather = state.scene.weather;
        m_zones_on = s.zones_on;
        m_scene_everywhere = state.scene.weather_everywhere;
        if (state.weather != nullptr) {
            if (s.weather_seconds) state.weather->set_time(*s.weather_seconds);
            state.weather->transition_zones_on(0.0); // (a change under way ends)
            state.weather->update(m_weather, 0.0, state.camera.position, state.scene_generation, state.scene.weather_zones,
                                  weather_zones_on(state.scene));
            state.weather->set_ground(s.ground);
            // (A zone the save does not have, made since or by a save from before zones: as it starts.)
            for (const world::WeatherZone& z : state.scene.weather_zones) {
                state.weather->set_zone_ground(z.name, {z.weather.wetness, z.weather.snow_cover, z.weather.ice});
            }
            for (const auto& [name, ground] : s.zone_grounds) state.weather->set_zone_ground(name, ground);
            state.weather->keep_gone_zones(s.zone_grounds, state.scene.weather_zones); // (one since removed: for an undo)
        }
    }
    if (s.time && state.clock != nullptr) state.clock->set_time(s.time->first, s.time->second); // until the scene's clock changes
    // (Glass that shatters by itself is cut as it was when the game saved began: before its bodies are made.)
    if ((s.playing || s.simulating) && state.physics != nullptr) (void)shatter_glass_by_default(state);
    if (!s.playing) state.logic.values = Json::object(); // (a game saved outside play has none)
    if (s.playing && state.play != nullptr && state.physics != nullptr) {
        state.logic.loading = true;
        const bool begun = state.play->start(state.scene, state.camera, state.scene_generation, s.player ? &*s.player : nullptr);
        state.logic.loading = false;
        if (begun) {
            state.logic.values = std::move(s.values);
            m_changed_waiting = std::move(s.changed);
            m_changed_play = state.play->plays();
            m_changed_seen = ~u64{0};
            place_changed(state); // (first: where bodies, walkers and ragdolls were is from where these stand)
            state.logic.from_save = m_status.slot;
            state.logic.happened("game.loaded", m_status.slot);
        } else {
            m_status.error = "loaded, but the player could not be put there";
            ++m_status.failures;
        }
    }
    if (state.physics != nullptr && s.has_bodies) {
        if (s.simulating) state.physics->set_simulating(true);
        if (state.physics->simulating()) {
            for (const SavedPose& pose : s.poses) m_poses_waiting[pose.entity] = pose;
            // A carried player's carrier put back later: carried again then, from where the save had it.
            if (s.player && s.player->carried_by && m_poses_waiting.count(*s.player->carried_by) != 0)
                m_carried_feet = std::make_pair(*s.player->carried_by, s.player->feet);
            m_poses_run = state.physics->runs();
            m_poses_held = 0;
        } else {
            m_status.bodies_skipped += s.poses.size();
        }
    }
    if (state.physics != nullptr && state.travel != nullptr && state.physics->simulating()) {
        m_people_waiting = std::move(s.people);
        m_people_next = 0;
        m_people_run = state.physics->runs();
    } else {
        m_status.people_skipped += s.people.size();
    }
    if (state.routines != nullptr) state.routines->hold = !m_people_waiting.empty();
    if (state.people != nullptr) state.people->hold = !m_people_waiting.empty();
    // What had grown, at the size it had (its entity in or not: it is drawn so once it is).
    m_status.grown = 0;
    if (state.physics != nullptr && state.growth != nullptr && state.physics->simulating()) {
        for (const Sections::Grown& g : s.growth) {
            if (state.growth->restore(state.scene, state.physics->runs(), g.entity, g.growth, g.seen ? &*g.seen : nullptr)) {
                ++m_status.grown;
            }
        }
    }
    // The checkpoint the game had reached (none: a save from before any).
    // (For the play this load started; a load that left nothing playing: none.)
    if (state.checkpoints != nullptr) state.checkpoints->restore(state, s.checkpoint, s.respawns);
    // The use points and trigger zones the game had used (a save from before they were kept: none, as new).
    // (Only into a play: with nothing playing there is nothing to have used them. Names the scene no longer has
    // are kept without harm: nothing asks for them.)
    if (state.play != nullptr && state.play->playing()) {
        if (state.uses != nullptr) {
            for (const UseState::Kept& k : s.uses_kept) state.uses->restore(k);
        }
        if (state.triggers != nullptr) {
            for (const TriggerState::Kept& k : s.zones_kept) state.triggers->restore(k);
        }
    }
    // The sound emitters the game had switched.
    if (state.audio != nullptr) {
        state.audio->clear_emitter_overrides();
        for (const auto& [emitter, on] : s.sounds_switched) state.audio->set_emitter_playing(emitter, on);
    }
    // Who followed whom (their entities in or not: each follows once it and its leader are).
    m_status.followers = 0;
    if (state.physics != nullptr && state.followers != nullptr && state.physics->simulating()) {
        for (const Sections::Following& f : s.followers) {
            if (state.followers->restore(state.scene, *state.physics, f.entity, f.leader, f.settings)) ++m_status.followers;
        }
    }
    // Who offered a hand or held the player (their character in or not: each reaches again once it is,
    // and the player rides its palm again once that is made).
    m_status.hands = 0;
    if (const auto around = hands_around(state); around && state.physics->simulating()) {
        for (const HandState::Saved& h : s.hands) {
            if (state.hands->restore(*around, h)) ++m_status.hands;
        }
    }
    // Who the player rode: on her shoulder again once she is in and posed.
    m_status.riding = false;
    if (const auto around = rides_around(state); around && s.ride && state.physics->simulating()) {
        m_status.riding = state.rides->restore(*around, *s.ride);
    }
    if (state.physics != nullptr && state.walkers != nullptr && state.physics->simulating()) {
        for (const SavedWalker& w : s.walkers) m_walkers_waiting[w.entity] = w;
        m_walkers_run = state.physics->runs();
    } else {
        m_status.walkers_skipped += s.walkers.size();
    }
    if (state.physics != nullptr && state.ragdolls != nullptr && state.meshes != nullptr && state.physics->simulating()) {
        for (const SavedRagdoll& g : s.ragdolls) m_ragdolls_waiting[g.entity] = g;
        m_ragdolls_run = state.physics->runs();
        m_ragdolls_unsure = false;
    } else {
        m_status.ragdolls_skipped += s.ragdolls.size();
    }
}

// What a loaded game had changed in the level, put as it had it: what is in now, and the rest as their cells come.
void GameSaves::place_changed(EditorState& state) {
    if (m_changed_waiting.empty()) return;
    if (state.play == nullptr || !state.play->playing() || state.play->plays() != m_changed_play) {
        m_changed_waiting.clear();
        return;
    }
    if (m_changed_seen == state.scene.list_edits()) return; // (nothing has come in since)
    state.scene.keep_entities(true, true); // (the game's: taken back when play stops, and in its next save)
    std::vector<world::EntityId> taken;
    for (auto it = m_changed_waiting.begin(); it != m_changed_waiting.end();) {
        const auto& [id, c] = *it;
        world::Entity* here = c.made ? nullptr : state.scene.modify(id);
        if (c.made) {
            world::Entity own = *c.as;
            if (state.scene.find(id) != nullptr) own.id = 0; // (the level has one of its own by that number since)
            (void)state.scene.add(std::move(own));
        } else if (here == nullptr) {
            ++it;
            continue;
        } else if (c.as) {
            *here = *c.as;
        } else {
            taken.push_back(id);
        }
        it = m_changed_waiting.erase(it);
    }
    (void)state.scene.remove_many(taken);
    state.scene.keep_entities(false);
    m_changed_seen = state.scene.list_edits();
}

void GameSaves::forget_ragdolls() {
    m_ragdolls_waiting.clear();
    m_ragdolls_from.reset();
}

void GameSaves::place_ragdolls(EditorState& state) {
    if (m_ragdolls_waiting.empty()) return;
    // Only for the simulation they were for (stopped since: ragdolls let go).
    if (state.physics == nullptr || state.ragdolls == nullptr || state.meshes == nullptr || !state.physics->simulating() ||
        state.physics->runs() != m_ragdolls_run) {
        m_status.ragdolls_skipped += m_ragdolls_waiting.size();
        forget_ragdolls();
        return;
    }
    // Each waits for what it lies on, as the walkers do for what they stand on, and then for its file
    // to be read (k_file_frames more at most); asked once: one refused then is not this save's.
    constexpr u32 k_hold_frames = 120;
    constexpr u32 k_file_frames = 600;
    // What one slept on may not be there (a body or another ragdoll of the load skipped): those made
    // from then on are made awake, to settle on what is.
    if (m_status.bodies_skipped != 0 || m_status.ragdolls_skipped != 0) m_ragdolls_unsure = true;
    const bool settling = state.physics->bodies().entities_waiting() || !m_poses_waiting.empty();
    constexpr usize k_looks = 256;
    usize budget = std::max<usize>(ragdolls_per_frame, 1);
    auto it = m_ragdolls_from ? m_ragdolls_waiting.lower_bound(*m_ragdolls_from) : m_ragdolls_waiting.begin();
    const usize looks = std::min(k_looks, m_ragdolls_waiting.size());
    for (usize looked = 0; looked < looks && budget > 0 && !m_ragdolls_waiting.empty(); ++looked) {
        if (it == m_ragdolls_waiting.end()) it = m_ragdolls_waiting.begin();
        SavedRagdoll& g = it->second;
        const world::Entity* e = state.scene.find(g.entity);
        if (e == nullptr) {
            ++it; // (its cell not streamed in yet)
            continue;
        }
        if (g.seen < k_hold_frames) ++g.seen;
        if (g.seen == 1 || (settling && g.seen < k_hold_frames)) {
            ++it;
            continue;
        }
        // Moved or scaled in the world since, hidden, or walking or limp since: not this save's.
        if (e->person != 0 || state.ragdolls->find(g.entity) != nullptr ||
            (state.walkers != nullptr && state.walkers->find(g.entity) != nullptr) ||
            !(e->transform.position == g.of_position) || !(e->transform.rotation == g.of_rotation) ||
            !(e->transform.scale == g.of_scale) || !e->visible) {
            ++m_status.ragdolls_skipped;
            m_ragdolls_unsure = true; // (another may have slept on it)
            it = m_ragdolls_waiting.erase(it);
            continue;
        }
        const DVec3& root = g.resume.bones.front().position;
        if (state.physics->bodies().ground_waiting(state.scene.terrain, root) ||
            m_ground_waiting.count(key_of(world::cell_of(root))) != 0) {
            ++it; // (its ground not in yet)
            continue;
        }
        if (!state.ragdolls->ready(state.scene, *state.meshes, g.entity) && g.unread++ < k_file_frames) {
            ++it; // (its file not read yet)
            continue;
        }
        --budget;
        if (m_ragdolls_unsure) {
            for (sim::BodyState& s : g.resume.bones) s.active = true;
        }
        if (state.ragdolls->resume(state.scene, *state.meshes, g.entity, g.resume).empty()) {
            ++m_status.ragdolls_applied;
        } else {
            ++m_status.ragdolls_skipped; // (other bones now, no room: asking again would not help)
            m_ragdolls_unsure = true;
        }
        it = m_ragdolls_waiting.erase(it);
    }
    m_ragdolls_from = it != m_ragdolls_waiting.end() ? std::optional<world::EntityId>(it->first) : std::nullopt;
}

void GameSaves::forget_people() {
    m_people_waiting.clear();
    m_people_next = 0;
}

// Each put where it was, sent on where it was going (its way looked for again from there), and its
// routine told what it had acted on.
void GameSaves::place_people(EditorState& state) {
    if (m_people_next >= m_people_waiting.size()) {
        if (!m_people_waiting.empty()) forget_people();
        return;
    }
    // Only for the simulation they were for (stopped since: everyone is back where the scene has them).
    if (state.physics == nullptr || state.travel == nullptr || !state.physics->simulating() ||
        state.physics->runs() != m_people_run) {
        m_status.people_skipped += m_people_waiting.size() - m_people_next;
        forget_people();
        return;
    }
    const PeopleTravel::Clock clock = PeopleTravel::clock_of(*state.physics);
    state.travel->sync(state.scene, clock.run, clock.seconds);
    usize budget = std::max<usize>(people_per_frame, 1), sends = std::max<usize>(people_sent_per_frame, 1);
    for (; m_people_next < m_people_waiting.size() && budget > 0; ++m_people_next, --budget) {
        const SavedPerson& s = m_people_waiting[m_people_next];
        if (world::find_person(state.scene.people, s.id) == nullptr) { // (gone from the world since)
            ++m_status.people_skipped;
            continue;
        }
        if (s.trip && sends == 0) break; // (the next frame's)
        if (s.moved && !state.travel->put(state.scene, s.id, s.at)) {
            ++m_status.people_skipped;
            continue;
        }
        bool sent = false;
        if (s.trip) {
            --sends;
            // (Part way along a long stretch it is farther from the road's nodes than `within`: one
            // put where it travelled to joins as far off as any may, people_travel.h.)
            sent = state.travel->send(state.scene, s.id, s.to, static_cast<float>(s.speed), s.within, s.place, true).empty();
        }
        // (One whose routine's trip cannot be sent again, the roads other than they were, is left to
        // its routine to send afresh; a trip of its own that cannot is not the routine's to mind.)
        if (s.did && state.routines != nullptr && (!s.trip || sent || !s.kept.own_trip)) {
            // (Its routine says something else now: the trip that was the routine's is not gone on with.)
            if (!state.routines->restore(state.scene, *state.travel, s.id, s.kept) && sent && s.kept.own_trip)
                state.travel->stop(s.id);
        } else if (s.did && state.routines != nullptr && !s.kept.behaviour.empty()) {
            // (Its trip could not be sent again: it is in its state still, and what the state or its
            // routine says is acted on afresh.)
            (void)state.routines->restore(state.scene, *state.travel, s.id, s.kept, true);
        }
        ++m_status.people_applied;
    }
    if (m_people_next >= m_people_waiting.size()) forget_people();
}

void GameSaves::forget_walkers() {
    m_walkers_waiting.clear();
    m_walkers_from.reset();
}

void GameSaves::place_walkers(EditorState& state) {
    if (m_walkers_waiting.empty()) return;
    // Only for the simulation they were for (stopped since: walkers let go).
    if (state.physics == nullptr || state.walkers == nullptr || !state.physics->simulating() ||
        state.physics->runs() != m_walkers_run) {
        m_status.walkers_skipped += m_walkers_waiting.size();
        forget_walkers();
        return;
    }
    // Each waits for what it stands on: its entity in the scene a frame (its cell's bodies and ground
    // seen by the physics), then while bodies are being made or put back (at most k_hold_frames:
    // streaming may keep some waiting anywhere for long).
    constexpr u32 k_hold_frames = 120;
    const bool settling = state.physics->bodies().entities_waiting() || !m_poses_waiting.empty();
    constexpr usize k_looks = 1024;
    usize budget = std::max<usize>(walkers_per_frame, 1);
    auto it = m_walkers_from ? m_walkers_waiting.lower_bound(*m_walkers_from) : m_walkers_waiting.begin();
    // Each looked at once at most (its `seen` counts frames, not looks).
    const usize looks = std::min(k_looks, m_walkers_waiting.size());
    for (usize looked = 0; looked < looks && budget > 0 && !m_walkers_waiting.empty(); ++looked) {
        if (it == m_walkers_waiting.end()) it = m_walkers_waiting.begin();
        SavedWalker& w = it->second;
        const world::Entity* e = state.scene.find(w.entity);
        if (e == nullptr) {
            ++it; // (its cell not streamed in yet)
            continue;
        }
        if (w.seen < k_hold_frames) ++w.seen;
        if (w.seen == 1 || (settling && w.seen < k_hold_frames)) {
            ++it;
            continue;
        }
        // Moved in the world since, given a body, hidden, or sent walking since: not this save's.
        // (Nor a person's entity, which an older save may name: it walks its trip.)
        if (e->person != 0 || state.walkers->find(w.entity) != nullptr || !(e->transform.position == w.of_position) ||
            !(e->transform.rotation == w.of_rotation) ||
            e->body != world::BodyKind::none || !e->visible) {
            ++m_status.walkers_skipped;
            it = m_walkers_waiting.erase(it);
            continue;
        }
        if (state.physics->bodies().ground_waiting(state.scene.terrain, w.resume.feet) ||
            m_ground_waiting.count(key_of(world::cell_of(w.resume.feet))) != 0) {
            ++it; // (its ground not in yet)
            continue;
        }
        --budget;
        if (state.walkers->resume(state.scene, w.entity, w.resume).empty()) {
            ++m_status.walkers_applied;
        } else {
            ++m_status.walkers_skipped;
        }
        it = m_walkers_waiting.erase(it);
    }
    m_walkers_from = it != m_walkers_waiting.end() ? std::optional<world::EntityId>(it->first) : std::nullopt;
}

void GameSaves::place_bodies(EditorState& state) {
    if (m_poses_waiting.empty()) return;
    // Only for the simulation they were put back for (stopped since: what it moved went back).
    if (state.physics == nullptr || !state.physics->simulating() || state.physics->runs() != m_poses_run) {
        m_status.bodies_skipped += m_poses_waiting.size();
        m_poses_waiting.clear();
        m_poses_from.reset();
        m_carried_feet.reset();
        return;
    }
    // Waiting on what they would rest on: the bodies being made and the ground round them (a game's too).
    // (Held at most k_hold_frames: streaming may keep some entity waiting anywhere for long.)
    constexpr u32 k_hold_frames = 120;
    if (state.physics->bodies().entities_waiting() && m_poses_held++ < k_hold_frames) return;
    constexpr usize k_looks = 8192;
    usize budget = std::max<usize>(poses_per_frame, 1);
    auto it = m_poses_from ? m_poses_waiting.lower_bound(*m_poses_from) : m_poses_waiting.begin();
    for (usize looked = 0; looked < k_looks && budget > 0 && !m_poses_waiting.empty(); ++looked) {
        if (it == m_poses_waiting.end()) it = m_poses_waiting.begin();
        const SavedPose& p = it->second;
        const world::Entity* e = state.scene.find(p.entity);
        if (e == nullptr) {
            ++it; // (its cell not streamed in yet)
            continue;
        }
        // Moved in the world since, or not a dynamic body (a kit stands fixed): not this save's.
        if (!(e->transform.position == p.of_position) || !(e->transform.rotation == p.of_rotation) ||
            e->body != world::BodyKind::dynamic || e->shape == world::Shape::kit) {
            ++m_status.bodies_skipped;
            it = m_poses_waiting.erase(it);
            continue;
        }
        const world::CellCoord under = world::cell_of(p.position);
        if (state.physics->bodies().ground_waiting(state.scene.terrain, p.position) ||
            m_ground_waiting.count(key_of(under)) != 0 || !state.physics->place_body(p.entity, p.position, p.rotation)) {
            ++it; // (its ground, or its body, not made yet)
            continue;
        }
        --budget;
        ++m_status.bodies_applied;
        if (m_carried_feet && m_carried_feet->first == p.entity) {
            // (Only while that player is still held by it: not one started again, let go or dropped since.)
            if (state.play != nullptr && state.play->carried_by() == p.entity)
                state.play->carry_from(m_carried_feet->second, p.entity);
            m_carried_feet.reset();
        }
        it = m_poses_waiting.erase(it);
    }
    m_poses_from = it != m_poses_waiting.end() ? std::optional<world::EntityId>(it->first) : std::nullopt;
}

void GameSaves::update(EditorState& state, double seconds) {
    follow(state);
    take(state);
    // The scene's weather changed: it shows again.
    if (m_weather_on && !(state.scene.weather == m_scene_weather)) drop_weather();
    if (m_zones_on && state.scene.weather_everywhere != m_scene_everywhere) drop_zones_on();
    usize tiles = std::max<usize>(ground_tiles_per_frame, 1);
    // A share of the cells (each cell's ground first: what lies on it settles on it), the ground's tiles fewer.
    const usize cells = std::max<usize>(cells_per_frame, 1);
    for (usize n = 0; n < cells && !m_applying.empty(); ++n) {
        auto& [c, d] = m_applying.back();
        if (d.ground) {
            if (tiles == 0) break;
            --tiles;
            apply_ground(state, c, std::move(*d.ground));
        }
        if (!d.damage.empty()) state.scene.set_game_damage(c, std::move(d.damage));
        m_applying.pop_back();
        ++m_status.applied;
    }
    press_waiting(state, tiles);
    place_changed(state);
    // After a world save: a cell whose tile is in and no longer the game's (its author changed
    // it since, so the game's ground there was dropped) is the world's in the far ground too.
    if (m_far_check && state.far_ground != nullptr && state.physics != nullptr && state.far_ground->game_cells() != 0) {
        // (One the simulation dented since is the dents' layer's: the game's still under them.)
        const std::vector<world::CellCoord> ours = state.physics->game_ground().ours_tiles(state.scene.terrain);
        const std::vector<world::CellCoord> dented = state.physics->ground().ours_tiles(state.scene.terrain);
        state.far_ground->keep_game_ground([&](world::CellCoord cell) {
            return state.scene.terrain.find(cell) == nullptr || m_ground_waiting.count(key_of(cell)) != 0 ||
                   std::ranges::find(ours, cell) != ours.end() || std::ranges::find(dented, cell) != dented.end();
        });
    }
    m_far_check = false;
    if (m_applying.empty() && m_sections != nullptr) finish_load(state);
    leave_waiting(state);
    place_bodies(state);
    place_walkers(state);
    place_ragdolls(state);
    place_people(state);
    // Until everyone is back nobody follows a routine or is given an entity (one would be sent
    // again, or stand where the scene has it and then be elsewhere).
    if (state.routines != nullptr) state.routines->hold = !m_people_waiting.empty();
    if (state.people != nullptr) state.people->hold = !m_people_waiting.empty();
    const bool playing = state.play != nullptr && state.play->playing();
    if (playing && std::isfinite(seconds) && seconds > 0.0)
        m_play_seconds = std::min(m_play_seconds + seconds, save::k_max_play_seconds);
    // Autosave: while playing (put down), every autosave_seconds of play (bodies still waiting saved as they were).
    if (playing && autosave_seconds > 0.0 && std::isfinite(autosave_seconds) &&
        m_play_seconds - m_autosaved_at >= autosave_seconds && !busy() &&
        !state.play->waiting_for_ground() && !root(state).empty()) {
        const std::string why = save_to(state, k_autosave_slot, true);
        if (!why.empty()) {
            m_status.autosave_error = why;
            m_autosaved_at = m_play_seconds; // (tried: again the next time round)
        }
    }
}

void GameSaves::apply_ground(EditorState& state, world::CellCoord cell, world::Terrain::Heights heights) {
    const usize n = state.scene.terrain.samples();
    if (state.physics == nullptr || heights.size() != n * n) {
        ++m_status.skipped; // (a forced load of a world with other samples)
        return;
    }
    // (Seen from afar too, before its tile is in and where its chunk draws its mesh.)
    if (state.far_ground != nullptr) state.far_ground->set_game_ground(cell, heights, static_cast<u32>(n));
    if (state.scene.terrain.find(cell) == nullptr) {
        m_ground_waiting[key_of(cell)] = std::move(heights);
        return;
    }
    if (!state.physics->press_game_ground(state.scene, cell, std::move(heights))) ++m_status.skipped;
}

void GameSaves::press_waiting(EditorState& state, usize& budget) {
    if (m_ground_waiting.empty() || budget == 0 || state.physics == nullptr) return;
    // A share looked at each frame, from where the last look ended (round and round).
    constexpr usize k_looks = 256;
    auto it = m_waiting_from ? m_ground_waiting.lower_bound(*m_waiting_from) : m_ground_waiting.begin();
    for (usize looked = 0; looked < k_looks && budget > 0 && !m_ground_waiting.empty(); ++looked) {
        if (it == m_ground_waiting.end()) it = m_ground_waiting.begin();
        const world::CellCoord c{it->first.x, it->first.z};
        if (state.scene.terrain.find(c) == nullptr) {
            ++it;
            continue;
        }
        --budget;
        if (!state.physics->press_game_ground(state.scene, c, std::move(it->second))) ++m_status.skipped;
        it = m_ground_waiting.erase(it);
    }
    // (Past the last: the next look starts at the first. No key stands for that: every key is a cell.)
    m_waiting_from = it != m_ground_waiting.end() ? std::optional<save::CellKey>(it->first) : std::nullopt;
}

// A loaded game's lakes left in the scene again, as the simulation left them (so stopping
// takes them out and a save in between does not hold them as the world's): each once the
// simulation runs, the load's cells are all applied and none of the save's ground under it
// still waits for its tile (a lake before its crater would lie on the ground as authored).
// Those left wait again when the run they were left in is over: stopping took them out with
// what else the simulation left, and the game's craters stay. Looked at when the ground
// waiting changes, not each frame.
void GameSaves::leave_waiting(EditorState& state) {
    if (m_water_waiting.empty() && m_water_ours.empty()) return;
    const bool running = state.physics != nullptr && state.physics->simulating();
    if (!m_water_ours.empty() && (!running || state.physics->runs() != m_water_run)) {
        // (What that run left is out of the scene first: one still there under its name is its
        // author's own since, changed while it ran, and is not left a second time beside it.)
        if (state.physics != nullptr) state.physics->restore_ground(state.scene);
        for (world::Water& w : m_water_ours) {
            const auto is = [&](const world::Water& o) { return o.name == w.name; };
            if (std::ranges::none_of(state.scene.water, is)) m_water_waiting.push_back(std::move(w));
        }
        m_water_ours.clear();
        m_water_ground = 0;
    }
    if (m_water_waiting.empty() || !running || !m_applying.empty() || m_sections != nullptr) return;
    // (Looked at again when the ground waiting, the scene's waters or the run change: a lake
    // waiting for room or a free name is left once there is one.)
    const usize mark = m_ground_waiting.size() + 1;
    if (m_water_ground == mark && m_water_count == state.scene.water.size() && m_water_run == state.physics->runs()) return;
    // (A run before's lakes still in the scene, stopped and started with no frame between: out first.)
    state.physics->restore_ground(state.scene);
    m_water_ground = mark;
    // (Stopped and started since the last look, with no frame between: what was left then is out.)
    m_water_run = state.physics->runs();
    std::vector<world::Water> ready;
    std::erase_if(m_water_waiting, [&](world::Water& lake) {
        // Every cell its shore's box touches (a shore's points may step over one).
        if (!lake.outline.empty() && !m_ground_waiting.empty()) {
            double x0 = lake.outline[0].x, x1 = x0, z0 = lake.outline[0].z, z1 = z0;
            for (const world::WaterPoint& p : lake.outline) {
                x0 = std::min<double>(x0, p.x), x1 = std::max<double>(x1, p.x);
                z0 = std::min<double>(z0, p.z), z1 = std::max<double>(z1, p.z);
            }
            const world::CellCoord lo = world::cell_of(DVec3{x0, 0.0, z0}), hi = world::cell_of(DVec3{x1, 0.0, z1});
            // (A hostile save's lake over thousands of cells: by the cells waiting instead.)
            if ((static_cast<i64>(hi.x) - lo.x + 1) * (static_cast<i64>(hi.z) - lo.z + 1) > 64) {
                for (const auto& [key, heights] : m_ground_waiting) {
                    if (key.x >= lo.x && key.x <= hi.x && key.z >= lo.z && key.z <= hi.z) return false;
                }
            } else {
                for (i32 z = lo.z; z <= hi.z; ++z) {
                    for (i32 x = lo.x; x <= hi.x; ++x) {
                        if (m_ground_waiting.count(key_of(world::CellCoord{x, z})) != 0) return false;
                    }
                }
            }
        }
        // A name the scene has by now (the world's water, or a lake play left meanwhile): a
        // free one; none to be had, or the scene full: it waits on (and is saved still).
        const auto taken = [&](const std::string& name) {
            const auto is = [&](const world::Water& w) { return w.name == name; };
            return std::ranges::any_of(state.scene.water, is) || std::ranges::any_of(ready, is);
        };
        if (state.scene.water.size() + ready.size() >= world::k_max_waters) return false;
        if (taken(lake.name)) {
            std::string name;
            for (u32 n = 2; n < 1000; ++n) {
                name = lake.name + " " + std::to_string(n);
                if (!taken(name)) break;
                name.clear();
            }
            if (name.empty() || name.size() > k_water_name_most) return false;
            lake.name = std::move(name);
        }
        ready.push_back(std::move(lake));
        return true;
    });
    m_water_count = state.scene.water.size() + ready.size();
    if (ready.empty()) return;
    m_water_ours.insert(m_water_ours.end(), ready.begin(), ready.end());
    state.physics->leave_water(state.scene, std::move(ready));
    // (Not left after all, while a GroundAsSaved has the simulation's water out: waiting again.)
    std::erase_if(m_water_ours, [&](world::Water& lake) {
        const auto is = [&](const world::Water& w) { return w.name == lake.name; };
        if (std::ranges::any_of(state.physics->water_left(), is)) return false;
        m_water_waiting.push_back(std::move(lake));
        m_water_ground = 0;
        return true;
    });
}

void GameSaves::follow(EditorState& state) {
    // Another scene or world: the game is not its (checked before a result is taken, which checks its own).
    const u64 session = state.world != nullptr ? state.world->session() : 0;
    if (m_generation != 0 && (m_generation != state.scene_generation || session != m_session)) {
        m_applying.clear();
        m_sections.reset();
        drop_weather();
        drop_zones_on();
        clear_ground(state);
        m_poses_waiting.clear();
        m_poses_from.reset();
        m_carried_feet.reset();
        forget_walkers();
        forget_ragdolls();
        forget_people();
        forget_base();
        if (m_status.doing == "applying") m_status.doing.clear();
        m_generation = 0;
    }
    if (m_play_generation != state.scene_generation || m_play_session != session) {
        m_play_seconds = 0.0;
        m_autosaved_at = 0.0;
        m_play_generation = state.scene_generation;
        m_play_session = session;
    }
}

} // namespace giant::editor
