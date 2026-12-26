// Explosives (destruction plan, step 6): charges put on walls, pillars or things, that go off by a
// fuse or when told to, and explosions at once. By its kilograms (of TNT, or what is as strong) one
// breaks what is near (PhysicsState::impact: pieces come loose, what held them up is weighed
// again, so a pillar taken out can bring a building down), throws what is loose, digs a crater in
// ground it lies on, flashes, smokes, is heard as far as it would be and shakes the player. A charge
// goes with what it is on, falling with a piece that comes loose; one near a blast goes off in turn.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace giant::editor {

struct EditorState;

class Explosives {
public:
    static constexpr float k_most_kilograms = 1.0e6f;
    static constexpr usize k_most_charges = 256;
    static constexpr usize k_blasts_a_frame = 4; // the rest the next frames: a chain rolls, it does not stall one
    static constexpr double k_no_fuse = std::numeric_limits<double>::infinity();

    struct Power {
        float kilograms = 1.0f;
        // What a blast does by its kilograms, unless said.
        std::optional<float> radius;  // metres within which it breaks things
        std::optional<float> impulse; // N s at its middle, falling to none at `radius`
    };
    static float radius_of(const Power& p);
    static float impulse_of(const Power& p);

    struct Charge {
        u32 id = 0;
        Power power;
        double fuse = k_no_fuse; // seconds left
        DVec3 at{};
        world::EntityId on = 0; // what it is on (0: where it lies)
        std::optional<u32> piece;
        Vec3 local{}; // on it, in its own frame
        // Where that piece is in its kit and its size: another there since is not what it was put on.
        DVec3 piece_at{};
        Vec3 piece_size{};
        bool falls = false; // let go of what it was on: until it meets something
        float speed = 0.0f; // m/s, down
    };
    // A charge put down; null: too many, or bad numbers. `on`: what it goes with.
    std::optional<u32> plant(const EditorState& state, const Power& power, const DVec3& at, world::EntityId on, std::optional<u32> piece,
                             double fuse);
    // Those named (all: none named) go off, k_blasts_a_frame a frame. Returns how many.
    usize detonate(std::span<const u32> ids);
    usize disarm(std::span<const u32> ids);
    const std::vector<Charge>& charges() const { return m_charges; }

    struct Blast {
        DVec3 at{};
        float kilograms = 0.0f;
        float radius = 0.0f;
        float impulse = 0.0f;
        usize loosened = 0;
        usize felled = 0;
        usize set_off = 0; // charges near it
    };
    // One going off now (while simulating; else nothing happens and none is returned).
    std::optional<Blast> explode(EditorState& state, const Power& power, const DVec3& at);
    // Each frame: fuses burn down while the game's time goes, charges go with what they are on.
    // Stopped simulating: none left.
    void update(EditorState& state, double seconds);
    // Another run of the simulation, or another scene, since: none of these are left. (update, plant and
    // explode do it; for who only looks.)
    void notice(const EditorState& state);
    // The fire and smoke of the bigger ones since the last call, once the effects have had their update.
    void draw(EditorState& state);
    u64 blasts() const { return m_blasts; }

private:
    std::vector<Charge> m_charges; // by id
    u32 m_next = 1;
    u64 m_blasts = 0;
    u64 m_run = 0;   // PhysicsState::runs, Scene::identity as they were
    u64 m_scene = 0;
    struct Fire {
        DVec3 at{};
        float size = 0.0f;
        u32 seed = 0;
    };
    std::vector<Fire> m_fires; // to be drawn, k_most_fires at most
    static constexpr usize k_most_fires = 32;
    void hold(const EditorState& state, Charge& c, const DVec3& at, world::EntityId on, std::optional<u32> piece);
};

} // namespace giant::editor
