// Game saves in the editor (engine/save's slots): what play made of the
// open world, saved beside it (<world>/saves/<slot>/) and loaded back,
// never written into the world's own files. A save holds, by cell, the
// damage shown (the game's, with what the bodies broke and the forest
// felled, and the world's kept records of the cells those touch) and the
// ground a game dented (craters, footprints: each such tile whole), and
// sections for the camera (where the player's eyes were), whether play was
// on, the weather it was going to with its ground, the time of day (the
// clock shown: put back until set_time, close_game or
// a change to the scene's clock), and the bodies
// (whether simulating, and where the moved dynamic entities are), and the
// walkers (where each stood, faced and moved, where it was going and how
// far it had got), and what has grown (each one's size and how far its
// spurt had got: GrowthState; put back at once), and the ragdolls (where each bone of each lies and how
// it moves, how long it has lain still), and the people (where each that
// travelled is, where each on a trip was going and how fast, and what each
// had last acted on of its routine: only while simulating). Loading stops play
// and simulating (what they broke since goes), shows the save's damage as
// the game's (world::Scene::set_game_damage, a share of cells a frame),
// presses the save's ground in (PhysicsState::press_game_ground, a few
// tiles a frame; a tile not streamed in yet waits for it), puts the camera
// and the weather back (the weather shown over the scene's
// own until set_weather, clear_weather or close_game), plays (or
// simulates) again if it was, and puts the bodies back where they were (a
// share a frame; one not streamed in yet waits while the simulation runs),
// and the walkers walking again from where they were (a share a frame, each
// once its entity and the ground under it are in; the way looked for again),
// and the ragdolls lying again as they lay (a few a frame, each once its
// entity, its file and the ground under it are in), and the people where
// they were (a share a frame: each put there, sent on to where it was
// going, a way looked for again, and its routine told what it had acted on,
// so nobody is sent a second time; until all are back nobody follows a
// routine or is given an entity).
//
// Autosave: while playing, every autosave_seconds of play, a save to the
// slot "autosave" (its own base: a save to another slot stays a save of
// changes), never while a save or load is under way.
//
// The disk is only touched on a job: a save gathers what to keep at once
// (copies, no text), and the job makes the text and commits it; a load's
// job opens the slot and reads and checks every chunk, and the frames
// apply them. A save to the slot last saved or loaded writes only the
// cells that changed since. View state: nothing here is undoable.
#pragma once

#include "editor_commands.h"

#include "people_routines.h"
#include "people_travel.h"
#include "ragdoll_state.h"
#include "walker_state.h"

#include "giant/core/jobs.h"
#include "giant/save/slot.h"
#include "giant/world/damage.h"
#include "giant/world/terrain.h"
#include "giant/world/weather.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class GameSaves {
public:
    // A cell of a game: its damage shown and its ground (none: as authored).
    struct GameCell {
        world::CellDamage damage;
        std::optional<world::Terrain::Heights> ground;
        bool operator==(const GameCell&) const = default;
    };

    GameSaves();
    ~GameSaves(); // waits for the job
    GameSaves(const GameSaves&) = delete;
    GameSaves& operator=(const GameSaves&) = delete;

    // Where the open world's slots are (empty: no world open, or the scene is not its).
    static std::filesystem::path root(const EditorState& state);
    // Which world a save is of: a hash of what its records depend on (its kits and those its mods
    // laid over it, scatter, ground samples).
    static u64 world_identity(const WorldStreaming& world);

    // Starts saving to `slot` (made if missing, replaced if not). Empty: started; else why not.
    std::string begin_save(EditorState& state, const std::string& slot);
    // Starts loading `slot`; `force`: even when it is of another version of the world.
    std::string begin_load(EditorState& state, const std::string& slot, bool force);
    // Each frame: a finished job's result taken (dropped if the scene or the
    // world was replaced since it began), and a load's cells applied, at most
    // cells_per_frame of them.
    void update(EditorState& state, double seconds);
    usize cells_per_frame = 64;
    usize ground_tiles_per_frame = 8; // of those, the ones with ground (each a whole tile pressed in)
    // A loaded game's bodies put back a frame (8192 looked at): most at once, so few land among
    // others not put back yet (the simulation steps between frames).
    usize poses_per_frame = 4096;
    double autosave_seconds = 300.0;  // of play between autosaves (0: none)
    static constexpr const char* k_autosave_slot = "autosave";
    // Saved bodies not put back yet (their entity's body not made yet).
    usize bodies_waiting() const { return m_poses_waiting.size(); }
    usize walkers_per_frame = 64; // a loaded game's walkers made again a frame (each a character)
    // Saved walkers not walking again yet (their entity or the ground under them not in yet).
    usize walkers_waiting() const { return m_walkers_waiting.size(); }
    usize ragdolls_per_frame = 4; // a loaded game's ragdolls made again a frame (each a body a bone)
    // Saved ragdolls not lying again yet (their entity, its file or the ground under them not in yet).
    usize ragdolls_waiting() const { return m_ragdolls_waiting.size(); }
    usize people_per_frame = 1024; // a loaded game's people put back a frame
    usize people_sent_per_frame = 64; // of those, the most sent on a frame (each a trip made: its ends looked for)
    // Saved people not put back yet.
    usize people_waiting() const { return m_people_waiting.size() - std::min(m_people_next, m_people_waiting.size()); }
    // Until the job in flight is done (tests, shutdown, a command that waits).
    void wait();
    // A save or load under way (its job, or a load's cells still being applied).
    bool busy() const;
    bool loading() const { return m_status.doing == "loading" || m_status.doing == "applying"; }

    // Starts deleting the slot's folder (the base forgotten if it is the base).
    std::string begin_delete(EditorState& state, const std::string& slot);

    // The game shown closed: its damage, the weather override and what the
    // last save or load was are forgotten (the world shows as it is kept).
    void close(EditorState& state);

    // A loaded game's ground for tiles not in the scene yet (pressed in as they stream in).
    usize ground_waiting() const { return m_ground_waiting.size(); }
    // A loaded game's lakes not left in the scene yet (not simulating, or their ground not in).
    usize water_waiting() const { return m_water_waiting.size(); }
    // The world was saved: the far ground's copy of the game's ground is checked at the next update.
    void world_saved() { m_far_check = true; }

    // The weather a load put back no more (set_weather, clear_weather).
    void drop_weather();
    // The weather a load put back, shown over the scene's own (null: the scene's shows).
    const std::optional<world::Weather>* weather() const { return m_weather_on ? &m_weather : nullptr; }
    // The same for whether its weather zones are there (use_weather_zones), or its weather is the same everywhere.
    void drop_zones_on() { m_zones_on.reset(); }
    bool weather_zones_on(const world::Scene& scene) const { return m_zones_on.value_or(!scene.weather_everywhere); }
    // Seconds played since the game began (loaded: the save's, on from there).
    double play_seconds() const { return m_play_seconds; }

    struct Status {
        std::string doing;      // "", "saving", "loading", "applying", "deleting"
        std::string slot;       // the one being saved or loaded, or the last
        std::string error;      // the last one's, if it failed
        std::string base_slot;  // the slot last saved or loaded (the next save there writes only changes)
        u64 saves = 0, loads = 0;
        u64 failures = 0;              // saves and loads (not autosaves) that failed on their job
        u32 written = 0, removed = 0; // the last save's chunk files written and cleaned
        usize cells = 0;               // the last save's or load's cells
        usize applied = 0;             // a load's cells applied so far
        usize tiles = 0;               // of the last save's or load's cells, those with ground
        usize skipped = 0;             // a loaded tile's ground not pressed (another sample count: forced)
        usize bodies = 0;              // the last save's or load's moved bodies
        usize bodies_applied = 0;      // a load's put back so far
        usize bodies_skipped = 0;      // a load's not put back: moved in the world since, not dynamic, or the simulation stopped
        usize walkers = 0;             // the last save's or load's walkers
        usize grown = 0;               // the last save's grown entities (GrowthState), or those a load put back
        usize followers = 0;           // the last save's followers (FollowerState), or those a load put back
        usize hands = 0;               // the last save's hands offered or holding (HandState), or those a load put back
        bool riding = false;           // the last save kept who the player rides (RideState), or a load put it back
        usize walkers_applied = 0;     // a load's walking again so far
        usize walkers_skipped = 0;     // a load's not: moved in the world since, given a body, hidden, sent walking
                                       // since, refused, or the simulation stopped
        usize ragdolls = 0;            // the last save's or load's ragdolls
        usize ragdolls_applied = 0;    // a load's lying again so far
        usize ragdolls_skipped = 0;    // a load's not: moved or scaled in the world since, hidden, walking or limp
                                       // since, refused (other bones now, too many), its file never read, or the
                                       // simulation stopped
        usize people = 0;              // the last save's or load's people (those moved, on a trip, or following a routine)
        usize people_applied = 0;      // a load's put back so far (sent on too where a way can be looked for)
        usize people_skipped = 0;      // a load's not: gone from the world since, or the simulation stopped
        u64 autosaves = 0;
        std::string autosave_error;    // the last autosave's (kept apart from `error`)
        double gather_ms = 0.0;        // the last save's gathering on the frame
    };
    const Status& status() const { return m_status; }
    // True while a load still holds `entity`'s walker or ragdoll to put back (it is not to be sent walking meanwhile).
    bool holds(world::EntityId entity) const {
        return m_walkers_waiting.count(entity) != 0 || m_ragdolls_waiting.count(entity) != 0;
    }

private:
    struct Pending;
    void take(EditorState& state);
    void forget_base();                                  // both
    void forget_base(const std::filesystem::path& slot); // the one of that slot
    // A new scene or world session seen: the game forgotten (each frame, and before each job begins).
    void follow(EditorState& state);
    void finish_load(EditorState& state);
    // A game's ground: the game ground and what waits for its tile forgotten (the ground as authored).
    void clear_ground(EditorState& state);
    // A loaded tile's ground pressed in, or kept waiting for its tile.
    void apply_ground(EditorState& state, world::CellCoord cell, world::Terrain::Heights heights);
    // Waiting tiles now in the scene pressed in (at most `budget`; looks at a share a frame).
    void press_waiting(EditorState& state, usize& budget);
    // A loaded game's bodies put back (a share a frame) while the simulation they were for runs.
    void place_bodies(EditorState& state);
    // A loaded game's walkers walking again (a share a frame) while the simulation they were for runs.
    void place_walkers(EditorState& state);
    void forget_walkers();
    // A loaded game's ragdolls lying again (a few a frame) while the simulation they were for runs.
    void place_ragdolls(EditorState& state);
    void forget_ragdolls();
    // A loaded game's people put back (a share a frame) while the simulation they were for runs.
    void place_people(EditorState& state);
    void forget_people();
    std::string save_to(EditorState& state, const std::string& slot, bool autosave);

    JobSystem m_jobs{1};
    // A save's chunk files, written several at a time (each is flushed to the disk: one after
    // another a save of 26 files took seconds on a PC). A step behind the frame's threads.
    JobSystem m_writers{3, JobSystem::Pace::deferred};
    WaitGroup m_group;
    std::mutex m_mutex;
    std::unique_ptr<Pending> m_done; // set by the job
    bool m_in_flight = false;

    Status m_status;
    // A slot as last saved or loaded, as it is on the disk, and its cells:
    // the user's slots' last, and the autosave's (each a save of changes).
    struct Base {
        std::filesystem::path path;
        save::Manifest manifest;
        std::shared_ptr<const std::map<save::CellKey, GameCell>> cells; // shared with a save's job
    };
    Base m_base, m_auto_base;
    Base& base_for(const std::filesystem::path& slot_path);
    u64 m_session = 0;    // the world's (WorldStreaming::session) when the bases were made
    u64 m_generation = 0; // the scene's

    // A load being applied.
    std::vector<std::pair<world::CellCoord, GameCell>> m_applying;
    std::map<save::CellKey, world::Terrain::Heights> m_ground_waiting;
    std::optional<save::CellKey> m_waiting_from; // where the next look at them starts (none: the first)
    // A loaded game's lakes (those play left where the ground was struck: PhysicsState::
    // leave_water) not in the scene yet: left again once simulating, each when the save's ground
    // under it is in.
    std::vector<world::Water> m_water_waiting;
    // Those left again, as the save had them, and the run of the simulation they were left in:
    // taken out when the game closes; waiting again once that run is over (stopping takes what
    // the simulation left out of the scene, and the game's craters stay).
    std::vector<world::Water> m_water_ours;
    u64 m_water_run = 0;
    bool m_far_check = false;
    usize m_water_count = 0; // the scene's waters then
    usize m_water_ground = 0; // m_ground_waiting's size when those waiting were last looked at (+1; 0: not yet)
    void leave_waiting(EditorState& state);
public:
    struct SavedPose {
        world::EntityId entity = 0;
        DVec3 position{};
        Quat rotation{};
        DVec3 of_position{}; // where the scene had it (a body moved in the world since is not this save's)
        Quat of_rotation{};
    };

    struct SavedWalker {
        world::EntityId entity = 0;
        WalkerState::Resume resume;
        DVec3 of_position{}; // where the scene had it (one moved in the world since is not this save's)
        Quat of_rotation{};
        u32 seen = 0; // frames its entity has been in the scene while it waits
    };

    struct SavedRagdoll {
        world::EntityId entity = 0;
        RagdollState::Resume resume;
        DVec3 of_position{}; // where the scene had it (one moved in the world since is not this save's)
        Quat of_rotation{};
        Vec3 of_scale{1.0f, 1.0f, 1.0f}; // (its bones are as large as it is)
        u32 seen = 0;   // frames its entity has been in the scene while it waits
        u32 unread = 0; // frames it has waited for its file since it could else be made
    };

    struct SavedPerson {
        world::PersonId id = 0;
        bool moved = false; // it is not where the scene has it: `at`
        PeopleTravel::Where at;
        bool trip = false; // it was on its way to `to` at `speed` (to `place`, if one was named)
        DVec3 to{};
        double speed = 1.4;
        double within = 500.0;
        std::string place;
        bool did = false; // it had acted on its routine: `kept`
        PeopleRoutines::Kept kept;
    };

private:
    std::vector<SavedPerson> m_people_waiting; // in the order of their ids, from m_people_next
    usize m_people_next = 0;
    u64 m_people_run = 0;
    std::map<world::EntityId, SavedRagdoll> m_ragdolls_waiting;
    std::optional<world::EntityId> m_ragdolls_from;
    u64 m_ragdolls_run = 0;
    bool m_ragdolls_unsure = false; // some body or ragdoll of the load was skipped: what another lay on may be gone
    std::map<world::EntityId, SavedWalker> m_walkers_waiting;
    std::optional<world::EntityId> m_walkers_from;
    u64 m_walkers_run = 0;
    std::map<world::EntityId, SavedPose> m_poses_waiting;
    std::optional<world::EntityId> m_poses_from;
    u64 m_poses_run = 0; // the simulation's run they are for
    u32 m_poses_held = 0; // frames held back while bodies are being made
    std::optional<std::pair<world::EntityId, DVec3>> m_carried_feet; // the player's carrier, waiting, and its feet
    struct Sections;
    std::unique_ptr<Sections> m_sections;
    // What the game had changed in the level (gates opened, things taken), put back by a load; one whose cell is
    // not in yet waits for it. No `as`: it had taken it away.
    struct Changed {
        std::optional<world::Entity> as;
        bool made = false; // the game's own, not the level's
    };
    std::map<world::EntityId, Changed> m_changed_waiting;
    u64 m_changed_play = 0; // the play they are for (PlayState::plays)
    u64 m_changed_seen = 0; // the scene's edits when last looked for
    void place_changed(EditorState& state);

    std::optional<bool> m_zones_on;    // a load's, over the scene's
    bool m_scene_everywhere = false;   // the scene's when that was put back
    bool m_weather_on = false;
    std::optional<world::Weather> m_weather;
    std::optional<world::Weather> m_scene_weather; // the scene's when the override was put back
    double m_play_seconds = 0.0;
    double m_autosaved_at = 0.0; // play seconds at the last save (any) or load
    u64 m_play_generation = 0, m_play_session = 0; // the scene and world it counts for
};

} // namespace giant::editor
