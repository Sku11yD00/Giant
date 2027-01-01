// Footprints too small for the terrain to hold: a person's, the player's, a
// small giant's, near the camera. The terrain holds a print only two of its
// spacings wide (a metre apart by default: a foot some seven times a
// person's), so these are drawn instead: each a pressed picture decal
// (render::Decal::press) sunk into the ground by parallax, its shape the
// foot's own sole as it came down (anim::FootSole, as footprint.h presses a
// giant's: bare toes, a flat sole, a heel's tip), the ground keeping its own
// colour and roughness, only darker where pressed (and duller, glossier or
// bluer by what it is: wet, mud, snow), as deep as the ground there gives
// (world::GroundGive: snow deep, mud and sand soft, rock and paved roads
// nothing). The renderer lays a print on the terrain alone: never on a road's
// mesh, a rock, or the shoe standing in it.
//
// Who leaves them: every animated character with foot joints and a sole
// within `reach` metres of the camera, as its feet come down
// (FootfallState::put_down), whatever its size, unless it is grown and the
// footfalls press that foot into the terrain (grown enough and wide enough);
// and the player within reach, a shoe's print every stride as they walk on
// the ground, when their figure does not put its own feet down. None where
// the sole's lowest point is off the terrain (a floor, a roof, in the air),
// none while the game's time stands still.
//
// Bounded: each picture is made once a sole and pose (by how deep it sinks,
// how its edge slumps and how long the sole is posed: a crowd of one file
// shares a few), at most one a frame (k_max_looks kept; one no print uses goes
// first), the prints waiting for theirs k_max_waiting at most; it reaches the
// GPU inside a frame (make_pictures: staged, never waited for). `most` prints
// are kept (the oldest go), each drawn to `reach` (fading over its last
// quarter); those left past it are dropped every k_cull_frames frames.
//
// View state: not undone, not saved; stopping the simulation, another run or
// another scene clears the prints (their pictures are kept for the next,
// unless nothing else holds their file any more).
#pragma once

#include "drawn_pose.h"
#include "footfall_state.h"
#include "footprint.h"

#include "giant/render/graphics_quality.h"
#include "giant/render/renderer.h"
#include "giant/world/scene.h"
#include "giant/world/weather.h"

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace giant::editor {

class AnimationState;
class GrowthState;

class FootprintTrail {
public:
    struct Settings {
        bool on = true;
        float depth = 0.015f; // metres a person's foot sinks into dirt (times its size and the ground's give; 0 to 0.5)
        float reach = 30.0f;  // metres from the camera they are made and drawn (5 to 150)
        u32 most = 512;       // prints kept, the oldest go first (0: none; to 4096)
    };
    const Settings& settings() const { return m_settings; }
    // The player's graphics level (Low and Medium keep fewer, nearer prints: what a print costs is
    // the pixels it covers and the prints over each pixel); High and Ultra keep the settings' own.
    void set_level(render::GraphicsQuality level) { m_level = level; }
    usize most_now() const;  // prints kept at this level
    float reach_now() const; // metres from the camera they are made and drawn at this level
    // Numbers that are none, or out of range, are put within it; fewer `most` drops the oldest.
    void set_settings(const Settings& settings);

    static constexpr float k_person_foot = 0.26f;  // metres: a person's foot (a print's size 1)
    static constexpr float k_least_sink = 0.002f;  // metres: shallower leaves nothing (rock)
    static constexpr usize k_max_looks = 48;       // pictures kept
    static constexpr usize k_max_waiting = 64;     // prints waiting for their picture
    static constexpr u64 k_cull_frames = 30;       // how often prints left past reach are dropped
    static constexpr usize k_near_prints = 64;     // none where one of the last so many lies (a quarter of its length)
    static constexpr float k_least_soften = 0.35f; // a picture's edge slumped this much at least (GroundGive::soften)
    static constexpr double k_player_stride = 0.7; // metres between the player's prints
    static constexpr double k_player_aside = 0.09; // metres each foot is off the middle of the way

    // Makes and drops a print's picture (main: the renderer's add_texture and remove_texture).
    // Without them no picture is made and no print is drawn.
    std::function<render::TextureId(const rhi::TextureDesc&, std::span<const u8>)> make_texture;
    std::function<void(render::TextureId)> drop_texture;
    // The player's foot come down (its sole's middle, the way it points, how long it is in metres), whether the
    // ground there takes a print or not; within reach, and while they are on.
    std::function<void(const DVec3& at, const Vec3& way, double length, bool left)> on_player_step;
    // Whether the last update followed the player's feet (else on_player_step is not called, however they walk).
    bool follows_player() const { return m_follows_player; }
    // Where things are drawn while simulating (walkers, physics, ragdolls, ...: the scene keeps
    // where they started): a character's prints are laid where it is drawn. None set: where the
    // animation has it (grown) or the scene does.
    DrawnPoseMaps drawn;

    // The player this frame (playing): where their feet are; `figure` (0: none) is the entity
    // drawn as their body (its own soles when it is posed).
    struct Player {
        world::EntityId figure = 0;
        DVec3 feet{};
    };

    // Each frame after the footfalls. `animation`, `growth` and `footfalls` may be null.
    // `seconds`: the game's time this frame (none: nothing is put down).
    void update(const world::Scene& scene, const AnimationState* animation, const GrowthState* growth,
                const FootfallState* footfalls, const std::optional<Player>& player, const DVec3& eye,
                const world::Ground& weather, bool simulating, u64 runs, double seconds);

    // A sole come down on the ground: its print, if the terrain is under it and gives. `sole`
    // (its file's: one picture a sole, kept by `file`) may be null (a shoe's: `left` or right).
    // True when it is printed now or waits for its picture.
    bool land(const world::Scene& scene, const PosedSole& posed, const anim::FootSole* sole, std::shared_ptr<const void> file,
              const world::Ground& weather, bool left = false);

    // Inside a frame (the renderer recording: its uploads staged, not waited for), before
    // decals(): the pictures made since sent to the GPU (make_texture).
    void make_pictures();
    // The prints whose pictures are on the GPU, oldest first (to the frame's decals).
    void decals(std::vector<render::Decal>& out) const;
    // Every print kept (one whose picture is not sent yet has no height map).
    const std::deque<render::Decal>& prints() const { return m_prints; }
    void clear();

    u64 made() const { return m_made; }        // printed, ever
    u64 dropped() const { return m_dropped; }  // none made: no picture to be had, or too many waiting
    u64 pictures_made() const { return m_pictures_made; }
    usize pictures() const { return m_looks.size(); }
    usize waiting() const { return m_waiting.size(); }
    usize tracked() const { return m_tracked.size(); }

    // A shoe's sole (26 cm, flat, its waist's inner side lifted: the arch) posed at `feet` with its
    // toes along `forward`, a left or a right.
    static PosedSole shoe(const DVec3& feet, const Vec3& forward, bool left);

private:
    struct Key {
        const anim::FootSole* sole = nullptr;
        bool left = false; // (a shoe's)
        i32 sink_step = 0, soften_step = 0, length_step = 0;
        bool operator==(const Key&) const = default;
    };
    // A picture: one sole's print at one depth, edge and length.
    struct Look {
        Key key;
        std::shared_ptr<const void> file;
        render::TextureId texture = render::k_no_texture;
        rhi::TextureDesc desc;
        std::vector<u8> bytes; // until make_pictures sends them
        // Its grid (as press_sole laid it), in the posed sole's cells: what each print scales.
        u32 along = 0, across = 0;
        double cell = 1.0, u0 = 0.0, v0 = 0.0;
        u32 users = 0;
        u64 used = 0; // the frame last used
    };
    struct Waiting {
        PosedSole posed;
        const anim::FootSole* sole = nullptr;
        std::shared_ptr<const void> file;
        world::Ground weather{};
        bool left = false;
    };
    struct Tracked {
        std::shared_ptr<const void> file;
        u32 left_joint = 0, right_joint = 0;
        bool joints = false;
        const anim::FootSole* left_sole = nullptr;
        const anim::FootSole* right_sole = nullptr;
        FootfallState::Foot left, right;
        bool seen = false;
    };
    enum class Made { printed, waits, none };
    Made print(const world::Scene& scene, const PosedSole& posed, const anim::FootSole* sole, const std::shared_ptr<const void>& file,
               const world::Ground& weather, bool left);
    Look* look_for(const PosedSole& posed, const Key& key, const std::shared_ptr<const void>& file, float soften, bool& waits);
    void push(const render::Decal& decal, usize look);
    void trim();
    void cull(const DVec3& eye);
    void drop_unheld_looks();

    render::GraphicsQuality m_level = render::GraphicsQuality::high;
    Settings m_settings;
    std::deque<render::Decal> m_prints;
    std::deque<usize> m_print_look; // each print's picture (an index in m_looks)
    std::vector<Look> m_looks;
    std::deque<Waiting> m_waiting;
    std::unordered_map<world::EntityId, Tracked> m_tracked;
    std::optional<DVec3> m_player_last;
    double m_player_walked = 0.0;
    bool m_player_left = true;
    bool m_follows_player = false;
    u32 m_pictures_this_frame = 0;
    u64 m_frame = 0;
    u64 m_scene = 0;
    u64 m_run = 0;
    u64 m_made = 0;
    u64 m_dropped = 0;
    u64 m_pictures_made = 0;
};

} // namespace giant::editor
