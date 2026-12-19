// Sounds a place makes and how it rings (s&box's sound points and Steam
// Audio's reverb, Unity's AudioSource and AudioReverbZone): emitters that
// play a sound round and round where they are (a stream, a radio, a
// generator's hum, a fire), heard quieter with distance and muffled through
// what stands between them and the listener; and reverb zones, boxes or
// spheres that give every sound heard while the listener is inside them the
// place's own tail (a cave's long one, a small room's short one). Kept with
// the scene (scene.h) and the world; heard by the editor's AudioState.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <optional>
#include <string>
#include <string_view>

namespace giant::world {

inline constexpr usize k_max_sound_emitters = 1024;
inline constexpr usize k_max_reverb_zones = 256;
inline constexpr usize k_max_sound_name_bytes = 64; // a sound's name (load_sound's)
inline constexpr float k_max_sound_loudness = 100.0f; // at 1 m
inline constexpr float k_max_sound_reach = 5000.0f;   // metres
inline constexpr float k_max_reverb_seconds = 12.0f; // (the mixer's longest tail)
inline constexpr float k_max_reverb_zone_size = 100000.0f; // metres across

// A sound played round and round from a place, or from an entity (where it is
// drawn) plus `position` as an offset.
struct SoundEmitter {
    std::string name;  // unique in the scene, 1 to k_max_name_bytes on one line
    std::string sound; // 1 to k_max_sound_name_bytes on one line: a sound's name (load_sound's, or one made here: river, sea, lapping, tone...)
    DVec3 position{};  // world metres; with `entity`, an offset from where it is (world axes)
    u64 entity = 0;    // 0: none
    float loudness = 1.0f; // its level at 1 m (0 to k_max_sound_loudness)
    float reach = 40.0f;   // metres it is heard to (1 to k_max_sound_reach): faded out over its last fifth
    float size = 0.0f;     // metres (0 to 100): within this, heard from all round (a waterfall, a crowd)
    bool occlude = true;   // muffled when something stands between it and the listener
    float through = 0.15f; // its level heard through what stands between (0 to 1; with highs over 900 Hz lost)
    bool playing = true;   // false: kept but silent (play_sound_emitter turns it on while playing)
    bool operator==(const SoundEmitter&) const = default;
};

enum class ReverbShape : u8 { box, sphere };
const char* to_string(ReverbShape shape);
std::optional<ReverbShape> reverb_shape_from_string(std::string_view name);

// A place's tail: while the listener is inside it, every sound it hears is
// sent into a tail `seconds` long (to -60 dB), `wet` of its direct level
// (0 to 2), faded in over `blend` metres in from its edges (0: at once).
// Where zones overlap, the one the listener is deepest in by its blend wins
// (ties: the smaller: a room inside a hall).
struct ReverbZone {
    std::string name;
    ReverbShape shape = ReverbShape::box;
    DVec3 position{};
    float yaw_degrees = 0.0f;   // a box turned about up
    Vec3 size{10.0f, 4.0f, 10.0f}; // a box's sides (a sphere: x across), 0.01 to k_max_reverb_zone_size
    float seconds = 1.5f;       // 0.1 to k_max_reverb_seconds
    float wet = 0.3f;           // 0 to 2
    float blend = 1.0f;         // metres, 0 to 100
    bool enabled = true;
    bool operator==(const ReverbZone&) const = default;
};

// What is wrong with one (empty: nothing).
std::string sound_emitter_problem(const SoundEmitter& emitter);
std::string reverb_zone_problem(const ReverbZone& zone);
// How deep `point` is inside the zone (metres from its nearest face; under 0: outside).
double reverb_zone_depth(const ReverbZone& zone, const DVec3& point);
// How much it has the listener at `point`: 0 outside, 1 at `blend` in from its edges or deeper (a
// blend past half its smallest side: to its middle, so even a small zone is whole there).
float reverb_zone_weight(const ReverbZone& zone, const DVec3& point);

} // namespace giant::world
