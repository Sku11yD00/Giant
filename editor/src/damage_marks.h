// Marks left where something hits and does not break it, or before it breaks (destruction plan,
// step 2): cracks round a chipped hollow in concrete, stone, brick and plaster, a dent in metal, a
// spider's web of cracks in glass, a gouge along the grain in wood. Drawn as decals (render::Decal)
// on the surface; nothing of the scene or its meshes changes.
//
// Every blow the physics reports makes one by itself: what falls or is thrown against something, a
// giant's limb, a bullet, a blast (impact(): found by rays, its marks on the walls round it). The
// look goes by what is hit (world::Material::surface of the entity or the kit's piece), the size by
// how hard; a blow on a mark deepens it instead of laying another. A mark goes with its thing: a
// kit's loose piece keeps its own as it falls. Stopping the simulation takes them away, as it
// mends what broke.
#pragma once

#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "giant/world/scene.h"

#include <array>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace giant::sim {
class ScenePhysics;
}

namespace giant::editor {

class MeshLibrary;

class DamageMarks {
public:
    enum class Kind : u8 { cracks, dent, web, gouge };
    static constexpr usize k_kinds = 4;

    struct Settings {
        bool on = true;
        u32 most = 2048; // kept at once (the oldest make way)
    };
    static constexpr u32 k_most_marks = world::k_max_damage_marks;
    static constexpr u32 k_most_a_frame = 64;      // new ones (or deepened) between two begin_frame calls
    static constexpr float k_least_share = 0.1f;   // of what a breakable piece takes: a blow under it leaves none
    static constexpr float k_least_blow = 60.0f;   // N s, on what does not break
    static constexpr float k_least_cracked = 3.0f; // metres: a smaller piece lying loose does not crack from a fall
    static constexpr float k_max_size = 40.0f;     // metres across
    static constexpr float k_most_of_loose = 1.5f; // times the length of a piece loose by itself: a wider mark on it goes

    struct Blow {
        world::EntityId entity = 0;
        std::optional<u32> piece; // a kit's
        DVec3 point{};
        Vec3 normal{}; // out of the surface
        float blow = 0.0f; // N s
        bool bullet = false; // small and deep, however light
    };
    // Where an entity's, or a kit piece's, own frame is now (a mark's `at` is in it). None: gone,
    // hidden, or split into smaller pieces.
    struct Frame {
        DVec3 position{};
        Quat rotation{};
    };
    static std::optional<Frame> frame(const world::Scene& scene, const sim::ScenePhysics& bodies, world::EntityId entity,
                                      std::optional<u32> piece);
    // The piece of a kit's placement nearest `point`, of those there now (one come apart: those cut from
    // it); `far_off`: how far its box is, m. Null: not a kit.
    static std::optional<u32> nearest_piece(const world::Scene& scene, const sim::ScenePhysics& bodies, world::EntityId entity,
                                            const DVec3& point, float* far_off = nullptr);
    // Where it is and how far it reaches in its own frame. None: gone, hidden, split, or not there yet
    // (cut from a piece still whole).
    struct Placed {
        Frame frame;
        Vec3 lo{}, hi{};
    };
    // (`meshes`: a mesh entity's own box, where it is loaded; none: as big as its scale.)
    static std::optional<Placed> placed(const world::Scene& scene, const sim::ScenePhysics& bodies, world::EntityId entity,
                                        std::optional<u32> piece, const MeshLibrary* meshes = nullptr);
    // A kit's piece as it was built, in the frame of its placement of that scale.
    static Placed in_kit(const world::Kit& kit, u32 piece, const Vec3& scale);
    struct Mark {
        Kind kind = Kind::cracks;
        u32 piece = k_no_piece;
        // In the frame of what it is on (turned and moved with it, its metres not scaled).
        Vec3 at{};
        Quat turn{}; // its y out of the surface
        float size = 0.0f;  // metres across the cracks
        float depth = 0.0f; // metres
        float stretch = 1.0f; // along its x (a gouge)
        Vec3 color{};         // of the hollow
        u32 seed = 0;
        u64 made = 0; // in order of making
        u32 hits = 1;
    };
    static constexpr u32 k_no_piece = ~0u;
    // Kept on one thing at most (a blow looks through its marks for one it deepens).
    static constexpr usize k_most_on_one = 2048;

    // What a surface shows (nothing: flesh, dirt, foliage).
    static std::optional<Kind> kind_of(const world::Material& material);
    // How wide a blow's mark is.
    static float size_of(Kind kind, float blow, bool bullet);

    void begin_frame() { m_left = k_most_a_frame; }
    // Marks what was hit, if it shows such a blow. True if it did.
    bool add(const world::Scene& scene, const sim::ScenePhysics& bodies, const Blow& blow);
    // The decals of the marks near enough to see (`pixel`: a pixel's size at a metre), where what
    // they are on is drawn now. Marks whose thing is gone go; those on a piece that broke into the
    // pieces cut from it go on with the one of them they were on, unless it is too small to carry
    // them (k_most_of_loose: a pane's web does not lie on the floor round one of its shards).
    void decals(const world::Scene& scene, const sim::ScenePhysics& bodies, const DVec3& camera, float pixel,
                std::vector<render::Decal>& out);
    void clear();

    Settings settings;
    void set_settings(const Settings& s);
    // Times `most` (DestructionQuality).
    void set_share(float share);
    usize most() const;
    usize size() const { return m_count; }
    std::array<u32, k_kinds> count() const;
    const std::unordered_map<world::EntityId, std::vector<Mark>>& marks() const { return m_marks; }

private:
    void make_room(usize room);

    std::unordered_map<world::EntityId, std::vector<Mark>> m_marks; // by what they are on
    float m_share = 1.0f;
    usize m_count = 0;
    u64 m_made = 0;
    u32 m_left = k_most_a_frame;
};

const char* to_string(DamageMarks::Kind kind);

} // namespace giant::editor
