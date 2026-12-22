// Cutscenes (timeline piece 1): named stretches of time that move the
// camera through keys, move placed entities along tracks, and play clips
// and sounds at set times. Plain data, saved with the scene and the world's
// world.json; the editor plays them (editor/src/cutscene_state.h).
//
// Keys are in time order, each later than the one before. The camera's
// position runs through its keys on a centripetal Catmull-Rom curve (no
// loops or overshoot where keys bunch up), its angles the shortest way
// round. A key's `ease` shapes the stretch from it to the next: linear, or
// smooth (slow out of the key and into the next). Before the first key and
// after the last a track holds still.
//
// A camera key may look at something (`look_at`: an entity, or a point),
// its own yaw and pitch then unused: at any moment each of the two keys
// round it faces its target from where the camera is then (an entity
// where it is drawn at that moment: its track's pose, as it grows), and
// the two are turned between the short way round as yaw and pitch are. So
// keys looking at one target keep it in the middle of the view the whole
// way. A cutscene's own `look_at` is that of every key without one; a key
// whose look_at is `own` keeps its own yaw and pitch under it. An entity is
// aimed at with an `offset` (world metres from its position) when given,
// else at the middle of what it draws when the editor knows it (a skinned
// character's body), else at its origin.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace giant::world {

constexpr usize k_max_cutscenes = 64;              // a scene's
constexpr usize k_max_cutscene_name_bytes = 128;
constexpr double k_min_cutscene_seconds = 0.01;    // a cutscene's length, at least
constexpr double k_max_cutscene_seconds = 600.0;   // and at most
constexpr usize k_max_cutscene_keys = 1024;        // a track's (the camera's too)
constexpr usize k_max_cutscene_tracks = 64;        // entity tracks a cutscene
constexpr usize k_max_cutscene_track_keys = 8192;  // keys of all its entity tracks together
constexpr usize k_max_cutscene_events = 1024;      // clip events a cutscene, and sound events
// All of a scene's cutscenes together (so 64 of the largest cannot make a scene of hundreds of megabytes).
constexpr usize k_max_scene_cutscene_keys = 65536;  // camera and track keys
constexpr usize k_max_scene_cutscene_events = 16384; // clips and sounds
constexpr usize k_max_cutscene_clip_bytes = 128;   // (as play_animation's: world::k_max_name_bytes)
constexpr usize k_max_cutscene_sound_bytes = 64;   // (as play_sound's)
constexpr double k_max_cutscene_reach = 1e8;       // metres: positions (as entities')
constexpr float k_max_cutscene_blend = 60.0f;      // seconds
constexpr float k_max_cutscene_loudness = 10000.0f;
constexpr float k_min_cutscene_fov = 10.0f;        // degrees, vertical (as set_camera's)
constexpr float k_max_cutscene_fov = 120.0f;
constexpr float k_min_cutscene_focus = 0.05f;      // metres
constexpr float k_max_cutscene_focus = 100000.0f;
// A shot's depth of field from its focus (as a lens's, roughly): what is sharp reaches this share of
// the focus either side of it, the blur is whole this share of the focus past that, and focused
// beyond k_cutscene_focus_far metres the blur fades (a far focus is sharp nearly everywhere).
constexpr float k_cutscene_focus_band = 0.15f;
constexpr float k_cutscene_focus_falloff = 1.5f;
constexpr float k_cutscene_focus_far = 20.0f;
constexpr float k_max_cutscene_clip_speed = 100.0f; // (as play_animation's: world::k_max_animation_speed)
constexpr float k_min_cutscene_sound_rate = 0.125f; // (as play_sound's and speak's)
constexpr float k_max_cutscene_sound_rate = 4.0f;

enum class CutsceneEase : u8 { linear, smooth };

// What a camera key looks at: nothing set (the cutscene's look_at, else its own yaw and pitch), an
// entity, a point, or (`own`, a key's alone) its own yaw and pitch whatever the cutscene's look_at.
struct CameraLook {
    enum class Kind : u8 { none, entity, point, own };
    Kind kind = Kind::none;
    u64 entity = 0; // EntityId (kind entity)
    DVec3 point{};  // world metres (kind point)
    // Kind entity: aimed this far from its position (world metres); none: the middle of what it
    // draws where that is known (CameraLookTargets), else its position.
    std::optional<DVec3> offset;
    bool on() const { return kind != Kind::none; }                               // set (a key's: over the cutscene's)
    bool aims() const { return kind == Kind::entity || kind == Kind::point; } // faces something
    bool operator==(const CameraLook&) const = default;
};
const char* to_string(CutsceneEase ease);
std::optional<CutsceneEase> cutscene_ease_from_string(std::string_view name);

// What happens at the end: the view handed back (stop), the last moment
// held until stopped (hold), or from the start again (loop).
enum class CutsceneEnd : u8 { stop, hold, loop };
const char* to_string(CutsceneEnd end);
std::optional<CutsceneEnd> cutscene_end_from_string(std::string_view name);

struct CameraKey {
    double t = 0.0;  // seconds from the start, 0 to the cutscene's length
    DVec3 position{};
    // As set_camera's (in text yaw, pitch and vertical_fov_degrees).
    float yaw_degrees = 0.0f;   // 0 looks down -Z, -360 to 360
    float pitch_degrees = 0.0f; // -89 to 89
    float fov_degrees = 0.0f;   // vertical, 10 to 120; 0: the view's own (every key or none)
    CutsceneEase ease = CutsceneEase::linear;
    CameraLook look_at{}; // none: the cutscene's look_at, or (none there either) yaw and pitch
    // Depth of field (a lens's focus, pulled from key to key): metres from the camera to what is
    // sharp, k_min_cutscene_focus to k_max_cutscene_focus; 0: none (every key or none). With it
    // `focus_blur`, how blurred the rest goes (0 to 1; 0: all sharp at this key).
    float focus = 0.0f;
    float focus_blur = 0.5f;
    bool operator==(const CameraKey&) const = default;
};

struct EntityKey {
    double t = 0.0;
    DVec3 position{};
    Quat rotation{}; // used when the track turns (in text {pitch, yaw, roll} degrees or [x, y, z, w])
    Vec3 scale{1.0f, 1.0f, 1.0f}; // used when the track scales
    CutsceneEase ease = CutsceneEase::linear;
    bool operator==(const EntityKey&) const = default;
};

// A placed entity moved while the cutscene plays (in the view only: the
// scene keeps where it stands). Rotation and scale are keyed on every key
// or none; none leaves the entity's own.
struct EntityTrack {
    u64 entity = 0; // EntityId
    bool turns = false;
    bool scales = false;
    std::vector<EntityKey> keys; // 1 to k_max_cutscene_keys
    bool operator==(const EntityTrack&) const = default;
};

// A clip played on a skinned entity at `t` (as play_animation, whose `id` is `entity` here).
struct ClipEvent {
    double t = 0.0;
    u64 entity = 0; // EntityId
    std::string clip;
    float blend_seconds = 0.2f; // 0 to k_max_cutscene_blend
    bool loop = true;           // (play_animation's default)
    float speed = 1.0f;         // -k_max_cutscene_clip_speed to k_max_cutscene_clip_speed (negative: backwards)
    bool operator==(const ClipEvent&) const = default;
};

// A sound at `t`: spoken by `entity` (as speak: from its mouth, its lips
// moving with a sound that has lip sync), or made at `at` (entity 0, as play_sound).
struct SoundEvent {
    double t = 0.0;
    std::string sound;
    u64 entity = 0; // EntityId; 0: none
    DVec3 at{};
    float loudness = 1.0f; // its level at 1 m, 0 to k_max_cutscene_loudness
    float rate = 0.0f;     // how fast it is played, 0.125 to 4; 0: the command's own (1, or a speaker's voice by its size)
    bool operator==(const SoundEvent&) const = default;
};

struct Cutscene {
    std::string name;      // unique among the scene's cutscenes
    double seconds = 10.0; // its length, k_min_cutscene_seconds to k_max_cutscene_seconds
    CutsceneEnd end = CutsceneEnd::stop;
    std::vector<CameraKey> camera;    // none: the view is left alone
    std::vector<EntityTrack> tracks;  // each entity once
    std::vector<ClipEvent> clips;     // by time (equal times in the order given)
    std::vector<SoundEvent> sounds;   // the same
    CameraLook look_at{};             // what camera keys without their own look at (none: their yaw and pitch)
    bool operator==(const Cutscene&) const = default;
};

// A name a cutscene may have: 1 to k_max_cutscene_name_bytes bytes.
bool cutscene_name_ok(std::string_view name);
// What is wrong with one, for people and the AI (none: it is fine).
std::optional<std::string> check_cutscene(const Cutscene& cutscene);
// Its camera and track keys, and its clips and sounds, counted.
usize cutscene_keys(const Cutscene& cutscene);
usize cutscene_events(const Cutscene& cutscene);
// What is wrong with a scene's list taken together (none: within the totals).
std::optional<std::string> check_cutscene_totals(std::span<const Cutscene> cutscenes);

// Where the camera is at `t` seconds (keys must not be empty). fov 0: the view's own.
struct CameraPose {
    DVec3 position{};
    float yaw_degrees = 0.0f; // -180 to 180
    float pitch_degrees = 0.0f;
    float fov_degrees = 0.0f;
    float focus = 0.0f;      // metres to what is sharp; 0: no depth of field of its own
    float focus_blur = 0.0f; // 0 to 1
};
// Keys looking at a point face it; those looking at an entity keep their yaw and pitch (and count as
// missing): the overloads below find entities.
CameraPose sample_camera(std::span<const CameraKey> keys, double t);

// Where an entity a camera key looks at is at `t` (the editor: where it is drawn then). None: not
// there. `centre`: no offset was given, so the middle of what it draws where that is known (a
// skinned character's body), else its position; without it, its position (the offset is added).
class CameraLookTargets {
public:
    virtual std::optional<DVec3> look_target(u64 entity, double t, bool centre) const = 0;

protected:
    ~CameraLookTargets() = default;
};
// What the camera's keys look at (each key's look_at, or `fallback` for keys without one), at `t`:
// a key whose target is not found (no such entity, `targets` null, or the camera on it) keeps its
// own yaw and pitch, and `missing` (when given) is set.
CameraPose sample_camera(std::span<const CameraKey> keys, double t, const CameraLook& fallback,
                         const CameraLookTargets* targets, bool* missing = nullptr);
// A cutscene's camera at `t` (keys must not be empty): its look_at the fallback.
CameraPose sample_camera(const Cutscene& cutscene, double t, const CameraLookTargets* targets, bool* missing = nullptr);
// The yaw and pitch key `key` faces from `from` at `t` (its look_at, or `fallback` without one): its
// target faced, or its own yaw and pitch (no target; one not found sets `missing` when given).
std::pair<float, float> camera_key_facing(const CameraKey& key, const CameraLook& fallback, const DVec3& from, double t,
                                          const CameraLookTargets* targets, bool* missing = nullptr);
// The yaw and pitch (degrees, as set_camera's; pitch within -89 to 89) facing `target` from `from`;
// none: they are one place. Straight up or down (level distance under a millionth of the height)
// keeps `yaw`.
std::optional<std::pair<float, float>> camera_facing(const DVec3& from, const DVec3& target, float yaw);
// Where a track puts its entity at `t` (keys must not be empty). A track
// without rotation or scale keys leaves those as they are in `out`.
struct TrackPose {
    DVec3 position{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
};
void sample_track(const EntityTrack& track, double t, TrackPose& out);

// The stretch `t` is in: the last key at or before it (0 before the first).
// Keys sorted by time; a binary search.
template <typename Key>
usize cutscene_segment(std::span<const Key> keys, double t) {
    usize lo = 0, hi = keys.size();
    while (hi - lo > 1) {
        const usize mid = lo + (hi - lo) / 2;
        if (keys[mid].t <= t) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

// Two key times this near are the same time (seconds): a key "at t" is the one within it.
constexpr double k_cutscene_same_time = 1e-6;
// The key at `t` (within k_cutscene_same_time), not counting keys[`other_than`]; none: no key
// there. Keys in time order: a binary search.
template <typename Key>
std::optional<usize> cutscene_key_at(const std::vector<Key>& keys, double t, usize other_than = static_cast<usize>(-1)) {
    const auto first = std::lower_bound(keys.begin(), keys.end(), t - k_cutscene_same_time,
                                        [](const Key& k, double v) { return k.t < v; });
    for (auto it = first; it != keys.end() && it->t <= t + k_cutscene_same_time; ++it) {
        const usize i = static_cast<usize>(it - keys.begin());
        if (i != other_than) return i;
    }
    return std::nullopt;
}

// A point on the centripetal Catmull-Rom curve from p1 to p2 (u from 0 to
// 1), shaped by p0 before and p3 after. Bunched or repeated points are
// taken as an end (the curve does not blow up).
DVec3 centripetal_catmull_rom(const DVec3& p0, const DVec3& p1, const DVec3& p2, const DVec3& p3, double u);

} // namespace giant::world
