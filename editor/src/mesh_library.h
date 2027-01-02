// Imported meshes, by file path. The scene stores only the path of each
// mesh an entity draws; the library imports a file the first time it is
// needed (glTF/GLB to cluster LOD) and hands it to the renderer.
//
// Importing is an asset load, not a scene change: it is not undoable and
// the mesh stays loaded for the session (until reload).
//
// A skinned file (a character) is also kept as one: its skeleton, clips and
// bind-space clusters, which the animation state copies to the renderer for
// each entity it animates (AnimationState). The mesh itself is the file in
// its rest pose, as any other (what entities not animated draw).
//
// A character's animations made after it, in files of their own (the
// scene's world::CharacterAnimations: add_animations), are read here too and
// their clips added to its own, joint by joint by name (anim::retarget: the
// file's turns on her own build). A file is taken only as an animation of
// her rig: its hips and feet named as hers, or half the joints it moves hers.
// An added clip keeps its name unless the character's own clips or an
// earlier file's have it; then it takes its file's name ("walk (walk_02)",
// numbered on only if that is taken too), and it answers to that name
// always (Skinned::find_clip), so taking other files off never loses it.
// A character whose list changes is given a new Skinned (its skeleton and
// clips anew, its body shared: entities animating it pick it up as they do
// a reload); one loaded later gets them as it is imported. Each file is
// read once (kept for the session once it has given a character clips),
// again on reload_animations or when its character is reloaded. Reading is
// done where it is asked for, on the thread that asks (as import is): the
// main thread, for the first add_animations of a file, a scene loaded and a
// reload. Undo and redo read nothing.
#pragma once

#include "cluster_cache.h"
#include "face_wrinkles.h"
#include "giant/anim/player.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/geometry/fracture.h"
#include "giant/geometry/gltf.h"
#include "giant/geometry/soft_parts.h"
#include "giant/render/renderer.h"
#include "giant/world/scene.h"

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <map>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// Which way is up in a material's uvs (`material`'s triangles of `mesh` as
// the file stands them, Y up): degrees from +v toward +u that height grows
// fastest along; NaN when its uvs say nothing of it (no triangles, flat,
// or uvs all in a line). A Character Creator eye's upper lid
// (world::EyeLook::lid_angle).
float uv_up_angle(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 material);

// How far an eye's opening reaches toward its upper lid and away from it: the
// furthest and nearest a shell lying over the opening (`shell`'s triangles; a
// Character Creator eye occlusion shell) comes along the lid's way, `lid_angle`
// degrees from +v toward +u, in uv from the eye's (`eye`'s) centre. The shell is
// set into the eye's uvs by the plane its uvs best map onto its mesh. NaNs when
// either says nothing (no triangles, uvs all in a line).
std::array<float, 2> uv_opening(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 eye,
                                u16 shell, float lid_angle);

class LiveReport;

class MeshLibrary {
public:
    // A skinned file's body: its geometry, which never changes once made
    // (shared by each Skinned of the file: one given new clips keeps it).
    struct SkinnedBody {
        geometry::SkinnedClusterMesh clusters; // bind space, base level
        // The same by part (Mesh::parts, one each in that order; none when
        // the file is drawn whole): what is copied to the renderer for an
        // animated entity then, each with every morph target of `clusters`.
        std::vector<geometry::SkinnedClusterMesh> parts;
    };
    // A skinned file's character, shared by every entity animating it (and
    // kept by them while a reload replaces it). A character given other
    // clips (add_animations) is a new one: its skeleton, clips and the like
    // copied, its body and wrinkles shared.
    struct Skinned {
        anim::Skeleton skeleton;
        std::vector<anim::Clip> clips; // names unique: the file's own, then those added from animation files
        // Per clip, the animation file it was added from ("": the file's own; none past the end:
        // the file's own too), and the name with its file's it answers to as well ("walk (walk_02)").
        std::vector<std::string> clip_files;
        std::vector<std::string> clip_file_names;
        std::vector<float> joint_radius; // per joint, for anim::pose_bounds
        std::vector<anim::BoneCapsule> capsules; // hit shapes round the bones (joint space)
        std::vector<geometry::SoftPart> soft_parts; // buttocks, belly, thighs: sprung by morphs (jiggle.h)
        std::vector<anim::BoneHull> hulls;       // the feet's (toes, heel in), then other bones' (joint space): limb bodies (LimbState)
        std::vector<anim::FootSole> soles;       // the feet's undersides, shoes and all: what their footprints are pressed by
        float thickest_capsule = 0.0f;           // the widest of their radii
        std::vector<Mat4> rest_model;            // each joint's model matrix in the rest pose
        // The radius of a sphere round the character as drawn in its rest pose (model space,
        // by anim::pose_bounds; `clusters` is bind space, which a scaled armature makes another size).
        float rest_radius = 0.0f;
        std::shared_ptr<const SkinnedBody> body; // never null
        const geometry::SkinnedClusterMesh& clusters() const { return body->clusters; }
        const std::vector<geometry::SkinnedClusterMesh>& parts() const { return body->parts; }
        // Its face's expression wrinkles (a Character Creator head with its wrinkle maps); null: none.
        std::shared_ptr<const FaceWrinkles> wrinkles;
        // The clip of that name (else the added clip of that name with its file's), or anim::k_no_clip.
        u32 find_clip(std::string_view name) const;
        // The animation file clip `clip` came from ("": the character's own).
        const std::string& clip_file(u32 clip) const;
    };
    // What an animation file gave a character (Mesh::added_animations).
    struct AddedAnimations {
        std::string file;               // normalised
        std::vector<std::string> clips; // the names its clips took (a name taken already: with the file's)
        usize dropped = 0;              // channels of joints (and morph targets) the character lacks
        std::string error;              // nothing added: why (not read, no clips, not of the character's rig)
        std::vector<std::string> warnings;
    };
    // An animation file as read for its clips.
    struct AnimationFile {
        anim::Skeleton skeleton;
        std::vector<anim::Clip> clips;
        std::vector<std::string> morphs; // the targets its morph weight channels name, by name
        std::vector<std::string> warnings;
    };
    // A file that uses two or more materials is drawn part by part, each
    // part the triangles of one material with that material's look (values
    // and maps); the triangles glTF's default material draws are a part
    // named "" with the default look. Most triangles first.
    // (`name`: the material's, "" for triangles with none; one alike before it in the list
    // makes it "name (2)", "name (3)": every part's name is its own.)
    struct Part {
        std::string name;                      // the material's
        u32 triangles = 0;
        float area = 0.0f;                     // square metres of its triangles, one side
        // Its triangles' box in the mesh's own space (min above max: not known): a flat pane of
        // glass among a wall piece's parts is found by it (scene_render's emit_glass).
        Vec3 box_min{1.0f, 1.0f, 1.0f};
        Vec3 box_max{-1.0f, -1.0f, -1.0f};
        render::MeshId id = render::k_no_mesh; // in its rest pose; k_no_mesh without a renderer
        std::optional<world::Material> material; // the file's look for it; none: the default look
        // The file's material is a cut-out or blended one drawn cut out by its base colour map's
        // alpha (hair cards among them): `material` has its own sides and cut-out.
        bool cut_out = false;
        // A clear shell (blended, its base colour's alpha under 0.4: a cornea over an eye,
        // glass): not drawn, as nothing is blended, unless the entity gives the part a look.
        bool hidden = false;
        // This one is solid and the file's first part cut out or leaves, so the entity's surface is
        // that part's alone: this keeps its file's (a bush's stem is not cut out by its leaves' cutoff).
        bool own_surface = false;
        // The surface (sides, translucency, cut-out, canopy, shadow) the part's file look draws
        // with on an entity whose own is `entity`, into `surface` (only those five fields are
        // written): the entity's, but that a part the file cuts out is cut out at the file's
        // cutoff while the entity has none, and is two-sided if either says so (leaves are lit
        // as the file says while the entity says nothing of them); it casts a
        // shadow only if both the entity and the file's look do. False for a part that came
        // in as hair cards, which keeps the file's whole (nothing is written).
        bool surface_on(const world::Material& entity, world::Material& surface) const {
            if (cut_out && material && material->hair_cards) return false;
            if (own_surface) {
                const world::Material file = material.value_or(world::Material{});
                surface.two_sided = file.two_sided;
                surface.translucency = file.translucency;
                surface.canopy = file.canopy;
                surface.casts_shadow = entity.casts_shadow && file.casts_shadow;
                surface.glow_light = entity.glow_light;
                surface.glow_motion = entity.glow_motion;
                surface.glow_dip = entity.glow_dip;
                surface.glow_speed = entity.glow_speed;
                surface.glow_at_night = entity.glow_at_night;
                surface.alpha_cutoff = file.alpha_cutoff;
                return true;
            }
            const bool cut = cut_out && material;
            // (Leaves the file says so of: lit as leaves whatever the wood they hang on is. And a part whose
            // file gives the colour of the light through it lets it through, where the entity says none.)
            const bool leaf = material && material->canopy > 0.0f;
            const bool lets_through = leaf || (material && material->through_color);
            surface.two_sided = entity.two_sided || ((cut || leaf) && material->two_sided);
            surface.translucency = entity.translucency > 0.0f || !lets_through ? entity.translucency : material->translucency;
            surface.canopy = entity.canopy > 0.0f || !leaf ? entity.canopy : material->canopy;
            surface.casts_shadow = entity.casts_shadow && (!material || material->casts_shadow);
            surface.glow_light = entity.glow_light;
            surface.glow_motion = entity.glow_motion;
            surface.glow_dip = entity.glow_dip;
            surface.glow_speed = entity.glow_speed;
            surface.glow_at_night = entity.glow_at_night;
            surface.alpha_cutoff = entity.alpha_cutoff != 0.0f || !cut ? entity.alpha_cutoff : material->alpha_cutoff;
            return true;
        }
    };
    static constexpr usize k_max_pick_triangles = 20000;
    static constexpr usize k_max_parts = 32; // a file with more materials is drawn whole, with one look
    static constexpr usize k_max_scattered_parts = 8; // (a plant's stem, leaves, flower...; a scattered file with more: whole)
    static constexpr usize k_max_wrinkle_triangles = 400000; // a head with more comes in without expression wrinkles
    // A part of at least this many triangles with a quarter of its corners
    // where it meets other parts (kept at every level of detail) is warned of.
    static constexpr u64 k_seam_warning_triangles = 4096;

    struct Mesh {
        std::string path;                      // normalised, as entities store it
        render::MeshId id = render::k_no_mesh; // k_no_mesh without a renderer
        u32 triangles = 0;                     // in the file
        u32 clusters = 0;
        u32 levels = 0;
        u32 coarsest_triangles = 0; // drawn when the whole mesh is tiny
        // Its box in its own space (min above max: no vertices), and its coarsest triangles (three
        // corners each; none past k_max_pick_triangles): what picking in the viewport tries (viewport_pick.h).
        Vec3 box_min{1.0f, 1.0f, 1.0f};
        Vec3 box_max{-1.0f, -1.0f, -1.0f};
        std::vector<Vec3> pick_triangles;
        float import_seconds = 0.0f;
        u64 serial = 0; // another each time its file is read: the same, and its triangles and looks are the same
        u64 stamp = 0; // of its file's triangles as it was read (cut_stamp); 0 for what no file holds whole
        std::vector<std::string> warnings;
        bool has_uvs = false; // the file has texture coordinates (material maps draw only then)
        // The file's own look: its material with the most triangles (values,
        // and maps: an image inside the file named "<path>#image<N>", one
        // beside it by its path). Entities given this file take it, under
        // the look fields given. Drawn in parts (`parts` below), it is the
        // first part's look, maps and all; drawn whole (one material, or more
        // than k_max_parts), its maps are kept only when it covers three
        // quarters of the mesh. None if the file has no materials, or glTF's
        // default covers most.
        std::optional<world::Material> material;
        bool named_mirror = false; // that material's name says it is a mirror
        u32 file_materials = 0; // materials the file's shown meshes use
        // An FBX with a Character Creator export's JSON beside it that names its materials
        // (cc_character.h): the JSON's "Generation" ("Character Creator" if it gives none).
        // "": not one.
        std::string character_creator;
        // Its parts (empty: drawn whole, `id`, with one look). The first is
        // the one an entity's own look fields are drawn on (`material` is
        // its look, with its maps); the rest take the file's.
        std::vector<Part> parts;
        // How many of the parts a scattered copy draws (scatter items, scattered kits' pieces): the
        // first and those not hidden, while they are at most k_max_scattered_parts. 0: drawn whole
        // as one mesh with one look (no parts, or too many: each is an instance a copy).
        u32 scattered_parts = 0;
        // Scattered in parts, but drawn whole where there is no room for them (a cell placed before
        // the file came, dense kinds run out): whether the first part's maps go on the whole (it
        // covers three quarters of the triangles).
        bool whole_maps = true;
        // The look of a scattered copy's first part (`scattered_parts`), or of the whole drawn as
        // one: as `material` without parts or with them scattered in parts; else the first part's,
        // its maps only when it covers three quarters of the triangles (else they would land on
        // the other parts' uvs).
        std::optional<world::Material> whole_material;
        std::shared_ptr<const Skinned> skinned; // null: not skinned
        // Skinned: its animation files' clips as last added, a file each in the scene's order.
        std::vector<AddedAnimations> added_animations;
        // A skinned file's geometry in the renderer, sent with the import
        // (Renderer::add_skinned_mesh of `skinned->clusters()`, or of each of
        // its parts in their order): never drawn itself, it is what each
        // animated entity's copy is made from (add_skinned_copy), so that
        // the first of a character to be animated costs its frame no upload
        // (43,760 triangles in three parts took 12 ms of one). Empty: not
        // skinned, no renderer, or the renderer refused it (the animation
        // then sends it itself, the first time it is wanted).
        std::vector<render::MeshId> skin_sources;
        // An assembly: its parts' meshes in the renderer (`id` is its merged far mesh, set as the
        // assembly), its placements and parts, and the parts' triangles stored and drawn near.
        std::vector<render::MeshId> assembly_parts;
        u32 assembly_placements = 0;
        u64 assembly_stored_triangles = 0;
        u64 assembly_drawn_triangles = 0;
        // A wood assembly with a trunk an axe can cut (geometry/chop.h): the meshes that draw it
        // notched and chopped down, made with it (each a mesh of its own in the library, named
        // "<path>#chop/<what>"). Null: not one.
        struct Chop {
            float height = 0.0f; // the cut, metres over its foot (its own space)
            float radius = 0.0f; // the trunk's there
            Vec3 center{};       // the trunk's middle there (the notch's band turns about it)
            const Mesh* open = nullptr;       // the assembly, its trunk without the notch's band
            const Mesh* top = nullptr;        // the assembly above the cut (what falls)
            const Mesh* stump = nullptr;      // the trunk below the cut
            const Mesh* stump_face = nullptr; // its flat top (cut wood)
            const Mesh* top_face = nullptr;   // the fallen trunk's flat foot (cut wood)
            const Mesh* stump_splinters = nullptr; // the same two ends where a blow snapped it
            const Mesh* top_splinters = nullptr;
            // Down, its trunk broken again (sim::FallenTree::broken) at `break_at`, metres over its
            // foot: the assembly above that, the assembly between the cut and that (with the stump:
            // all of the lower trunk), and their splintered ends. 0 and null: it has no fit height.
            float break_at = 0.0f;
            const Mesh* crown = nullptr;
            const Mesh* butt = nullptr;
            const Mesh* crown_splinters = nullptr;
            const Mesh* butt_splinters = nullptr;
            const Mesh* log = nullptr;        // a log's side, 1 in radius and length (scaled to each log)
            const Mesh* log_face = nullptr;   // its two flat ends (cut wood)
            // The notch's band by stage (the first stage first) and the wood its wedge shows. `turns`
            // 1: made opening toward +Z and turned about `center` to where the blows came from.
            // More (a trunk not round: a band follows its outline): as many again for each step
            // of yaw, 2 pi / turns apart, [turn * stages + stage]; the nearest is drawn, not turned.
            std::vector<const Mesh*> bark;
            std::vector<const Mesh*> wood;
            u32 turns = 1;
        };
        std::shared_ptr<const Chop> chop;
        // The file's hair curves (its line primitives; geometry::ImportResult::curves:
        // the file's space, at rest), shared with what grows hair from them. Null: none.
        std::shared_ptr<const std::vector<std::vector<Vec3>>> curves;
        // Put to rest (rest): out of the renderer (`id` and the parts' ids k_no_mesh), its geometry
        // let go, the rest of what is known of it kept; drawn again once woken (wake, load).
        bool resting = false;
    };
    struct Loaded {
        const Mesh* mesh = nullptr; // null on failure
        std::string error;
    };

    // A tree made from rules (geometry::make_tree) rather than read from a
    // file: "@tree/<broadleaf or conifer>/<seed>/<wood or leaves>", its trunk
    // and branches or its leaves (put both in a kit, or a scatter item each).
    // The same name gives the same tree on every machine; its look is bark,
    // or leaves (two-sided, lit as a crown, translucent, fluttering).
    static constexpr std::string_view k_tree_prefix = "@tree/";
    // A tree made from rules as an assembly (geometry::make_assembly_tree): a trunk part once and
    // a few branch parts placed many times, drawn near as its parts and far as one merged mesh
    // (Renderer::set_assembly): "@assembly/<broadleaf or conifer>/<seed>/<wood or leaves>".
    static constexpr std::string_view k_assembly_prefix = "@assembly/";
    // An assembly file (geometry/assembly.h, ".assembly"): its parts of one material, the first
    // the file names unless the path ends "|<material>" ("trees/oak.assembly|leaves"); each part
    // a mesh file beside it (drawn whole, one look: its file's busiest material's).
    static constexpr std::string_view k_assembly_extension = ".assembly";
    static bool is_assembly_file(std::string_view path); // by its ending, in any case, with or without "|<material>"
    // A box to be cut to break, no file behind it: "@box/<width>x<height>x<depth>" in whole
    // millimetres, middle at its origin, a cube entity's uvs. What a cube of glass or a mirror
    // shatters from (make_breakable), so its shards have its real thickness however it is stretched.
    static constexpr std::string_view k_box_prefix = "@box/";
    static std::string box_path(const Vec3& size); // (each side 1 mm to 10 km)
    static std::optional<Vec3> box_size(std::string_view path); // metres
    // A box whose top slopes, no file behind it: "@wedge/<width>x<height at x 0>x<height at x width>x<depth>"
    // in whole millimetres (a height may be 0: a point there), from its origin along x and up, its depth
    // half each way along z. What a grey-box gable is made of (building_commands.cpp).
    // "~<a>_<b>_<c>_<d>_<e>_<f>" after it (whole millionths, c and f from 0 to 999999) maps its picture by
    // where a point is, in metres from its origin: u = a x + b y + c, v = d x + e y + f (so a made gable carries
    // its wall's picture at the wall's size, whatever its own); without, a cube's uvs (each face one whole picture).
    struct Wedge {
        float width = 1.0f, from = 0.0f, to = 1.0f, depth = 1.0f; // metres
        bool mapped = false;
        std::array<double, 6> uv{}; // a b c d e f
    };
    static constexpr std::string_view k_wedge_prefix = "@wedge/";
    // A mesh stretched along its own axes with its picture kept the size it has on the mesh unstretched:
    // "<mesh>#by=<x>x<y>x<z>[@<x>_<y>_<z>]", the factors in whole ten-thousandths (a file, or an object of one).
    // Its corners are moved as a scale would move them; each corner's uv moves on by the picture's own run
    // across its faces times how far the corner moved, so a wall cut shorter shows fewer bricks, not narrower
    // ones. What the point `about` shows stays (whole millimetres in the mesh's own frame, left out at its
    // origin: where a building piece's kit has its own origin, so the cut piece's picture starts as its
    // neighbour's does). What a building piece cut to a gap or a roof's last row is drawn
    // with (building_commands.cpp); a mesh without uvs is scaled instead.
    static constexpr std::string_view k_stretch_marker = "#by=";
    struct Stretched {
        std::string mesh;
        Vec3 by{1.0f, 1.0f, 1.0f};
        Vec3 about{};
    };
    // (Factors 0.0001 to 10000; all 1: the mesh's own name. A mesh already stretched is not stretched again: nullopt.)
    static std::optional<std::string> stretched_path(std::string_view mesh, Vec3 by, Vec3 about = {});
    static std::optional<Stretched> stretched_name(std::string_view path);
    static std::string wedge_path(const Wedge& wedge);
    static std::optional<Wedge> wedge_size(std::string_view path);
    // A made mesh as it is imported, by its name (a box's, a wedge's, or a file's mesh stretched with its picture
    // kept: k_stretch_marker): its corners, normals and uvs. None for any other path.
    static std::optional<geometry::ImportResult> made_import(std::string_view path);
    // What draws a choppable assembly cut ("<assembly path>#chop/<open, top, stump, stump_face,
    // top_face, stump_splinters, top_splinters, crown, butt, crown_splinters, butt_splinters, log, log_face, bark<stage> or wood<stage>>"): made with the assembly, never asked for by hand.
    static constexpr std::string_view k_chop_marker = "#chop/";
    // One piece of a mesh file cut to break (geometry/fracture.h): "<file>#cut/<style>/<pieces>/
    // <under>/<seed>/<stamp>/<piece>", the piece's mesh about its own middle (CutMade::Piece::
    // middle), its cut faces of a material of their own named "Inside <its busiest>". The stamp is
    // of the file's triangles and the cutter's version, so a piece never comes from another cut
    // than its kit was made of: a file exported anew is another cut (recut_kits makes the kit again).
    // Made by a breakable kit from a file (create_kit), never asked for by hand.
    static constexpr std::string_view k_cut_marker = world::k_cut_mesh_marker;
    struct CutAsk {
        std::string file; // normalised
        geometry::BreakStyle style = geometry::BreakStyle::chunks;
        u32 pieces = 0;
        u32 under = 0;
        u32 seed = 0;
        u64 stamp = 0; // 0: of the file as it is now
        std::optional<world::Surface> made_of; // what a person said it is made of (its inside shows that); none: as its names say
        bool operator==(const CutAsk&) const = default;
    };
    // The ask in a piece's path, if it is one.
    static std::optional<CutAsk> cut_ask(std::string_view path);
    struct CutMade {
        struct Piece {
            u32 parent = 0xFFFFFFFFu; // the first-level piece it was cut from
            u32 level = 1;
            Vec3 middle;              // where its mesh's own origin is, in the file's frame
            std::vector<Vec3> hull;   // its collision about `middle`, as world::KitPiece's hull
            std::vector<u32> hull_parts;
            u16 material = 0;         // the file's material most of its outside has (its parent's, with none)
            // Its mesh about `middle`, ready to draw: whole, and each material's triangles (the
            // file's material, one past them the cut faces', or none), most triangles first.
            geometry::ClusterMesh clusters;
            struct Part {
                u16 material = 0;
                u32 triangles = 0;
                geometry::ClusterMesh clusters; // empty with one part only: the whole is it
            };
            std::vector<Part> parts;
        };
        CutAsk ask;
        std::vector<Piece> pieces;
        u32 open_pieces = 0; // left open (a mesh with holes)
        bool grain_up = false; // the file is longest up (a post: wood tears along that)
        std::shared_ptr<const geometry::ImportResult> source; // the file as read
    };
    static std::string cut_path(const CutAsk& ask, u32 piece);
    // Cuts a file's mesh as asked, or reads the cut back from the disk where one like it was made
    // (cluster_cache.h's folder) (kept until forget_cuts: its pieces' imports that follow use it;
    // `fresh` reads the file again). Null with why (a stamp that is not the file's: it has changed).
    std::shared_ptr<const CutMade> cut(const CutAsk& ask, bool fresh, std::string& error);
    // The stamp a cut of the file as it is now has; 0 if it cannot be read.
    u64 cut_stamp(const std::string& file);
    static void forget_cuts();

    // Without a renderer (tests), meshes are imported and measured only.
    // `clusters`: the folder big meshes' built clusters are kept in (cluster_cache.h); empty: none kept.
    explicit MeshLibrary(render::Renderer* renderer, std::filesystem::path clusters = {});
    const ClusterCache& cluster_cache() const { return m_clusters; }
    ~MeshLibrary();
    MeshLibrary(const MeshLibrary&) = delete;
    MeshLibrary& operator=(const MeshLibrary&) = delete;

    // Models made in the editor ("@model/<name>/<version>", model_mesh.h) are made from the scene: `source`
    // gives one's triangles for its name (none: no such model, or not that version). Asked on the main thread
    // only, by load, reload and load_later, before any other thread makes the mesh.
    using ModelSource = std::function<std::optional<geometry::ImportResult>(std::string_view path)>;
    void set_model_source(ModelSource source) { m_model_source = std::move(source); }
    // A made shape ("@model/", "@block/") an edit has put another in the place of: kept a while (an undo is
    // likely), then let go when nothing of `scene` draws it, so hundreds of edits to one piece leave a few
    // shapes behind and not hundreds. Whoever goes back to one loads it again. Main thread.
    static constexpr usize k_spare_made = 64;
    void superseded(const std::string& path, const world::Scene& scene);
    // load, of a made shape that only what is changed in this same frame draws (the piece an edit gives it to):
    // told of by made_version() and not by version(), at which everything in the scene is looked through again,
    // a tenth of a second where 100,000 things stand. A file, or one on its way: as load.
    Loaded load_made(std::string_view path);

    // Imports the file unless it is loaded already. Failures are not kept,
    // so a fixed file can be tried again.
    Loaded load(std::string_view path);
    // Imports it again from disk (the file changed); the old one stays if
    // the new import fails.
    Loaded reload(std::string_view path);
    // Reads the named objects of a glTF at once ("file|object" meshes: a pre-cut file's pieces),
    // so the loads of them that follow do not each read and parse the whole file again. Those
    // already loaded are skipped unless `reload`. What no load takes is dropped by forget_read.
    void read_file_objects(const std::string& file, std::span<const std::string> objects, bool reload);
    void forget_read() { m_read_objects.clear(); }
    // Loads (`again`: reloads) it in the background: read and made on other threads while the
    // editor goes on, then handed to the renderer a few meshes a frame (poll). Asked again it says
    // how far it is; once done it says so, with what load would give, until it is taken
    // (forget_loading), so whoever waits for several can ask for each until all are there. A file
    // loaded already is there at once. load and reload of a file on its way finish it on the spot.
    struct Loading {
        bool done = false;
        Loaded loaded;            // once done
        float seconds = 0.0f;     // since it was asked for (done: what it took)
        u32 meshes_made = 0;      // a choppable tree's cut meshes and itself, made so far
        u32 meshes = 0;           // of so many (0: not known yet)
    };
    // `ahead`: nobody waits for it yet: it comes after all that is waited for, and joins it once asked for without.
    Loading load_later(std::string_view path, bool again = false, bool ahead = false);
    void forget_loading(std::string_view path);
    // Cuts a file in the background as `cut` does and makes every piece's mesh, on other threads, then
    // hands them over (poll) as one: asked again until it is done. Then `made` is the cut without its
    // triangles (each piece's place, hull, parent), its pieces loaded; null with why in `error`. Kept, and
    // given at once when asked again, while the file on the disk and as loaded is the one it was cut from.
    struct Cutting {
        bool done = false;
        std::string path; // what loading() and is_loading call it while it is on its way
        std::shared_ptr<const CutMade> made;
        std::string error;
    };
    // (While the whole is loaded again because the file changed, `path` is the file's.)
    Cutting cut_later(const CutAsk& ask, bool ahead = false);
    // What was asked for ahead and has not started is not made.
    void forget_ahead();
    // Meshes nothing near uses (mesh_keeper.h): a plain mesh read from a file (can_rest) taken out
    // of the renderer, so its geometry goes from memory and the GPU; its entry stays (what is
    // known of it, with `resting`: every pointer to it stays good), and it is read again in the
    // background when woken (wake), or at once by load. version() moves on. False: not one that
    // rests (skinned, an assembly, a tree that chops, a cut or a made shape, a mesh with
    // animations, on its way, resting already, or no renderer).
    bool can_rest(const Mesh& mesh) const;
    bool rest(const Mesh& mesh);
    // A resting mesh read again in the background (as load_later, handed over by poll); not one:
    // nothing. Whether it is on its way now.
    bool wake(const Mesh& mesh);
    // A mesh of a world read in the background as wake does, whether resting or never read yet
    // (mesh_keeper.h: what a cell coming in uses); its return moves no version if it is a plain
    // mesh (can_rest's kinds). Whether it is on its way (false: its last read failed and the file
    // is the same; a stat, so the caller keeps what failed rather than asking every frame).
    bool fetch(std::string_view path);
    // Of the kinds that may rest (can_rest, whatever it is doing now).
    bool plain(const Mesh& mesh) const;
    // How many rest now.
    u32 resting() const { return m_resting; }
    // Those woken and drawn again since last asked. Their return leaves version() as it was (the
    // scene's draw lists are not made anew for them): who keeps them marks what uses them changed.
    std::vector<const Mesh*> take_woken();
    // Those put to rest since `seen` (0 at first), added to `out`; `seen` moves on. False: more
    // rested than are remembered (k_rested_kept), so look at all that may have.
    bool rested_since(u64& seen, std::vector<const Mesh*>& out) const;
    static constexpr usize k_rested_kept = 4096;
    // Goes up whenever a mesh rests or is back from rest (neither moves version()).
    u64 rests_and_wakes() const { return m_rests_and_wakes; }
    // Files read and made by whoever asked, not in the background (made shapes, "@...", not counted).
    u64 read_here() const { return m_read_here; }
    // That kept cut, if there is one (cut_later has made it and it still is the file's).
    std::shared_ptr<const CutMade> ready_cut(const CutAsk& ask);
    // Once a frame, on the main thread: hands over what is made, for about `ms` at most, and
    // starts the next that waits, in the order asked for: small files up to k_poll_files at once, a tree or
    // a big file (k_big_file) alone, on up to six threads below the frame's. Several done close together go
    // into the library together (k_hand_over_seconds): each time, the scene's draw lists are made anew.
    // `woken_only`: only meshes woken from rest (MeshLibrary::wake) are started and handed over (in play).
    void poll(double ms = k_poll_ms, bool woken_only = false);
    // What is on its way, in the order asked for: path and how far.
    std::vector<std::pair<std::string, Loading>> loading() const;
    // Whether a file (by its normalized path) is; and a count that goes up whenever that may have changed for any.
    bool is_loading(std::string_view path) const;
    // Whether the last read of it (load_later, fetch) is done and failed (and not forgotten yet).
    bool failed(std::string_view path) const;
    u64 loading_serial() const { return m_loading_serial; }
    static constexpr double k_poll_ms = 2.0;
    // No more than so many meshes handed over a frame: each is four small copies on the GPU, and
    // the device keeps 256 between two frames before it waits for one.
    static constexpr u32 k_poll_meshes = 40;
    static constexpr usize k_poll_files = 3;
    static constexpr u64 k_big_file = 32ull << 20;
    static constexpr float k_hand_over_seconds = 0.2f;
    static constexpr float k_hand_over_ahead_seconds = 2.0f; // with no file there that is waited for
    // Done and not asked about for so long: let go (the mesh stays), so the same asked again much
    // later (a file exported anew) is read again.
    static constexpr float k_forget_seconds = 120.0f;
    const Mesh* find(std::string_view path) const;
    // Its counts, for take_snapshot (live_snapshot.h).
    void report_live(LiveReport& report) const;
    // For a path already normalised (as entities store it): a hash lookup,
    // cheap enough to run per entity per frame.
    const Mesh* find_normalized(const std::string& path) const;
    const std::vector<std::unique_ptr<Mesh>>& meshes() const { return m_meshes; }
    // Changes whenever a mesh is imported or replaced.
    u64 version() const { return m_version; }
    // Changes whenever a made shape comes (load_made) or goes (superseded), besides version().
    u64 made_version() const { return m_made_version; }

    // Follows the scene's lists of characters' animation files
    // (world::Scene::character_animations): a loaded character whose list
    // changed gets its clips anew, and is replaced (version() moves on). Only
    // compares the list's stamp when nothing changed. A file that cannot be
    // read now adds nothing (said in Mesh::added_animations and the log).
    void follow_animations(const world::Scene& scene);
    // What `character`'s clips would be with `files` as its list of
    // animation files (each one's report, in order), changing nothing. Reads
    // a file not read before: kept aside, and kept for the session once a
    // character is given its clips (forget_tried lets the rest go).
    std::vector<AddedAnimations> try_animations(const Mesh& character, const std::vector<std::string>& files);
    // Lets go of files try_animations read that no character was given clips from.
    void forget_tried() { m_tried.clear(); }
    // Whether some character's list names `file` (follow_animations).
    bool is_animation_file(std::string_view file) const;
    // Reads `file` again from disk and gives every loaded character whose
    // list names it its clips anew. Returns those characters' paths; on
    // failure none, with why in `error` (what was read before stays).
    std::vector<std::string> reload_animations(std::string_view file, std::string& error);
    // Why a file cannot be given clips: it is not skinned. (One wording, for whoever refuses.)
    static std::string not_skinned(const std::string& path);

    // The mesh paths that draw a file whole, one a piece of a kit: an `.assembly` file's
    // "<file>|<material>" for each material its parts name, in the order first named (a tree of
    // bark and leaves: two); any other file itself (its materials are its parts). None, with why
    // in `error`, for an assembly file that cannot be read.
    static std::vector<std::string> whole_file_paths(std::string_view path, std::string& error);

    // "a/./b\\c.glb" -> "a/b/c.glb": one spelling per file, forward slashes.
    static std::string normalize(std::string_view path);
    // A scene's lists with their paths so (normalize), a character listed twice made one and its
    // files each once, sorted by character, as the scene keeps them.
    static void normalize_animations(std::vector<world::CharacterAnimations>& lists);

private:
    // The model meshes given by m_model_source, by path (read by prepare on any thread).
    ModelSource m_model_source;
    mutable std::mutex m_models_mutex;
    std::unordered_map<std::string, std::shared_ptr<const geometry::ImportResult>> m_models;
    std::deque<std::string> m_model_order;  // oldest first
    static constexpr usize k_kept_models = 64;
    void give_model(const std::string& path);
    std::shared_ptr<const geometry::ImportResult> given_model(const std::string& path) const;

    Loaded import(const std::string& path, Mesh* replace);
    // Import in two halves: prepare does all that takes time, on any thread (it reads files and
    // the cluster cache and changes nothing of the library or the renderer); commit hands what it
    // made to the renderer and the library, on the main thread. `work`: what a chop mesh is made
    // from, held by its tree's import. `job`: told how far it is, and asked whether to give up (between steps).
    struct Prepared;
    struct ChopWork;
    struct Job; // a load in the background (load_later)
    // `object`: "file|object" of a glTF read already (take_read).
    std::unique_ptr<Prepared> prepare(const std::string& path, const ChopWork* work, Job* job,
                                      std::optional<geometry::ImportResult> object = std::nullopt);
    // What read_file_objects read of "file|object" (on the main thread; a pre-cut file's pieces are
    // read all at once when the first is asked for), or none.
    std::optional<geometry::ImportResult> take_read(const std::string& path, bool again);
    // The next of its meshes given to the renderer (a choppable tree's cut meshes, then its own);
    // false when none is left, or one was refused (`error`: what it had of it is let go).
    bool upload_next(Prepared& prepared);
    // All of it uploaded: into the library, in place of `replace` if given. `within`: a tree's cut
    // mesh, told of with its tree (version() moves on once).
    Loaded commit(Prepared& prepared, Mesh* replace, bool within = false);
    // A choppable tree's cut meshes, into the library and named in its Mesh::chop.
    void commit_chops(Mesh& mesh, Prepared& prepared);
    // Its meshes out of the renderer.
    void release(const Mesh& mesh);
    void release(Prepared& prepared);
    Job* job(const std::string& path) const;
    static Loading how_far(const Job& job);
    // The job's meshes made (waited for) and handed over now, whole; its result.
    Loaded finish(Job& job);
    // In poll: starts the job's thread; false when none is to be had.
    bool start(Job& job);
    // The cut's pieces' meshes made (on a thread), as a Prepared of nothing but them (`chops`).
    std::unique_ptr<Prepared> prepare_cut(Job& job);
    // The jobs of a path given up.
    void let_go(const std::string& path);
    // The file as read for its clips: kept, or tried, or read now (and kept aside as tried); null with why.
    const AnimationFile* animation_file(const std::string& file, std::string& error);
    // `skinned`'s own clips, then each of `files`' (read: animation_file), in order. `keep`: files
    // that gave clips are kept for the session.
    void add_animation_clips(Skinned& skinned, const std::vector<std::string>& files, std::vector<AddedAnimations>& report,
                             bool keep);
    // The mesh given its list's clips anew, as a new Skinned.
    void give_animations(Mesh& mesh);

    render::Renderer* m_renderer;
    ClusterCache m_clusters;
    u64 m_loading_serial = 0;
    std::vector<std::unique_ptr<Job>> m_jobs;   // after m_clusters: their threads end before it does
    std::unordered_map<std::string, Job*> m_job_index; // the first job of each path (index_jobs after an erase)
    void index_jobs();
    std::vector<std::unique_ptr<Job>> m_ending; // given up, their threads not ended yet
    // Cuts made in the background, without their triangles, and what their files were then.
    struct ReadyCut {
        CutAsk ask; // as asked (its stamp 0)
        std::shared_ptr<const CutMade> made;
        std::filesystem::file_time_type written{};
        std::uintmax_t bytes = 0;
    };
    std::vector<ReadyCut> m_ready_cuts;
    std::vector<std::string> m_read_again; // files read again in the background, their stretches not yet
    u64 m_read_here = 0;
    std::chrono::steady_clock::time_point m_handed_over{}; // when the last background loads went into the library
    std::vector<std::unique_ptr<Mesh>> m_meshes; // stable addresses
    std::unordered_map<std::string, Mesh*> m_by_path;
    std::vector<std::string> m_superseded; // superseded()'s, each once, oldest first (at most twice k_spare_made)
    std::unordered_map<std::string, geometry::ImportResult> m_read_objects; // read_file_objects': "file|object"
    u64 m_version = 0;
    u64 m_made_version = 0;
    bool m_making_quietly = false; // in load_made
    u64 m_serial = 0; // the last Mesh::serial given
    u32 m_resting = 0;
    std::vector<const Mesh*> m_woken;
    std::vector<const Mesh*> m_rested; // rested in order, the first at m_rested_base
    u64 m_rested_base = 0;
    u64 m_rests_and_wakes = 0;
    // The stamp of the scene's lists as last followed, and the lists by normalised character path.
    u64 m_followed = 0;
    std::map<std::string, std::vector<std::string>> m_animations;
    // Animation files read, by normalised path: those some character was given clips from, kept
    // for the session (whether a list names them now or not: an undo or redo reads nothing), each
    // read again only by a reload; and those read for a try and not yet given (try_animations).
    std::map<std::string, AnimationFile> m_animation_files;
    std::map<std::string, AnimationFile> m_tried;
};

} // namespace giant::editor
