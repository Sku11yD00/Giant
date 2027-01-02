// The editable world: entities with a transform, a shape and a material,
// plus the scene's lighting. Plain data; the renderer gets a copy of what
// it needs each frame (it never includes this module).
//
// Scenes save as JSON text (format "giant-scene"), so people, git diffs and
// the AI can read them. Units: metres, degrees in the editor, +Y up,
// right-handed; colours are linear.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/cutscene.h"
#include "giant/world/damage.h"
#include "giant/world/effects.h"
#include "giant/world/material_maps.h"
#include "giant/world/look_zone.h"
#include "giant/world/building.h"
#include "giant/world/building_set.h"
#include "giant/world/model.h"
#include "giant/world/soundscape.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/terrain.h"
#include "giant/world/weather_zone.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <span>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace giant::world {

// Stable for the life of the scene and saved with it. 0 is "none". No id
// is over k_max_any_entity_id, so ids survive JSON readers that use
// doubles. The scene's own entities (those it hands ids to, those files
// hold) have ids up to k_max_entity_id; the ids from k_person_entity_base
// on are those of the entities standing for people (Entity::person), each
// its person's own (person_entity_id).
using EntityId = u64;
using PersonId = u32; // a person's id (Person, below); 0: none
constexpr EntityId k_max_any_entity_id = (u64{1} << 53) - 1;
constexpr EntityId k_person_entity_base = u64{1} << 52;
constexpr EntityId k_max_entity_id = k_person_entity_base - 1;
// Those a game makes while it is played (Scene::keep_entities) have ids from here: never one the level has or
// will have, in cells that are not in as well, so a saved game's things are never taken for the level's own.
constexpr EntityId k_made_entity_base = EntityId{1} << 51;
constexpr EntityId person_entity_id(PersonId person) { return k_person_entity_base + person; }
// The ids from here on are guests' (Scene::put_guest): past every person's.
constexpr EntityId k_guest_entity_base = k_person_entity_base + (u64{1} << 51);
constexpr bool is_guest(EntityId id) { return id >= k_guest_entity_base && id <= k_max_any_entity_id; }

// Built-in shapes are about one metre: a 1 m cube, a 1 m wide sphere, a 1 m
// square plane facing +Y. `mesh` draws the imported file in Entity::mesh.
// `kit` places every piece of the kit named in Entity::kit. `decal` stamps
// its material onto the surfaces inside its box (1 m, scaled), from above.
// `cloth` hangs a sheet of cloth (Entity::cloth) from its origin, which the
// wind blows about (giant/sim/cloth.h); entities only, not kit pieces or
// scatter items. `rope` hangs a rope or a chain (Entity::rope) from its
// origin (giant/sim/rope.h); entities only, as cloth.
enum class Shape { cube, sphere, plane, mesh, kit, decal, cloth, rope };

// Cloth and ropes: hung things with a mesh of their own, their scale unused, that are no bodies (ropes are kept out of fixed cubes and balls: giant/sim/rope.h).
constexpr bool hangs(Shape shape) { return shape == Shape::cloth || shape == Shape::rope; }

// Longest Entity::mesh path: k_max_mesh_path_bytes (material_maps.h).
// Longest entity, kit or piece name, in bytes of UTF-8.
constexpr usize k_max_name_bytes = 128;
constexpr usize k_max_kit_pieces = 4096;

const char* to_string(Shape shape);
std::optional<Shape> shape_from_string(std::string_view name);

// What a decal stamps (render::DecalShape, by name in scenes).
// image: the material's maps over the stamp (base colour with its alpha or opacity map as the
// cut-out, normal, roughness), sunk by `height_map` where `depth` is set.
enum class DecalShape { disc, rectangle, ring, splat, cracks, image };
const char* to_string(DecalShape shape);
std::optional<DecalShape> decal_shape_from_string(std::string_view name);

inline constexpr float k_max_decal_depth = 100.0f; // metres
inline constexpr float k_max_decal_reach = 100000.0f; // metres

struct DecalSettings {
    DecalShape shape = DecalShape::disc;
    float opacity = 1.0f;  // 0 to 1
    float softness = 0.1f; // edge fade, 0 (crisp) to 1, a fraction of the stamp
    u32 seed = 0;          // varies splat and cracks
    // A hole this many metres deep seen in a disc, rectangle or splat stamp (a pothole, a
    // crater; 0: flat): shown by parallax, the surface itself unchanged. 0 to k_max_decal_depth.
    float depth = 0.0f;
    // An image's height image (its red; "" none): with `depth`, the stamp sinks by it, `depth`
    // metres where it is black, level where it is `height_surface` (0.01 to 1) or brighter.
    std::string height_map;
    float height_surface = 0.5f;
    // Metres from the camera it is drawn to, fading out over the last quarter (0: any distance).
    float reach = 0.0f;
    bool operator==(const DecalSettings&) const = default;
};

// A hanging sheet of cloth (Shape::cloth): a flag, a banner, a curtain, a
// sail, washing on a line. It hangs in its entity's x-y plane from the
// entity's origin, `width` across (x) and `height` down (-y), its scale
// unused; what holds it is `pin`: its top edge (a banner, a curtain), its
// two top corners (washing on a line, an awning) or its left edge (a flag
// on a pole). Lighter cloth blows about more; stiffer cloth folds less.
enum class ClothPin { top, corners, left };
const char* to_string(ClothPin pin);
std::optional<ClothPin> cloth_pin_from_string(std::string_view name);

struct ClothSettings {
    float width = 1.0f;     // metres, 0.05 to 20
    float height = 1.5f;    // metres, 0.05 to 20
    ClothPin pin = ClothPin::top;
    float weight = 0.3f;    // kilograms per square metre, 0.02 (silk) to 5 (heavy canvas)
    float stiffness = 0.5f; // 0 (hangs in soft folds) to 1 (stiff)
    bool operator==(const ClothSettings&) const = default;
};

// A rope or a chain (Shape::rope): a washing line, a rope bridge's hand
// line, a chain across a gate, a bell pull, a hanging chain. One end is
// held at its entity's origin; the other `end` metres from it in the
// entity's own space (turned with it, its scale unused), held there too
// or, with `hold_end` false, hanging free (the rope then hangs from the
// origin, as long as `end` is far times `slack`). It is `slack` times as
// long as the two ends are apart (1: taut; more: it sags), `thickness`
// metres across (a chain's links that wide), and drawn as a twisted rope
// or as chain links (`look`). Heavier ones are blown about less. It
// sags, swings in the wind, is thrown by blasts and lies on the ground
// under it and on the fixed cubes and balls it meets.
//
// An end may be tied to another entity (RopeTie): it goes where that goes
// (a crate that falls, a lamp that swings, someone walking), and what
// falls is held back by the rope (it hangs, swings, is towed).
enum class RopeLook { rope, chain, cable }; // (a cable: smooth, a power line or a wire)
const char* to_string(RopeLook look);
std::optional<RopeLook> rope_look_from_string(std::string_view name);

constexpr float k_max_rope_span = 100.0f; // metres between its ends

// What an end of a rope is tied to, and where on it. A thing in the rope's
// own prefab instance is named by its part (so every instance's rope is
// tied to that instance's own), any other by its id: one of the two, or
// neither (not tied: the end is where the rope has it). One that is not
// there is as if not tied.
struct RopeTie {
    EntityId to = 0;
    u64 part = 0;
    Vec3 at{}; // in its own space, scaled and turned with it: [0, 0.5, 0] is a cube's top
    bool tied() const { return to != 0 || part != 0; }
    bool operator==(const RopeTie&) const = default;
};
constexpr float k_max_rope_tie_at = 1000.0f; // any of `at`

struct RopeSettings {
    Vec3 end{2.0f, 0.0f, 0.0f}; // metres, in the entity's space: 0.05 to k_max_rope_span from the origin
    bool hold_end = true;
    float slack = 1.1f;         // 1 to 3
    float thickness = 0.03f;    // metres, 0.005 to 0.5
    RopeLook look = RopeLook::rope;
    float weight = 0.3f;        // kilograms a metre, 0.01 (string) to 50 (ship's chain)
    RopeTie tie_start;          // the end at the origin
    RopeTie tie_end;            // the other (tied, it is held there whatever `hold_end` says)
    bool operator==(const RopeSettings&) const = default;
};
// What is wrong with it for a scene ("" nothing): its numbers and the ends' distance.
std::string rope_problem(const RopeSettings& rope);

// A hanging thing that swings (SwingSettings::on): a lantern, a sign, a
// bell, a lamp on a chain. It hangs from a pivot `length` metres straight
// above its origin and swings about it as a pendulum: pushed by the
// weather's wind on its sides (its scale, as a box, for primitives and
// kits; its mesh's size for a mesh), knocked by shots and blasts, pulled
// back by gravity. `hinge` free swings any way (on a rope or a chain);
// `x` only about its own x axis (a sign on two hooks: it swings across its
// face). It goes at most `limit` degrees from hanging straight. View
// state as it moves: the scene keeps where it hangs at rest.
enum class SwingHinge { free, x };
const char* to_string(SwingHinge hinge);
std::optional<SwingHinge> swing_hinge_from_string(std::string_view name);

struct SwingSettings {
    bool on = false;
    float length = 0.5f;  // metres, 0.02 to 20: the pivot above the origin
    SwingHinge hinge = SwingHinge::free;
    float weight = 2.0f;  // kilograms, 0.05 to 1000
    float limit = 80.0f;  // degrees, 5 to 175
    bool operator==(const SwingSettings&) const = default;
};

// A light an entity or kit piece carries (a lamp, a lantern, a street
// light): a point light at its origin plus `offset` (in its own space,
// scaled and turned with it; for cloth, whose scale is unused, in metres), or a spot shining down its own -Y. Its light
// at 1 m is colour x intensity, in the sun's units (the default sun is 3),
// fading to nothing at `range`. With `shadows` (on unless told not to) it casts
// them (the nearest in view); without, it lights its
// room's box, unshadowed. A rect is a glowing
// panel (a window, a TV, a softbox) `width` along its own X by `height`
// along its own Z (scaled with it), shining down its own -Y like a spot:
// lit by its whole face, its highlights its shape.
enum class LampKind : u8 { point, spot, rect };
const char* to_string(LampKind kind);
std::optional<LampKind> lamp_kind_from_string(std::string_view name);
constexpr float k_max_lamp_intensity = 1e6f;

struct Lamp {
    bool on = false;
    LampKind kind = LampKind::point;
    Vec3 color{1.0f, 0.8f, 0.55f}; // linear, 0 to 1 (a warm lamp)
    float intensity = 3.0f;       // 0 to k_max_lamp_intensity
    float range = 10.0f;          // metres, 0.1 to 1000
    Vec3 offset{};                // metres, -100 to 100 each
    float inner_degrees = 30.0f;  // spot: full light inside this, 0 to 89
    float outer_degrees = 45.0f;  // spot: none outside this, 0.1 to 89
    float source_radius = 0.05f;  // metres, 0 to 10: the bulb's size (point and spot)
    float width = 1.0f;           // rect: metres, 0.01 to 100, along its own X (before its scale)
    float height = 1.0f;          // rect: metres, 0.01 to 100, along its own Z (before its scale)
    bool shadows = true;          // casts shadows (the nearest 128 in view, points about 100); off: unshadowed in its room
    float shadow_near = 0.1f;     // metres, 0.01 to 10: nothing nearer the light casts (its own shade)
    // Lit only while it is dark out: it comes on at dusk (sooner under a dark sky) and goes off at
    // dawn, all of them together, and the glow of the surface that carries it with it.
    bool at_night = false;
    bool operator==(const Lamp&) const = default;
};

// A mirror an entity carries (render::Reflector; planar reflections): a flat
// rectangle through its origin plus `offset` (in its own space, scaled and
// turned with it, as the rectangle is), `width` across its own X. Facing
// `front` it reflects on its +Z side, `height` up its own Y (a wall mirror:
// on a cube's front face with offset [0, 0, 0.5]); facing `up`, on its +Y
// side, `height` along its own Z (a polished floor: a plane as it lies, or a
// cube's top with offset [0, 0.5, 0]). The entity's own smooth surface there
// shows the mirrored world (give it a metallic material with roughness under
// 0.1); this says only where the mirror is. Kept while off. Cube, plane and
// mesh entities (a flat face to show it), and a breakable kit placed (what
// make_breakable made of one) until something comes loose. (create_entity sets
// it by itself for a file that is one flat pane of polished metal named a mirror.)
enum class MirrorFacing : u8 { front, up };
const char* to_string(MirrorFacing facing);
std::optional<MirrorFacing> mirror_facing_from_string(std::string_view name);

struct Mirror {
    bool on = false;
    MirrorFacing facing = MirrorFacing::front;
    float width = 1.0f;  // 0.01 to 1000, before the entity's scale
    float height = 1.0f; // 0.01 to 1000
    Vec3 offset{};       // -100 to 100 each
    // A large flat pane of glass (a cube with a glass material, thin one way) mirrors by itself, with
    // no mirror on: a window shows the street's image (the renderer's glass_reflections). Off: this
    // one does not (its soft reflections stay).
    bool glass = true;
    bool operator==(const Mirror&) const = default;
};

// Hair an entity wears (when on): strands grown from the top of its shape
// (cube and sphere entities) or from a character's skin round one of its
// joints (mesh entities with a skinned file: `joint`), simulated near the
// camera and drawn by the renderer's hair passes. The shape of the hair is geometry::GroomParams',
// its look render::HairLook's. Kept while off.
constexpr i32 k_max_hair_strands = 200000;
constexpr i32 k_max_hair_guides = 1024;
constexpr usize k_max_hair_joint_bytes = 128;
// The axes a groom file's points are in (the file does not say): the
// engine's own, right-handed with +Z up (Houdini or Maya set so), or
// left-handed with +Z up (a groom made for Unreal).
enum class HairAxes : u8 { y_up, z_up, z_up_left };
const char* to_string(HairAxes axes);
std::optional<HairAxes> hair_axes_from_string(std::string_view name);
struct Hair {
    bool on = false;
    i32 strands = 20000;            // 1 to k_max_hair_strands
    i32 guides = 256;               // 1 to k_max_hair_guides (and at most `strands`): the strands that are simulated
    float top = 0.5f;               // 0.01 to 1: the share of the shape's height, from its top, that grows hair
    std::string joint;              // a character's joint it grows round and rides (empty: the first named like a head)
    bool from_file = false;         // a mesh entity's: its file's own hair curves (line primitives) instead of grown ones
    // A groom file (Alembic, .abc) whose curves are worn instead of grown
    // ones (and before `from_file`): modelled round the head they are for,
    // so in a character's model space, where they ride `joint`; else in
    // the entity's. Up to k_max_mesh_path_bytes; empty: none.
    std::string file;
    float file_scale = 1.0f;        // 0.0001 to 10000: the file's units in metres (0.01: centimetres)
    HairAxes file_axes = HairAxes::y_up;
    float length = 0.25f;           // metres, 0.001 to 10
    float length_variation = 0.2f;  // 0 to 1: strands are shorter by up to this share
    float droop = 0.8f;             // 0 to 1: stands on end to hangs
    float curl_radius = 0.0f;       // metres, 0 to 1
    float curl_turns = 0.0f;        // 0 to 100, along a full-length strand
    float frizz = 0.0f;             // metres, 0 to 1: a strand's wander by its tip
    float clump = 0.0f;             // 0 to 1: tips drawn in to locks
    i32 seed = 1;                   // 1 to 1000000
    float melanin = 0.5f;           // 0 to 1: white through blond and brown to black
    float redness = 0.2f;           // 0 to 1: ginger
    Vec3 tint{1.0f, 1.0f, 1.0f};    // linear, 0 to 1 (dye)
    float roughness = 0.3f;         // 0.05 to 1
    float width = 0.00008f;         // metres across a strand at its root, 0.00001 to 0.01
    float tip_width = 0.3f;         // 0 to 1: its width at the tip, as a share
    float variation = 0.15f;        // 0 to 1: how much strands differ in shade
    bool moves = true;              // simulated (near the camera); off, it keeps its shape
    float stiffness = 8.0f;         // Hz, 0 to 60: how firmly the roots hold the style
    float damping = 2.0f;           // 1/s, 0 to 60
    bool operator==(const Hair&) const = default;
};

struct Transform {
    DVec3 position{};  // metres; doubles so a 20 km world keeps millimetres
    Quat rotation{};   // unit quaternion
    Vec3 scale{1.0f, 1.0f, 1.0f};
    bool operator==(const Transform&) const = default;
};

// What a thing is made of, as a bullet meets it (giant/sim/ballistics.h):
// how hard it is to go through, whether shots glance off it. `standard`
// is a middling solid (unset); the ground is dirt.
enum class Surface : u8 { standard, flesh, wood, glass, dirt, foliage, brick, concrete, metal, stone, plaster, drywall };
constexpr usize k_surface_count = 12;
const char* to_string(Surface surface);
std::optional<Surface> surface_from_string(std::string_view name);

// Skin (characters): light under it spreads out before it leaves (red
// furthest) over `scatter` metres at its widest (0.0005 to 0.1), `strength`
// (0 to 1) of its diffuse light; its highlight is two lobes, at the
// roughness times lobe_roughness[0] and [1] (0.1 to 4), the second
// `lobe_mix` (0 to 1) of it; `transmission` (0 to 1) of the light from the
// sun or a shadow-casting lamp passes through its thin parts (ears,
// fingers); `transmission_map` (an image file, as MaterialMaps' paths;
// empty: none) says where it is thin (Character Creator's Transmission
// Map: white the ears' rims and nostrils, black where nothing passes; it
// shows from 0.75, whole from 0.9):
// with one, that light is the map's share of it, reddened, whatever the
// character's size, wherever nothing thicker than such a part (at her size)
// stands between it and the light; without, the light's way through her by
// its shadow depths says how much (none through a grown giant).
// `detail_normal` (an image file, as MaterialMaps' paths; empty:
// none) is a fine normal map (pores, wrinkles) over the uvs times
// `detail_tiling` (1 to 256), on top of the material's own, its bumps
// `detail_strength` (0 to 1) as deep as the map's. Seen so close that the
// map's texels grow past a pixel (a giant's skin), finer copies of it fade
// in below, so the skin never turns soft however large it is drawn.
// `gloss` (0 to 1) is how glossy the skin is of its roughness map's
// smoothness: roughness 1 - gloss * (1 - the material's), so 1 keeps the
// material's and less is rougher (Character Creator's Specular and
// roughness scales: their importers' "smoothness max", about 0.85). A
// giant's detail bumps (a mesh entity drawn larger than its file) keep a
// person's size: what is too fine to draw roughens the skin instead.
// Relief (skinned characters near the camera; architecture.md, "Skin
// relief"): their triangles are cut finer where their edges pass a few
// pixels on screen, each edge into at most 2^`relief_levels` (0 to 6; 0:
// none), and the new points pushed out along the normal by `displacement`
// (an image file, red the height; empty: none, the triangles rounded alone)
// over the mesh's uvs, its whole range `displacement_depth` metres (0 to
// 0.05; a person's pores and wrinkles a millimetre or two) at the
// character's own size (a giant's grows with her).
// `shine`: how its shine varies over it (real skin's does: a dull cheek, a
// shiny nose, dark pores; one even gloss all over is much of what looks
// like wax). It is cooked into the material's roughness texture (without a
// roughness map it does nothing) and costs nothing to draw. `mask` (an image
// file, its red; empty: none) is how much of its highlights and reflections
// it keeps, times `cavity_map` (likewise: dark in the pores and creases) by
// `cavity` (0 to 1) of it. `areas` (at most 3): masks of parts of it, one
// in each of an image's four channels, and how much smoother (over 1) or
// rougher each part is: its smoothness (1 - roughness) times `gloss` (0 to 2).
// `wet_spots` (at most 4): boxes of its uvs (least u and v, most u and v; 0
// to 1) where clear water lies on it (the pink inner corners of the eyes),
// by `wet` (0 to 1): at 1 as smooth as the skin's `gloss` lets it be.
struct SkinShineArea {
    std::string mask;
    float gloss[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    bool operator==(const SkinShineArea&) const = default;
};
inline constexpr usize k_max_skin_shine_areas = 3;
inline constexpr usize k_max_skin_wet_spots = 4;
struct SkinShine {
    std::string mask;
    std::string cavity_map;
    float cavity = 0.5f;
    std::vector<SkinShineArea> areas;
    float wet = 1.0f;
    std::vector<std::array<float, 4>> wet_spots;
    bool empty() const { return mask.empty() && cavity_map.empty() && areas.empty() && wet_spots.empty(); }
    bool operator==(const SkinShine&) const = default;
};
struct SkinLook {
    float scatter = 0.012f;
    float strength = 1.0f;
    float lobe_roughness[2] = {0.75f, 1.3f};
    float lobe_mix = 0.15f;
    float transmission = 1.0f;
    std::string transmission_map;
    // Where its detail normals show (an image's red: white all of them, black none, as lips and
    // lids have no pores: Character Creator's MicroNormalMask) and where its light spreads (an
    // image's red: mid grey as `strength` says, black not at all, white twice it, kept to 1:
    // Character Creator's SSS Map). Cooked into one texture, read once; "" for none.
    std::string detail_mask;
    std::string spread_mask;
    std::string detail_normal;
    float detail_tiling = 16.0f;
    float detail_strength = 1.0f;
    float gloss = 1.0f;
    bool detail_green_down = false; // the detail map is DirectX-authored
    std::string displacement;
    float displacement_depth = 0.0f;
    u32 relief_levels = 5;
    SkinShine shine;
    bool operator==(const SkinLook&) const = default;
};

// An eye (characters): a mesh with uvs whose iris is centred at uv
// (0.5, 0.5), `iris_radius` wide in uv (0.02 to 0.5), under a clear cornea:
// the iris lies `iris_depth` (0 to 0.45 of its radius) below it and shifts
// as the eye turns. `painted`: the material's base colour map holds the
// iris and pupil; else they are drawn, `iris_color` with a black pupil
// `pupil_radius` (0 to 0.95 of the iris) wide over the material's base
// colour as the white. A dark ring `limbal` wide (0 to 0.5 of the iris
// radius), `limbal_darkness` deep (0 to 1), rims the iris; or, with
// `limbal_to` (iris radii from the centre, 0 to 4; 0: that ring), the iris
// darkens that deep from `limbal_from` (0 to limbal_to) smoothly out to
// limbal_to, as Character Creator's Limbus Dark Scale. A painted iris, with
// `white_to` (iris radii, 0 to 4; 0: as painted), gives way softly to
// `white_color` (linear) from `white_from` (0 to white_to) out to white_to,
// and back to its painted white as far past it, as Character Creator fades
// the iris into its white across the iris's edge. The eye is wet:
// its highlight at `cornea_roughness` (0.045 to 1) off a cornea bulging by
// `bulge` (0 to 1); `shade` (0 to 1) darkens the white toward the lids,
// toward `shade_color` (linear; black: darker alone, Character Creator's
// Eye Corner Darkness Color a warm grey), over the white from 1.5 iris
// radii out to the edge (squared); or, with `shade_to` (uv from the eye's
// centre, 0.02 to 1; 0: that), wholly from shade_to out, fading in from
// `shade_from` (0 to shade_to). The white is drawn
// `white_brightness` (0 to 2) as bright, the iris `iris_brightness` (0 to
// 2): Character Creator's ScleraBrightness and Iris Color Brightness.
// The upper lid shades the white under it (Character Creator's eye
// occlusion shell, its Shadow Strength and Colour): `lid_shade` (0 to 1,
// 0 none) of the way toward `lid_color` (linear), fading in from
// `lid_from` to `lid_to` (uv from the eye's centre, -1 to 1, measured
// toward the upper lid: negative below the centre), the lid lying `lid_angle` degrees (-180 to 180)
// from the uvs' +v toward +u (imports work it out from the mesh).
// Tears stand along the lower lid (opposite `lid_angle`), a thin wet line
// that catches the light: `tear_line` high (0 to 1, 0 none), `tear_width`
// wide (uv, 0.002 to 0.1), wherever skin is drawn against the eye there.
struct EyeLook {
    float iris_radius = 0.15f;
    float pupil_radius = 0.3f;
    float iris_depth = 0.35f;
    float limbal = 0.15f;
    float limbal_darkness = 0.7f;
    Vec3 iris_color{0.25f, 0.4f, 0.55f};
    bool painted = false;
    float cornea_roughness = 0.06f;
    float bulge = 0.3f;
    float shade = 0.5f;
    Vec3 shade_color{0.0f, 0.0f, 0.0f};
    float white_brightness = 1.0f;
    float iris_brightness = 1.0f;
    float shade_from = 0.0f;
    float shade_to = 0.0f;
    float lid_shade = 0.0f;
    Vec3 lid_color{0.5f, 0.5f, 0.5f};
    float lid_from = 0.05f;
    float lid_to = 0.3f;
    float lid_angle = 0.0f;
    float limbal_from = 0.0f;
    float limbal_to = 0.0f;
    float white_from = 0.0f;
    float white_to = 0.0f;
    Vec3 white_color{0.85f, 0.8f, 0.78f};
    float tear_line = 0.0f;
    float tear_width = 0.02f;
    bool operator==(const EyeLook&) const = default;
};

// Hair on cards (characters): strips of mesh with the hair painted on
// them (the base colour map's alpha cuts the strands out: give the
// material an alpha_cutoff and two sides), lit as hair, not as a flat
// sheet: two highlights run across the strands, a white one of `shine` (0
// to 4) moved `shift` (-0.5 to 0.5) along them toward the roots, and a
// second in the hair's own colour of `second_shine` (0 to 4) moved the
// other way; `backlight` (0 to 1) of the light from behind glows through.
// The strands run along the cards' v (from v = 0, the roots, to 1, the
// tips; `along_u`: along u; `flip`: roots at 1), darker toward the roots
// by `root_darkness` (0 to 1). Across a card, `strands` (1 to 1024 over
// the whole width of the uvs) strands each catch the light a little
// apart, by `variation` (0 to 1), so a highlight is a band of streaks
// and not a stripe. The material's roughness (and its map's) is the
// highlights' width, its metal is not used, and its occlusion map says
// how deep a strand lies under the others (white: on top): the deep
// ones take less of the lights too, by `depth_shade` (0 to 1). Cheaper
// than strands by far and the same at every distance: for crowds and
// open worlds.
// A hair card look may carry Character Creator's own hair maps (image
// files over the mesh's uvs, linear; "" for none, then the cards' uvs and
// the hashed strands above stand in): `flow_map`, each texel's strand
// direction in the normal maps' frame (red along +u, green up the image;
// `flow_green_down`: down), which turns both highlights; `root_map`, grey
// from a strand's root (0) to its tip (1), which takes the uvs' place for
// how far along the strand a texel is; `id_map`, grey, each strand's own
// number, which takes the hash's place: a strand's lightness and its
// highlights' place vary by it, and the highlights move by `id_shift_dark`
// for 0 to `id_shift_light` for 1 (each -0.5 to 0.5) on top of `shift`.
// `recolor` (0 to 1) of the colour map gives way to a colour made from
// its lightness: `root_tip` (0 to 1) of a blend from `root_color` at the
// roots to `tip_color` at the tips (linear, 0 to 1; the root map's), and
// over it up to two dyes (HairDye) on the strands whose ID falls in their
// range. Character Creator's hair imports with these (cc_character.h).
struct HairDye {
    Vec3 color{1.0f, 1.0f, 1.0f}; // linear, 0 to 1
    float strength = 0.0f;        // 0 to 1 (0: none)
    // The strands it dyes: IDs from `from` to `to` (0 to 1), wholly at `peak`.
    float from = 0.1f;
    float peak = 0.2f;
    float to = 0.3f;
    // How much it is kept to one end of the strands by the root map: `root_mask` (0 to 1) of it
    // fades from the tips (none at the roots); `root_mask_invert` (0 to 1) turns that toward the roots.
    float root_mask = 0.0f;
    float root_mask_invert = 0.0f;
    bool operator==(const HairDye&) const = default;
};
struct HairCardLook {
    float shine = 1.0f;
    float second_shine = 0.6f;
    float shift = 0.1f;
    float backlight = 0.4f;
    float root_darkness = 0.3f;
    float strands = 96.0f;
    float variation = 0.3f;
    float depth_shade = 0.5f;
    bool along_u = false;
    bool flip = false;
    std::string flow_map;
    bool flow_green_down = false;
    std::string root_map;
    std::string id_map;
    // Where it shines (an image over the mesh's uvs, grey, linear; "" for none: everywhere):
    // both highlights times it. Character Creator's "Hair Specular Mask Map".
    std::string shine_mask;
    float id_shift_dark = 0.0f;
    float id_shift_light = 0.0f;
    float recolor = 0.0f;
    float root_tip = 1.0f;
    Vec3 root_color{0.14f, 0.07f, 0.045f};
    Vec3 tip_color{0.33f, 0.18f, 0.12f};
    // The colour painted on the vertices of a mesh with bones (Character Creator's hair, dark at the
    // scalp): `painted` (0 to 1; 0: not used) of the way to `painted_color` (linear) where it is
    // black, not at all where it is white.
    float painted = 0.0f;
    Vec3 painted_color{0.0f, 0.0f, 0.0f};
    HairDye dyes[2];
    bool operator==(const HairCardLook&) const = default;
};

// How what is green in a material turns with the year: automatic, never, as leaves (yellow to red, then
// brown) or as grass (to straw).
enum class SeasonTurn : u8 { automatic, evergreen, leaves, grass };
const char* to_string(SeasonTurn turn);
std::optional<SeasonTurn> season_turn_from_string(std::string_view name);

// How what glows changes by itself: a failing tube or a flame's embers, a slow breath, a beacon.
enum class GlowMotion : u8 { steady, flicker, pulse, blink };
const char* to_string(GlowMotion motion);
std::optional<GlowMotion> glow_motion_from_string(std::string_view name);
inline constexpr float k_least_glow_speed = 0.1f;
inline constexpr float k_most_glow_speed = 4.0f;
// The share (1 - dip to 1) of its glow it has at `seconds`: a pulse takes 2 s and a blink 1 s at
// speed 1; `seed` sets flickers apart (the others keep step). Steady: 1.
float glow_share(GlowMotion motion, float dip, float speed, double seconds, u64 seed);

// Grime and wear laid over a material where it is drawn (the layering GTA VI's art leans on):
// cheap per-pixel touches that keep many copies of one thing, and one thing's large faces, from
// looking cloned or factory clean. Automatic: a value not given is the material's surface's
// (grime_of), so every material has it with nothing set; a value given (0 turns it off) is kept
// for that material and everything drawn with it.
struct Grime {
    // Copies of one thing differ in brightness (0 to 1): each placed copy (an entity, a kit's
    // piece, a scattered item) gets a tone of its own that stays with it, and its colour is times
    // 1 - copy_tone / 2 to 1 + copy_tone / 2 by it. Automatic by surface (grime_of): metal 0.08,
    // stone 0.1, wood 0.14, dirt 0.22, foliage 0.16, standard 0.1, flesh 0; what is laid edge to edge
    // little, or its joints show: brick and concrete 0.03, plaster and drywall 0.02. On a mesh in parts, every part takes the entity's.
    std::optional<float> copy_tone;
    // Large soft blotches of dirt and wear (0 to 1), laid in the world (so a row of walls or a
    // pavement runs on across its pieces with no seam and no repeat), darker and a little rougher
    // where dirtier: colour times 1 - noise * 0.6 to 1 + noise * 0.6 at the extremes. Things that
    // can move (a body that is not fixed, a swing) carry theirs with them instead; what bends out of shape (characters, cloth, ropes) and what is
    // very smooth (roughness under 0.1) takes none. Automatic by
    // surface (grime_of): stone and dirt 0.3, concrete and brick 0.25, metal, plaster and
    // standard 0.2, wood 0.15, foliage 0.1, drywall 0.08, flesh 0.
    std::optional<float> noise;
    // The blotches' size: metres across the largest (0.25 to 64; a finer layer half as large lies
    // over them). Automatic by surface: concrete and dirt 4, brick and standard 3, metal 2, foliage
    // 2, wood 1.5.
    std::optional<float> noise_size;
    // Dirt splashed up from the ground (0 to 1): the foot of what stands on the terrain is browner,
    // darker and rougher, all at the ground to none ground_height metres up, its edge ragged by
    // splashes of its own and the blotches. On its sides, not its tops or undersides; not on roads, what can move,
    // nor what takes no blotches; within 128 m of the camera. Automatic by surface: brick and concrete 0.5, wood 0.4, standard 0.3,
    // metal 0.25, dirt, foliage and flesh 0.
    std::optional<float> ground;
    // How far up it reaches: metres (0.05 to 10). Automatic by surface: brick and concrete 0.8, wood
    // and standard 0.6, metal 0.4.
    std::optional<float> ground_height;
    // The ground reaches up the foot of what stands on it, metres (0 to 0.5: where its specks end, not its
    // soil), so nothing meets the terrain in a hard line. Where `ground` shows,
    // and on a rock's shoulders; not on flat tops, on a small thing at most a tenth of its size, on what
    // stands on a road none. None under a roof (as the ground's dirt).
    // From the terrain's own heights: relief under 0.1 m or so. Automatic by surface: dirt 0.25, brick, concrete,
    // stone and plaster 0.22, wood and standard 0.18, metal 0.12, foliage and flesh 0. Not a band: the terrain's own
    // look as soil against it (a crust centimetres high), specks of earth splashed higher and a film under them, none
    // from this height up (seam_cover).
    std::optional<float> seam;
    // Rain streaks (0 to 1): dark runs of dirt that rainwater leaves down outside walls, strongest under the wall's
    // top, fainter all the way down. Only on sides that stand outdoors (never inside a building or under a roof), on what
    // stays put, within 120 m of the camera. Automatic by surface: concrete and plaster 0.5, brick and stone 0.35,
    // metal 0.3, wood 0.2, the rest 0 (standard too: what it is made of is not known, a car as likely as a wall).
    std::optional<float> streaks;
    // Algae (0 to 1): a green film in patches at an outside wall's damp foot, up to 0.7 m, more on the sides turned
    // north (-z). Where streaks show. Automatic by surface: stone 0.5, brick and concrete 0.35, plaster and wood 0.3, the
    // rest 0.
    std::optional<float> algae;
    // How long it has stood empty (0 to 1; 0 by itself, on every surface: nothing is until it is said to be): grime
    // comes indoors. Dust lies on floors and ledges under its roof, thinner where the outdoors is a step away, earth is
    // carried in there; its inside walls stain down from the ceiling and take the ground's dirt and algae at the foot;
    // everything is dirtier, its glass too. On a placement of a kit (a kit entity's own material's grime): for all its
    // pieces but those with a value of their own.
    std::optional<float> abandoned;
    // Glass's own wear (0 to 1 each; only on glass, Material::glass: the values above leave it clean),
    // laid in its own space so it rides with it, each copy of one thing its own:
    // `smudges`: greasy wipes and smears, hazing its reflections and a little of what shows through;
    // `prints`: fingerprints, ridged up close and a faint oval haze further off, many more on what is
    // held (a cup, a bottle: under a metre across) than on a window;
    // `dust`: a pale dry film, heaviest on faces turned up, dimming what shows through;
    // `spots`: dried water drops, rings of chalky white a few millimetres across.
    // Each catches the light as the real ones do: plain against a dark ground, bright in the sun.
    // Automatic on glass: smudges 0.3, prints 0.25, dust 0.15, spots 0.15.
    std::optional<float> smudges;
    std::optional<float> prints;
    std::optional<float> dust;
    std::optional<float> spots;
    bool operator==(const Grime&) const = default;
};
// Grime::noise_size's range, metres.
inline constexpr float k_grime_noise_size_min = 0.25f;
inline constexpr float k_grime_noise_size_max = 64.0f;
// Grime::ground_height's.
inline constexpr float k_grime_ground_height_min = 0.05f;
inline constexpr float k_grime_ground_height_max = 10.0f;
inline constexpr float k_grime_seam_max = 0.5f; // Grime::seam's most
// Glass's automatic wear (Grime::smudges, prints, dust, spots).
inline constexpr float k_glass_smudges = 0.3f;
inline constexpr float k_glass_prints = 0.25f;
inline constexpr float k_glass_dust = 0.15f;
inline constexpr float k_glass_spots = 0.15f;
// A material's grime as drawn: each value the material gives, else its surface's.
struct GrimeValues {
    float copy_tone = 0.0f;
    float noise = 0.0f;
    float noise_size = 3.0f;
    float ground = 0.0f;
    float ground_height = 0.6f;
    float seam = 0.0f;
    float streaks = 0.0f;
    float algae = 0.0f;
    float abandoned = 0.0f;
    float smudges = 0.0f; // glass's (Grime::smudges and on)
    float prints = 0.0f;
    float dust = 0.0f;
    float spots = 0.0f;
};
// A physically based material (metal/roughness, as artists know it).
struct Material {
    Vec3 base_color{0.8f, 0.8f, 0.8f}; // linear, 0 to 1
    float roughness = 0.5f;             // 0 mirror to 1 matte
    float metallic = 0.0f;              // 0 or 1 for real materials
    Vec3 emissive{};                    // linear, added light; may exceed 1
    Surface surface = Surface::standard; // what bullets meet (not drawn)
    // How it moves in the wind (world/wind.h), each 0 to 4: `sway` bends it
    // from its base (1: a tree, 2 to 3: bushes and grass), `flutter` shakes
    // what stands out from its middle (leaves, needles). 0: still.
    float sway = 0.0f;
    float flutter = 0.0f;
    // Leaves, grass, cloth: drawn from both sides (the back lit as the
    // side facing the viewer), and how much sun shines through (0 to 1,
    // tinted by the base colour) to the side away from it.
    bool two_sided = false;
    float translucency = 0.0f;
    // Reflections a wide soft glow, never sharp (render::Material::soft_reflections). For what the engine
    // draws in its thousands (icicles): not an entity's setting, and not saved.
    bool soft_reflections = false;
    // The colour of that light through it (linear, 0 to 4; times maps.through), in the base
    // colour's place: a leaf's light through it is yellower than its face (a file's
    // KHR_materials_diffuse_transmission, Unreal's subsurface colour). None: its base colour.
    std::optional<Vec3> through_color;
    // Casts the sun's and lamps' shadows (true). Eyelashes do not: their cards' shadow pages
    // texels wide lay a hard dark comb over the eye's white (her eyes navy and shard-striped in
    // the sun when grown), where a real lash's thin strands cast almost nothing. Contact shadows
    // still darken near them.
    bool casts_shadow = true;
    // What it gives off (emissive) lights what is round it, as bounce light (true; needs global
    // illumination). False: it glows itself alone.
    bool glow_light = true;
    // Its glow by itself: how it changes (GlowMotion), how far down it goes (0 not at all, 1 out),
    // how fast (k_least_glow_speed to k_most_glow_speed), and whether it glows only once it is
    // dark (as Lamp::at_night: signs, windows).
    GlowMotion glow_motion = GlowMotion::steady;
    float glow_dip = 1.0f;
    float glow_speed = 1.0f;
    bool glow_at_night = false;
    // Glass (windows, bottles, visors, ice): seen through, tinted by the
    // base colour (white: clear), blurred by its roughness, bending what is
    // behind it by `refraction` (0 to 1: a pane 0.05, a bottle 0.5). It
    // casts no shadow. Not the ground, skin, an eye, hair or a cut-out.
    bool glass = false;
    float refraction = 0.05f;
    // Cut-outs (leaves on cards, grass blades, fences): where the base
    // colour map's alpha is under this (0 to 1), nothing is there. 0: solid.
    float alpha_cutoff = 0.0f;
    // Leafy crowns: how far (0 to 1) the shading normal bends outward from
    // the middle of the thing, so a crown of leaves is lit as one soft,
    // rounded mass instead of a scatter of flat cards. 0: as modelled.
    float canopy = 0.0f;
    // How it turns with the year (Clock::seasons): what is green in leaves and grass (turns_as).
    // (Of a part's own look: over its entity's; automatic there: as the entity's.)
    SeasonTurn season = SeasonTurn::automatic;
    Grime grime; // laid over it where drawn (automatic by `surface`: grime_of)
    MaterialMaps maps; // entities, kit pieces and scatter items (kept, not drawn, on decals and cloth)
    std::optional<SkinLook> skin; // skin (none: not skin); not on the ground
    std::optional<EyeLook> eye;   // an eye (none: not one; never with skin); not on the ground
    std::optional<HairCardLook> hair_cards; // hair on cards (none: not; never with skin or an eye); not on the ground
    bool operator==(const Material&) const = default;
};

// What `m` lays over its colour (Grime): its own values where given, else its surface's (skin,
// eyes and hair cards: none; glass its own wear alone, k_glass_smudges and on). The ground is not given any (render: its layers have theirs).
// `placement`: Grime::abandoned of the kit entity it is a piece of, for a material with none of its own.
GrimeValues grime_of(const Material& m, std::optional<float> placement = std::nullopt);

// Whether a file's name is an evergreen's: "ScotsPine_02", "@tree/conifer/...", "holly bush" (pine, fir,
// spruce, cedar, palm, ivy and so on, as words of their own: no "spine", "firewood" or "palmier"). A
// folder named so counts too, unless the file's own name says a tree that turns ("Pine Valley/oak.glb").
bool looks_evergreen(std::string_view name);
// How `m`'s green turns on the mesh file `mesh`: Material::season, or, automatic, two-sided things with
// `canopy` as leaves, two-sided cut-outs that let light through as grass, and neither where the mesh or its
// map is named after an evergreen. All else stays (evergreen). render::turns_as is the same but for the names.
SeasonTurn turns_as(const Material& m, std::string_view mesh);

// How an entity takes part in physics (giant/sim): fixed collides and
// never moves (the ground's rocks, a standing house: the default), dynamic
// falls and is pushed (a crate, debris), none does not collide (decor).
// Decals never collide.
enum class BodyKind { fixed, dynamic, none };
const char* to_string(BodyKind body);
std::optional<BodyKind> body_from_string(std::string_view name);

// The shape a mesh entity collides with. automatic: exact for what stands still (its triangles: ways in
// stay open), hulls for what falls, swings or is driven (triangles do not move); leaves, grass and hair
// do not collide. exact: that, leaves and all. hulls: up to eight rounded shapes that follow it. hull:
// one, drawn tight round it. box: its box.
enum class Collision : u8 { automatic, exact, hulls, hull, box };
const char* to_string(Collision collision);
std::optional<Collision> collision_from_string(std::string_view name);

// Heaviest a dynamic body may be (kilograms): a city block's worth.
constexpr float k_max_body_mass = 1.0e9f;

// The animation a skinned mesh entity plays (its file's clip, by name),
// looping or once, at a speed (1 normal; negative plays back). No clip:
// it stands in its rest pose. The editor plays it (view state may play
// something else for a while: play_animation).
//
// `matched`: instead of one clip, the editor picks among these clips of
// the file frame by frame, by how the entity moves (motion matching: a
// walker walks, runs, turns and stands with whichever fits); "*" alone is
// every clip of the file. `clip` then plays only while the file cannot be
// matched (its hips and feet not found, none of the clips there).
constexpr float k_max_animation_speed = 100.0f;
constexpr usize k_max_matched_clips = 256;
struct EntityAnimation {
    std::string clip;
    float speed = 1.0f; // -k_max_animation_speed to k_max_animation_speed
    bool loop = true;
    std::vector<std::string> matched; // clip names, each once (at most k_max_name_bytes each, k_max_matched_clips in all)
    bool operator==(const EntityAnimation&) const = default;
};

// What sets one character apart from another that draws the same file, saved with the entity
// (a skinned mesh's; kept, doing nothing, on others):
// - `shapes`: weights its morph targets (blend shapes: a face's, a body's) hold, by name, over
//   what its clips and rest weights give. What a command holds (the editor's set_morphs) and a
//   line being said go over them. Names the file lacks do nothing.
// - its soft parts' jiggle: each setting its own, or none for the editor's (set_jiggle).
constexpr float k_max_shape_weight = 10.0f;
constexpr usize k_max_entity_shapes = 1024;
struct ShapeWeight {
    std::string name; // the morph target's
    float weight = 0.0f; // within +-k_max_shape_weight
    bool operator==(const ShapeWeight&) const = default;
};
struct EntityCharacter {
    std::vector<ShapeWeight> shapes; // by name, each once (sorted): at most k_max_entity_shapes
    std::optional<bool> jiggle;
    std::optional<float> jiggle_hz;      // 0.5 to 8: swings a second (a person-sized one)
    std::optional<float> jiggle_damping; // 0.05 to 1: 1 does not bounce
    std::optional<float> jiggle_amount;  // 0 to 3: times how far it strays
    bool operator==(const EntityCharacter&) const = default;
};

// A look of its own for one part of a mesh drawn in parts (a file using
// several materials: each material's triangles are a part, named as the
// material is; the editor's MeshLibrary makes them). The part with the
// most triangles takes the entity's own material; any other takes the
// file's look for it unless the entity names it here. Its `material` is
// that part's whole look (colour, maps, skin or an eye, sides, cut-out),
// but for `sway` and `flutter`, which every part takes from the entity so
// that the mesh moves as one, and `surface`, which is the entity's.
// Names no part of the file has (or its first part's) do nothing.
constexpr usize k_max_entity_parts = 32;
struct PartLook {
    std::string name; // the part's name (the material's in the file, "" for triangles with none); each once an entity
    Material material;
    bool operator==(const PartLook&) const = default;
};



// An entity that is part of a prefab's placement (an instance; prefab.h):
// the prefab by name, which of its parts (the part's key), the instance (its
// members share it: the id of the first entity made for it) and the
// instance's own place, which the part's place is relative to. Empty name:
// none. Kept by the prefab commands; saved with the entity.
struct PrefabLink {
    std::string name;
    u64 part = 0;
    EntityId instance = 0;
    Transform origin;
    bool operator==(const PrefabLink&) const = default;
};

// A piece of a living building (building.h): which one, which of its places the piece fills (the same number each time
// the building is made, while the place is there), and what it was made as: its kit (a hash of the name; 0: another by
// hand) and its place in the building's own frame. A piece that is no longer so was changed by hand, and stays as it is
// when its building is made again. Building 0: none. Kept by the building commands; saved with the entity.
struct BuildingLink {
    u64 building = 0;
    u64 key = 0;
    u64 kit = 0;
    Vec3 at{};
    Quat turn;
    bool operator==(const BuildingLink&) const = default;
};

struct Entity {
    EntityId id = 0;
    std::string name;
    Transform transform;
    Shape shape = Shape::cube;
    // A glTF/GLB file (UTF-8 path, relative to the editor's working folder,
    // which is the project folder; not to the scene file), drawn
    // when shape is `mesh`. Kept when the shape changes, so it can change back.
    std::string mesh;
    // The kit drawn when shape is `kit` (kept when the shape changes).
    std::string kit;
    Material material; // unused by kits (their pieces have their own)
    std::vector<PartLook> parts; // when shape is `mesh` (kept otherwise): at most k_max_entity_parts
    DecalSettings decal; // used when shape is `decal`
    ClothSettings cloth; // used when shape is `cloth` (kept when the shape changes)
    RopeSettings rope;   // used when shape is `rope` (kept when the shape changes)
    SwingSettings swing; // when on: cube, sphere, plane, mesh and kit entities swing (kept otherwise)
    Lamp lamp;           // when on: it gives light, any shape (hidden entities give none)
    Mirror mirror;       // when on: cube, sphere, plane and mesh entities carry a mirror (hidden ones none)
    EntityEffect effect; // when on: it runs the effect where it stands (effects.h), any shape
    Hair hair;           // when on: cube and sphere entities wear hair (kept otherwise)
    bool visible = true;
    BodyKind body = BodyKind::fixed;
    float mass = 0.0f; // kilograms, when dynamic; 0: from its size (as water)
    Collision collision = Collision::automatic; // when shape is `mesh` (kept otherwise)
    EntityAnimation animation; // when shape is `mesh` and the file is skinned (kept otherwise)
    EntityCharacter character; // likewise
    // Not 0: it stands for this person (people.h) while the person is near:
    // made and taken away by the editor as the camera moves, so never saved
    // (not in a scene's text, not in a cell's file): the person is. Its id
    // is person_entity_id(person), and the scene keeps such entities after
    // all others in its list (so the others' places never depend on them).
    PersonId person = 0;
    BuildingLink building; // a living building's piece
    PrefabLink prefab; // in a prefab's instance (prefab.h); never on one standing for a person
    bool operator==(const Entity&) const = default;
};

// A reusable group of whole entities (a lamp post with its lamp and its
// sign, a camp: Unity's and Godot's prefabs): placed any number of times as
// instances, each a set of ordinary entities linked to it (PrefabLink).
// Changing the prefab changes every instance, but for what an instance's
// entity has made its own (an override: a field group that differs from the
// part's; prefab.h). Its parts are entities whose `id` is the part's key
// (1 up, unique in the prefab, never an entity's id) and whose transform is
// relative to the prefab's origin; they carry no link and stand for no one.
constexpr usize k_max_prefab_parts = 256;
constexpr usize k_max_prefabs = 256;
constexpr u64 k_max_prefab_part_key = u64{1} << 32;
struct Prefab {
    std::string name; // unique in the scene
    std::vector<Entity> parts;
    u64 next_key = 1; // the key the next new part takes (keys are never used again: links in unloaded cells)
    bool operator==(const Prefab&) const = default;
};

// Kilograms a cubic metre of what a surface is (a breakable piece's weight, by its material's
// surface: a pre-cut file's "giant_material"); standard and the rest: water's, as any body.
float surface_density(Surface s);

// What a material is made of, guessed from its name and its images' names (the surest word: what
// it is built of over what lies on it; the material's name before its images'; "M_RedBrick_01",
// "Mossy_Rock", "oak_bark_diffuse.png"), else its
// look: glass, metal (metallic 0.5 or more). Standard if nothing says. Importers fill only a
// surface not said; what a file or a person says wins.
Surface guess_surface(std::string_view material_name, std::span<const std::string_view> image_names, float metallic, bool glass);

// A breakable kit's pieces may be cut from others (a pre-cut file's levels: a wall panel cut into
// chunks, a chunk into shards): a piece with a `parent` stands for nothing while its parent holds
// and is neither drawn nor solid; when its parent comes loose, the parent's children come loose in
// its place (the parent is "split": drawn no more). A `whole` piece is the thing uncut (the file's
// "_whole" mesh): drawn while the placement has nothing loose, never solid; while it is drawn the
// uncut pieces are not, so no seams show on what stands whole.
constexpr u32 k_no_parent = ~0u;
constexpr usize k_max_hull_points = 64; // a mesh piece's collision hull, points kept
constexpr usize k_max_hull_parts = 16;  // convex parts of one piece's collision
constexpr u32 k_max_piece_level = 4;
constexpr usize k_max_piece_children = 64; // pieces cut from one (a pre-cut file's limit)

// One part of a kit, placed relative to the kit entity's transform.
struct KitPiece {
    std::string name;
    Shape shape = Shape::cube; // not `kit`: kits do not nest
    std::string mesh;
    Transform transform;
    Material material;
    DecalSettings decal;
    Lamp lamp; // when on: each placement gives its light
    // Breakable pieces from a pre-cut file (all left as they are in a hand-made kit):
    u32 parent = k_no_parent; // the piece it was cut from, earlier in the list
    u32 level = 0;            // 1 to k_max_piece_level as the file names it (0: not said)
    bool whole = false;       // the uncut look (see above)
    // A mesh piece's collision: the corners of its convex hull in the piece's own frame (before
    // its transform's scale). Empty: a mesh piece is not solid (as before).
    std::vector<Vec3> hull;
    // A piece that is not about convex (a corner of a house, a wall round its doorway) is solid as
    // several hulls, the points of each after the last's: how many are each one's. Empty: one hull.
    std::vector<u32> hull_parts;
    float strength = 0.0f; // N s it takes to come loose; 0: the kit's
    bool support = false;  // carries weight (a column, a beam, a load-bearing wall): for the stress solver
    bool anchor = false;   // fixed to the ground whatever its height
    bool operator==(const KitPiece&) const = default;
};

// A reusable assembly of pieces (a modular wall, a house, a tree with its
// rocks): placed any number of times by kit entities, which all share its
// meshes and materials. Changing a kit changes every placement.
constexpr float k_max_kit_hold = 1000.0f; // Kit::hold
constexpr float k_max_kit_break_effects = 4.0f; // Kit::break_effects
constexpr float k_max_kit_bend = 10.0f; // Kit::bend
constexpr float k_max_kit_burns = 10.0f; // Kit::burns
constexpr float k_default_kit_strength = 1500.0f; // a 100 kg rock at 15 m/s
constexpr float k_max_kit_strength = 1e9f;
// A breakable kit's glass pieces (Material::glass, or Surface::glass: windows) give way at this
// share of its strength: a pane a person leans on holds, one bumped by a giant shatters.
constexpr float k_glass_strength_share = 0.02f;

struct Kit;

// The other ways a kit is cut to break (Kit::other_cuts): copied and compared as one thing, whole kits
// being compared every frame.
class KitCuts {
public:
    bool empty() const { return m_kits == nullptr; }
    usize size() const;
    const Kit& operator[](usize i) const;
    const Kit* begin() const;
    const Kit* end() const;
    void set(std::vector<Kit> kits);
    bool operator==(const KitCuts& other) const;

private:
    std::shared_ptr<const std::vector<Kit>> m_kits; // never an empty one
};

struct Kit {
    std::string name; // unique in the scene
    std::vector<KitPiece> pieces;
    // Breakable (a building): while simulating, a piece struck hard enough
    // comes loose and falls, and so does whatever it held up (pieces that
    // touch are joined; those at the kit's bottom stand on the ground).
    bool breakable = false;
    // The blow a piece takes before it comes loose, newton seconds: about
    // the mass times the speed of what strikes it (0: k_default_kit_strength).
    float strength = 0.0f;
    // How well built it is, once pieces of it are gone: what is left takes this times what its
    // material's makers allow for (a wall out is borne, most of a storey is not). Under 1 shoddy,
    // 0: never weighed, it stands while its pieces touch.
    float hold = 1.0f;
    // How much dust and chips it throws up as it breaks, and how loud: times what its materials
    // make by themselves (0: none).
    float break_effects = 1.0f;
    // How well what breaks off hangs on, bent, where its material does (steel, the steel in concrete, the
    // fibres of wood): times what it does by itself (0: it falls clean off).
    float bend = 1.0f;
    // How readily it takes light where its material does (wood, foliage): times what it does by itself
    // (0: never, treated or soaked).
    float burns = 1.0f;
    // Placed against others that break and join too (a house snapped together from wall, floor and roof
    // kits), it is one building with them: they carry one another and come down together. Off: each
    // placement stands on its own lowest pieces, whatever is under it.
    bool joins = true;
    // Its uncut piece's look is its own, not its file's (a tint given to the wall it was made of): kept when
    // the file is exported anew and cut again.
    bool own_look = false;
    // How many ways it is cut to break, its own pieces the first, so that placements side by side do not
    // break alike: 0 as many as suits it (default_kit_cuts), 1 the one.
    u32 cuts = 0;
    // Placements take its ways in turn (cut_for), not any of them: kits made since this was so, what games have
    // saved of older ones going by the way they took.
    bool in_turn = false;
    // The others: each this kit in all but its pieces and its name (match_cuts), which no list shows. Each
    // placement breaks by one of them all, always the same (cut_for).
    KitCuts other_cuts{};
    bool operator==(const Kit&) const = default;
};
inline constexpr u32 k_most_kit_cuts = 8;
// Four, fewer for a kit of hundreds of pieces (a whole building: seldom two side by side).
u32 default_kit_cuts(usize pieces);
// The kit as placement `id` of it breaks: `kit` or one of its other cuts. Pieces of a placement (by their
// index: sim::PiecePose, KeptPiece) are this kit's.
const Kit& cut_for(const Kit& kit, u64 id);
// Its other cuts' names and settings made as its own (after any change to those).
void match_cuts(Kit& kit);
// The kit's own name of one of its cuts' (any other name: the same).
std::string_view name_of_kit(std::string_view cut);
// Each piece of a kit, its other cuts' too.
template <typename F>
void each_piece(const Kit& kit, F&& f) {
    for (const KitPiece& p : kit.pieces) f(p);
    for (const Kit& cut : kit.other_cuts) {
        for (const KitPiece& p : cut.pieces) f(p);
    }
}
template <typename F>
void each_piece(Kit& kit, F&& f) {
    for (KitPiece& p : kit.pieces) f(p);
    if (kit.other_cuts.empty()) return;
    std::vector<Kit> cuts(kit.other_cuts.begin(), kit.other_cuts.end());
    for (Kit& cut : cuts) {
        for (KitPiece& p : cut.pieces) f(p);
    }
    // (Nothing changed: still the one thing its copies hold, told the same at a glance.)
    if (!std::equal(cuts.begin(), cuts.end(), kit.other_cuts.begin())) kit.other_cuts.set(std::move(cuts));
}
// The same pieces, in every way they are cut (whatever their settings).
bool same_pieces(const Kit& a, const Kit& b);
// Whether a kit may be called this: no control characters (its cuts are told by one).
bool kit_name_ok(std::string_view name);
// The blow a kit's piece takes before it comes loose (N s): its own (KitPiece::strength), else the
// kit's, a glass piece's k_glass_strength_share of it. A piece out of range: the kit's.
float piece_strength(const Kit& kit, usize piece);

// What the name of a piece cut from a mesh file has between the file and how it was cut (the
// editor's MeshLibrary makes them).
inline constexpr std::string_view k_cut_mesh_marker = "#cut/";
// How a kit's pieces were cut from its file, as a number: another for any other cut (its file
// exported anew, more pieces); 0 for a kit that was not cut so.
u32 kit_cut(const Kit& kit);

// Whether a kit has a whole piece (its uncut pieces are drawn only once a placement breaks).
bool has_whole(const Kit& kit);
// Whether a piece of a kit (`kit_has_whole`: has_whole of it) is drawn: `broken` the placement has
// pieces loose; `loose` the piece is loose (its pose drawn), `split` it came loose as its children
// (drawn no more).
bool piece_drawn(const KitPiece& piece, bool kit_has_whole, bool broken, bool loose, bool split);

// Scatter layers (rules for strewing things over the ground; see
// giant/world/scatter.h for how they place).

// A scatter item that is a tree: while simulating, its trunk stands as a
// body things bump into, and struck hard enough (or by impact) it snaps at
// its foot and topples, falling as a body of its own onto what is there
// (other trees it knocks down in turn; buildings it is heavy enough to break).
// N s: a tree of its own size falling on it does not fell it (no chain through
// a whole forest); one much bigger, a building's wall, a giant's foot do.
constexpr float k_default_tree_strength = 8000.0f;
constexpr float k_default_tree_snap = 2.5f;
constexpr float k_default_tree_breaks = 1.0f;
constexpr float k_max_tree_snap = 1000.0f; // (and of `breaks`)
struct ScatterTree {
    float trunk_radius = 0.25f; // metres, at scale 1
    float height = 10.0f;       // metres, at scale 1: the trunk, foot to top (what falls)
    // The blow it takes before it snaps (newton seconds, at scale 1;
    // 0: k_default_tree_strength), grown with the trunk's cross-section
    // (the scale squared).
    float strength = 0.0f;
    // A blow this many times its strength snaps the trunk in two and leaves a splintered stump;
    // a lesser one that fells it tears it up whole, roots and all (each tree a little its own
    // way). 0: it never snaps. Only a tree whose wood can be drawn cut does (an assembly's).
    float snap = k_default_tree_snap;
    // Once down, a blow this many times what a tree its size gets landing flat breaks its trunk
    // again, into lower trunk and crown (each tree a little its own way: at 1 a third to a half break
    // as they land, more thrown over something). 0: never. Only a tree that can snap does.
    float breaks = k_default_tree_breaks;
    bool operator==(const ScatterTree&) const = default;
};

// One kind of thing a layer places.
struct ScatterItem {
    Shape shape = Shape::cube; // not decal
    std::string mesh;          // shape mesh: a glTF file, as Entity::mesh
    std::string kit;           // shape kit: one of the scene's kits
    Material material;         // built-in shapes and meshes
    float weight = 1.0f;       // how often it is picked, against the layer's others (> 0)
    float scale_min = 1.0f;    // uniform scale, picked evenly between
    float scale_max = 1.0f;
    float align = 0.0f; // 0: upright; 1: along the ground's normal (rocks)
    float sink = 0.0f;  // metres into the ground, at scale 1 (roots on a slope)
    std::optional<ScatterTree> tree; // none: it never falls (rocks, grass)
    bool operator==(const ScatterItem&) const = default;
};

// Where a layer places, on the ground (x, z metres; from <= to).
struct ScatterArea {
    double from_x = 0.0;
    double from_z = 0.0;
    double to_x = 0.0;
    double to_z = 0.0;
    bool operator==(const ScatterArea&) const = default;
};

// A dab of a scatter brush: a circle on the ground (metres), from a painting or erasing stroke.
struct ScatterDab {
    double x = 0.0;
    double z = 0.0;
    float radius = 1.0f;
    bool operator==(const ScatterDab&) const = default;
};
constexpr usize k_max_scatter_dabs = 65536; // a layer's erase, or a paint node's
constexpr float k_min_scatter_dab_radius = 0.1f;
constexpr float k_max_scatter_dab_radius = 256.0f;

// A rule that keeps a layer's points away from another's: none within `distance` metres (on the
// ground, x and z) of a point of `layer`, which must come before it in the list and avoid nothing
// itself (so each layer is worked out from the rules alone, in one pass).
struct ScatterAvoid {
    std::string layer;
    float distance = 2.0f;
    bool operator==(const ScatterAvoid&) const = default;
};
constexpr usize k_max_scatter_avoid = 8;
constexpr float k_max_scatter_avoid_distance = 32.0f; // metres: within the cells round a cell
constexpr float k_scatter_avoid_reach = 4.0f; // an avoid distance is at most this many of the avoided layer's spacings
constexpr usize k_max_scatter_outline = 256;          // points
// Dense layers (ScatterLayer::dense): items drawn over all of them (the
// renderer's foliage kinds), and how far one grows from the camera.
constexpr usize k_max_dense_scatter_kinds = 16;
constexpr float k_min_dense_reach = 1.0f;
constexpr float k_max_dense_reach = 256.0f;
// A placed layer's draw distance (ScatterLayer::draw_distance): 0 (as far as the placer places), or this range.
constexpr float k_min_scatter_draw_distance = 32.0f;
constexpr float k_max_scatter_draw_distance = 20000.0f;

constexpr float k_min_scatter_spacing = 0.25f; // metres
constexpr float k_max_scatter_spacing = 1000.0f;
constexpr usize k_max_scatter_items = 64;
constexpr usize k_max_scatter_layers = 64;

// A scatter graph (like Unreal's PCG graphs): nodes that make points, thin
// them, move them and give them items, wired by name. Each node takes the
// points of the nodes named in `inputs` (all listed before it) and hands
// on its own; the `output` node's points are the layer's placements. See
// giant/world/scatter_graph.h for what each node does.
enum class ScatterOp : u8 {
    sample,      // points about `spacing` apart (a jittered grid) over the ground; no inputs
    noise,       // density x clumps of a noise `size` metres across, `amount` of the way
    keep,        // keeps a point by chance: its density x `share`
    density,     // keeps points whose density is `min` to `max`
    height,      // keeps points on ground `min` to `max` metres high
    slope,       // keeps points on ground `min` to `max` degrees steep
    area,        // keeps points inside (or with `outside`, outside) `area`
    outline,     // keeps points inside (or outside) `outline`
    transform,   // scale x `scale_min`..`scale_max`, turn `yaw_min`..`yaw_max`, `align`, `sink`
    prune,       // drops points within `distance` of a stronger one (`by`)
    subtract,    // drops the first input's points within `distance` of the second's
    avoid_layer, // drops points within `distance` of `layer`'s (an earlier layer avoiding nothing)
    items,       // gives each point one of `items` (indices into the layer's items), by weight
    merge,       // all its inputs' points, in order
    distance_to, // keeps points `min` to `max` metres from the world's `to` (water, a path), fading over `fade`
    along,       // points every `spacing` metres along the world's `to` lines, `offset` out from their edge; no inputs
    around,      // `count` points `min` to `max` metres round each place tagged `match`; no inputs
    paint,       // points about `spacing` apart (as sample) inside its brush `dabs` only; no inputs
    input,       // in a library graph: the points of its caller's input number `index`; no inputs
    subgraph,    // the library graph `subgraph` run on its inputs (its input nodes' points): that graph's output
};
enum class ScatterPruneBy : u8 { random, larger, denser };
// What in the world a distance_to, along or around node looks at (see scatter_graph.h's ScatterFeatures):
// water (lakes' shores, rivers' banks, the sea where the ground is under it), rivers (the recipe's and
// the water's), paths (the recipe's), places (people's places, by tag).
enum class ScatterFeature : u8 { water, rivers, paths, places };
// Which side of a line along puts its points: both, left or right (looking downstream, or from a
// path's first point), or on its middle.
enum class ScatterSides : u8 { both, left, right, middle, steps }; // (steps: across a river where it steps down)
struct ScatterNode {
    std::string id; // unique in the graph
    ScatterOp op = ScatterOp::sample;
    std::vector<std::string> inputs;
    u32 seed = 1;
    float spacing = 4.0f; // sample
    float jitter = 0.9f;  // sample
    float size = 32.0f;   // noise: metres across
    float amount = 1.0f;  // noise: 0 to 1
    float share = 1.0f;   // keep: 0 to 1
    float min = 0.0f;     // density, height, slope
    float max = 1.0f;
    ScatterArea area;                 // area
    std::vector<GroundPoint> outline; // outline
    bool outside = false;             // area, outline: keep those outside instead
    float scale_min = 1.0f;           // transform: multiplies the item's scale
    float scale_max = 1.0f;
    float yaw_min = 0.0f; // transform: degrees about up
    float yaw_max = 360.0f;
    float align = -1.0f; // transform: 0 upright to 1 along the slope; -1 the item's
    float sink = 0.0f;   // transform: metres more into the ground (at scale 1)
    float distance = 2.0f;                      // prune, subtract, avoid_layer
    ScatterPruneBy by = ScatterPruneBy::random; // prune
    std::string layer;                          // avoid_layer
    std::vector<u32> items;                     // items: the layer's items' indices
    ScatterFeature to = ScatterFeature::water;  // distance_to, along, around (places)
    std::string match;                          // distance_to, along: a name (empty: all); around: a tag
    float fade = 0.0f;                          // distance_to: metres inside min and max the density fades over
    float offset = 0.0f;                        // along: metres out from the line's edge (middle: from its middle)
    ScatterSides sides = ScatterSides::both;    // along
    u32 count = 8;                              // around: points round each place
    std::vector<ScatterDab> dabs;               // paint: where it was painted (brush_scatter)
    u32 index = 0;                              // input: which of the caller's inputs (from 0)
    std::string subgraph;                       // subgraph: the name of a graph of Scene::scatter_graphs
    // Where the editor's graph panel draws it (editor only: saved, never read in placing it, so
    // moving a node is no change of what the layer places: same_placed_graph). has_xy false: not
    // placed by hand yet (the panel lays it out itself).
    float x = 0.0f, y = 0.0f;
    bool has_xy = false;
    bool operator==(const ScatterNode&) const = default;
};
struct ScatterGraph {
    std::vector<ScatterNode> nodes;
    std::string output; // a node's id; empty: the last node
    bool operator==(const ScatterGraph&) const = default;
};
constexpr usize k_max_scatter_nodes = 64; // a graph as written (a layer's, or a library graph)
constexpr float k_max_scatter_node_xy = 1e6f; // ScatterNode x, y: the editor's canvas units, either way
// A reusable graph of the scene's library (Scene::scatter_graphs), run by subgraph nodes
// (scatter_graph.h, expand_scatter_graph). Its input nodes stand for the caller's inputs, and its
// items nodes pick among the calling layer's items. It has no paint nodes: brushes act on layers'
// own graphs.
struct ScatterSubgraph {
    std::string name; // unique in the library
    ScatterGraph graph;
    bool operator==(const ScatterSubgraph&) const = default;
};
constexpr usize k_max_scatter_subgraphs = 64;
constexpr usize k_max_scatter_call_depth = 4;       // subgraph nodes inside library graphs, nested
constexpr usize k_max_expanded_scatter_nodes = 256; // a layer's graph with every call expanded
constexpr usize k_max_scatter_node_inputs = 8;
// Metres past a cell a graph may read points from (prune, subtract and
// avoid_layer distances added up along the wires): within the cells round it.
constexpr float k_max_scatter_graph_reach = 48.0f;

struct ScatterLayer {
    std::string name; // unique in the scene
    std::vector<ScatterItem> items;
    float spacing = 4.0f; // metres between points, about
    float density = 1.0f; // the share of points kept (0 to 1)
    float jitter = 0.9f;  // 0: an even grid; 1: anywhere in its square
    // Clumps: a noise this many metres across (0: none) thins the points,
    // `clumping` (0 to 1) of the way to keeping only its high parts.
    float clump_size = 0.0f;
    float clumping = 0.0f;
    // The ground it may go on: height (metres) and slope (degrees from flat).
    float height_min = -k_max_terrain_height;
    float height_max = k_max_terrain_height;
    float slope_min = 0.0f;
    float slope_max = 90.0f;
    std::optional<ScatterArea> area; // none: wherever there is ground
    std::vector<GroundPoint> outline; // none, or 3 or more points: only inside them (and the area)
    std::vector<ScatterAvoid> avoid;  // keeps clear of earlier layers' points
    // Erased by hand (brush_scatter): no point of the layer, its rules' or its graph's, inside
    // these dabs (layers avoiding it see them gone too). On a dense layer: none grows there.
    std::vector<ScatterDab> erase;
    // A graph places the points instead of the rules above (spacing to
    // avoid are then not used; area, outline and avoid must be left out:
    // they are nodes of the graph).
    std::optional<ScatterGraph> graph;
    // Dense: grass, twigs, pebbles. Not placed per cell but grown by the
    // GPU each frame within `reach` metres of the camera (thinned out over
    // its last third), bent by stomps and torn out by deep ones. Its items
    // are meshes or built-in shapes (no kits or trees); it has no avoid
    // rules or graph, and no layer avoids it; its area, outline and erased
    // dabs hold it through a mask (world/dense_mask.h). At most
    // k_max_dense_scatter_kinds items over all dense layers are drawn.
    bool dense = false;
    float reach = 40.0f; // dense only: k_min_dense_reach to k_max_dense_reach metres
    // Placed (not dense) only: cells whose centre is farther than this from the camera draw none of
    // it, so pebbles and bushes stop near while trees go on (the budget of instances goes to what is
    // seen); its points still count for layers avoiding it there. 0: as far as the placer places.
    float draw_distance = 0.0f;
    // Dense only: none grows on ground under water (lakes, rivers, the sea).
    bool keep_out_of_water = true;
    // None on the ground recipe's trails and roads (world/roads.h), and none placed right by them or
    // by what stands along them, under its wires too (scatter_graph.h's k_road_clear). A layer
    // whose graph looks at paths itself (distance_to, along) says where it goes: held by neither.
    bool keep_off_paths = true;
    u32 seed = 1;
    bool visible = true;
    bool operator==(const ScatterLayer&) const = default;
};

// One sun plus sky and ground ambient light (a hemisphere): enough for a
// readable lit scene until the voxel GI arrives.
struct Lighting {
    // Where the sun is: elevation above the horizon and compass heading
    // (0 = north = -Z, 90 = east = +X).
    float sun_elevation_degrees = 50.0f;
    float sun_azimuth_degrees = 135.0f;
    Vec3 sun_color{1.0f, 0.95f, 0.88f};
    float sun_intensity = 3.0f; // multiplies sun_color
    Vec3 sky_color{0.15f, 0.34f, 0.71f};    // the background, and light from above
    Vec3 ground_color{0.22f, 0.2f, 0.18f};  // light bounced from below
    float ambient_intensity = 0.6f;         // multiplies sky and ground light
    float exposure = 1.0f;                  // camera brightness, before tone mapping
    // How far the moon stands before the sun, by day (clock.h's eclipse_light): 0 clear of it, 1 a total
    // eclipse. Negative: the same from the sun's other side, so 0 to 1 and then -1 to 0 has it cross.
    float eclipse = 0.0f;
    // The light is the moon's (clock.h's lighting at night; never saved): its colour is
    // taken as it is above the air (weather.h's sun_above_air).
    bool moon = false;
    bool operator==(const Lighting&) const = default;
};

// A unit vector pointing towards the sun.
Vec3 sun_direction(const Lighting& lighting);

// The time of day (clock.h works out the sky from it). On, it places the
// sun (and at night the moon) instead of Lighting's angles; the editor
// runs it while playing, `speed` game seconds to each real one.
struct Clock {
    bool on = false;
    double hours = 12.0;        // local solar time, 0 to 24
    i32 day = 172;              // of the year, 1 to 365 (172: midsummer in the north)
    float latitude = 45.0f;     // degrees, -90 (south pole) to 90
    float north_degrees = 0.0f; // the compass heading the world's -Z points to, 0 to 360
    float speed = 60.0f;        // game seconds a real second while playing (0 to 86400; 60: an hour a minute)
    // Leaves and grass turn with the date (clock.h's season_of): how far (0: never, always as they are
    // in summer; 1: all the way), and the day they look as of, by the northern year whatever the
    // date and the latitude (1 to 365; 0: the date's own).
    float seasons = 1.0f;
    i32 season_day = 0;
    bool operator==(const Clock&) const = default;
};

// Where a game played in this world begins: a new game's player is put on
// what is under `position` (where its eyes would be, so a point over the
// place: one under the ground with no floor under it counts as on the
// ground), looking along `yaw_degrees` (0 down -Z, 90 down -X, as a camera's).
struct PlayerStart {
    DVec3 position{};
    float yaw_degrees = 0.0f; // -180 to 180
    bool operator==(const PlayerStart&) const = default;
};

// Falling out of the world (Unreal's Kill Z, a kill plane under a Unity or
// Godot level): while the world is played, a player whose feet come under
// `height` is put back at the last checkpoint, the view fading in from
// black over `fade_seconds`. None set: it falls on (a game then puts a
// trigger zone with `respawn` under its map itself). Bodies and walkers
// need none (sim::PhysicsWorld::fall_floor).
struct FallLimit {
    double height = 0.0;       // metres, the world's y
    float fade_seconds = 0.6f; // 0 to 10
    bool operator==(const FallLimit&) const = default;
};

// How much of a show breaking, blasts and fire make in this world, over what each material and building
// does by itself (set_break_effects, set_damage_marks, set_smoke, set_fire). How much of it a PC can carry
// at once is that PC's own (the editor's DestructionQuality), not the world's.
constexpr float k_max_destruction_times = 4.0f; // dust, chips, sound, shake, smoke
constexpr float k_max_fire_spread = 10.0f;
constexpr u32 k_max_damage_marks = 16384;
struct Destruction {
    float dust = 1.0f, chips = 1.0f, sound = 1.0f, shake = 1.0f; // times what what breaks makes (0: none)
    float smoke = 1.0f;        // times the smoke and dust that hang where it blew up or came down
    bool fire = true;          // explosions set things alight
    float fire_spread = 1.0f;  // times how fast it goes from one thing to the next (0: it does not)
    bool marks = true;         // blows leave cracks, dents and gouges
    u32 most_marks = 2048;     // kept at once; the oldest make way
    // Plain boxes of glass (and a breakable kit's own) shatter into shards when struck, with nothing asked
    // for first: they are cut as simulating starts. Off: they stand as they are till made breakable.
    bool glass_shatters = true;
    bool operator==(const Destruction&) const = default;
};

// How this world runs, in the editor and in the finished game: how often the game saves itself, and how much
// of the world is loaded round the camera (set_run_settings). Metres, and seconds of play.
struct RunSettings {
    double autosave_seconds = 300.0; // between two (0: never)
    double load_radius = 1536.0;     // the things and the detailed ground
    double plant_radius = 2048.0;    // plants and stones placed one by one; simpler ones past it
    double far_radius = 32768.0;     // the roughly drawn land (the far ground's level 2)
    bool operator==(const RunSettings&) const = default;
};
constexpr double k_max_autosave_seconds = 86400.0;
constexpr double k_min_load_distance = 64.0, k_max_load_distance = 8192.0;
constexpr double k_min_plant_distance = 128.0, k_max_plant_distance = 16384.0;
constexpr double k_max_far_distance = 131072.0;

// The game a world is: what it is called when it is exported, the C# scripts that run it, the sounds loaded
// with it, and how its player moves (set_game_rules). Empty and default: as a world has always been.
struct GameRules {
    std::string name;    // the exported game's (empty: asked for)
    std::string version; // and its version (empty: "1")
    std::string scripts; // the scripts' assembly, a path from the working folder (empty: none)
    std::vector<std::string> include; // files and folders its scripts load by name, packed with it
    struct Sound {
        std::string name, path; // load_sound's, loaded as the world opens
        bool operator==(const Sound&) const = default;
    };
    std::vector<Sound> sounds;
    bool climb = true;         // the player climbs walls walked into
    double walk_speed = 4.0;   // metres a second
    double run_speed = 8.0;
    double jump_height = 1.3;  // metres
    bool operator==(const GameRules&) const = default;
};
constexpr double k_max_player_speed = 50.0, k_max_jump_height = 50.0;
constexpr usize k_max_game_includes = 256, k_max_game_sounds = 256, k_max_game_path = 1024;
// What is wrong with the rules (a number out of range, a text too long), or nothing.
std::optional<std::string> game_rules_problem(const GameRules& rules);

// A camera rig (Cinemachine's virtual cameras, s&box's camera components):
// how the view is set while the world is played, once use_camera_rig turns
// to it (a game's logic: a key, a trigger zone, a cutscene's event), in
// place of the player's own eyes, blended in and back out over seconds.
// `follow`: behind and above what it follows (`offset`: metres to its right,
// up and ahead, turned with it), looking at it; `orbit`: `distance` out from
// it at `yaw_degrees` round and `pitch_degrees` above, turning
// `orbit_speed` degrees a second, looking at it; `fixed`: standing at
// `position`, looking at what it follows (`look_at`) or along its yaw and
// pitch. What it follows: `target`, an entity's id (0: the player), where it
// is drawn; looked at `look_offset` over it. `damping` and `look_damping`:
// seconds it lags behind where it would be and where it would look (0:
// none). `collide` (follow and orbit): kept out of the fixed world between
// what it looks at and itself (ground, walls). `scale_with_target`: its
// offsets and distance grow with what it follows (a giant 50 times a
// person's size framed as a person is). `fov_degrees`: its field of view (0: the view's
// own). `sway`: degrees of steady handheld wobble.
enum class CameraRigKind : u8 { follow, orbit, fixed };
const char* to_string(CameraRigKind kind);
std::optional<CameraRigKind> camera_rig_kind_from_string(std::string_view name);
inline constexpr usize k_max_camera_rigs = 256;
struct CameraRig {
    std::string name; // unique in the scene
    CameraRigKind kind = CameraRigKind::follow;
    u64 target = 0;                       // the entity it follows (0: the player)
    Vec3 offset{0.0f, 2.5f, -6.0f};       // follow: right, up, ahead of it (metres)
    float distance = 6.0f;                // orbit: metres out (0.5 to 10000)
    float yaw_degrees = 0.0f;             // orbit: round it (0: from +Z looking down -Z); fixed: where it looks
    float pitch_degrees = 20.0f;          // orbit: above it; fixed: up is positive (-89 to 89)
    float orbit_speed = 0.0f;             // orbit: degrees a second (-720 to 720)
    DVec3 position{};                     // fixed: where it stands
    bool look_at = true;                  // fixed: turned to what it follows
    Vec3 look_offset{0.0f, 1.5f, 0.0f};   // the point looked at, from what it follows
    float damping = 0.15f;                // seconds (0 to 10)
    float look_damping = 0.08f;           // seconds (0 to 10)
    bool collide = true;                  // (follow and orbit: a fixed rig stands where it is put)
    bool scale_with_target = true;        // offset, look_offset and distance times what it follows' size
    float fov_degrees = 0.0f;             // 0, or 10 to 150
    float sway = 0.0f;                    // degrees (0 to 10)
    bool operator==(const CameraRig&) const = default;
};
// What is wrong with one (empty: nothing): a name of 1 to k_max_name_bytes
// on one line, finite numbers in the ranges above.
std::string camera_rig_problem(const CameraRig& rig);

// A key that runs a command while the world is played (the editor's
// commands: grow, order, speak, ...): how a game gives its player something
// to press. `key` is the key's name as the editor knows it ("g", "f1",
// "1"); `command` a command's name; `args` its arguments as the text of a
// JSON object ("{}" for none).
struct KeyBind {
    std::string key;
    std::string command;
    std::string args = "{}";
    // What it does, in the player's words ("she grows"): how the pause menu's Controls page lists it
    // (empty: it is not listed there).
    std::string label;
    bool operator==(const KeyBind&) const = default;
};
inline constexpr usize k_max_key_binds = 64;
inline constexpr usize k_max_key_bind_args = 2048; // bytes of `args`
inline constexpr usize k_max_key_bind_label = 80;  // bytes of `label`
// What is wrong with one (empty: nothing): a key of 1 to 16 lower-case
// letters, digits and underscores; a command of 1 to 64 letters, digits and
// underscores beginning with a letter; args the text of a JSON object of at
// most k_max_key_bind_args bytes; a label of at most k_max_key_bind_label
// bytes with no control characters. (Whether the key and command exist, the
// command is one a key may run and takes the args, is for who runs it.)
std::string key_bind_problem(const KeyBind& bind);

// A language the game's text is in (Godot's and Unity's string tables):
// `code` ("en", "fr", "pt_br"), the `name` the player picks it by
// ("Français"), and its strings by key ("menu.resume", "line.ilsa.hello").
// A game's UI shows one with "{#key}" in its text, its subtitles and toasts
// too; the first language is the game's own, what a key another language
// leaves out shows in. Text may hold values itself ("and {n} more").
struct Language {
    std::string code;
    std::string name;
    std::map<std::string, std::string, std::less<>> strings;
    bool operator==(const Language&) const = default;
};
inline constexpr usize k_max_languages = 32;
inline constexpr usize k_max_language_strings = 16384;
inline constexpr usize k_max_string_key = 96;    // bytes: lower-case letters, digits, '_', '.', '-'
inline constexpr usize k_max_string_text = 2048; // bytes of UTF-8 (new lines allowed, no other control characters)
inline constexpr usize k_max_language_name = 48;
// What is wrong with a code (1 to 16 lower-case letters, digits and '_'), a key, a text, a name (empty: nothing).
std::string language_code_problem(std::string_view code);
std::string string_key_problem(std::string_view key);
std::string string_text_problem(std::string_view text);
std::string language_problem(const Language& language); // all of its own (not whether its code is taken)

// A typeface of the game's UI: a font file of the game's by the `name` a
// screen's widget asks for it ("font": "title"). The one named "text" is what
// everything with no font named is written in, instead of the engine's own.
struct UiFont {
    std::string name;
    std::string path; // of a .ttf, .otf or .ttc, as a mesh's
    bool operator==(const UiFont&) const = default;
};
inline constexpr usize k_max_ui_fonts = 8;
inline constexpr usize k_max_ui_font_name = 32; // bytes: lower-case letters, digits and '_'
inline constexpr std::string_view k_text_font = "text";
std::string ui_font_problem(const UiFont& font); // (empty: nothing; not whether the file is there)

// A trigger zone (Godot's Area3D, s&box's trigger): a box or a sphere in the
// world that runs commands when something goes in (`on_enter`) or comes out
// (`on_exit`) while the world is played: a door that opens as the player
// nears, a toast in a cave, a cutscene at a ridge. What it watches (`who`):
// the player; bodies physics moves (dynamic entities); people; or the
// entities listed in `entities` (a giant, a cart). `once`: it fires its enter
// once a play; `cooldown`: seconds before it may enter again. A command is as
// a key's (KeyBind): a command's name and its args as JSON text; who runs it
// holds it to what a game may run.
enum class TriggerShape : u8 { box, sphere };
enum class TriggerWho : u8 { player, bodies, people, entities };
const char* to_string(TriggerShape shape);
const char* to_string(TriggerWho who);
std::optional<TriggerShape> trigger_shape_from_string(std::string_view name);
std::optional<TriggerWho> trigger_who_from_string(std::string_view name);
struct TriggerAction {
    std::string command;
    std::string args = "{}";
    bool operator==(const TriggerAction&) const = default;
};
inline constexpr usize k_max_triggers = 1024;
inline constexpr usize k_max_trigger_actions = 8;      // each of on_enter and on_exit
inline constexpr usize k_max_trigger_entities = 64;
inline constexpr float k_max_trigger_size = 100000.0f; // metres across
struct TriggerZone {
    std::string name; // unique in the scene
    TriggerShape shape = TriggerShape::box;
    DVec3 position{};
    float yaw_degrees = 0.0f;           // a box turned about up
    Vec3 size{2.0f, 2.0f, 2.0f};        // a box's sides, metres (a sphere: size.x across)
    TriggerWho who = TriggerWho::player;
    std::vector<u64> entities;          // with who = entities: their ids
    std::vector<TriggerAction> on_enter;
    std::vector<TriggerAction> on_exit;
    bool enabled = true;
    bool once = false;
    float cooldown = 0.0f; // seconds, 0 to 3600
    // True: its commands run for each thing that goes in and comes out.
    // False: as a group (a door): on_enter as the first goes in, on_exit
    // as the last comes out.
    bool each = true;
    bool operator==(const TriggerZone&) const = default;
};
// What is wrong with one (empty: nothing): a name of 1 to k_max_name_bytes
// on one line, a size of at least 0.001 and at most k_max_trigger_size, a finite place, actions'
// commands and args as a key's, at most k_max_trigger_actions each, at most
// k_max_trigger_entities ids (each once; some when it watches entities),
// a cooldown of 0 to 3600.
std::string trigger_problem(const TriggerZone& zone);
// Whether `point` is inside the zone.
bool trigger_contains(const TriggerZone& zone, const DVec3& point);

// A use point (s&box's use, Godot's interaction area): a spot in the world
// the player can use while the world is played. Within `reach` of the
// player's eyes and (with `look`) looked at, the game shows its `label`
// beside the player's use key ("[E] open the gate"); the key pressed runs
// its `actions` (each as a trigger zone's: what a game may run). With
// `entity`, `position` is in that entity's own space (a handle on a door
// that swings, a lever on a cart) and the point goes with the entity where
// it is drawn; an action's "$other" is that entity. `label` may hold keys of
// the game's languages ("{#use.gate}"). `once`: used once a play;
// `cooldown`: seconds before it may be used again. `through_walls` false:
// not while something solid stands between the eyes and it.
inline constexpr usize k_max_uses = 1024;
inline constexpr usize k_max_use_label = 80; // bytes
struct UsePoint {
    std::string name; // unique in the scene
    DVec3 position{};
    u64 entity = 0;   // 0: none (position is the world's)
    float reach = 2.0f; // metres from the eyes, 0.1 to 1000
    std::string label;
    std::vector<TriggerAction> actions;
    bool enabled = true;
    bool once = false;
    float cooldown = 0.0f; // seconds, 0 to 3600
    bool look = true;
    bool through_walls = false;
    bool operator==(const UsePoint&) const = default;
};
// What is wrong with one (empty: nothing): a name as a zone's, a finite
// place, a reach of 0.1 to 1000, a label of at most k_max_use_label bytes on
// one line, at most k_max_trigger_actions actions as a key's, a cooldown of
// 0 to 3600.
std::string use_problem(const UsePoint& point);

// A way for walkers the ground does not give (nav/nav.h's links): from one
// point to another, a jump over a gap, a drop off a ledge, a climb. Its ends
// are where one stands (the ground's height there is what counts; y is for
// whoever draws it).
enum class NavLinkKind : u8 { jump, drop, climb };
const char* to_string(NavLinkKind kind);
std::optional<NavLinkKind> nav_link_kind_from_string(std::string_view text);
inline constexpr usize k_max_nav_links = 4096;
inline constexpr float k_max_nav_link_length = 64.0f; // metres between its ends, over the ground
inline constexpr float k_max_nav_link_cost = 10000.0f;
struct NavLink {
    std::string name; // unique in the scene
    DVec3 from{};
    DVec3 to{};
    bool both_ways = false; // a drop is one way as made; a jump or a ladder is often both
    NavLinkKind kind = NavLinkKind::jump; // how a walker crosses: a hop in an arc, a step off and a fall, straight up or down at a climb's pace
    float cost = 0.0f;   // metres on top of its length: how much rather a walker walks round (0 to k_max_nav_link_cost)
    bool enabled = true; // off: as if it were not there (a drawbridge up)
    // Several walkers may be over it at once (a wide gap any number leap). False: one at a time, the rest wait
    // their turn at its start (a ladder, a rope, a plank).
    bool together = false;
    // The clip a walker's character plays while it crosses, by name in its own file (up to
    // k_max_name_bytes, on one line). Empty: the clip named as the way it crosses (jump, drop or
    // climb) if its file has one. A file with no such clip plays none: it is moved as it stood.
    std::string clip;
    bool operator==(const NavLink&) const = default;
};
// What is wrong with one (empty: nothing): a name of 1 to k_max_name_bytes on
// one line, finite ends within 1e8 no more than k_max_nav_link_length apart
// over the ground and at least a metre, a cost of 0 to k_max_nav_link_cost,
// a clip name of at most k_max_name_bytes on one line.
std::string nav_link_problem(const NavLink& link);

// A character's animations made after it, in files of their own (Character
// Creator's "Motion" export, a walk from elsewhere): each file's clips are
// added to the character's, joint by joint by name (the editor's
// add_animations). `mesh` is the character's skinned file, as Entity::mesh
// names it; `files` the animation files, each once, in the order added.
struct CharacterAnimations {
    std::string mesh;
    std::vector<std::string> files;
    bool operator==(const CharacterAnimations&) const = default;
};
inline constexpr usize k_max_animated_characters = 1024;  // characters with files of animations, in a scene
inline constexpr usize k_max_character_animation_files = 256; // files a character
// What is wrong with a scene's list (empty: nothing): each a character
// once, sorted by `mesh`, its paths 1 to k_max_mesh_path_bytes, its files 1
// to k_max_character_animation_files, each once. (Whether the files are
// there and hold clips is for whoever reads them.)
std::string character_animations_problem(const std::vector<CharacterAnimations>& list);

// The weather (weather.h for presets, blending and the light it gives):
// clouds, wind, fog and haze. A scene with none keeps the flat sky colours
// of its Lighting; with one, the sky is an atmosphere the sun shines
// through, with clouds that drift on the wind and shade the ground.
struct Weather {
    float cloud_cover = 0.35f;      // 0 clear to 1 overcast: how much of the sky the clouds fill
    float cloud_density = 0.5f;     // 0 to 1: how thick they are (light and dark)
    float high_clouds = 0.3f;       // 0 to 1: thin ice cloud far above the rest (long wisps)
    float rainbow = 1.0f;           // 0 to 1: how plain the rainbow is where rain falls in sunlight (0: none)
    float aurora = 0.0f;            // 0 to 1: the northern lights in the night sky (0: none; faint and low in the north to overhead)
    float cloud_base = 1500.0f;     // metres above 0, 100 to 10000
    float cloud_thickness = 1500.0f; // metres, 100 to 10000
    float cloud_scale = 1.0f;       // 0.25 to 4: the clouds' size (1: about 3 km across)
    float wind_direction_degrees = 90.0f; // where it blows to, compass (0 = north = -Z, 90 = east = +X)
    float wind_speed = 10.0f;       // metres a second, 0 to 200 (moves the clouds)
    float fog_density = 0.0f;       // 0 to 1: at 1 a dense ground fog hides things about 15 m away (0.6: about 85 m)
    float fog_height = 200.0f;      // metres, 1 to 10000: the fog thins by half each this much higher
    float haze = 1.0f;              // 0 to 10: dust and moisture in the air (paler sky, redder sun)
    // 0 to 1: dust or sand blown through the air: 0.2 hides things about 2.9 km away, 0.5 about 460 m, 1
    // (a sandstorm's heart) about 115 m; it dims and reddens the sun. Rain washes most of it out.
    float dust = 0.0f;
    float precipitation = 0.0f;     // 0 to 1: how hard it rains or snows
    float temperature = 10.0f;      // degrees Celsius, -50 to 50: snow below about 0, rain above 2
    // 0 to 1: thunderstorms standing round the horizon (towers with anvils,
    // rain under them, lightning), the 12 nearest out to 120 km; 0 none, 1 one in
    // about every third 24 km square (weather.h storm_cells).
    float storms = 0.0f;
    // 0 to 1: how much the weather changes on its own (weather.h
    // changing_weather): 0 it stays as set; above, it wanders from these
    // values towards clearer or wetter spells and back (rain, storms; snow
    // when cold), longer spells and smaller swings the lower it is.
    float changes = 0.0f;
    // The ground as the scene starts (what has fallen before): 0 to 1. The
    // editor then wets, dries, covers and melts it as the weather goes on.
    float wetness = 0.0f;
    float snow_cover = 0.0f;
    float ice = 0.0f; // still water frozen over (0 open, 1 all of it)
    float sea_ice = 0.0f; // the sea's (0 open water, floes between, 1 closed from shore to shore)
    // 0 to 1: a deep freeze over whatever weather it is (a switch: 1 on; between, blending in): the air at
    // k_extreme_cold or below, so what falls is snow, and water freezing over in minutes, not hours.
    float extreme_cold = 0.0f;
    // What the land's dust looks like (linear, 0 to 1 each): sand here; red earth, grey ash.
    Vec3 dust_color{0.72f, 0.5f, 0.29f};
    // Metres above 0 the weather stands on, -10000 to 10000: its clouds,
    // thunderstorms, fog and snow in the air are measured up from here, not
    // from 0 (a mountain pass at 2000 m: 2000, or its fog, drifts and
    // blizzard thin out to nothing below the pass and its clouds sit under it).
    float ground_level = 0.0f;
    bool operator==(const Weather&) const = default;
};

// A body of water (water.h for the queries): a lake (a level inside its
// shore), a river (a strip down its path, its level and width per point)
// or the sea (a level everywhere: the shore is where the ground rises over
// it). Bodies never move the ground: carve their beds with the terrain
// brushes.
enum class WaterKind : u8 { lake, river, sea };

struct RiverPoint {
    double x = 0.0; // metres
    double z = 0.0;
    float width = 10.0f; // metres across
    float level = 0.0f;  // the surface's height here (metres)
    bool operator==(const RiverPoint&) const = default;
};

struct WaterPoint {
    double x = 0.0;
    double z = 0.0;
    bool operator==(const WaterPoint&) const = default;
};

// --- People (living-world plan LW1; people.h checks them) --------------------
//
// The people who live in the world: thousands of small records kept by the
// scene or the world, not by cells (they cross cells). The editor makes the
// few near the camera real characters (an entity apiece) and keeps the rest
// as records. Here: who they are and where they start; where each is while
// the world runs is the simulation's, kept by game saves.

// A spot people go to: a home, a workplace, a bench. `tags` say what it is
// for ("home", "work", "rest": any words; routines ask for places by tag).
constexpr usize k_max_places = 65536;
constexpr usize k_max_place_tags = 8;
constexpr usize k_max_tag_bytes = 32;
struct Place {
    std::string name; // unique in the scene, 1 to k_max_name_bytes
    DVec3 position;   // metres; its middle, on the ground
    float radius = 1.0f; // metres (0.25 to 1000): anywhere within is there
    float yaw = 0.0f;    // degrees: the way one stands there (a bench's front)
    std::vector<std::string> tags; // each once, 1 to k_max_tag_bytes of lower-case letters, digits and _
    bool operator==(const Place&) const = default;
};

// How a kind of person looks: what the entity drawn for one is given. Many
// people share one, so a crowd costs a few meshes.
constexpr usize k_max_person_looks = 1024;
// What people of a look show while they do an activity of their routine
// (RoutineEntry::activity) where it has them be: `clip` of the look's file
// plays instead of the motion matching (which takes over again when they
// walk). An activity the look names no clip for shows as standing.
constexpr usize k_max_look_activities = 32;
constexpr usize k_max_look_tints = 16;
struct LookActivity {
    std::string activity; // 1 to k_max_tag_bytes of a-z, 0-9 and _ (as a routine's)
    std::string clip;     // 1 to k_max_name_bytes
    float speed = 1.0f;   // 0.01 to k_max_animation_speed
    bool loop = true;     // (once: its last pose is held)
    bool operator==(const LookActivity&) const = default;
};
struct PersonLook {
    std::string name; // unique in the scene, 1 to k_max_name_bytes
    std::string mesh; // a skinned glTF/GLB file (as Entity::mesh)
    float height = 1.0f; // the entity's scale, all axes (0.1 to 10)
    Material material;
    std::vector<PartLook> parts; // as Entity::parts
    Hair hair;
    std::vector<std::string> matched; // the clips it is motion matched among (as EntityAnimation::matched; empty: {"*"})
    std::vector<LookActivity> activities; // each activity once (at most k_max_look_activities)
    // The base colours its people come in (linear, 0 to 1; at most k_max_look_tints): each person has
    // one of them by its seed, in place of `material`'s (people.h: person_tint). None: all the material's.
    std::vector<Vec3> tints;
    // (A member added here: editor PeopleState::update tells what an entity is made from, member by member.)
    bool operator==(const PersonLook&) const = default;
};

// One person. `id` is its own for good (never used again in the scene).
constexpr usize k_max_people = 65536;

// A routine: what the people who have it do through the day (living-world
// plan LW3). Each entry begins at an hour and holds until the next (the
// last holds over midnight until the first), and says what one does then
// and where: where it is, at its home, at a named place, or at a place
// with a tag (each person its own: the nearest to its home).
constexpr usize k_max_routines = 1024;
constexpr usize k_max_routine_entries = 24;
enum class RoutineAt : u8 { stay, home, place, tag };
struct RoutineEntry {
    float from = 0.0f;    // the hour it begins (0 to under 24), rising through the list
    std::string activity; // what one does then: a word as a place's tag is ("sleep", "work")
    RoutineAt at = RoutineAt::stay;
    std::string name;     // place: a Place's name; tag: a place's tag; else empty
    float speed = 1.4f;   // metres a second going there (0.1 to 20)
    bool operator==(const RoutineEntry&) const = default;
};
// What one with the routine does while alarmed (LW5c: by what it heard or
// saw) instead of what the hour says: the last of these whose `over` its
// alarm is at or over. Calm again, it does what the hour says.
constexpr usize k_max_routine_alarms = 8;
struct RoutineAlarm {
    float over = 0.5f; // the alarm (over 0, to 1) at or over which it holds, rising through the list
    RoutineEntry does; // as an entry of the day's (its `from` is not used: 0)
    bool operator==(const RoutineAlarm&) const = default;
};
struct Routine {
    std::string name; // unique in the scene, 1 to k_max_name_bytes
    std::vector<RoutineEntry> entries; // 1 to k_max_routine_entries
    std::vector<RoutineAlarm> alarmed; // at most k_max_routine_alarms
    bool operator==(const Routine&) const = default;
};
// A behaviour: what the people who have it do as things happen to them
// (living-world plan LW6), as a small state machine. One with it is in one
// of its states (the first, to begin with). A state says what one does
// while in it (as a routine's entry does: an activity, and stay, home, a
// place or a tag, at a speed; or nothing of its own, and then its routine
// says, the hour's entry or an alarmed one), and has transitions: each
// names another state, and is taken when all its conditions hold (the
// first such, in the order written).
constexpr usize k_max_behaviours = 256;
constexpr usize k_max_behaviour_states = 16;
constexpr usize k_max_behaviour_transitions = 8;
constexpr usize k_max_behaviour_conditions = 4;
enum class BehaviourWhen : u8 {
    alarm_over,  // its alarm is at or over `value` (over 0, to 1)
    alarm_under, // its alarm is under `value` (over 0, to 1)
    sensed,      // what alarmed it most of late is of `kind` (shot, impact, blast, splash, voice, other, sight)
    arrived,     // it is where the state sent it (or the state sends it nowhere)
    failed,      // it could not be sent where the state says
    after,       // it has been in the state `value` seconds (of the simulation's; over 0, to a day's 86400)
    hour,        // the time of day is from `value` to `until` (hours, 0 to under 24; over midnight when until is the less)
};
struct BehaviourCondition {
    BehaviourWhen when = BehaviourWhen::arrived;
    float value = 0.0f; // alarm_over, alarm_under, after, hour: see above; else 0
    float until = 0.0f; // hour: when it ends; else 0
    std::string kind;   // sensed: one of the kinds (people.h sensed_kind_ok); else empty
    bool operator==(const BehaviourCondition&) const = default;
};
struct BehaviourTransition {
    std::string to;                             // a state of the behaviour (not the one it is in)
    std::vector<BehaviourCondition> conditions; // 1 to k_max_behaviour_conditions: all must hold
    bool operator==(const BehaviourTransition&) const = default;
};
struct BehaviourState {
    std::string name;  // unique in the behaviour: a word as a place's tag is
    bool own = false;  // it says what one does itself (`does`); else the person's routine says
    RoutineEntry does; // own: as a routine's entry (its `from` is not used: 0); else as made
    std::vector<BehaviourTransition> transitions; // at most k_max_behaviour_transitions
    bool operator==(const BehaviourState&) const = default;
};
struct Behaviour {
    std::string name;                   // unique in the scene, 1 to k_max_name_bytes
    std::vector<BehaviourState> states; // 1 to k_max_behaviour_states; one begins in the first
    bool operator==(const Behaviour&) const = default;
};
// The people a mod brings (mods.h) have ids of their own, from
// k_mod_person_base on: a range for each mod's slot, so the world's own
// people (ids under the base) and other mods' never meet them, and a mod's
// people keep their ids whatever else is on.
constexpr PersonId k_mod_person_base = PersonId{1} << 30;
constexpr u32 k_max_mod_slots = 512;
constexpr u32 k_max_mod_people = 65535; // one mod's, numbered from 1 in its file
constexpr PersonId mod_person_id(u32 slot, u32 number) { return k_mod_person_base + slot * (k_max_mod_people + 1) + number; }
static_assert(mod_person_id(k_max_mod_slots - 1, k_max_mod_people) == (PersonId{1} << 30) + (PersonId{1} << 25) - 1);
struct Person {
    PersonId id = 0;
    std::string name;    // at most k_max_name_bytes; need not be unique
    std::string look;    // a PersonLook's name
    std::string home;    // a Place's name ("" for none)
    std::string routine; // a Routine's name ("" for none: it stays where it is)
    std::string behaviour; // a Behaviour's name ("" for none: its routine alone says what it does)
    DVec3 position;      // where it starts (metres)
    float yaw = 0.0f;    // degrees
    u32 seed = 0;        // what tells it apart from others of its look (tint, pace)
    bool operator==(const Person&) const = default;
};

// --- Routes (living-world plan LW2; routes.h checks them) --------------------
//
// The world's roads and paths as a coarse graph: nodes (points on the
// ground) and links between them (walked both ways). People far from the
// camera travel along it by the clock; near, they walk the ground itself
// from node to node. Kept by the scene or the world, not by cells.
using RouteNodeId = u32; // 0: none
constexpr usize k_max_route_nodes = 65536;
constexpr usize k_max_route_links = 262144;
struct RouteNode {
    RouteNodeId id = 0; // its own for good (never used again in the scene)
    DVec3 position;     // metres, on the ground
    bool operator==(const RouteNode&) const = default;
};
enum class RouteKind : u8 { path, road }; // a road is quicker going (nav/route.h: RouteSettings)
struct RouteLink {
    RouteNodeId a = 0, b = 0; // a < b, both nodes there; a pair once
    float width = 2.0f;       // metres (0.5 to 100)
    RouteKind kind = RouteKind::path;
    bool operator==(const RouteLink&) const = default;
};
struct Routes {
    std::vector<RouteNode> nodes; // by rising id
    std::vector<RouteLink> links; // by rising (a, b)
    RouteNodeId next_id = 1;      // one past the last id any node here ever had
    bool operator==(const Routes&) const = default;
};

constexpr usize k_max_waters = 256;
constexpr usize k_max_water_points = 4096;
constexpr float k_most_water_bed = 50.0f; // Water::bed_depth at most (metres)

struct Water {
    std::string name; // unique in the scene
    WaterKind kind = WaterKind::lake;
    float level = 0.0f;               // lake and sea: the surface's height (metres)
    std::vector<WaterPoint> outline;  // lake: its shore in order (3 or more points; the water is inside)
    std::vector<RiverPoint> path;     // river: down its middle, upstream first (2 or more points)
    float flow = 1.0f;                // river: metres a second downstream (0 to 20)
    Vec3 color{0.02f, 0.06f, 0.07f};  // what it scatters back (its colour seen deep), 0 to 1
    Vec3 absorption{0.45f, 0.09f, 0.065f}; // light lost a metre through it, per channel (clear water: red first)
    float turbidity = 0.1f;           // 0 clear to 1 muddy: how much light it scatters back
    float waves = 1.0f;               // 0 still to 4: how high the wind raises its waves
    float litter = 0.3f;              // lake and river: leaves and twigs afloat on it, 0 none to 1 as under trees in autumn
    bool visible = true;              // hidden: not there (not drawn, nothing floats)
    bool from_recipe = false;         // made by the ground recipe's rivers (made again when it changes)
    float bed_depth = 0.0f;           // lake and river: how deep (metres) the editor keeps its bed dug, and its banks; 0: its ground is its author's
    bool operator==(const Water&) const = default;
};

// What changed in a scene since its last take_changes().
struct SceneChanges {
    // Entities added, removed or handed out by Scene::modify, oldest first
    // (an id may be listed more than once, and may be gone by now).
    std::vector<EntityId> ids;
    // Everything may have changed: the list was cleared, or it grew too
    // long to be worth keeping.
    bool all = false;
};

class Scene {
public:
    Scene() = default;
    // A copy or a moved-to scene is a new scene: all changed, new identity.
    Scene(const Scene& other);
    Scene(Scene&& other) noexcept;
    Scene& operator=(const Scene& other);
    Scene& operator=(Scene&& other) noexcept;
    ~Scene() = default;

    // Adds `entity` and returns its id (0, adding nothing, once all 2^52 - 1
    // ids have been handed out). Id 0 gets a new id; a non-zero id
    // (restoring a deleted entity, loading) must be unused. `at` is its
    // place in the entity list (default: the end). One standing for a
    // person (Entity::person) takes that person's entity id and goes after
    // all others whatever `at` (0, adding nothing, when it is there already);
    // the order among those is not kept (one of the scene's own added at the
    // end takes the first one's place, which goes last: nothing else moves).
    EntityId add(Entity entity, std::optional<usize> at = std::nullopt);
    // Returns the removed entity and where it was, for undo.
    struct Removed {
        Entity entity;
        usize index = 0;
    };
    std::optional<Removed> remove(EntityId id);
    // Many at once, in one pass (a forest felled in one command). Ids that
    // are not in the scene are skipped. The result is in list order.
    std::vector<Removed> remove_many(std::span<const EntityId> ids);
    // Puts back what remove_many returned, each at its old place.
    void restore_many(std::vector<Removed> removed);

    const Entity* find(EntityId id) const;
    // Guests: something made elsewhere (a prop a road's rule stands) that is here as an entity is for as long as
    // whoever put it wants: told of in take_changes, solid and breakable, but in no list, not found by `find` (so no
    // command takes it for an entity it may change or save), not saved, copied or modified. Its id is one of theirs
    // (is_guest); put again, it is changed.
    void put_guest(Entity guest);
    bool remove_guest(EntityId id);
    const std::unordered_map<EntityId, Entity>& guests() const { return m_guests; }
    // An entity, or a guest here now: for what acts on whatever stands there (physics, marks, fire).
    const Entity* find_here(EntityId id) const;
    // The entity, to change: marks it changed (see take_changes), so call
    // it only to change it.
    Entity* modify(EntityId id);
    // In creation order (the outliner's order).
    const std::vector<Entity>& entities() const { return m_entities; }
    usize size() const { return m_entities.size(); }
    // Goes up whenever entities are added, removed or moved in the list (not when one is changed): an index
    // into entities() kept from before means another entity once it moves. A copy counts afresh (identity).
    u64 list_edits() const { return m_list_edits; }
    // How many are the scene's own: those not standing for people, which
    // come first in the list (and are what is saved).
    usize authored() const;
    void clear(); // entities only; lighting, kits, terrain and scatter are kept

    // What a game does to the entities while it is played, taken back after. keep_entities(true): each
    // entity added, changed or removed from now on is kept as it was before the first time (false: what
    // follows is not; what is kept stays; `by_game`: counted in entities_by_game). take_back_entities puts all of them as they were, in
    // their places, and forgets them; forget_entities only forgets. Cost: one copy for each entity
    // touched, however often. Not those standing for people or guests; a copied or assigned scene keeps none.
    void keep_entities(bool on, bool by_game = true) {
        m_keeping = on;
        m_keeping_games = by_game;
    }
    void take_back_entities();
    void forget_entities();
    // What is kept, to put back another time (and again): the entities as they were before they were touched.
    struct Kept {
        std::optional<Entity> before; // none: it was not there
        bool by_game = false;
        bool taken = false;           // it was taken away (else one not here streamed out, as authored)
    };
    struct Journal {
        std::unordered_map<EntityId, Kept> kept;
        std::vector<EntityId> order; // the list's before the first was taken away
    };
    Journal take_journal(); // (and keeps no more)
    void put_back(Journal journal);
    usize entities_kept() const { return m_kept.size(); }
    usize entities_by_game() const { return m_kept_by_game; } // of those, the ones the game itself touched
    bool game_touched() const { return m_game_touched; }      // ever since keep_entities, also what is gone again
    bool made_by_game(EntityId id) const; // it was not there before
    std::vector<EntityId> ids_by_game() const; // them, by id (not in the scene: it took them away)

    // Hands over what changed since the last call (kits, lighting and the
    // meshes entities name are not tracked: compare those). A scene
    // made, copied or assigned starts as "all changed".
    SceneChanges take_changes();
    // What the next take_changes() would hand over, left there (for a
    // follower that must catch up between frames: a command's answer).
    const SceneChanges& untaken_changes() const { return m_changes; }
    // Tells apart scenes (a copy or an assignment is a new scene), so a
    // follower of take_changes knows when to start over.
    u64 identity() const { return m_identity.value; }

    Lighting lighting;
    // By name, in creation order. Names are unique (the commands and
    // load_scene keep them so).
    std::vector<Kit> kits;
    const Kit* find_kit(std::string_view name) const;
    // What a placement is made of: its kit, as it breaks (cut_for); null: the scene has no such kit.
    const Kit* kit_of(const Entity& placement) const;
    // By name, in creation order; names unique (prefab.h).
    std::vector<Prefab> prefabs;
    const Prefab* find_prefab(std::string_view name) const;
    Prefab* find_prefab(std::string_view name);
    Kit* find_kit(std::string_view name);
    // The ground (terrain.h): it tracks its own changes (Terrain::take_changes).
    Terrain terrain;
    // What is strewn over the ground (scatter.h), by name, in order (not
    // tracked: compare).
    std::vector<ScatterLayer> scatter;
    // The graphs layers' subgraph nodes run, by name, in order (not tracked: compare).
    std::vector<ScatterSubgraph> scatter_graphs;
    // How the ground is made from height maps (ground_recipe.h): steps in order (not tracked:
    // compare). The terrain's tiles hold what it made, with what was shaped by hand on top.
    GroundRecipe recipe;
    // None: the flat sky of `lighting` (not tracked: compare).
    std::optional<Weather> weather;
    // The time of day the scene starts at (not tracked: compare).
    Clock clock;
    // Where a new game begins (none: wherever the view is; not tracked: compare).
    std::optional<PlayerStart> player_start;
    // How far down the player may fall while playing (none: no end; not tracked: compare).
    std::optional<FallLimit> fall_limit;
    Destruction destruction; // (not tracked: compare)
    RunSettings run;         // (not tracked: compare)
    GameRules game_rules;    // (not tracked: compare)
    // Camera rigs, by name in the order made (not tracked: compare).
    std::vector<CameraRig> camera_rigs;
    // Keys that run commands while playing, by key (sorted), one a key, at
    // most k_max_key_binds (not tracked: compare).
    std::vector<KeyBind> key_binds;
    // The languages the game's text is in, the game's own first, at most k_max_languages (not
    // tracked: commands that change them count `languages_revision` up, so who follows them
    // compares that and the scene's generation, not every string, each frame).
    std::vector<Language> languages;
    u64 languages_revision = 0; // (not saved)
    // The game UI's typefaces, at most k_max_ui_fonts, each name once (not tracked: compare; the revision
    // counted up when one is set, its file maybe another under the same path).
    std::vector<UiFont> ui_fonts;
    u64 ui_fonts_revision = 0; // (not saved)
    // Trigger zones, by name in creation order (not tracked: compare).
    std::vector<TriggerZone> triggers;
    // Use points, by name in creation order (not tracked: compare).
    std::vector<UsePoint> uses;
    std::vector<NavLink> nav_links;
    // Characters' animations in files of their own, by mesh (sorted), each
    // once. Changed only by set_character_animations, which gives the list
    // a stamp no list has had before (copies keep theirs; an empty list
    // never set has 0): equal stamps, the same list, so one who follows it
    // compares stamps, not lists, each frame.
    const std::vector<CharacterAnimations>& character_animations() const { return m_character_animations; }
    void set_character_animations(std::vector<CharacterAnimations> list);
    u64 character_animations_stamp() const { return m_character_animations_stamp; }
    // Lakes, rivers and the sea (water.h), by name, in order (not tracked: compare).
    std::vector<Water> water;
    // The people who live here (people.h), their looks and the places they
    // go to, in order (not tracked: compare). `next_person_id`: one past
    // the last id any person here ever had (but mods' people: theirs are from k_mod_person_base on).
    std::vector<Place> places;
    std::vector<PersonLook> person_looks;
    std::vector<Person> people;
    PersonId next_person_id = 1;
    // What people do through the day (people.h), by name, in order (not tracked: compare).
    std::vector<Routine> routines;
    // How people behave as things happen (people.h), by name, in order (not tracked: compare).
    std::vector<Behaviour> behaviours;
    // The roads and paths people travel by (routes.h; not tracked: compare).
    Routes routes;
    // Particle looks and effects (effects.h), by name, in order (not tracked: compare).
    std::vector<ParticleLook> particle_looks;
    std::vector<Effect> effects;
    // Cutscenes (cutscene.h), by name, in order, at most k_max_cutscenes (not tracked: compare).
    std::vector<Cutscene> cutscenes;
    // Sounds played round and round from places, and places' reverb (soundscape.h), by name in
    // creation order, at most k_max_sound_emitters and k_max_reverb_zones (not tracked: compare).
    std::vector<SoundEmitter> sound_emitters;
    std::vector<ReverbZone> reverb_zones;
    // Places with a look of their own (look_zone.h), by name in creation order, at most
    // k_max_look_zones (not tracked: compare).
    std::vector<LookZone> look_zones;
    // Modular building sets (building_set.h), by name in creation order, at most
    // k_max_building_sets (not tracked: compare).
    std::vector<BuildingSet> building_sets;
    // Living buildings (building.h), in the order made, at most k_max_buildings (not tracked: compare).
    std::vector<Building> buildings;
    // Models made in the editor (model.h), by name in creation order, at most k_max_models (not tracked: compare).
    std::vector<Model> models;
    // Places with a weather of their own (weather_zone.h), by name in creation order (a later one
    // over an earlier where they meet), at most k_max_weather_zones (not tracked: compare).
    std::vector<WeatherZone> weather_zones;
    // The scene's weather is the same everywhere: its zones are kept but none is there.
    bool weather_everywhere = false;
    // How much of the weather gets on the camera's lens (0 none to 1): drops of rain and spray that run down
    // and dry, frost from the edges in in the cold. The view's alone.
    float weather_on_lens = 0.0f;
    // Icicles under what overhangs while snow lies and it freezes, by themselves: how much of their length, 0 none to 1.
    float icicles = 1.0f;

    // Damage kept (damage.h), by cell: copied, saved and loaded with the
    // scene, not undone by itself (commands record it). Setting a cell's
    // marks the kit placements its records name, before and after, as
    // changed (take_changes), so what follows them sees the change.
    const Damage& damage() const { return m_damage; }
    const CellDamage* damage_in(CellCoord cell) const;
    // Replaces the cell's damage (empty: none), sorted (sort_damage).
    // `hold_empty`: an empty one is held as an entry of its own, saying
    // "none here" (an undo for a cell streamed out: what the cell's file
    // holds then gives way to it when the cell comes back, as an entity
    // put back by an undo does).
    void set_damage(CellCoord cell, CellDamage damage, bool hold_empty = false);
    // The record of a kit placement shown (null: none): the game's, else the
    // kept one (of a cell the game holds nothing of); with `placed`, the
    // one made where it is placed now (two cells' files may name it: one
    // kept before it moved, stale).
    // One made of another cut of its kit is stale too.
    const KeptKit* kept_kit(EntityId id, const Transform* placed = nullptr) const;
    // Whether a record's pieces are the pieces its kit has now (a kit cut again has others).
    bool cut_as(const KeptKit& kept) const;
    // Counts every set_damage and set_game_damage (a follower looks over the damage only when it moved).
    u64 damage_edits() const { return m_damage_edits; }
    // The guests damage is kept of, by the cell it is kept in (one of each layer), there now or not.
    template <typename F> void each_kept_guest(F&& f) const {
        for (const auto* index : {&m_kept_kits, &m_game_kits}) {
            for (const auto& [id, cell] : *index) {
                if (is_guest(id)) f(cell, id);
            }
        }
    }

    // The game's damage (a game save's, loaded), by cell: shown over the
    // kept damage (a cell the game holds is the game's, whole), never saved
    // with the scene or the world (save_world's files stay as authored),
    // copied and moved with the scene. Kit placements it names, and those
    // the cell's kept records name (hidden or shown again), are marked
    // changed. Empty: not held (the kept damage shows; a game can break
    // more than the world kept, never less).
    const Damage& game_damage() const { return m_game; }
    const CellDamage* game_damage_in(CellCoord cell) const;
    void set_game_damage(CellCoord cell, CellDamage damage);
    void clear_game_damage();
    // What a cell shows: the game's, else the kept (null: none).
    const CellDamage* shown_damage_in(CellCoord cell) const;

    // The id the next new entity gets.
    EntityId next_id() const { return m_next_id; }
    // A number for the next one's name ("Cube 12"): its id, or while a game makes things one that goes on from there.
    u64 next_number() const { return m_keeping && m_keeping_games ? m_next_id + (m_next_made - k_made_entity_base) : m_next_id; }
    // New ids start at `next` or later (ids of deleted entities stay unused).
    void reserve_ids_below(EntityId next) { m_next_id = next > m_next_id ? next : m_next_id; }

private:
    void reindex(usize from);
    void changed(EntityId id);
    void used(EntityId id) { // (the next new one's is another)
        // (A game's own put back by an undo is one handed out already; a file's own may have any number.)
        const bool made = id >= k_made_entity_base && (id < m_next_made || (m_keeping && m_keeping_games));
        EntityId& next = made ? m_next_made : m_next_id;
        next = std::max(next, id + 1);
    }
    void keep(EntityId id); // before it is changed, added or removed
    void keep_taken(EntityId id);
    void set_layer(Damage& layer, std::unordered_multimap<EntityId, CellCoord>& index, CellCoord cell,
                   CellDamage damage, bool hold_empty);

    // A new value on construction, copy and assignment.
    struct Identity {
        Identity();
        Identity(const Identity&) : Identity() {}
        Identity& operator=(const Identity&);
        u64 value = 0;
    };

    std::vector<CharacterAnimations> m_character_animations;
    u64 m_character_animations_stamp = 0;
    std::vector<Entity> m_entities;
    std::unordered_map<EntityId, usize> m_index; // id -> place in m_entities
    std::unordered_map<EntityId, Entity> m_guests;
    EntityId m_next_id = 1;
    EntityId m_next_made = k_made_entity_base;
    Damage m_damage;
    std::unordered_multimap<EntityId, CellCoord> m_kept_kits; // the cells whose damage holds each kit's records
    Damage m_game;
    std::unordered_multimap<EntityId, CellCoord> m_game_kits;
    u64 m_damage_edits = 0;
    u64 m_list_edits = 0;
    SceneChanges m_changes{{}, true};
    bool m_keeping_games = false;
    bool m_game_touched = false;
    usize m_kept_by_game = 0;
    bool m_keeping = false; // (not copied nor moved with the scene)
    std::unordered_map<EntityId, Kept> m_kept;
    std::vector<EntityId> m_kept_order; // the list's order before the first was taken away
    Identity m_identity;
};

// JSON text, stable key order, with a trailing newline.
std::string save_scene(const Scene& scene);
// A cell's damage on its own (a game save's chunk), with the tile's heights
// when a game's ground is in it (`ground`: samples x samples, as Terrain's),
// and the weather.
std::string save_cell_damage(const CellDamage& damage, const Terrain::Heights* ground = nullptr);
std::string save_weather(const Weather& weather);
// Bodies of water on their own (a game save's: the lakes play left), as a scene's "water".
std::string save_water(std::span<const Water> water);

// A ground recipe's steps on their own, as a scene's "ground_recipe" (the editor's commands take
// and give them so).
// `baked`: false leaves the path steps' baked stretches out (the editor's panel, sending the
// steps back with set_ground_recipe's baked_from, so a long baked road is not text each edit).
std::string save_ground_recipe(const GroundRecipe& recipe, bool baked = true);

struct LoadError {
    std::string message; // what is wrong and where, for people and the AI
};
// A cutscene on its own (JSON text), as one of a scene's "cutscenes" (the
// editor's commands take and give them so), and back: strict, as
// load_scene (unknown keys refused, every value checked); clip and sound
// events are put in time order (equal times kept in the order given).
// `out` is replaced only on success.
std::string save_cutscene(const Cutscene& cutscene);
std::optional<LoadError> load_cutscene(std::string_view text, Cutscene& out);
// Strict, like load_scene; `out` is replaced only on success.
std::optional<LoadError> load_ground_recipe(std::string_view text, GroundRecipe& out);
// Replaces `out` only on success. Unknown keys are errors (typos must not
// silently drop data); missing optional keys take their defaults.
std::optional<LoadError> load_scene(std::string_view text, Scene& out);
// Every kit placement and tree foot must be in `cell`. `ground` (null: a
// chunk with heights is refused) is set to the tile's heights, or none.
std::optional<LoadError> load_cell_damage(std::string_view text, CellCoord cell, CellDamage& out,
                                          std::optional<Terrain::Heights>* ground = nullptr);
std::optional<LoadError> load_weather(std::string_view text, Weather& out);
std::optional<LoadError> load_water(std::string_view text, std::vector<Water>& out);

// --- Worlds streamed by cell ----------------------------------------------------
//
// A world is a folder: world.json (WorldIndex: lighting, kits, the meshes
// its cells use, which cells have a file) and cells/<x>_<z>.cell.json, one
// per cell with entities. Each is text like a scene; the editor loads
// cells around the camera and unloads far ones (editor/src/world_streaming.h).
// A cell's file also holds its terrain tile, if it has one.

struct WorldIndex {
    EntityId next_id = 1; // one past the last id any cell holds
    Lighting lighting;
    std::vector<Kit> kits;
    std::vector<Prefab> prefabs; // (a world's own: mods bring none)
    std::vector<ScatterLayer> scatter;
    std::vector<ScatterSubgraph> scatter_graphs;
    GroundRecipe recipe;
    std::optional<Weather> weather;
    Clock clock;
    std::optional<PlayerStart> player_start;
    std::optional<FallLimit> fall_limit;
    Destruction destruction; // (not tracked: compare)
    RunSettings run;         // (not tracked: compare)
    GameRules game_rules;    // (not tracked: compare)
    std::vector<CameraRig> camera_rigs;
    std::vector<KeyBind> key_binds;
    std::vector<Language> languages;
    std::vector<UiFont> ui_fonts;
    std::vector<TriggerZone> triggers;
    std::vector<UsePoint> uses;
    std::vector<NavLink> nav_links;
    std::vector<CharacterAnimations> character_animations;
    std::vector<Water> water;
    std::vector<Place> places;
    std::vector<PersonLook> person_looks;
    std::vector<Person> people;
    PersonId next_person_id = 1;
    // What people do through the day (people.h), by name, in order (not tracked: compare).
    std::vector<Routine> routines;
    // How people behave as things happen (people.h), by name, in order (not tracked: compare).
    std::vector<Behaviour> behaviours;
    // The roads and paths people travel by (routes.h; not tracked: compare).
    Routes routes;
    std::vector<ParticleLook> particle_looks;
    std::vector<Effect> effects;
    std::vector<Cutscene> cutscenes;
    std::vector<SoundEmitter> sound_emitters;
    std::vector<ReverbZone> reverb_zones;
    std::vector<LookZone> look_zones;
    std::vector<BuildingSet> building_sets;
    // Living buildings (building.h), in the order made, at most k_max_buildings (not tracked: compare).
    std::vector<Building> buildings;
    std::vector<Model> models;
    std::vector<WeatherZone> weather_zones;
    bool weather_everywhere = false; // as Scene::weather_everywhere
    float weather_on_lens = 0.0f;    // as Scene::weather_on_lens
    float icicles = 1.0f;            // as Scene::icicles
    std::vector<std::string> meshes; // imported when the world opens
    std::vector<CellCoord> cells;    // cells that have a file
    // The ground: one sample spacing and material for every tile, and the
    // cells whose file holds a tile (all listed in `cells`).
    u32 terrain_samples = k_default_terrain_samples;
    TerrainMaterial terrain_material;
    std::vector<CellCoord> terrain_cells;
    // The far ground still owed by a save cut short (world/far_ground.h):
    // cells whose level-1 chunk is not written over their tile yet, and
    // level-1 chunks whose level-2 chunk is not. Empty after a full save.
    std::vector<CellCoord> far_owed;
    std::vector<CellCoord> far_owed_2;
    // Cells whose file holds something seen from farther off than cells are loaded from (a
    // giant), and from how many metres (over 0,
    // at most k_max_seen_far): such a cell is loaded while the camera is that near. Each a
    // cell of `cells`, once.
    struct SeenFar {
        CellCoord cell;
        float metres = 0.0f;
        bool operator==(const SeenFar&) const = default;
    };
    std::vector<SeenFar> seen_far;
};
inline constexpr float k_max_seen_far = 65536.0f;

// "<x>_<z>.cell.json", in the world's cells folder.
std::string cell_file_name(CellCoord cell);

// JSON text, stable order (meshes sorted, cells by z then x), trailing newline.
std::string save_world_index(const WorldIndex& world);
// Replaces `out` only on success; strict, like load_scene.
std::optional<LoadError> load_world_index(std::string_view text, WorldIndex& out);

// Entities alone, wherever they stand, as text and back (a game save's: what the game made of them). Strict.
std::string save_entities(std::span<const Entity> entities);
std::optional<LoadError> load_entities(std::string_view text, std::vector<Entity>& out);

// One cell's entities, sorted by id, so an unchanged cell saves the same
// text, and its terrain tile if it has one ("heights", rows of text as in
// a scene; samples x samples of them).
// Its kept damage too, if any ("damage": damage.h), and its tile's paint
// if painted ("paint": hex rows, with heights only).
std::string save_cell(CellCoord cell, std::span<const Entity> entities,
                      const Terrain::Heights* heights = nullptr, const CellDamage* damage = nullptr,
                      const Terrain::Paint* paint = nullptr);
// Replaces `out` and `heights` only on success (`heights` empty when the
// file holds no tile). Every entity must be in `cell` (by position) and
// ids unique in the file; a tile must be `terrain_samples` a side (the
// world's; 0: none may be there). Kits are not checked (the world's index holds them): an
// entity naming a missing kit just draws nothing.
// `damage` (when given) takes the cell's kept damage (empty: none; it is
// read and checked either way). `paint` (when given) takes the tile's
// paint (empty: none).
std::optional<LoadError> load_cell(std::string_view text, CellCoord cell, u32 terrain_samples,
                                   std::vector<Entity>& out, std::optional<Terrain::Heights>& heights,
                                   CellDamage* damage = nullptr, Terrain::Paint* paint = nullptr);
// The same for a cell that must hold no terrain (terrain_samples 0).
std::optional<LoadError> load_cell(std::string_view text, CellCoord cell, std::vector<Entity>& out);

} // namespace giant::world
