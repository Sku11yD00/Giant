// The editor's sound: the mixer (engine/audio) on the speakers when there
// are any, the listener at the camera, and sounds traced through the scene
// as they are played: bodies and kits by the physics' rays near, the
// terrain marched far (a cliff 2 km off answers), each surface as hard as
// what it is made of. View state: playing is not undoable.
#pragma once

#include "giant/audio/lipsync.h"
#include "giant/audio/mixer.h"
#include "giant/audio/propagation.h"
#include "giant/audio/shot.h"
#include "giant/core/jobs.h"
#include "giant/platform/audio_output.h"
#include "giant/sim/physics.h"
#include "giant/world/scene.h"
#include "giant/world/water.h"
#include "giant/world/weather.h"

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::editor {

struct EditorCamera;
class PhysicsState;

// What the listener hears of the water round it (water plan W5d): little
// waves lapping where lakes meet land, the sea's waves on its shore (louder
// with the wind and its `waves`), rivers running (louder the faster), each
// from where it is (`*_dir` world, level, from the listener; `*_spread` 0:
// from there, 1: all round) and how loud (0 to about 1.5), and whether the
// listener is under the surface (`depth` metres).
struct WaterHeard {
    float shore = 0.0f, sea = 0.0f, river = 0.0f;
    Vec3 shore_dir{0, 0, 1}, sea_dir{0, 0, 1}, river_dir{0, 0, 1};
    float shore_spread = 1.0f, sea_spread = 1.0f, river_spread = 1.0f;
    bool under = false;
    float depth = 0.0f;
};
// Water running white at a place (the water that moves: WaterWake::rush) heard with the
// rivers: `loud` by 1 over its distance from the listener (2 m at least), from where it is.
void hear_rush(WaterHeard& heard, const DVec3& listener, const DVec3& at, float loud);
// The water at a place (x, z) and the ground's height there (none: no terrain).
using WaterLookup = std::function<std::optional<world::WaterHere>(double x, double z)>;
using GroundLookup = std::function<std::optional<double>(double x, double z)>;
// Looked for round the listener (k_water_ways ways out, k_water_steps places
// along each to k_water_heard_reach metres, 1 m apart near, 9 m far): a
// lake's or the sea's shore where water meets land along a way (dry ground:
// higher than the water; a river's banks looked past), each heard by 1 over
// its distance (2 m at least, the height over it counted), a river where it
// runs, by its speed. Water narrower than the gaps between places (a pond a
// few metres across 30 m off) can be missed: it would be faint there. A few
// ways a call (`ways`; what each found kept, heard again from where the
// listener is now), so a frame looks up a few dozen places, not all of them
// (a lake's lookup runs over its outline: a few microseconds at most); every
// way on the first call and after a jump (k_water_jump metres in a call). `wind` the wind's speed (m/s) over the water. `reached`: the
// water reaches the listener when under its surface (not in a room under
// it: physics' water_reaches; there no lapping round it either); none: always.
inline constexpr double k_water_heard_reach = 48.0;
inline constexpr u32 k_water_ways = 16;
inline constexpr usize k_water_steps = 13;
inline constexpr double k_water_jump = 8.0; // moved further in a call: every way looked along again
class WaterHearing {
public:
    WaterHeard update(const WaterLookup& water, const GroundLookup& ground, const DVec3& listener, float wind,
                      const std::function<bool(double level)>& reached = {}, u32 ways = 2, float ice = 0.0f,
                      float sea_ice = 0.0f);

private:
    struct Found {
        bool there = false;
        DVec3 at{};          // where (its surface's height)
        double weight = 0.0; // how loud at 1 m
    };
    struct Way {
        Found shore, sea, river;
    };
    std::array<Way, k_water_ways> m_ways{};
    u32 m_next = 0;
    DVec3 m_last{};      // the listener at the last call
    bool m_looked = false;
};

// How sheltered the listener is from the weather, by rays against what stands still (not the
// player's own body, a walker or a giant overhead). `cover`: how much is overhead (straight up
// and from four places 2 m round: a doorway or an eave is half under); `roof_near`: how much
// of that cover is near enough to hear the rain drum on it (all within 6 m, none past 15: a
// cliff or a high bridge shelters without a sound); `open`: how much of the way round at ear
// height leads out under the sky (k_ways level ways, a few looked along a call and what each
// found kept: open when the sky is over its end, 20 m on or just short of what it meets; a
// door or a window stood open lets the weather's sound in, a room's own walls do not). Coming
// under cover or moved k_jump metres since, every way is owed again (shut until looked
// along, k_catch_up a call). All eased over half a second.
class WeatherShelter {
public:
    // Metres to what stands still from `from` along unit `direction` within `reach` (none: nothing).
    using Ray = std::function<std::optional<double>(const DVec3& from, const Vec3& direction, double reach)>;
    struct Found {
        float cover = 0.0f, roof_near = 0.0f, open = 1.0f;
    };
    // `ways`: level ways looked along this call (2 casts each; k_catch_up while any are owed).
    // 5 casts up besides: 13 casts a call at most.
    Found update(const Ray& ray, const DVec3& ear, double seconds, u32 ways = 2);
    const Found& found() const { return m_found; }
    void reset() { *this = {}; }
    static constexpr u32 k_ways = 16, k_catch_up = 4;
    static constexpr double k_side_reach = 20.0, k_jump = 4.0;

private:
    std::array<float, k_ways> m_open{};
    u32 m_next = 0, m_owed = 0, m_sweep = 0;
    bool m_looked = false;
    DVec3 m_last{}; // where every way was last owed from
    Found m_found;
    float m_cover_eased = 0.0f, m_near_eased = 0.0f, m_open_eased = 1.0f;
};

class AudioState {
public:
    // The made sounds added: gunshot, crack, impact, click, tone, footfall, growth_pulse; lapping,
    // sea, river, underwater; rain, rain_roof, wind, thunder; splash, plop; crumble,
    // snap, shatter, clang, thud, creak, swing, explosion. `lip_cache`: the folder lip sync baked for loaded sounds is kept in
    // (main: giant_cache/lipsync in the working folder; empty: none kept, baked each time).
    explicit AudioState(std::filesystem::path lip_cache = {});
    ~AudioState(); // a lip sync bake under way finishes first; those not begun are dropped
    AudioState(const AudioState&) = delete;
    AudioState& operator=(const AudioState&) = delete;

    // The speakers (main, not hidden). False: none; the mixer is rendered by update.
    bool open_device();
    bool device() const { return m_output != nullptr; }
    std::string device_name() const;

    audio::Mixer& mixer() { return m_mixer; }
    // How loud the player has the whole game (0 to 1, as heard: half is half as loud, not half the signal), and
    // the speakers silent for as long as `hush` (an export taking its frames).
    void set_player_volume(float volume) {
        m_player_volume = volume;
        hush(m_hushed);
    }
    void hush(bool on) {
        m_hushed = on;
        m_mixer.volume.store(on ? 0.0f : m_player_volume * m_player_volume, std::memory_order_relaxed);
    }
    const audio::Mixer& mixer() const { return m_mixer; }

    // Named sounds.
    std::optional<audio::SoundId> find(const std::string& name) const;
    std::vector<std::string> names() const;
    // A WAV file as `name` (replacing none: a name is kept for good), with
    // its lip sync and subtitles where a .lipsync file lies beside it
    // (audio::lipsync_path_for). Empty: done; else why not.
    //
    // Drop-in lip sync: with no file beside it and `auto_lips`, a sound of
    // at most k_auto_lips_seconds is given lip sync of its own (no text, so
    // no subtitles) on a worker: read from the lip cache when that holds it
    // for this file (its whole path and its bytes unchanged), else baked
    // (audio::bake_lipsync) and kept there. Never written beside the sound:
    // the user's folder is theirs. It is taken on by the first update after
    // it is done (or finish_lip_bakes), and a lip sync set meanwhile
    // (bake_lip_sync) stays. Every sound loaded is baked, not only those
    // spoken: the first line said then has its lips too, a bake costs a
    // worker a fraction of the sound's length once (the cache keeps it), and
    // what is loaded by name is mostly voices (the effects are made here;
    // sounds never spoken, such as pulse voices, are loaded with auto_lips
    // off). Closing waits for a bake already running (it stops between its
    // steps, so at most one step: under a second for a long line); bakes not
    // begun are dropped. The cache is never pruned but for the same file's
    // older entries and temp files an editor stopping mid-write left (an
    // entry is some 15 kB a second of sound).
    std::string load(const std::string& name, const std::string& path, bool auto_lips = true);
    // The same, in place of the file loaded by the name before (a world's sounds: another world has its own
    // "door"). Not in place of one made here.
    std::string load_in_place(const std::string& name, const std::string& path);
    static constexpr double k_auto_lips_seconds = 120.0;
    // Whether a sound has lip sync: none, being baked (or read from the cache), or ready.
    enum class Lips : u8 { none, baking, ready };
    Lips lips(const std::string& name) const;
    static const char* to_string(Lips lips);
    // Waits for the lip sync bakes under way and takes them on (tests, tools; a frame never waits).
    void finish_lip_bakes();
    // Bakes wait until let go again (tests: what shows meanwhile; finish_lip_bakes waits for ever while held).
    void hold_lip_bakes(bool hold) { m_lip_hold->store(hold, std::memory_order_release); }
    u64 lips_baked() const { return m_lips_baked; }   // bakes taken on, ever (one a lip sync set meanwhile beat: not)
    u64 lips_cached() const { return m_lips_cached; } // read from the lip cache, ever
    const std::filesystem::path& lip_cache() const { return m_lip_cache; }
    // A sound's lip sync (null: none). Shared: a line being spoken keeps its own.
    std::shared_ptr<const audio::LipSync> lipsync(const std::string& name) const;
    std::shared_ptr<const audio::LipSync> lipsync(audio::SoundId sound) const;
    void set_lipsync(const std::string& name, std::shared_ptr<const audio::LipSync> sync);
    // Where `name` was loaded from (empty: made here, or not a sound).
    std::string path_of(const std::string& name) const;
    bool loaded_from(const std::string& name, const std::string& path) const {
        const auto at = m_paths.find(name);
        return at != m_paths.end() && at->second == path;
    }
    static constexpr usize k_max_sounds = 256;

    // Each frame: the listener at the camera; with no speakers, `seconds` of
    // the mix rendered and dropped (so what plays ends; at most 0.25 s); lip
    // sync baked since taken on.
    void update(const EditorCamera& camera, double seconds);
    // The listener's right (world, level) for a view turned `yaw_degrees` (as the camera's: 0 looks down -Z).
    static Vec3 right_of(float yaw_degrees);
    const DVec3& listener() const { return m_listener; }

    // Each frame: the weather shown (null: none) and the ground under it. Rain, snow and fog take the
    // highs sooner (air: 1 dry, about 4 at most: a blizzard in fog); snow lying on the ground deadens
    // its echoes (up to 80% less given back).
    // The weather is heard too, played round and round (audio::Ambience slots 4 to 6): the rain
    // falling in the open, by how hard it rains (snow falls silent); the rain on the roof where the
    // listener is `sheltered` (0 open sky to 1 all under cover: the open rain then duller and
    // fainter, as through walls); the wind from `wind` (the ground wind's velocity, m/s: none
    // under k_wind_heard, all of it from k_wind_gale), from where it blows, fainter and duller
    // under cover. `roof_near` (0 to 1): how much of that cover is near enough overhead to hear
    // the rain drum on it (a roof: 1; a cliff or a bridge high over: 0). Under water all three
    // nearly gone. `open_sides` (0 to 1: WeatherShelter's `open`): how much of the way round
    // under that cover is open (a porch, an open door): by its square root the rain and wind
    // come in as they are outside, not through the walls (one door in a room: a quarter).
    void set_weather(const world::Weather* shown, const world::Ground& ground, const Vec3& wind = {},
                     float sheltered = 0.0f, float roof_near = 1.0f, float open_sides = 0.0f);
    // Thunder: each new strike in `cells` (world::storm_cells: known by StormCell::strike) is
    // heard late by its distance (3 s a kilometre): from where it flashed in the cloud, or,
    // when it comes down to the ground (StormCell::to_ground), from the nearest of its channel
    // (the foot, for a listener on the ground: a strike close by is a crack at once). None from
    // past k_thunder_reach (far lightning is silent). A crack near, a long roll far (the air
    // takes its highs, more in rain: set_weather's air), under cover fainter and duller
    // (`sheltered`, `open_sides` as set_weather's, as they are when it arrives). Strikes wait
    // here until their sound is half a second off (`seconds`: the frame's, real time), so a far
    // one holds no voice meanwhile: k_max_thunders wait at most (a new nearer one takes the
    // farthest's place), at most 2 new a call, and each is one voice of four taps (the roll).
    // Their number given to the mixer this call.
    u32 thunder(std::span<const world::StormCell> cells, double seconds, float sheltered = 0.0f,
                float open_sides = 0.0f);
    // How loud a strike `metres` off is at the listener in the open (its first tap's gain).
    static float thunder_gain(double metres);
    static constexpr double k_thunder_reach = 20000.0;
    static constexpr u32 k_max_thunders = 8;
    u64 thunders() const { return m_thunders; } // given to the mixer, ever
    u32 thunders_waiting() const { return m_thunder_count; }
    struct ThunderHeard {
        double distance = 0.0, delay = 0.0; // metres; seconds from the flash
        float gain = 0.0f, lowpass = 0.0f;
    };
    const ThunderHeard& last_thunder() const { return m_last_thunder; }
    float air() const { return m_air; }
    float snow_cover() const { return m_snow; }
    // What of it is heard now (the gains given the mixer): open rain, rain on the roof, wind.
    struct WeatherHeard {
        float rain = 0.0f, roof = 0.0f, wind = 0.0f;
    };
    const WeatherHeard& weather_heard() const { return m_weather_heard; }
    static constexpr float k_wind_heard = 2.0f, k_wind_gale = 20.0f; // (the ground wind: WeatherEffects::k_gale_wind)
    static constexpr u32 k_weather_slot = 4; // (0 to 3 are the water's)

    // The water heard round the listener (WaterHearing::update) as sounds played round
    // and round (audio::Ambience slots 0 to 3: shore, sea, river, under
    // water), and under the surface the whole mix muffled (k_under_muffle
    // Hz). Each frame (cheap: the mixer eases what it is given).
    void set_water(const WaterHeard& heard);
    const WaterHeard& water_heard() const { return m_water_heard; }
    static constexpr float k_under_muffle = 400.0f;

    // The scene's sound emitters and reverb zones (world/soundscape.h), each frame after set_water,
    // with the listener at `listener` (the camera now) and an entity's place by `where` (none: gone,
    // its emitter silent):
    // - emitters: the k_emitter_slots loudest heard there (each its loudness by distance, the air
    //   taking its highs, faded out over the last fifth of its reach) are played round and round
    //   (audio::Ambience slots 7 on, after the weather's), each keeping its slot while it stays among them. One that
    //   something stands in front of (a ray from the listener stopping `size`, at least 0.5 m,
    //   short of it, as a shot's report is traced: bodies and the terrain, not characters) is heard
    //   at `through` of its level with its highs over 900 Hz gone. Rays a frame: those heard, then
    //   the others in turn, k_emitter_casts in all; the rest keep what they last found.
    // - the reverb zone the listener is most in (world::reverb_zone_weight; ties: the smaller) sets
    //   the tail's length (Mixer::set_room) and how much of each sound played meanwhile goes into
    //   it (its wet, faded in over the zone's blend), the emitters' too; none: as traced.
    // About a microsecond an emitter and a zone, and a ray each of those heard.
    using EntityPlace = std::function<std::optional<DVec3>(u64 id)>;
    void set_soundscape(const world::Scene& scene, const PhysicsState* physics, const DVec3& listener,
                        const EntityPlace& where);
    static constexpr u32 k_fire_slot = k_weather_slot + 3; // (after the weather's three)
    static constexpr u32 k_first_emitter_slot = k_fire_slot + 1;
    static constexpr u32 k_emitter_slots = static_cast<u32>(audio::k_max_ambience) - k_first_emitter_slot;
    // (The water's four, the weather's three and the emitters' each have slots of their own:
    // two that shared one would each silence the other's sound every frame.)
    static constexpr u32 k_weather_slots = 3;
    static_assert(k_weather_slot >= 4 && k_fire_slot >= k_weather_slot + k_weather_slots && k_emitter_slots == 12);
    static constexpr u32 k_emitter_casts = 16;
    static constexpr float k_occluded_lowpass = 900.0f;
    struct EmitterHeard {
        std::string name;
        u32 slot = 0;          // the ambience slot
        float gain = 0.0f;     // as played
        float lowpass = 20000.0f;
        double distance = 0.0;
        bool occluded = false;
    };
    const std::vector<EmitterHeard>& emitters_heard() const { return m_emitters_heard; }
    u64 emitter_casts() const { return m_emitter_casts; } // rays cast for emitters, ever
    // A game turning an emitter on or off for this play (play_sound_emitter); forgotten by
    // clear_emitter_overrides (play stopping). The scene's own `playing` stays as it is.
    void set_emitter_playing(const std::string& name, bool playing);
    void clear_emitter_overrides();
    // Those of emitters the scene no longer has let go (a removed one's switch is not a new one's of its name).
    void keep_emitter_overrides(const world::Scene& scene);
    std::optional<bool> emitter_playing_override(const std::string& name) const;
    const std::map<std::string, bool>& emitter_overrides() const { return m_emitter_overrides; } // (saved with a game)
    struct Room {
        std::string zone;
        float weight = 0.0f; // 0 to 1
        float seconds = 1.0f, wet = 0.0f;
    };
    const std::optional<Room>& room() const { return m_room; } // none: in no zone
    // A play as heard in the room (the reverb zone the listener is in): sent to the mixer.
    void send(audio::Play play);
    struct Sent {
        float reverb_send = 0.0f, reverb_seconds = 0.0f;
    };
    const Sent& last_sent() const { return m_last_sent; } // the last play's tail, as sent (tests, tools)

    // The scene as a sound meets it: the physics' ray (null: none) within
    // physics_reach, the terrain marched past it, the nearer hit taken.
    // `skip_entity` (read at each cast; null or 0: none): that entity's bodies are let through too.
    audio::RayCast ray_cast(const world::Scene& scene, const PhysicsState* physics, const u64* skip_entity = nullptr) const;
    double physics_reach = 1000.0;

    // `sound` made at `at`, `loudness` its level at 1 m, heard at the listener now; `rate`: how fast it
    // is played (audio::Play::rate: slower is lower and longer).
    audio::Heard play(const world::Scene& scene, const PhysicsState* physics, audio::SoundId sound, const DVec3& at,
                      float loudness, const audio::EchoSettings& settings, float rate = 1.0f);

    // Sounds by size (giant-scale characters, part 13). Something `size` times a person sounds lower
    // and slower: its footfalls are played at size_rate (size to the power -0.2: 0.63 at ten times,
    // held at k_least_size_rate from a hundred times, where the thud is still at 30 Hz and over: what
    // ordinary speakers play), its voice at voice_rate (size to the power `pitch`, within
    // k_least_voice_rate and k_most_voice_rate): k_voice_pitch deepens it (0.71 at ten times, half
    // from a hundred: a voice slowed more is not understood); a game may raise it instead (the
    // sample sandbox, the owner's choice of 2026-12-13: 0.07, 1.17 at ten times, 1.5 from 330).
    static constexpr float k_least_size_rate = 0.4f, k_least_voice_rate = 0.5f, k_most_voice_rate = 1.5f;
    static constexpr float k_voice_pitch = -0.15f;
    static float size_rate(float size);
    static float voice_rate(float size, float pitch = k_voice_pitch);
    // What speak's voices follow (-0.5 to 0.5; set_growth_pulse's voice_pitch).
    float voice_pitch = k_voice_pitch;
    // A foot put down (FootfallState: `impulse` its blow, N s) at `at` on the ground: the footfall
    // sound at that rate, from a quarter of `size` metres over it, 25 m at most (the ankle: a rise in the ground or
    // its own print's rim does not stand in its way), as loud at 1 m as footfall_loudness (0.05 times
    // the impulse to the power 0.4: a person's hard step 0.2, at ten times 5, at a hundred 130, 200
    // at most) times `gain`, but never over k_footfall_most (times a `gain` under 1) at the listener (a step beside the
    // player is a blow, not a flat-topped mix), with a knock's echoes (16 rays within 300 m). At most
    // k_max_footfalls a frame; none from past k_footfall_reach metres, nor that would be heard
    // under k_unheard (its loudness over its distance). False: not played.
    bool footfall(const world::Scene& scene, const PhysicsState* physics, const DVec3& at, float size, float impulse,
                  float gain = 1.0f);
    static float footfall_loudness(float impulse);
    // What burns, heard as one ("fire", played round and round): `gain` 0 to 1 at the ear, from
    // `direction` (unit), `spread` 0 to 1 all round.
    void set_fire(float gain, const Vec3& direction, float spread);
    // Something breaking (BreakEffects chooses which, and how many a frame): `loudness` at 1 m, but
    // never over `most` at the listener, with a knock's echoes. None that would be heard under
    // k_unheard. False: not played.
    bool breaking(const world::Scene& scene, const PhysicsState* physics, audio::SoundId sound, const DVec3& at, float loudness,
                  float rate, float most);
    u64 breaks() const { return m_breaks; }
    usize breaking_now() const { return m_breaking.size(); }
    static constexpr usize k_most_breaking = 24; // of the mixer's voices
    static constexpr usize k_loud_breaking = 8;  // more, for what is twice as loud as the quietest of those
    void stop_all() {
        m_mixer.stop_all();
        m_breaking.clear();
    }
    static constexpr u32 k_max_footfalls = 4;
    static constexpr float k_unheard = 0.002f, k_footfall_most = 1.0f;
    static constexpr double k_footfall_reach = 5000.0;
    u64 footfalls() const { return m_footfalls; }
    float last_footfall_loudness() const { return m_last_footfall; }
    float last_footfall_rate() const { return m_last_footfall_rate; }
    float last_footfall_heard() const { return m_last_footfall_heard; } // its loudest tap's gain as played
    // A voice: `sound` from `at` (a mouth) of something `size` times a person: played at `rate`
    // (0: voice_rate of its size), `loudness` (a person's, at 1 m) times voice_gain (its size, 1000
    // at most: a mouth that much wider moves that much more air), echoes as play's.
    audio::Heard speak(const world::Scene& scene, const PhysicsState* physics, audio::SoundId sound, const DVec3& at,
                       float size, float loudness, const audio::EchoSettings& settings, float rate = 0.0f);
    static float voice_gain(float size);
    // How far a voice's echoes are looked for, by the speaker's size: a person's as a knock's (16
    // rays within 300 m, no bending: cheap); larger, farther surfaces (300 m times size^0.75, at
    // most 8 km: a giantess's laugh comes back off hills kilometres away, seconds late), more rays
    // from 3 times a person (to 96 at 100 times), bent over ridges from 10 times (it carries past them).
    static audio::EchoSettings voice_echoes(float size);
    // A growth pulse (GrowthPulses) of something `size` times a person, from `at` (her middle):
    // the growth_pulse sound at pulse_rate (size to the power -0.1, from k_least_pulse_rate: a
    // giant's lower and longer, but kept near the pulse it goes with), as loud at 1 m as
    // pulse_loudness (2 times its size to the power 0.8) times `gain`, held to k_pulse_most at
    // the listener (beside her it is a blow, not a flat-topped mix), echoed as a voice. False:
    // not played (no such sound, `gain` 0, or unheard: as footfall's).
    static constexpr float k_least_pulse_rate = 0.7f, k_pulse_most = 0.9f;
    static float pulse_rate(float size);
    static float pulse_loudness(float size);
    bool growth_pulse(const world::Scene& scene, const PhysicsState* physics, const DVec3& at, float size, float gain = 1.0f);
    u64 pulses() const { return m_pulses; }
    u64 played() const { return m_played; }
    const std::optional<audio::Heard>& last() const { return m_last; }

    // A shot fired (sim::Shot; `drag` the bullets'): the report from the muzzle (loudness from its
    // energy: a rifle's 3100 J about 100), and, when the bullet is faster than sound and its shock
    // cone sweeps over the listener, the crack from where it left the flight (muffled when the
    // listener cannot see that point). The flight ends at `range` metres when the caller knows where
    // the bullet stopped or glanced off (a resolved shot), else where a ray along the aim meets
    // something. Past k_full_shots a frame, a shot's report is traced with no echoes or bending
    // (bounded work, rule 9).
    struct ShotHeard {
        audio::Heard report;
        float report_loudness = 0.0f;
        audio::Crack crack;
        float crack_loudness = 0.0f;
        bool crack_occluded = false;
        double range = 0.0; // metres the flight was taken to (where it was met, or spent)
    };
    ShotHeard shot(const world::Scene& scene, const PhysicsState* physics, const DVec3& origin, const Vec3& velocity,
                   float mass, float drag, std::optional<double> range = std::nullopt);
    static constexpr u32 k_full_shots = 8;
    u64 shots() const { return m_shots; }
    // Where bullets struck (energy left there, joules): a knock each (16 echo rays within 300 m, no
    // bending: at most about 33 casts), at most k_max_impacts a frame, none past 1 km from the
    // listener. "A frame" is counted by update() with seconds > 0 (the main loop's every frame).
    void impact(const world::Scene& scene, const PhysicsState* physics, const DVec3& point, float energy);
    static constexpr u32 k_max_impacts = 8;
    u64 impacts() const { return m_impacts; }
    // How loud these are at 1 m (what the people hear goes by the same: people_senses.h): a shot's
    // report by its round's energy (0 for one that is no shot), a knock by the energy left where a
    // bullet struck, a splash by how hard the thing went in.
    static float shot_loudness(float mass, float speed);
    static float impact_loudness(float energy);
    static float splash_loudness(const sim::WaterEntry& entry);
    // Something gone into water (sim::WaterEntry, water plan W5e) heard
    // where it broke the surface: a splash, or a plop for something small
    // (under k_plop_mass kg or k_plop_size m), as loud as the root of its
    // energy going in (0.25 sqrt(m v^2 / 2), v^2 its speed down squared and
    // a quarter of its speed across squared: a 300 kg crate from 4.5 m
    // about 29, a person jumping off 2 m about 9.9, a stone tossed in about
    // 1), with its echoes (16 rays within 300 m, as a knock); none past 1 km
    // or with bad numbers (false: not heard).
    bool splash(const world::Scene& scene, const PhysicsState* physics, const sim::WaterEntry& entry);
    // A physics step's: at most k_max_splashes of them, the loudest where the
    // listener is first (energy over distance squared), and at most
    // k_max_splashes_frame a frame (update with seconds > 0; a command's
    // many fixed steps are one frame, as for impacts).
    void splashes_from(const world::Scene& scene, const PhysicsState* physics,
                       std::span<const sim::WaterEntry> entries);
    static constexpr u32 k_max_splashes = 8;
    static constexpr u32 k_max_splashes_frame = 16;
    static constexpr float k_plop_mass = 2.0f, k_plop_size = 0.25f;
    u64 splashes() const { return m_splashes; }
    bool last_splash_small() const { return m_last_splash_small; } // (a plop)
    float last_splash_loudness() const { return m_last_splash; }

    // The same heard alone, rendered for `seconds` into stereo frames (not the speakers).
    struct Recording {
        audio::Heard heard;
        std::vector<float> frames; // interleaved stereo at k_sample_rate
        float peak = 0.0f;
        double first_heard = -1.0; // seconds: the first sample over 1e-4 (-1: none)
    };
    Recording record(const world::Scene& scene, const PhysicsState* physics, audio::SoundId sound, const DVec3& at,
                     float loudness, const audio::EchoSettings& settings, double seconds, float rate = 1.0f);

private:
    audio::Heard trace_only(const world::Scene& scene, const PhysicsState* physics, const DVec3& at,
                            audio::EchoSettings settings) const;

    float m_player_volume = 1.0f;
    bool m_hushed = false;
    audio::Mixer m_mixer;
    std::unique_ptr<platform::AudioOutput> m_output; // after the mixer: closed first
    std::map<std::string, audio::SoundId> m_names;
    std::map<std::string, audio::SoundId> m_put_aside; // by path: read before, their names another file's since (load_in_place)
    std::unordered_map<audio::SoundId, std::filesystem::file_time_type> m_written; // when each one's file was written, as read
    bool recorded_again(audio::SoundId id, const std::string& path) const;
    static constexpr usize k_most_put_aside = 256;
    std::map<std::string, std::string> m_paths;
    std::map<audio::SoundId, std::shared_ptr<const audio::LipSync>> m_lipsync;
    DVec3 m_listener{};
    Vec3 m_right{1, 0, 0}, m_up{0, 1, 0};
    u64 m_played = 0;
    u64 m_breaks = 0;
    struct Breaking {
        double left = 0.0; // seconds until it is over
        float heard = 0.0f;
    };
    std::vector<Breaking> m_breaking; // those sounding
    u64 m_shots = 0, m_impacts = 0, m_splashes = 0, m_footfalls = 0, m_pulses = 0;
    u32 m_impacts_this_frame = 0, m_shots_this_frame = 0, m_splashes_this_frame = 0, m_footfalls_this_frame = 0;
    float m_last_footfall = 0.0f, m_last_footfall_rate = 1.0f, m_last_footfall_heard = 0.0f;
    float m_last_splash = 0.0f;
    bool m_last_splash_small = false;
    struct SplashOrder {
        const sim::WaterEntry* entry = nullptr;
        float heard = 0.0f;
    };
    std::vector<SplashOrder> m_splash_order; // (splashes_from's scratch)
public:
    bool sounds_connected = false; // connect_sounds done (once only)
private:
    float m_air = 1.0f, m_snow = 0.0f;
    WeatherHeard m_weather_heard;
    bool m_fire_heard = false;
    std::array<u64, 32> m_strikes{}; // the last strikes met (heard or not), a ring
    u32 m_strike_next = 0;
    u64 m_thunders = 0;
    ThunderHeard m_last_thunder;
    struct ThunderWaiting {
        double distance = 0.0, left = 0.0; // metres; seconds until it is heard
        Vec3 direction{0, 1, 0};
        u64 strike = 0;
    };
    std::array<ThunderWaiting, k_max_thunders> m_thunder_waiting{};
    u32 m_thunder_count = 0;
    // When each thunder now sounding ends, by thunder()'s own clock: at most this many at once
    // (a sky full of strikes never takes the mixer's voices from everything else).
    std::array<double, 8> m_thunder_until{};
    double m_thunder_clock = 0.0;
    WaterHeard m_water_heard;
    std::optional<audio::Heard> m_last;
    std::vector<float> m_scratch; // headless renders

    // set_soundscape's: per scene emitter (by index; its name to tell it is the same one).
    struct EmitterKept {
        std::string name;
        bool looked = false, occluded = false;
        bool top = false; // (set_soundscape's, while it runs: among those heard)
        std::string sound_name;                   // what `sound` was found for
        audio::SoundId sound = audio::k_no_sound; // (sounds are never taken away: kept once found)
        u32 slot = 0;     // 0: none (else the slot + 1)
    };
    std::vector<EmitterKept> m_emitters;
    struct Candidate {
        u32 index = 0;
        audio::SoundId sound = audio::k_no_sound;
        float level = 0.0f; // heard, occlusion as last found
        float open = 0.0f;  // heard with nothing between
        double distance = 0.0;
        DVec3 at{};
    };
    std::vector<Candidate> m_candidates; // in the scene's order
    std::vector<Candidate> m_top;        // the loudest, loudest first
    std::vector<EmitterHeard> m_emitters_heard;
    std::map<std::string, bool> m_emitter_overrides;
    u32 m_cast_cursor = 0;
    u64 m_emitter_casts = 0;
    bool m_emitters_sounding = false; // a slot was given last frame (else none to clear)
    std::optional<Room> m_room;
    float m_room_sent = 0.0f; // the tail's length last given the mixer (set_room)
    Sent m_last_sent;

    // Drop-in lip sync (load): the bakes' results, handed over from the worker under m_lip_mutex
    // (m_lips_landed counts them, so a frame with none takes no lock).
    struct LipBake {
        audio::SoundId sound = 0;
        std::shared_ptr<const audio::LipSync> sync; // null: none (the file could not be read)
        bool cached = false;                        // read from the lip cache
    };
    void take_lip_bakes();
    std::filesystem::path m_lip_cache;
    std::set<audio::SoundId> m_lips_baking;
    u64 m_lips_baked = 0, m_lips_cached = 0;
    std::mutex m_lip_mutex;
    std::vector<LipBake> m_lip_done; // (m_lip_mutex)
    std::atomic<u32> m_lips_landed{0};
    std::atomic<bool> m_stopping{false};
    std::shared_ptr<std::atomic<bool>> m_lip_hold = std::make_shared<std::atomic<bool>>(false);
    WaitGroup m_lip_group;
    std::unique_ptr<JobSystem> m_lip_jobs; // last: destroyed first
};

// The terrain's surface along a ray (a march with growing steps, then
// halving onto it), at most `max_distance`: none when it meets none.
std::optional<audio::RayHit> march_terrain(const world::Terrain& terrain, const DVec3& from, const Vec3& direction,
                                           double max_distance);
// How much of a sound each surface gives back.
float hardness_of(world::Surface surface);

} // namespace giant::editor
