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
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::world {

constexpr usize k_max_cutscenes = 64;              // a scene's
constexpr usize k_max_cutscene_name_bytes = 128;
constexpr double k_max_cutscene_seconds = 600.0;   // a cutscene's length
constexpr usize k_max_cutscene_keys = 1024;        // a track's (the camera's too)
constexpr usize k_max_cutscene_tracks = 64;        // entity tracks a cutscene
constexpr usize k_max_cutscene_track_keys = 8192;  // keys of all its entity tracks together
constexpr usize k_max_cutscene_events = 1024;      // clip events a cutscene, and sound events
// All of a scene's cutscenes together (so 64 of the largest cannot make a scene of hundreds of megabytes).
constexpr usize k_max_scene_cutscene_keys = 65536;  // camera and track keys
constexpr usize k_max_scene_cutscene_events = 16384; // clips and sounds
constexpr usize k_max_cutscene_clip_bytes = 256;
constexpr usize k_max_cutscene_sound_bytes = 64;   // (as play_sound's)
constexpr double k_max_cutscene_reach = 1e8;       // metres: positions (as entities')
constexpr float k_max_cutscene_blend = 60.0f;      // seconds
constexpr float k_max_cutscene_loudness = 10000.0f;
constexpr float k_min_cutscene_fov = 1.0f;         // degrees, vertical
constexpr float k_max_cutscene_fov = 170.0f;

enum class CutsceneEase : u8 { linear, smooth };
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
    float yaw_degrees = 0.0f;   // as the editor camera's: 0 looks down -Z, -360 to 360
    float pitch_degrees = 0.0f; // -89 to 89
    float fov_degrees = 0.0f;   // vertical; 0: the view's own (every key or none)
    CutsceneEase ease = CutsceneEase::linear;
    bool operator==(const CameraKey&) const = default;
};

struct EntityKey {
    double t = 0.0;
    DVec3 position{};
    Quat rotation{}; // used when the track turns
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

// A clip played on a skinned entity at `t` (as play_animation).
struct ClipEvent {
    double t = 0.0;
    u64 entity = 0; // EntityId
    std::string clip;
    float blend_seconds = 0.2f; // 0 to k_max_cutscene_blend
    bool loop = false;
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
    bool operator==(const SoundEvent&) const = default;
};

struct Cutscene {
    std::string name;      // unique among the scene's cutscenes
    double seconds = 10.0; // its length, over 0 to k_max_cutscene_seconds
    CutsceneEnd end = CutsceneEnd::stop;
    std::vector<CameraKey> camera;    // none: the view is left alone
    std::vector<EntityTrack> tracks;  // each entity once
    std::vector<ClipEvent> clips;     // by time (equal times in the order given)
    std::vector<SoundEvent> sounds;   // the same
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
};
CameraPose sample_camera(std::span<const CameraKey> keys, double t);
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

// A point on the centripetal Catmull-Rom curve from p1 to p2 (u from 0 to
// 1), shaped by p0 before and p3 after. Bunched or repeated points are
// taken as an end (the curve does not blow up).
DVec3 centripetal_catmull_rom(const DVec3& p0, const DVec3& p1, const DVec3& p2, const DVec3& p3, double u);

} // namespace giant::world
