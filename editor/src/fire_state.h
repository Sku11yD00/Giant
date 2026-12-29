// Fire that spreads (destruction plan, smoke and fire): wood and foliage take light from an explosion,
// from `ignite`, or from what burns beside them, by themselves and by their material. A burning piece
// flames, glows, blackens and smokes (SmokeState: the smoke fills the house), heats what touches it
// (above it soonest, down the wind outside) and what stands near, and once it is burnt through it
// crumbles: what it held up is weighed again and comes down (sim::ScenePhysics::give_way). Rain puts out what the
// sky is over. world::Kit::burns turns one building up or down, or off.
//
// Only while simulating: stopping puts all of it out, and back as it was.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "giant/sim/scene_physics.h"
#include "giant/world/scene.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::editor {

struct EditorState;

class FireState {
public:
    static constexpr u32 k_no_piece = ~0u;
    static constexpr usize k_most_burning = 1024; // at once, times DestructionAmounts::effects (within a quarter and twice)
    static constexpr usize k_most_known = 8192;   // burning, warm or burnt out (past it the first that are out are known only by what is left of them)
    static constexpr usize k_tables_a_tick = 1;   // kits' tables of what is beside what, made
    static constexpr usize k_most_lights = 16;
    static constexpr usize k_most_smoking = 10;   // places it smokes from
    static constexpr usize k_most_char = 2048;    // blackened pieces drawn
    static constexpr float k_most = world::k_max_fire_spread;        // Settings::spread
    static constexpr double k_reach = 1500.0;     // metres: farther no flame is drawn

    struct Settings {
        bool on = true;       // off: explosions set nothing alight (ignite does, and what burns goes on)
        float spread = 1.0f;  // times how fast it goes from one thing to the next (0: it does not)
        bool operator==(const Settings&) const = default;
    };
    Settings settings;

    // How readily what is made of it takes light: wood 1, foliage more, plasterboard hardly, stone not at all.
    static float takes_light(world::Surface surface);
    // Seconds something so many metres thick burns.
    static float burns_for(world::Surface surface, float thick);

    // What burns within `radius` of a point is heated by `heat` there, falling to none at its edge (1: it takes
    // light). Returns how many took light. While simulating.
    usize heat(EditorState& state, const DVec3& at, float radius, float heat);
    // That entity (or piece of a kit) set alight; false: it does not burn, or did already.
    bool ignite(EditorState& state, world::EntityId entity, std::optional<u32> piece);
    // Put out within `radius` (what is put out is wet: it takes light again only by more heat). Returns how many.
    usize extinguish(const EditorState& state, const DVec3& at, double radius);
    void clear();

    // Each frame, after the effects' update and before SmokeState's; `rain` 0 to 1.
    void update(EditorState& state, double seconds, const Vec3& wind, float rain);
    // The same with nothing drawn, in the last frame's wind and rain (time moved on at once: step_physics).
    void step(EditorState& state, double seconds);
    // The blackened pieces as they are now, glowing while they burn.
    void decals(const EditorState& state, float pixel, std::vector<render::Decal>& out) const;

    struct Spot {
        world::EntityId entity = 0;
        u32 piece = k_no_piece; // a kit's
        float heat = 0.0f;      // 1: it takes light
        float fuel = 0.0f;      // seconds left
        float whole = 1.0f;     // of so many
        bool lit = false;
        bool through = false;   // burnt through: it crumbles
        bool sky = false;       // nothing over it
        // As it was last placed.
        DVec3 at{};
        Quat turn{};
        Vec3 half{};
    };
    const std::vector<Spot>& spots() const { return m_spots; }
    usize burning() const { return m_burning; }
    bool full(const EditorState& state) const { return m_burning >= most(state); } // as many burn as may
    u64 burnt() const { return m_burnt; } // out for want of anything left, this run
    // How loud and which way (AudioState::set_fire).
    struct Heard {
        float gain = 0.0f;
        float outside = 0.0f; // so much of it from too far to be in the room with the listener
        Vec3 direction{0.0f, 0.0f, 1.0f};
        float spread = 1.0f;
    };
    const Heard& heard() const { return m_heard; }

private:
    // A kit at one size: which pieces are beside which (one for all its placements).
    struct House {
        std::string kit;
        usize pieces = 0;
        Vec3 scale{};
        std::vector<std::vector<u32>> beside;
    };
    // What may burn at all, and how far it reaches from where it is: looked for among all that is there
    // now and then, not at every blast.
    struct May {
        world::EntityId entity = 0;
        double reach = 0.0;
        bool kit = false;
    };
    void look_for(const EditorState& state);
    usize most(const EditorState& state) const;
    void light(Spot& s);
    void gone(Spot& s); // (swept later; what comes to be there is another)
    // What was cut from a piece come apart burns (or is charred) as it was.
    void hand_down(const EditorState& state, const world::Kit& kit, const Spot& was);
    static u64 key(world::EntityId entity, u32 piece) { return entity * 0x9E3779B97F4A7C15ull ^ piece; }
    void notice(const EditorState& state);
    Spot* spot(const EditorState& state, world::EntityId entity, u32 piece); // made if there is none; null: it does not burn
    bool place(const EditorState& state, Spot& s) const;
    bool warm(const EditorState& state, world::EntityId entity, u32 piece, float heat);
    const House* house(const world::Entity& e, const world::Kit& kit);
    void crumble(const EditorState& state, Spot& s, const world::Kit& kit, bool looks);
    void burn(EditorState& state, usize index, float seconds, const Vec3& wind, float rain);
    void sweep();
    void show(EditorState& state, double seconds);
    void smoke(EditorState& state, double seconds);

    std::vector<Spot> m_spots;
    std::unordered_map<u64, u32> m_index;
    std::vector<std::unique_ptr<House>> m_houses;
    usize m_tables_left = 0;
    std::unordered_map<world::EntityId, std::vector<float>> m_left; // of what is out and no longer known: of its fuel, 0 to 1, by piece
    std::vector<May> m_may;
    double m_may_until = -1.0; // of m_clock
    usize m_may_of = 0;        // entities there were
    u64 m_may_kits = 0;        // ScenePhysics::kits_version, as of m_houses below
    u64 m_kits = 0;
    struct Smoking {
        i64 x = 0, y = 0, z = 0;
        u32 cloud = 0;
    };
    std::vector<Smoking> m_smoking;
    std::vector<std::pair<world::EntityId, u32>> m_through; // scratch
    Heard m_heard;
    Vec3 m_wind{};
    float m_rain = 0.0f;
    usize m_burning = 0;
    u64 m_burnt = 0;
    double m_owed = 0.0;
    double m_clock = 0.0;
    double m_smoke_owed = 0.0;
    u32 m_tick = 0;
    u32 m_frame = 0;
    u64 m_run = 0; // PhysicsState::runs, Scene::identity as they were
    u64 m_scene = 0;
};

} // namespace giant::editor
