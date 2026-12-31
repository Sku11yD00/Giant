// Voxel bricks: the unit the shared voxel world is stored, streamed and
// mirrored on the GPU in. A brick is 8x8x8 voxels; each voxel is either
// empty or holds a surface colour and normal (a surface voxelization: the
// shell of what is there, which is what far geometry and lighting see).
//
// The layout is the GPU's (render/shaders/voxel_march.slang): 16 u32 of
// occupancy bits, one packed u32 per voxel, then 16 u32 of stand-in bits
// (voxels the far field may show: touched by small objects, which it
// stands in for, not by the big ones that stay meshes). Voxel (x, y, z)
// is index x + 8 * y + 64 * z.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <array>
#include <limits>

namespace giant::voxel {

inline constexpr u32 k_brick_edge = 8;
inline constexpr u32 k_brick_voxels = k_brick_edge * k_brick_edge * k_brick_edge;

constexpr u32 voxel_index(u32 x, u32 y, u32 z) { return x + k_brick_edge * (y + k_brick_edge * z); }
// The share of a voxel water must cover to show over the ground there (BrickBuilder).
inline constexpr float k_water_share = 0.5f;
// A far wood's voxel (BrickBuilder::add_block) keeps all its crowns' squares from this cover up
// (whole from k_wood_closed); under k_wood_closed, a thin wood:
// its voxels filled with the share of crowns kept (cut_keep) the march carves, the ground showing
// between them (under a quarter kept, filled or not by squares as well).
inline constexpr float k_wood_whole = 0.35f;
// A far wood's cover from which its canopy is closed: its voxels whole (walls of leaves, no gaps).
// Under it a thin wood, three quarters of its crowns kept at most (cut_keep).
inline constexpr float k_wood_closed = 0.5f;
// A thin wood's voxel this wide (metres) and wider keeps no gaps (the march's crowns there a few
// pixels wide: gaps would sparkle): a lower slab, coloured towards its ground. Matches
// voxel_march.slang's k_thin_voxel.
inline constexpr float k_thin_voxel = 32.0f;
// A voxel of a tree's leaves standing in (BrickBuilder::set_canopy) takes their colour this much
// darker (as a far tile's, render's far_canopy_shade, about 0.83).
inline constexpr float k_leaf_voxel_shade = 0.89f;
// A voxel of leafy stand-ins is a far wood's only from this size up (metres; the clipmap's level 4,
// whose window reaches 512 m along the axes). Finer ones, which light what is drawn near them, are
// plain voxels with their own light: as far woods' (whole, lit by the open sky) they lit a tree's
// own trunk pale grey under its canopy. The far field's march (voxel_march.slang,
// march_voxels_woods) begins at the finest level whose half window reaches where the far field
// starts, so one begun past 256 m (a scatter radius over about 300 m) shows crowns alone; one
// begun nearer shows such trees' finer voxels plain: squares with their own light.
inline constexpr float k_crown_voxel = 4.0f;

// A voxel's colour (linear RGB in [0, 1], stored as RGB565 of its square
// root, so darks keep their steps) and unit normal (octahedral, 8 bits per
// axis), in one u32: colour in the low 16 bits.
u32 pack_voxel(const Vec3& color, const Vec3& normal);
// A tree (its leaves and its wood: what bends in the wind) or cut-outs alone (grass, a leafy card, a fence of
// wire): this bit, between green and blue (5 bits a colour; a cut voxel's green has it, and is a wood
// by its code). Air passes through them: air_shelter.slang takes no crown, bough or trunk for a roof or a
// wall (boughs did for one: a dense wood in fog was dark as a room, its rays 7 ms, PC 2026-12-26).
inline constexpr u32 k_leaf_bit = 1u << 5;
// How what is green turns with the year, of a tree's voxel (k_leaf_bit, or a cut voxel): what is left of
// its colour's blue (a cut voxel's green) over threes. The nearest such value, a step of colour up or down
// (1/31 of blue, 1/63 of green), so no voxel gives up a bit for it and a wood is no darker on the whole.
enum class Turn : u8 { leaves, stays, grass };
u32 mark_turn(u32 voxel, Turn turn);
Turn turn_of(u32 voxel); // (a wall's: stays)
// Weights of what turns how, summed (the rest: as leaves), and which is most (a tie: stays).
struct Turns {
    float stays = 0.0f;
    float grass = 0.0f;
    void add(Turn turn, float weight) {
        if (turn != Turn::leaves) (turn == Turn::stays ? stays : grass) += weight;
    }
    Turn most(float weight) const {
        const float leaves = weight - stays - grass;
        return stays >= leaves && stays >= grass ? Turn::stays : grass > leaves ? Turn::grass : Turn::leaves;
    }
};
Vec3 unpack_color(u32 voxel);
Vec3 unpack_normal(u32 voxel); // unit (a zero normal packs as +Y; water's is +Y)
// A thin voxel: a wall, floor or roof thinner than the voxel, its faces' normals cancelling. It
// keeps the axis its faces lie across (`axis`: 0 x, 1 y, 2 z) in a normal code pack_voxel never
// makes (127 then 253, 255 or 254 for x, y, z: pack_voxel writes those as 128), unpacked as that
// axis, and its light is found for each of its two faces (render/shaders/voxel_light.slang: a
// second light word, voxel_gi.slang's light_slot): a room's thin wall keeps the sunlit outside's
// light off its inner face.
u32 pack_thin_voxel(const Vec3& color, u32 axis);
constexpr bool thin_voxel(u32 voxel) { return (voxel >> 16 & 255u) == 127u && (voxel >> 24) >= 253u; }
// Of a thin voxel: its axis (0 x, 1 y, 2 z).
constexpr u32 thin_axis(u32 voxel) { return (voxel >> 24) == 253u ? 0u : (voxel >> 24) == 255u ? 1u : 2u; }
// pack_voxel, or pack_thin_voxel where the summed `normal` of faces of total `weight` is shorter
// than k_thin_normal of it (opposite faces mostly cancelling), across the axis along which the
// faces' normals, each taken positive (`spread`: their absolute values summed), mostly lie, if
// along it they reach k_thin_facing of `weight` (faces that faced somewhere: not a tree's crowns
// added as points, which face nowhere).
inline constexpr float k_thin_normal = 0.3f;
inline constexpr float k_thin_facing = 0.5f;
u32 pack_faced_voxel(const Vec3& color, const Vec3& normal, float weight, const Vec3& spread);
// Water's surface (lakes and rivers: a mirror the shaders treat as one,
// water plan W5b): its colour (what it scatters back) and a normal code
// pack_voxel never makes (both octahedral bytes 0, a -Z pack_voxel writes
// as 255, 255), facing up.
u32 pack_water_voxel(const Vec3& color);
constexpr bool water_voxel(u32 voxel) { return (voxel >> 16) == 0u; }
// A cut voxel: a far tile's woods filling only a slab of it, from `bottom`
// to `top` (shares of its height, in sixteenths: bottom rounded down, top
// up; at least a sixteenth, an eighth from the bottom), facing up. Its normal code is one pack_voxel
// never makes (first octahedral byte 0, the second not: pack_voxel writes
// a first byte of 0 as 1), the second byte the slab: bottom sixteenths in
// its high 4 bits, top sixteenths less one in its low 4. The far field and
// every march see only the slab (render/shaders/voxel_march.slang), so a
// wood lower than a coarse voxel is a low slab there, not a cube.
// `keep`: of a thin wood (cover under k_wood_closed), the share of the far field's crowns kept
// (a quarter, a half or three quarters; 1, any other: all, a wood whole), in the colour's lowest
// red and blue bits (red and blue then 4 bits each, rounded alike whatever is kept: unpack_color).
u32 pack_cut_voxel(const Vec3& color, float bottom, float top, float keep = 1.0f);
constexpr bool cut_voxel(u32 voxel) { return (voxel >> 16 & 255u) == 0u && (voxel >> 24) != 0u; }
float cut_bottom(u32 voxel); // 0 to 1, of the voxel's height (0 for a voxel not cut)
float cut_top(u32 voxel);    // ...and its top (1 for a voxel not cut)
float cut_keep(u32 voxel);   // 0.25, 0.5, 0.75 or 1 (1 for a voxel not cut)

// A voxel's light (the GPU's light pool, render/shaders/voxel_gi.slang):
// the bounce and sky light reaching it (linear RGB, 9-bit mantissas over a
// shared 4-bit exponent, up to about 64) and whether the sun reaches it, in
// one u32. 0 (exponent 0) means not lit yet.
inline constexpr u32 k_unlit = 0;
inline constexpr float k_max_light = 63.875f;
u32 pack_light(const Vec3& light, bool sun);
Vec3 unpack_light(u32 light);
constexpr bool light_lit(u32 light) { return (light >> 27 & 15u) != 0; }
constexpr bool light_sun(u32 light) { return (light >> 31) != 0; }

struct Brick {
    std::array<u32, k_brick_voxels / 32> occupancy{}; // bit i % 32 of word i / 32
    std::array<u32, k_brick_voxels> voxels{};         // pack_voxel; 0 where empty
    std::array<u32, k_brick_voxels / 32> stand_in{};  // a subset of occupancy

    bool occupied(u32 index) const { return (occupancy[index / 32] >> (index % 32) & 1u) != 0; }
    bool stands_in(u32 index) const { return (stand_in[index / 32] >> (index % 32) & 1u) != 0; }
    void set(u32 index, u32 voxel, bool stands = false) {
        occupancy[index / 32] |= 1u << (index % 32);
        if (stands) {
            stand_in[index / 32] |= 1u << (index % 32);
        }
        voxels[index] = voxel;
    }
    u32 count() const;
    bool empty() const { return count() == 0; }
};
static_assert(sizeof(Brick) == 2176, "the GPU reads 2176-byte bricks");

// True if the triangle touches the axis-aligned box (separating axis test,
// Akenine-Moller): conservative, so a surface voxelized with it has no holes.
bool triangle_overlaps_box(const Vec3& box_center, const Vec3& half_size, const Vec3& a, const Vec3& b,
                           const Vec3& c);

// Builds one brick from triangles. Positions are in the brick's frame:
// its minimum corner at the origin, voxels `voxel_size` wide. Each voxel a
// triangle touches gets the triangle's colour and facing (the average of
// every triangle touching it; where stand-in triangles touch it, theirs
// only, so a far tree keeps its colour over the ground it stands on).
// Ground triangles (terrain) are left out of a voxel that something else
// lies flat across: solid, upward-facing triangles (a road's thin slab,
// a floor, a flat rock) covering at least half the voxel's plan, in
// voxels of k_lying_max_voxel or less. The voxel
// takes the road's colour and facing, the same in every voxel along it,
// rather than a mix weighted by how many of the ground's small triangles
// happen to reach each one (a staircase of ground-coloured voxels through a
// road, bouncing the wrong colour). Elsewhere (a wall's foot, a house in a
// coarse voxel of hillside, grass cards) the ground mixes in as ever.
//
// Cut-out triangles (coverage under 1: leaves and grass whose texture cuts
// most of them away) fill a voxel only as often as they would hide what is
// behind it: each adds its coverage times its area in the voxel (its area
// shared evenly among the voxels it touches) over the voxel's face, and a
// voxel only they touch is filled when that sum reaches a threshold
// dithered per voxel (stable across rebuilds by `seed`). A thin grass card
// leaves a sparse voxel field; a dense clump, a solid one. Their colour and
// facing count by coverage.
// The largest voxel (metres) in which something lying flat hides the ground (above).
inline constexpr float k_lying_max_voxel = 1.0f;

class BrickBuilder {
public:
    // Empties it (cheap: clears only the voxels touched since the last
    // reset). `seed`: picks the dither (the brick's place, so a brick built
    // again comes out the same).
    void reset(float voxel_size, u32 seed = 0);
    // Returns how many voxels it tested (the work done, for budgets).
    // `stand_in`: from a small object the far field stands in for.
    // `coverage`: the share of the surface its texture leaves (1: solid);
    // 0 or less (or NaN) adds nothing. `facing`: the way it faces for
    // lighting, if not its own (leafy crowns bend theirs outward); zero or
    // not finite: its own. `ground`: the terrain's (see above; not with
    // stand_in).
    u32 add_triangle(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& color, bool stand_in = false,
                     float coverage = 1.0f, const Vec3& facing = {}, bool ground = false);
    // Water's surface (either winding): a voxel it covers at least
    // k_water_share of (its area in the voxel over a face) is water
    // (pack_water_voxel, its colour) over what else is there (the bed at
    // the shore), unless a stand-in's (a far tree over the water); less,
    // and what else is there shows (a narrow river in a coarse voxel of
    // its valley), water only where nothing else is (a voxel it only
    // touches, at its edge, is not water).
    u32 add_water_triangle(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& color);
    // A block of small things too many to add one by one (a far tile's
    // column of trees): the box `lo` to `hi` in the brick's frame, `cover`
    // (0 to 1) the share of its plan they cover. Each voxel it reaches
    // takes, as a stand-in's cut-out, that cover times the share of the
    // voxel's plan the box lies over: filled when the sum reaches the
    // voxel's dithered threshold, so a thin wood is a sparse field and a
    // thick one solid. (A thin wood with a quarter of k_wood_whole or more
    // fills every voxel and keeps its share of crowns, cut_keep.) A voxel only blocks fill is a cut voxel
    // (pack_cut_voxel): a slab from their lowest bottom in it, as thick as
    // they are on average by share (down to its floor where the voxel's
    // own ground is in it too), so a wood lower than a coarse voxel is a
    // low slab there, not a cube taller than it; water over half of it
    // wins, and a part under a sixteenth of a voxel where the block goes on
    // into the next is left out. Facing up. Returns the voxels looked at.
    // `turns`: the shares of it that keep their green all year and that turn as grass (mark_turn).
    u32 add_block(const Vec3& lo, const Vec3& hi, const Vec3& color, float cover, const Turns& turns = {});
    // A whole object far smaller than a voxel, at `at` (outside the brick: nothing), as its
    // `triangles` would add were each wholly in that voxel: their `area` in all (cut-outs' cover),
    // the sum of their unit `normals` (its facing; zero: +Y), `color` and `coverage` as
    // add_triangle's. One voxel looked at, not every triangle's. `ground`: the terrain's (a far
    // tile in a coarse voxel); a point never lies flat across a voxel (above).
    // `top`: the highest point of what it stands for (a leafy crown's: Sum::canopy_top; NaN: `at`).
    u32 add_point(const Vec3& at, u32 triangles, float area, const Vec3& normals, const Vec3& color,
                  bool stand_in = false, float coverage = 1.0f, bool ground = false,
                  float top = std::numeric_limits<float>::quiet_NaN());
    // Stand-in triangles added from now on are a tree's leafy crown (or not): a voxel they fill
    // most of is a far wood's (a cut voxel, whole), shaded as the far woods are, not by its own
    // light and facing (voxel_march.slang, resolve.slang).
    // (`leaves`: they are leaves made as triangles, not a closed crown or the wood that carries
    // them: such a voxel is their colour alone, however many twigs' triangles are in it too.)
    // (`bare`: leafy only as wood that moves with leaves is, no crown of its own: a voxel of it
    // alone takes the colour of the leaves in its brick.)
    void set_canopy(bool canopy, bool leaves = false, bool bare = false) {
        m_canopy = canopy;
        m_leaves = canopy && leaves;
        m_bare = canopy && !leaves && bare;
    }
    // Triangles added from now on are what bends in the wind (a tree, its wood too: k_leaf_bit).
    void set_airy(bool airy) { m_airy = airy; }
    // How the green of triangles added from now on turns with the year (mark_turn: most of a voxel's,
    // its leaves' alone where the voxel's colour is theirs).
    void set_turn(Turn turn) { m_turn = turn; }
    bool empty() const { return m_touched == 0; }
    Brick build() const;
    // The dither threshold of voxel `index` under the current seed, in (0, 1].
    float threshold(u32 index) const;

private:
    struct Part {
        Vec3 color{};
        Vec3 normal{};
        Vec3 spread{}; // the normals' absolute values, summed as `normal` (a thin voxel's axis)
        float weight = 0.0f;
        float cover = 0.0f; // cut-out triangles' coverage times area, over the voxel's face
        bool solid = false; // a triangle with full coverage touches it
        bool hard = false;  // and one that is no tree's (set_airy): no k_leaf_bit
        Turns turns; // of `weight`
        float lying = 0.0f; // solid upward triangles' area in the voxel, over its face (own only)
    };
    struct Sum {
        Part own;    // triangles of objects that stay meshes
        Part ground; // the terrain's: left out where `own` lies flat across the voxel
        Part stand;  // the stand-in triangles'
        Part water; // water's surface
        // Of `stand`, what blocks gave (add_block): their share, their lowest bottom in the voxel
        // and their thickness in it times their share (shares of its height); and whether stand-in
        // triangles gave the rest.
        float block = 0.0f;
        float block_bottom = 2.0f;
        float block_thick = 0.0f;
        bool shapes = false;
        float canopy = 0.0f; // of `stand`'s weight, leafy crowns' (set_canopy)
        float bare = 0.0f;   // of it, bare wood's (set_canopy)
        float leaves = 0.0f; // of it, leaves' made as triangles, and their colour's sum
        Vec3 leaf_color{};
        Turns leaf_turns; // of `leaves`
        // The highest point of leafy crowns' triangles in the voxel (set_canopy; metres in the brick):
        // a coarse voxel of crowns is a slab up to it, not a cube (seen from up high, a far wood of
        // whole voxels was a field of boxes and steps, the owner's PC, 2026-12-12).
        float canopy_top = -1e30f;
        // Of `own`'s and `stand`'s normals, solid downward faces' (undersides: build), the highest one's height at
        // the voxel's middle, and the highest ground's and lying floor's there (metres in the brick).
        Vec3 under{};
        Vec3 under_stand{}; // (of `stand`'s)
        float under_top = -1e30f;
        float ground_top = -1e30f;
        float floor_top = -1e30f;
        bool touched = false;
    };
    void add(u32 index, const Vec3& color, const Vec3& normal, float coverage, float cover, bool stand_in,
             bool ground);
    bool fills(const Part& part, u32 index) const;
    bool fills_wood(const Part& part, u32 index, bool blocks) const;
    static float wood_keep(const Part& part); // a far wood's share of crowns kept (pack_cut_voxel)
    std::array<Sum, k_brick_voxels> m_sums{};
    std::array<u16, k_brick_voxels> m_list{}; // the touched voxels, so reset clears only them
    float m_voxel_size = 1.0f;
    bool m_water = false; // add_triangle adds water (add_water_triangle)
    bool m_airy = false;   // triangles added let air through (set_airy)
    Turn m_turn = Turn::leaves; // and how they turn (set_turn)
    bool m_canopy = false; // stand-in triangles added are leafy crowns' (set_canopy)
    bool m_leaves = false; // and leaves made as triangles
    bool m_bare = false;   // or bare wood
    float m_brick_leaves = 0.0f; // the brick's leaves made as triangles so far, and their colour's sum
    Vec3 m_brick_leaf_color{};
    Turns m_brick_leaf_turns;
    u32 m_seed = 0;
    u32 m_touched = 0;
};

} // namespace giant::voxel
