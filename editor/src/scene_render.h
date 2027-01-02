// Hands the scene to the renderer as plain data (the renderer never sees
// world types).
#pragma once

#include "mesh_library.h"
#include "road_meshes.h"
#include "road_props.h"
#include "road_scars.h"
#include "road_wear.h"
#include "terrain_meshes.h"

#include "giant/core/jobs.h"
#include "giant/render/renderer.h"
#include "giant/sim/forest.h"
#include "giant/sim/scene_physics.h"
#include "giant/world/crush_map.h"
#include "giant/world/dense_mask.h"
#include "giant/world/roads.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <array>
#include <deque>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <vector>

namespace giant::editor {

class FarGround;
class ScatterPlacer;
class TextureLibrary;

// People drawn far off with no entity (crowds plan; people_figures.h): each
// a baked pose's meshes (pose_bakes.h) where the person is, with its look.
// They keep their slots from frame to frame, and the slots go to the
// renderer in chunks of k_figure_chunk, each a cell of its own: one coming,
// going or moving re-sends its chunk alone.
inline constexpr u32 k_figure_chunk = 64;
struct FigureDraw {
    world::Transform at;
    const world::PersonLook* look = nullptr;             // null: an empty slot, nothing drawn
    // Its pose's, a part each (PoseBakes::Pose::meshes). One list is one look's: figures of a look in
    // different poses (standing, the poses of a walk) point at different lists.
    const std::vector<render::MeshId>* meshes = nullptr;
    // What its first part is drawn with when not the look's own material: the look's in the person's
    // tint (world::person_material). Good for the call like the rest, and kept where it is from call
    // to call (a material's textures are looked up by where its maps are). Null: the look's own.
    const world::Material* material = nullptr;
    // (With no look, but meshes and a material: one mesh by itself, the list's first, kept out of the voxel
    // world: an icicle, icicles.h.)
    bool operator==(const FigureDraw&) const = default;
};
struct FigureDraws {
    // (Every slot's pointers good for the call: a chunk is read whole when any of it changed.)
    std::span<const FigureDraw> slots;
    // One for each k_figure_chunk slots: changes (to a number never had) when any of them does. Never 0.
    std::span<const u64> versions;
};

// What the renderer draws of a scene, kept from frame to frame by world
// cell (world::k_cell_size): a frame rebuilds only the cells whose
// entities changed (world::Scene::take_changes), and those of a kit that
// changed; importing a mesh, a new scene or a material falling out of use
// rebuild them all (as does the material table filling up with unused
// entries). Equal materials share one table entry, so every
// placement of a kit, and every entity with the same look, sends its
// material once.
struct SceneFrame {
    // For the renderer: instances by cell (render::CellRange says where
    // each cell's are; a cell keeps its place from frame to frame, with
    // room to grow, and places no cell has are holes: instances with no
    // mesh, sent as cells of their own), the material table, the decals.
    std::vector<render::Instance> instances;
    std::vector<render::CellRange> cells;
    std::vector<render::Material> materials;
    // Skin materials' looks (render::Material::skin_look; at most
    // render::k_max_skin_looks, later skin materials draw as plain until the
    // table is made again), and each look's detail normal map's,
    // displacement map's and transmission map's textures (TextureLibrary
    // refs, k_no_ref for none).
    std::vector<render::SkinLook> skin_looks;
    std::vector<u32> skin_detail;
    std::vector<u32> skin_displacement;
    std::vector<u32> skin_transmission;
    std::vector<u32> skin_masks; // (its masks texture's: SkinLook::detail_mask and spread_mask cooked as one)
    std::vector<u32> skin_key; // each look's key words (k_skin_key_words: MaterialKey bits 19 to 27, 52 to 55, its gloss, its transmission map, its masks)
    // Faces with expression wrinkles (FaceWrinkles): an animated entity whose mesh has them
    // takes a slot (at most render::k_max_skin_wrinkles; later ones show none), its head's
    // skin look names it, and pose_faces fills its grid from the entity's pose each frame.
    struct Face {
        world::EntityId entity = 0; // 0: a free slot
        std::shared_ptr<const FaceWrinkles> wrinkles;
        world::SkinShine shine; // its skin's areas and wet spots alone, cooked into the roughness maps
        // Its skin's colour shade and second normal map, cooked into the sets' colour and normal
        // maps too (they lie over the skin's own: a mouth's shading stays under a crease).
        world::ColourShade shade;
        std::string normal_second;
        float normal_second_strength = 0.0f;
        std::array<u32, 9> maps{}; // TextureLibrary refs: the sets' normal, roughness and colour maps
        std::vector<float> shown;  // each rule's value in the grid
        std::vector<u32> grid;
    };
    std::vector<Face> faces;
    std::vector<render::SkinWrinkles> skin_wrinkles; // the renderer's, one a face (pose_faces)
    // Animated characters whose skin can glow (a growth pulse): those of `glow_wanted` (set by
    // the game; null: none) take a slot when their cell is built (at most render::k_max_skin_glows;
    // one no longer wanted gives its slot up to the next; past them: no glow), their skin looks
    // name it (their own: the rest share theirs), and the game fills skin_glows, one a slot
    // (strength 0: none), each frame before the renderer takes it. Whoever changes glow_wanted
    // redraws the entities it adds or drops (GrowthPulses::take_redraw).
    const std::set<world::EntityId>* glow_wanted = nullptr;
    std::vector<world::EntityId> glow_entities;
    std::vector<render::SkinGlow> skin_glows;
    // Eye materials' looks (render::Material::eye_look), shared and capped
    // the same way.
    std::vector<render::EyeLook> eye_looks;
    std::vector<u32> eye_key; // each look's key words (MaterialKey bits 29 to 40, then the eye's more words: scene_render.cpp's k_eye_key_words)
    // Hair card materials' looks (render::Material::hair_card_look), shared
    // and capped the same way.
    std::vector<render::HairCardLook> hair_card_looks;
    std::vector<std::array<u32, 4>> hair_card_maps; // each look's flow, root and ID maps and shine mask (TextureLibrary refs)
    // Each look's key words: MaterialKey bits 42 to 51, then the k_hair_key_more_words from 56.
    static constexpr usize k_hair_key_more_words = 36;
    std::vector<u32> hair_card_key;
    std::vector<render::Decal> decals;
    std::vector<render::LocalLight> lights; // the lamps entities and kit pieces carry (world::Lamp)
    std::vector<render::Reflector> reflectors; // the mirrors entities carry (world::Mirror)
    u32 cells_rebuilt = 0; // by the last scene_frame
    // What scene_frame took from the scene (it takes them all), kept for the
    // other followers of its changes (the physics), who take it in turn
    // with take_for_followers. Past a million ids it says "all" instead.
    world::SceneChanges for_followers;
    world::SceneChanges take_for_followers() {
        world::SceneChanges out = std::move(for_followers);
        for_followers = {};
        return out;
    }
    // The same changes kept again for the animation (AnimationState), taken
    // apart from the physics' (which may take its own early).
    world::SceneChanges for_animation;
    world::SceneChanges take_for_animation() {
        world::SceneChanges out = std::move(for_animation);
        for_animation = {};
        return out;
    }
    // Cells rebuilt whole a frame for fallen trees coming or going (the rest
    // wait for the next frames; moving ones are made again in place).
    u32 fallen_rebuilds_per_frame = 8; // (those that waited the longest first)
    u32 fallen_turns = 0;              // cells with Cell::fallen_turn
    // Changed cells rebuilt a frame: once this many instances are rebuilt, the rest wait for the
    // next frames (a hundred towers placed at once come in over a few frames, not in one long
    // one), a cell waiting more than k_cell_most_waits frames rebuilt whatever comes. Starting
    // over (a scene loaded or made anew) builds everything at once, and a cell left empty goes at
    // once. Meanwhile a waiting cell draws what it had (something moved out of it into a cell
    // rebuilt already shows in both for those frames). cells_waiting: this frame's (cutscene
    // export and a camera jump wait for them).
    usize rebuild_instances_per_frame = 32768;
    static constexpr u32 k_cell_most_waits = 30;
    u32 cells_waiting = 0;
    usize scatter_room = 0; // instances reserved once for scatter to grow into (0: not yet)
    // Where entities are drawn instead of where the scene has them (the
    // physics' poses), during a scene_frame call.
    const std::unordered_map<world::EntityId, world::Transform>* poses = nullptr;
    // Breakable kits' loose pieces, drawn where they are (likewise).
    const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>* piece_poses = nullptr;
    // Posed entities whose bodies are moving (sim::ScenePhysics::moving),
    // kept out of the voxel world (likewise).
    const std::unordered_set<world::EntityId>* moving = nullptr;
    // Fallen scatter trees, drawn where they lie (likewise).
    const sim::FallenTrees* fallen = nullptr;
    // Scatter trees with an axe's notch in them, drawn so (likewise). Those chopped down are
    // drawn from `fallen` (FallenTree::cut): their stump where they stood, the rest where it lies.
    const sim::ChoppedTrees* chopped = nullptr;
    // Animated skinned entities' own posed meshes, drawn instead of their
    // files' (likewise).
    const std::unordered_map<world::EntityId, render::MeshId>* skinned = nullptr;
    // Those of them drawn in parts (MeshLibrary::Mesh::parts): `skinned` has
    // the first part's posed mesh, this the rest's in order (likewise).
    const std::unordered_map<world::EntityId, std::vector<render::MeshId>>* skinned_parts = nullptr;
    // Cloth entities' meshes (likewise).
    const std::unordered_map<world::EntityId, render::MeshId>* cloth = nullptr;
    // Rope entities' meshes: set by the caller before scene_frame, for that call (it clears it).
    const std::unordered_map<world::EntityId, render::MeshId>* ropes = nullptr;
    // Where swinging entities are drawn when the physics does not pose them (likewise).
    const std::unordered_map<world::EntityId, world::Transform>* swings = nullptr;
    const std::unordered_map<world::EntityId, world::Transform>* walkers = nullptr;
    const std::unordered_map<world::EntityId, world::Transform>* ragdolls = nullptr;
    const std::unordered_map<world::EntityId, world::Transform>* grown = nullptr; // (GrowthState: first of all)
    const std::unordered_set<world::EntityId>* growing = nullptr; // (those of them whose size is changing)
    // Where the cutscene playing moves entities (CutsceneState::poses): drawn there before anything
    // else but `grown` (which puts its size on top of these). Set by the owner, kept between
    // scene_frame calls (null: none).
    const std::unordered_map<world::EntityId, world::Transform>* cutscene = nullptr;

    // What an entity drew in its cell (instances from `first`, decals from
    // `decal_first`, within the cell's), so moving it can be done in place.
    struct Slot {
        world::EntityId id = 0;
        u32 first = 0;
        u32 count = 0;
        u32 decal_first = 0;
        u32 decals = 0;
        u32 light_first = 0; // its lamps (the entity's, or its kit pieces' in order)
        u32 lights = 0;
        bool mirrors = false; // it has a reflector in the cell (`reflectors`)
        bool glass = false;   // a kit that lies broken and has glass: standing again, its panes get their reflectors
    };

    // Material image files are cooked by `textures` (set by the owner; null:
    // materials draw their plain values), each material's textures kept
    // beside it (TextureLibrary refs: base colour, normal, roughness-metal,
    // occlusion) and their renderer ids filled in as they become ready.
    TextureLibrary* textures = nullptr;
    // The ground recipe's road meshes (road_meshes.h; set by the owner, null: none), drawn with
    // their tiles' ground.
    RoadMeshes* roads = nullptr;
    // What stomps left on roads and trails (road_scars.h; null: none), drawn with their cells' ground.
    RoadScars* road_scars = nullptr;
    std::vector<const RoadScar*> scar_scratch;
    // Wear along roads and trails near the camera (road_wear.h; null: none), with their cells' ground.
    RoadWear* road_wear = nullptr;
    // Roadside props (road_props.h; null: none): the kits its rules stand along trails and roads,
    // and the wires between them (`wire_meshes`; null: none drawn), drawn with their cells.
    RoadProps* road_props = nullptr;
    RoadWireMeshes* wire_meshes = nullptr;
    // Wires whose pole is down, still drawn as strung till their rope's mesh is loaded: in which cell each is.
    std::unordered_map<world::EntityId, world::CellCoord> wires_waiting;
    std::vector<const RoadProp*> prop_scratch;
    std::vector<const RoadPropWire*> wire_scratch;
    std::vector<TextureLibrary::MaterialRefs> material_textures; // per material
    // Each material's own two_sided and alpha_cutoff (materials[i] has them
    // only while the material is used: each kind is a raster pass).
    struct MaterialKind {
        bool two_sided = false;
        float alpha_cutoff = 0.0f;
        bool casts_shadow = true;
        u32 skin_look = render::k_no_skin_look; // (materials[i] has it only while used)
        u32 eye_look = render::k_no_eye_look;   // (the same)
        u32 hair_card_look = render::k_no_hair_card_look; // (the same)
        bool glass = false;                               // (the same: one unused would keep glass's pass on)
        // A road's RoadLook::dry_roughness (k_not_a_road: no road's): what materials[i].road_dry_shift is
        // found from, with its roughness texture's mean, each time the textures change.
        float road_dry = k_not_a_road;
        RoadImageLook road_image; // (and what its road_image is found from, with its colour texture's slices)
        Vec3 base_color{};        // (its own, for a slab of a road wearing a picture: set_textures)
    };
    static constexpr float k_not_a_road = -2.0f;
    std::vector<MaterialKind> material_kind;
    u64 textures_version = ~u64{0};
    // Each material's maps' refs, by address, within one scene_frame call.
    std::unordered_map<const world::MaterialMaps*, TextureLibrary::MaterialRefs> maps_seen;
    // Each skin's detail, displacement and transmission maps' refs, by address, the same way.
    std::unordered_map<const world::SkinLook*, std::array<u32, 4>> skin_seen;
    // Each hair card look's maps' refs (flow, root, ID), by address, the same way.
    std::unordered_map<const world::HairCardLook*, std::array<u32, 4>> hair_seen;
    // A skin material found the looks full (the table is made again when
    // an unused material holds one, freeing it).
    bool skin_refused = false;
    bool eye_refused = false; // (the same, for eyes)
    bool hair_cards_refused = false; // (and for hair cards)

    // Lamps lit only at night (world::Lamp::at_night): marked k_night_lamp in `lights`, and the
    // materials of what carries them, with the glow they were given (lit_at_night).
    static constexpr u32 k_night_lamp = 1;
    // With them what glows only at night or changes by itself (world::Material::glow_motion).
    struct MovingGlow {
        u32 material = 0;
        Vec3 emissive{};
        bool at_night = false;
        world::GlowMotion motion = world::GlowMotion::steady;
        float dip = 1.0f;
        float speed = 1.0f;
        u32 phase = 0; // (flickers: one of eight, so neighbours are out of step)
    };
    std::vector<MovingGlow> moving_glows;
    std::vector<render::LocalLight> lit_lights; // (lit_at_night's, when there are any such lamps)
    std::optional<float> abandoned;  // Grime::abandoned of the kit placement whose pieces are emitted
    bool carries_night_lamp = false; // (while what carries one is emitted)
    u32 glow_phase = 0;              // (while a thing is emitted: which of the flickers is its own)
    bool evergreen_mesh = false;     // (while what is drawn from a file named after an evergreen is emitted)

    struct MaterialKey {
        // The values, the texture refs, 1 for the ground's terrain material,
        // then two-sided, translucency, alpha cutoff and canopy; then skin:
        // 1 when it is, its seven values and its detail map's ref; then an
        // eye: 1 when it is, and its twelve values; then hair cards: 1
        // when it is, and their ten values; then skin's detail strength;
        // then skin relief's displacement map's ref, its depth and levels;
        // then hair cards' Character Creator numbers and their maps' refs;
        // then skin's gloss (k_skin_gloss_word); then an eye's shade colour and
        // white's and iris's brightness, the shade's reach and the upper lid's shade
        // and the limbal ring's reach, a painted iris's soft edge and the tear line (k_eye_more_word);
        // then skin's transmission map's ref (k_skin_through_word); then its grime's
        // (world::Grime, k_grime_word on); then its glow and light-through maps' refs, whether it
        // has a through_color, and that colour (k_glow_word on); then a road's section (k_road_word on).
        u32 bits[108 + k_hair_key_more_words];
        bool operator==(const MaterialKey&) const = default;
    };
    struct MaterialHash {
        usize operator()(const MaterialKey& k) const;
    };
    std::unordered_map<MaterialKey, u32, MaterialHash> lookup; // material -> index
    std::vector<u32> users; // instances using each material
    // Materials nothing uses stay in the table (they come back when used
    // again) until more than this many, and more than the used ones.
    usize compact_unused_over = 256;
    // Dense scatter layers' items as the GPU's foliage kinds (FrameInput::foliage), made
    // each frame; each kind holds one user of its material (foliage_held, last frame's).
    std::vector<render::FoliageKind> foliage;
    bool foliage_coming = false; // a visible dense layer has items (their meshes may be loading still)
    std::vector<u32> foliage_held;
    // The masked layers' bits (FoliageMaskSync::bits: each layer keeps its own while its tiles
    // are made); none: given in order each frame (world::dense_mask(layers, water)'s).
    const world::DenseMaskBits* mask_bits = nullptr;
    std::vector<u32> scratch;
    std::vector<u32> piece_counts; // scratch: instances each piece of a moved kit draws
    std::vector<u8> piece_drawn;   // scratch: whether each piece of a moved kit is drawn (world::piece_drawn)

    struct Cell {
        std::vector<world::EntityId> ids; // the entities in it
        std::vector<render::Instance> instances;
        std::vector<render::Decal> decals;
        std::vector<render::LocalLight> lights;
        std::vector<render::Reflector> reflectors;
        u64 version = 0; // new each rebuild, unique in the process (0: never built)
        bool dirty = true;
        // Only its ground changed (a terrain tile's or far ground's mesh, the
        // ground's look): its first ground_count instances are made again
        // in place, the rest kept, and the renderer told only they changed.
        bool ground_dirty = false;
        u32 ground_count = 0;
        u32 ground_decals = 0; // its first decals: the ground's (stomps' scars on its roads), made again with it
        // Only its fallen trees moved (the same ones): the instances drawing
        // them, from fallen_first (after every other), are made again in place.
        bool fallen_dirty = false;
        u32 fallen_waits = 0;     // frames it waited for its turn among fallen_rebuilds_per_frame
        bool fallen_turn = false; // has it the next frame: waited the longest
        u32 fallen_first = 0;
        u32 fallen_decals = 0;          // its decals before the fallen trees'
        u32 fallen_end = 0;             // past its last fallen tree's instance: broken roadside props come after
        u32 fallen_decals_end = 0;
        // The points drawn there, in order: the fallen, then the notched (k_notched_point set).
        std::vector<u32> fallen_points;
        // Its entities by id, as last built, and those only moved since
        // (posed or swung: moved again in place, if they can be).
        std::vector<Slot> slots;
        std::vector<world::EntityId> moved;
        u64 prev_version = 0; // what an in-place change was made from (0: a full rebuild)
        u32 changed_first = 0; // and the instances it changed
        u32 changed_count = 0;
        bool ground = false; // it draws a terrain tile (so it stays without entities)
        bool scattered = false; // it draws scatter placements (so it stays too)
        bool propped = false; // it draws roadside props (road_props.h)
        // Its place in `instances`: capacity instances from first, the
        // ones past its own holes. placed: it has one (maybe of none).
        u32 first = 0;
        u32 capacity = 0;
        bool placed = false;
        u32 waits = 0; // frames it has waited to be rebuilt (rebuild_instances_per_frame)
    };
    std::unordered_map<world::CellCoord, Cell, world::CellCoordHash> grid;
    // The figures (FigureDraws): a cell for each chunk of their slots, in
    // no place of the world, each as many instances a slot as the most
    // parts any figure in it has (holes where one draws fewer, or nothing).
    // A chunk nobody is drawn in has no instances.
    std::vector<Cell> figure_cells;
    std::vector<u64> figure_versions; // each chunk's, as last built
    std::vector<u32> figure_rebuilt;  // scratch: the chunks built this call
    // Scratch: what a look's figure draws in a pose (its instances as emit
    // makes them, in figure_made), made once a call for each pose met (by
    // its list of meshes: FigureDraw::meshes).
    struct FigureLook {
        u32 first = 0;
        u32 count = 0;
        bool textured = false; // its file has uvs
    };
    std::unordered_map<const std::vector<render::MeshId>*, FigureLook> figure_looks;
    // The table's material for each tinted one met this call (FigureDraw::material): looked up once.
    std::unordered_map<const world::Material*, u32> figure_tints;
    Cell figure_made;
    std::vector<render::MeshId> figure_rest; // scratch: a figure's meshes after its first
    std::vector<u32> figure_materials_before, figure_materials; // scratch: the materials a chunk drew with, and draws with
    std::unordered_map<world::EntityId, world::CellCoord> where; // entity -> its cell
    // Roadside props broken (guests of the scene, drawn as entities; `where` has them too).
    struct BrokenProp {
        world::CellCoord cell{};
        bool down = false;                   // its top is off, its wires with it
        std::vector<world::CellCoord> wired; // then: the cells its wires are drawn with
    };
    std::unordered_map<world::EntityId, BrokenProp> props_broken;
    std::vector<world::CellCoord> order;                          // cells by z, then x (decals go so)
    // Holes in `instances` no cell has (first -> size), joined, to find
    // room in; and the same holes as sent to the renderer, as cells of
    // their own: one piece per place a cell left (first -> size, version),
    // kept until a cell takes it. Past holes_allowed (and half the list)
    // holes in all, or with the list past render::k_max_instances, it is
    // laid out again end to end.
    struct Free {
        u32 count = 0;
        u64 version = 0;
    };
    std::map<u32, Free> free;
    std::map<u32, Free> pieces;
    usize holes_allowed = 4096;
    std::vector<world::CellCoord> rebuilt; // scratch
    std::vector<world::Kit> kits;                                 // as last built
    u64 scene_identity = 0;
    u64 meshes_version = ~u64{0};
    world::TerrainMaterial terrain_material; // as last built
    bool ground_layered = false;             // as last built: shaded in the terrain pass
    // The ground's layers (render::FrameInput::terrain_layers), made again
    // each scene_frame call, with their TextureLibrary refs (base colour,
    // normal, roughness-metal, none).
    std::vector<render::TerrainLayer> terrain_layers;
    std::optional<render::TerrainLayer> plain_ground; // (render::FrameInput::plain_ground)
    std::vector<std::array<u32, 4>> terrain_layer_textures;
};

// The scene's visible entities, with kits expanded into their pieces, and
// the terrain's tiles whose meshes `terrain` has built (each first in its
// cell, render::Instance::always_mesh). Mesh entities and pieces whose file
// is not imported are left out, as are kit entities whose kit is missing.
// Takes the scene's changes (and `terrain`'s changed cells: call
// TerrainMeshes::update first). Within a cell, instances and decals go in
// id (creation) order; decals of cells go by z, then x. With `far` (updated
// first, and taking `terrain`'s changed cells itself), a tile draws only
// where the far ground says, and its chunks are drawn from their corner cells.
// With `scatter` (updated first), each cell's scatter placements draw after
// its entities, as their items (kits expanded); a cell is rebuilt when its
// placements change (ScatterPlacer::take_changed) or a kit changes.
// With `poses`, an entity in it is drawn there (position and rotation; it
// stays in the cell the scene puts it in), and the cells of the entities in
// `redraw` (whose pose changed or went) are rebuilt. With `piece_poses`, a
// kit's loose pieces are drawn where they are (world transforms), the rest
// of it where it stands. With `fallen`, a cell's fallen scatter trees (of
// the placement it draws: the same serial) are drawn where they lie, and
// the cells in `redraw_cells` are rebuilt. With `skinned`, a mesh entity in
// it draws that mesh (its animated copy) instead of its file's; entities
// that came or went from it are in `redraw`. With `cloth`, a cloth entity
// in it draws that mesh (ClothState); one not in it draws nothing. The
// entities in `moved` are drawn elsewhere now (a pose moved or went) and
// nothing else about them changed: they are moved in place where they can
// be (the renderer told only of those instances), else their cells are
// rebuilt. With `swings`, a swinging entity the physics does not pose is
// drawn there (SwingState); swinging entities' instances are marked
// render::Instance::moves (kept out of the voxel world). With `walkers`,
// a walking entity (WalkerState) is drawn there, marked moving too. With
// `moving`, posed entities whose bodies moved lately are marked moving, as
// are loose kit pieces moving (sim::PiecePose::moving); still again, they
// are drawn into the voxel world. With `ragdolls`, a character gone limp
// (RagdollState) is drawn there (before a walker's or a swing's pose),
// marked moving for as long as it is one. With `figures`, those are drawn
// too (render::Instance::moves: they come, go and are put elsewhere), in cells of their
// own; without, none are.
// Each face's wrinkles for this frame. `pose_of` says how an entity's face is now: its
// morph weights and how much of its creases to show (face_wrinkle_scale of its size on
// screen), or no weights when it is no longer drawn posed with the mesh those wrinkles are
// of (its cell was made again without the face, so its slot is given up, as is that of an
// entity that left `scene`). Once a frame, after the animation's step and the scene
// frame, before the renderer takes it: SceneFrame::skin_wrinkles is what it reads.
struct FacePose {
    const std::vector<float>* weights = nullptr;
    float scale = 1.0f;
};
// How much of a face's creases show by its animated entity's size on screen (its pose
// sphere's radius in pixels): none under 100 (they are under a pixel, and a crowd's faces
// are not worked out), all from 140, eased between so nothing pops.
inline float face_wrinkle_scale(float pixels) {
    const float t = (pixels - 100.0f) / 40.0f;
    return t > 0.0f ? (t < 1.0f ? t * t * (3.0f - 2.0f * t) : 1.0f) : 0.0f; // (NaN: 0)
}
void pose_faces(SceneFrame& out, const world::Scene& scene,
                const std::function<FacePose(world::EntityId, const FaceWrinkles&)>& pose_of);

// A scattered item's seed for its tone (render::Instance::seed) from where it stood: by its place
// across alone, so the ground changing under it (a stomp, the terrain brush) keeps its tone.
u32 scattered_copy_seed(const DVec3& standing);

void scene_frame(world::Scene& scene, const render::Renderer& renderer, const MeshLibrary& meshes,
                 SceneFrame& out, TerrainMeshes* terrain = nullptr, FarGround* far = nullptr,
                 ScatterPlacer* scatter = nullptr,
                 const std::unordered_map<world::EntityId, world::Transform>* poses = nullptr,
                 std::span<const world::EntityId> redraw = {},
                 const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>* piece_poses = nullptr,
                 const sim::FallenTrees* fallen = nullptr, std::span<const world::CellCoord> redraw_cells = {},
                 const std::unordered_map<world::EntityId, render::MeshId>* skinned = nullptr,
                 const std::unordered_map<world::EntityId, render::MeshId>* cloth = nullptr,
                 std::span<const world::EntityId> moved = {},
                 const std::unordered_map<world::EntityId, world::Transform>* swings = nullptr,
                 const std::unordered_map<world::EntityId, world::Transform>* walkers = nullptr,
                 const std::unordered_set<world::EntityId>* moving = nullptr,
                 const std::unordered_map<world::EntityId, world::Transform>* ragdolls = nullptr,
                 const std::unordered_map<world::EntityId, std::vector<render::MeshId>>* skinned_parts = nullptr,
                 const FigureDraws* figures = nullptr,
                 const std::unordered_map<world::EntityId, world::Transform>* grown = nullptr,
                 const std::unordered_set<world::EntityId>* growing = nullptr,
                 const sim::ChoppedTrees* chopped = nullptr);

// A kit piece placed by a kit entity: the piece's transform inside the
// entity's (exact for uniform scales; a non-uniform entity scale stretches
// rotated pieces along the piece's own axes).
world::Transform place(const world::Transform& parent, const world::Transform& child);

render::Lighting scene_lighting(const world::Lighting& lighting, std::optional<float> daylight = std::nullopt);

// How dark it is out, in degrees the sun lies under where lamps come on (negative: day). They come on
// with the sun a little over the horizon, sooner under a sky full of cloud (0 to 1).
float darkness_out(float sun_elevation_degrees, float cloud_cover);
// The frame's lights with the lamps lit only at night (world::Lamp::at_night) by that: left out by
// day, coming up together at dusk, and the glow of what carries them with them. Called
// once a frame, after scene_frame; good until the next call of either.
std::span<const render::LocalLight> lit_at_night(SceneFrame& frame, float darkness, double seconds = 0.0);

// Keeps the renderer's painted terrain tiles (Renderer::set_terrain_paint)
// the terrain's, with the ground recipe's trails and roads painted over
// them (world/roads.h: drawn, never stored in the terrain). Once a frame:
// tiles no trail or road reaches are handed over at once when their paint
// changes (all of them for a new terrain or another spacing); those one
// reaches wait for a worker, which paints them a batch at a time (one batch
// in flight; a frame never waits, rule 9, and a tile shows its old paint
// until its new one is in). A tile waits again when its own paint changes,
// when it comes or goes (streamed, made, removed), or when what covers it
// changes (world::path_tiles' keys: a path moved in one place repaints the
// tiles near there alone).
class TerrainPaintSync {
public:
    TerrainPaintSync() = default;
    ~TerrainPaintSync();
    TerrainPaintSync(const TerrainPaintSync&) = delete;
    TerrainPaintSync& operator=(const TerrainPaintSync&) = delete;

    void update(world::Terrain& terrain, const world::GroundRecipe& recipe, render::Renderer& renderer);
    // Updates until no tile waits (tests and tools; never in a frame). sent() counts all it sent.
    void finish(world::Terrain& terrain, const world::GroundRecipe& recipe, render::Renderer& renderer);
    usize sent() const { return m_sent; }                 // tiles handed over by the last update
    usize to_send() const { return m_to_send.size(); }    // changed tiles not handed over yet (k_send_bytes a frame)
    // The terrain's own paint is handed over within this many bytes an update (at least a tile;
    // tiles taken away count a sixteenth of one): ground painted, put back or removed by the
    // thousand tiles at once reaches the renderer over the next frames, in the order it
    // changed.
    static constexpr usize k_send_bytes = usize{4} << 20;
    static constexpr usize k_loading_send_bytes = usize{64} << 20; // behind a loading screen
    usize send_bytes = k_send_bytes;
    usize path_tiles() const { return m_tiles.size(); }   // tiles some painted trail or road reaches
    usize waiting() const { return m_waiting.size(); }    // of those, not painted as they are yet
    static constexpr usize k_batch = 16;                  // tiles a worker's batch

    // A tile's paint as handed over: `own` (the terrain's; null: none) with each path's layer raised
    // to its cover and the painted layers above it lowered under it, so a trail shows over the hand
    // painting (`runs`: those over the tile; none: `own` alone). Empty when neither paints it.
    static world::Terrain::Paint tile_paint(const world::Terrain::Paint* own, u32 samples, double x0, double z0,
                                            double spacing, std::span<const world::SurfacedPath> paths,
                                            std::span<const world::PathRun> runs);

private:
    struct Job {
        std::shared_ptr<const std::vector<world::SurfacedPath>> paths;
        u32 samples = 0;
        double tile_size = 0.0, spacing = 0.0;
        std::vector<world::CellCoord> tiles;
        std::vector<u64> counts;
        std::vector<std::vector<world::PathRun>> runs;
        std::vector<world::Terrain::Paint> paint; // the terrain's in, the drawn out
        std::vector<u8> own;                      // whether the terrain had paint there
    };
    void mark(world::CellCoord c) { m_waiting[c] = ++m_count; }
    void queue(world::CellCoord c) {
        if (m_to_send_set.insert(c).second) m_to_send.push_back(c);
    }
    void take_made(render::Renderer& renderer);
    void start(const world::Terrain& terrain);

    u64 m_identity = 0;
    u64 m_edits = ~u64{0};
    double m_tile_size = 0.0;
    u32 m_samples = 0;
    usize m_sent = 0;
    std::shared_ptr<const std::vector<world::SurfacedPath>> m_paths = std::make_shared<const std::vector<world::SurfacedPath>>();
    world::PathTiles m_tiles;
    std::unordered_map<world::CellCoord, bool, world::CellCoordHash> m_present; // path tiles: had ground when looked at
    std::unordered_map<world::CellCoord, u64, world::CellCoordHash> m_waiting;  // the count each was marked at
    std::deque<world::CellCoord> m_to_send; // tiles with no path whose paint changed, oldest first
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_to_send_set;
    u64 m_count = 0;
    std::shared_ptr<Job> m_job; // in flight
    WaitGroup m_done;
    JobSystem m_jobs{1}; // last: destroyed (finishing its job) first
};

// Keeps the renderer's GPU foliage ground (Renderer::set_foliage_heights,
// set_foliage_crush) the terrain's and the stomps': once a frame, the tiles
// within `reach` metres (and a tile more) of `around` whose heights are new
// or changed, the crushed tiles among them (`crushed`: CrushMap tiles
// changed since last frame, PhysicsState::take_crushed), and those tiles
// left two tiles behind taken away. Reach 0: all taken away. Crush only
// with the terrain on world cells (its tiles k_cell_size square), and only
// where foliage grows to be crushed (`foliage`; the sea's bed and grime
// near the ground read the heights alone, and a crush tile is 256 KB).
class FoliageGroundSync {
public:
    void update(const world::Terrain& terrain, const world::CrushMap& crush, std::span<const world::CellCoord> crushed,
                const DVec3& around, double reach, render::Renderer& renderer, bool foliage = true);
    usize tiles() const { return m_heights.size(); } // tiles whose heights it gave
    usize sent() const { return m_sent; }             // heights and crush tiles handed over by the last update

private:
    void drop(render::Renderer& renderer);

    u64 m_identity = 0;
    double m_tile_size = 0.0;
    u32 m_samples = 0;
    std::unordered_map<world::CellCoord, u64, world::CellCoordHash> m_heights; // given: their version
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_crush;         // given
    bool m_crushes = false; // the crush was sent, last update
    usize m_sent = 0;
};

// Broken glass's cut faces (a cut piece's part named "Inside ...", MeshLibrary's cut) show the pale green,
// ground edge a pane has seen end on: clear as its faces, a shard lying on the ground could hardly be
// seen. False, `edge` untouched: not glass, or not a cut face. (A box's shards are of one look all
// round, with no such part: theirs waits for the cut to give them one.)
bool glass_cut_edge(const world::Material& look, std::string_view part, world::Material& edge);

} // namespace giant::editor
