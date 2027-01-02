// Blockout: a level drawn fast from simple shapes, played at once, and sent to Blender at true scale.
//
// A block is an entity whose mesh is a shape made from its name ("@block/<shape>/<w>x<h>x<d>[/...]",
// whole millimetres), not a file: a box, a ramp, stairs, a cylinder, a wall with a doorway, a window or
// an arch in it, or a hollow room. The name is the whole block, so the scene's text keeps it, undo puts it
// back and a resize is a new name, never a stretch: its corners stay square and its grid shows metres.
// Every block stands on its own origin: the middle of its footprint, at its bottom. Its width runs along
// its own x (a ramp and stairs rise toward +x; a wall runs along x), its height up y, its depth along z
// (a wall's thickness). Its picture (k_block_grid_image) is laid in metres from its low corner, so a grid
// cell is a metre on every block and every face, however large.
//
// The whole blockout (or the blocks picked) goes to Blender as one .glb in metres with Y up (glTF's own;
// Blender turns it to Z up itself), each block a node of its own with its place and its entity's id, and
// its look a grid; a file beside it (".giant.json") names the point the file is measured from, so the
// pieces modelled there come back to their places (import_blockout_pieces; tools/blender/giant_blockout).
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/gltf.h"
#include "giant/texture/texture.h"
#include "giant/world/scene.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

enum class BlockShape : u8 { box, ramp, stairs, cylinder, doorway, window, arch, room };
inline constexpr usize k_block_shape_count = 8;
const char* to_string(BlockShape shape);
std::optional<BlockShape> block_shape_from_string(std::string_view name);

// Sizes in metres. What a shape does not use is left at its default and not named.
struct Block {
    BlockShape shape = BlockShape::box;
    Vec3 size{1.0f, 1.0f, 1.0f}; // width (x), height (y), depth (z)
    u32 steps = 0;               // stairs: 1 to k_most_steps (0: as many as k_step_height needs)
    u32 sides = 0;               // cylinder: 3 to k_most_sides (0: 16)
    // doorway, window, arch: the opening, in the middle of the wall; a window's stands `sill` off its
    // bottom (a doorway's and an arch's at 0); an arch's top is round (its height to the top of the round).
    float opening_width = 0.0f;  // 0: a default that fits (1 m, or what the wall leaves)
    float opening_height = 0.0f; // 0: a default that fits (2.1 m a door, 1.2 a window)
    float sill = 0.0f;           // window: 0 is a default (0.9 m, or what the wall leaves)
    // room: its walls', floor's and ceiling's thickness (0: 0.2 m), a ceiling, a doorway in its front (-z) wall.
    float wall = 0.0f;
    bool ceiling = false;
    bool door = false;
    bool operator==(const Block&) const = default;
};

inline constexpr std::string_view k_block_prefix = "@block/";
inline constexpr float k_least_block = 0.01f; // metres a side at least
inline constexpr float k_most_block = 10000.0f;
inline constexpr u32 k_most_steps = 256;
inline constexpr u32 k_most_sides = 128;
inline constexpr float k_step_height = 0.18f; // a comfortable stair's rise: stairs with no count take the nearest
inline constexpr float k_player_height = 1.8f; // the figure drawn beside what is drawn, for scale

// The block's name (one name a block: each size rounded to whole millimetres, defaults left out), and the
// block a name stands for. None for a name that is not a block's, or one that is not as block_path writes it.
std::string block_path(const Block& block);
std::optional<Block> block_from_path(std::string_view path);
inline bool is_block_path(std::string_view path) { return path.starts_with(k_block_prefix); }

// The block with its defaults worked out (steps, sides, the opening): what is built and shown.
Block resolved(const Block& block);
// Why the block cannot be built ("" when it can): a size out of range, an opening that does not fit its wall.
std::string block_problem(const Block& block);

// What the player can do at a height over where it stands (Blockd's and Godot CSG Blockout's player gauges): walk
// up it as a step, jump onto it, or only climb it. In metres, from the player's own settings: its height, step
// height, the height its jump reaches (jump speed squared over twice gravity) and the steepest slope it walks.
struct PlayerReach {
    float height = 1.8f;
    float step = 0.4f;
    float jump = 1.27f;
    float slope_degrees = 50.0f;
};
enum class PlayerCan { walk, jump, climb };
PlayerCan reach_of(float rise, const PlayerReach& reach);
// What a block asks of the player standing at its foot, and the words for it: "walk up", "jump up", "climb up";
// stairs by each step; a ramp by its slope; a doorway or an arch by whether it walks through its opening, a
// window by its sill. A room says nothing (text empty).
struct ReachSaid {
    PlayerCan can = PlayerCan::walk;
    std::string text;
};
ReachSaid reach_text(const Block& block, const PlayerReach& reach);

// Its triangles, normals, uvs (metres from its low corner, k_block_grid_image's cells) and tangents, one
// material: as MeshLibrary imports a file. `block` must have no problem.
geometry::ImportResult block_import(const Block& block);

// Its box in its own space (x and z about the origin, y up from 0).
inline Vec3 block_lo(const Block& b) { return {-b.size.x * 0.5f, 0.0f, -b.size.z * 0.5f}; }
inline Vec3 block_hi(const Block& b) { return {b.size.x * 0.5f, b.size.y, b.size.z * 0.5f}; }

// A face of a block's box: +x, -x, +y, -y, +z, -z.
enum class BlockFace : u8 { px, nx, py, ny, pz, nz };
inline constexpr usize k_block_faces = 6;
const char* to_string(BlockFace face);
std::optional<BlockFace> block_face_from_string(std::string_view name);
// Its axis (0 x, 1 y, 2 z) and which way it faces along it (+1, -1).
inline usize face_axis(BlockFace f) { return static_cast<usize>(f) / 2; }
inline float face_sign(BlockFace f) { return static_cast<usize>(f) % 2 == 0 ? 1.0f : -1.0f; }

// A block whose face `face` is pushed out `by` metres (in: less than 0), the face across from it staying where
// it was: its size along that axis and the entity's place both change (its turn, not its scale, is taken into
// account: a block has scale 1). The size is kept to [k_least_block, k_most_block].
struct BlockPlace {
    Block block;
    world::Transform transform;
};
BlockPlace push_face(const Block& block, const world::Transform& at, BlockFace face, float by);

// The look a new block takes: the grid, tinted `colour` (linear), matte.
inline constexpr std::string_view k_block_grid_image = "@image/blockout_grid";
world::Material block_material(const Vec3& colour);
// Named colours for blocks (the tool's and the Details card's swatches): what each stands for in a level.
struct BlockColour {
    const char* name;
    Vec3 colour; // linear
};
inline constexpr std::array<BlockColour, 8> k_block_colours = {{
    {"Grey", {0.55f, 0.55f, 0.55f}},      // anything
    {"Floor", {0.42f, 0.44f, 0.48f}},     // walked on
    {"Wall", {0.70f, 0.68f, 0.62f}},      // stands in the way
    {"Cover", {0.80f, 0.45f, 0.12f}},     // waist high, to hide behind
    {"Climb", {0.20f, 0.55f, 0.25f}},     // climbed or jumped on
    {"Hazard", {0.75f, 0.12f, 0.10f}},    // hurts
    {"Water", {0.12f, 0.35f, 0.75f}},     // wet
    {"Goal", {0.85f, 0.75f, 0.15f}},      // where to go
}};

// The grid picture, made here (TextureLibrary's built-in images): a metre a repeat, a line each quarter.
void block_grid_image(texture::Image& out);

// A PNG of an RGBA image (stored, not squeezed: for the export's own grid, a few hundred kilobytes).
std::vector<u8> encode_png(const texture::Image& image);

// One thing of the export: its mesh in its own space (metres, Y up; any scale already in it), where it
// stands relative to the export's origin, its colour and, for a block, the grid picture's uvs.
struct ExportThing {
    std::string name;
    world::EntityId id = 0;
    std::string block;        // its block's name ("": not a block)
    geometry::TriangleMesh mesh;
    Vec3 position{};          // relative to the origin
    Quat rotation{};
    Vec3 colour{0.8f, 0.8f, 0.8f};
    bool grid = true;         // its uvs are metres (the grid picture fits)
    // A colour a face (a model's): each triangle's colour in `colours` (empty: all `colour`). Written as one
    // primitive a colour, each with its colour's material, so Blender shows each face's colour.
    std::vector<Vec3> colours;
    std::vector<u16> triangle_colours;
    std::string model;        // its model's name ("": not a model)
};
// The .glb of them, and the ".giant.json" written beside it (the origin, in the scene's metres, and each
// thing's id, name and block). `origin` is in the scene's metres (doubles: far from the world's middle).
struct ExportFiles {
    std::vector<u8> glb;
    std::string giant_json;
};
ExportFiles blockout_files(std::span<const ExportThing> things, const DVec3& origin, std::string_view source);

// The block an entity draws (none: not a block), and a new block entity: solid by its triangles, the grid look.
std::optional<Block> entity_block(const world::Entity& e);
world::Entity make_block_entity(const Block& b, const DVec3& at, const Quat& turn, const Vec3& colour, std::string name);

// The point a blockout is measured from: the middle of the things' boxes along x and z, their bottom in y,
// each put on a whole metre (so what is drawn on a metre grid stays on it in Blender).
DVec3 export_origin(std::span<const std::pair<DVec3, DVec3>> boxes);

} // namespace giant::editor
