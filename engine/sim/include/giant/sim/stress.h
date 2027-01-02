// How a breakable thing carries its own weight, and where it gives when some of it is gone (the
// destruction plan's stress solver). Its pieces are rigid blocks, glued where they touch by bonds
// that stretch, shear, bend and twist a little, as stiff as their material and as wide as the
// contact; the blocks' weights are balanced through them to the ground (conjugate gradients on
// the six ways each block moves). What each bond carries is weighed against what it can take.
//
// Nobody says how strong a house is: whatever stands when it is whole was built to. So a bond
// takes `safety` times what it carries in the whole thing (or what its harder worked bonds do, where
// it carries little): a house stands with a window out, or a wall; with most of its ground floor
// gone what is left is overloaded, gives, hands its load on, and the rest comes down after it.
//
// Pure maths, no physics world: safe on a worker thread.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <array>
#include <span>
#include <vector>

namespace giant::sim {

// What a material does where it has come apart but not off: how it bends, and when it tears.
struct Bending {
    // A share of what the weight hanging on it bends it with, held out level: near 1 it creeps down a
    // little, at 0.84 it swings down a radian before it stops, at 0.64 to hang (0: it does not bend).
    float stiff = 0.0f;
    float holds = 0.0f; // Pa of the seam: pulled harder, it tears
    float most = 0.0f;  // radians
    float wears = 0.0f; // radians in all, back and forth
};
Bending bending_of(world::Surface surface);

struct StressBlock {
    Vec3 center{};     // metres, in the thing's own frame
    float mass = 0.0f; // kg
    bool fixed = false; // held by the ground
    Vec3 load{};        // N on it besides its weight (what lies on it, a hand pressing)
};

// Two blocks' contact: a box, thin along `axis`.
struct StressBond {
    u32 a = 0;
    u32 b = 0;
    Vec3 at{};                          // its middle
    std::array<float, 3> size{1, 1, 1}; // of the contact, metres (along `axis` it is not read)
    u8 axis = 1;                        // 0 x, 1 y, 2 z: the way through it
    world::Surface surface = world::Surface::standard; // the weaker of the two
};

// What a bond carries, each as a share of what its material stands of it (1: real concrete, wood
// ... of that size would be at its end).
struct BondStress {
    float pressed = 0.0f;
    float pulled = 0.0f;
    float sheared = 0.0f;
    float most() const { return std::max(pressed, std::max(pulled, sheared)); }
};

// What a material stands (Pa) and how stiff it is.
struct MaterialStrength {
    float pressed = 30.0e6f;
    float pulled = 3.0e6f;
    float sheared = 5.0e6f;
    float stiffness = 25.0e9f;
    float safety = 3.0f; // times what it carries whole that it is built to take
    // And the share of its strength any joint of it takes, however little it carried: brickwork's
    // bear a thousandth of what brick stands, and must not run apart for one brick out. A wall by
    // itself with a hole in it pulls up to a tenth or so on the joints round it: mortar stands that
    // (0.1 MPa, brick or stone). Timber and steel frames, far
    // stronger than what they carry, go by what they carry.
    float bears = 0.02f;
    // Metres of it that hang out level with nothing under them, whatever the weighing says (a slab's
    // edge past its last column, the masonry over a gap arching to both sides): what hangs further, and
    // over a quarter further than when the thing was whole, comes down (overhang, may_hang, hangs_too_far).
    float hangs = 4.0f;
};
MaterialStrength strength_of(world::Surface surface);
// The one that gives first.
world::Surface weaker(world::Surface a, world::Surface b);

struct StressSettings {
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    u32 iterations = 400;   // of the solver at most
    float tolerance = 1e-3f; // of the load left unbalanced
};

class StressSolver {
public:
    // The contacts whose two blocks are both `alive` (empty: all) and that are not `cut` (empty:
    // none). A block with no way to the ground carries nothing (all its bonds read 0).
    StressSolver(std::span<const StressBlock> blocks, std::span<const StressBond> bonds, const StressSettings& settings = {});

    struct Result {
        std::vector<BondStress> bonds;
        u32 iterations = 0;
        float unbalanced = 0.0f; // share of the load
        bool settled() const { return unbalanced <= 0.05f; }
    };
    // Starts from the last answer (kept in here): a thing a little changed is solved in a fraction
    // of the steps.
    Result solve(std::span<const u8> alive = {}, std::span<const u8> cut = {});
    void set_load(u32 block, const Vec3& load);

private:
    std::vector<StressBlock> m_blocks;
    std::vector<StressBond> m_bonds;
    StressSettings m_settings;
    std::vector<double> m_moves; // six a block, scaled
};

// What each bond takes before it gives, from what the whole thing's carry (`intact`): its
// material's safety times `safety` times that, or what its harder worked joints carry (nine in ten carry less)
// where it carries less: a wall that bears nothing now takes its share when its neighbour goes. And
// never less than MaterialStrength::bears (times `safety`).
std::vector<float> bond_capacity(std::span<const StressBond> bonds, std::span<const BondStress> intact, float safety = 1.0f);

// How far out each block hangs, metres measured level (across `down`): 0 where it stands, on the ground
// (fixed) or on a block under it that stands, through a contact that lies level; else the shortest way
// through the contacts to one that stands. k_hangs_free with no way there (it falls anyway), or not
// `alive`. The weighing lets a storey hang by its floors from the house beside it where enough
// joints share the pull; nothing built does, so the storeys over a blown-out corner are let go by this.
constexpr float k_hangs_free = 1.0e30f;
// What a contact in `cut` is (0: whole). Nothing hangs by one that gave under its load, but what lies well on it
// (its middle over it, or k_on_crack beside) lies there still: a wall cracked all over its door stands. One that
// is no more, or never was, bears nothing either.
constexpr u8 k_cracked = 1;
constexpr u8 k_parted = 2;
constexpr float k_on_crack = 0.5f; // m
std::vector<float> overhang(std::span<const StressBlock> blocks, std::span<const StressBond> bonds, std::span<const u8> alive = {},
                             std::span<const u8> cut = {}, const Vec3& down = {0.0f, -1.0f, 0.0f});
// And how far each may: k_hangs_more times what it does in the whole thing (`whole`, from overhang), or
// `safety` times what its joints' material does (MaterialStrength::hangs, the most of them) where that is more.
constexpr float k_hangs_more = 1.25f;
std::vector<float> may_hang(std::span<const StressBlock> blocks, std::span<const StressBond> bonds, std::span<const float> whole,
                            float safety = 1.0f, std::span<const float> holds = {});
// Which blocks are let go for it (1): those more than k_hang_slack past what they may (two rooms built alike must
// not differ by the last bit of a float), where they hang together with one that is k_hang_well past it. The way
// out to a block goes from middle to middle through pieces of all shapes, and a stone or two out of the wall
// below makes it a little longer: no slab drops one piece of its middle for that.
constexpr float k_hang_slack = 0.25f;
constexpr float k_hang_well = 1.5f;
std::vector<u8> hangs_too_far(std::span<const StressBond> bonds, std::span<const float> hangs, std::span<const float> may,
                              std::span<const u8> cut = {});

} // namespace giant::sim
