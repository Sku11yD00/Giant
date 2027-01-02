// What glows (a material's `emissive`) as lights for the voxel world, so a sign, a screen or a pool
// of lava lights what is round it (docs/architecture.md "Glowing surfaces"). The voxels' cones would
// find something so small and bright by chance only, one voxel in a few (blotches); as lights
// (src/voxel_lamps.h) every voxel near takes its share, with a march towards it for its shadow, into its
// light word: what pixels take from there (LocalLight::glow).
//
// An instance is one of three things by its mesh's box and how much surface it has:
// - a panel (thin, or a mesh of one side): a rect light a side it shows, laid just off that face;
// - a big body (over k_glow_body across its middle side): the six sides of its box, as panels;
// - anything smaller: points along its longest side, sending what its surface does on average.
// Long and wide ones are several, up to k_glow_most_patches. A side against another thing's box (a
// sign's back on its wall) sends nothing: its light would come out in the room behind. What holds
// a lamp inside it (a bulb's glass) is left to that lamp. Small ones close together are one, in cells
// that grow with their distance, so a wall of buttons or a far town costs a few.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"

#include <functional>
#include <span>
#include <unordered_map>
#include <memory>
#include <vector>

namespace giant::render {

inline constexpr u32 k_max_glows = 512;         // glowing instances a frame lights by (the brightest at the eye)
inline constexpr u32 k_max_glow_lights = 512;   // lights made of them
inline constexpr u32 k_glow_most_patches = 8;   // along one side of a panel or a tube
inline constexpr float k_glow_body = 0.6f;      // metres
inline constexpr float k_glow_least = 0.004f;   // irradiance (over pi) where a glow's light ends
inline constexpr float k_glow_range_most = 48.0f; // metres
inline constexpr u32 k_glow_look_again = 90;    // frames between looks at what is round one
inline constexpr u32 k_glow_looks = 32;         // looks a frame; one not looked at yet gives no light
inline constexpr double k_glow_change_most = 12.0; // metres round a changed one lit again soon

// A mesh as a glow sees it (glow_shape): its rest box, the area of its triangles and the sum of their
// normals, each as long as its triangle's area (near nothing for a closed body).
struct GlowShape {
    Vec3 lo{}, hi{};
    float area = 0.0f;
    Vec3 facing{};
};
GlowShape glow_shape(const geometry::ClusterMesh& mesh);

struct GlowChange { // where light came, went or changed: lit again soon
    DVec3 lo, hi;
};

class GlowLights {
public:
    using MeshLookup = std::function<std::shared_ptr<const geometry::ClusterMesh>(MeshId)>; // null: not there, or skinned
    // The instances whose boxes meet one, by index, into the list (VoxelScene::over).
    using Near = std::function<void(const DVec3& lo, const DVec3& hi, std::vector<u32>& out)>;
    // This frame's lights. `meshes_version` moves when a mesh is added or removed.
    void find(std::span<const Instance> instances, std::span<const CellRange> cells, std::span<const Material> materials,
              std::span<const LocalLight> lamps, u64 meshes_version, const MeshLookup& meshes, const Near& touching,
              const DVec3& camera);
    void forget(); // global illumination off, or none wanted

    const std::vector<LocalLight>& lights() const { return m_lights; }
    std::span<const GlowChange> changes() const { return m_changes; }
    u32 glowing() const { return static_cast<u32>(m_glowing.size()); } // instances
    u32 measured() const { return m_measured; } // meshes measured so far (tests)
    u32 used() const { return static_cast<u32>(m_picks.size()); }      // of them, those the lights are of

private:
    struct Body { // an instance's box: its middle, its sides' ways and half their lengths, metres
        DVec3 middle{};
        Vec3 axis[3];
        float half[3];
        float area = 0.0f;  // of its surface
        Vec3 facing{};      // the way a mesh of one side faces (zero: closed, or both sides show)
    };
    struct Seen { // one as it last was
        DVec3 position{};
        float power = 0.0f; // the brightest channel's
        u32 looked = 0;     // the frame its surroundings were looked at (0: not yet)
        u32 blocked = 0;    // its box's sides (a bit each: -x, +x, -y, +y, -z, +z) against something
        bool lamp = false;  // a lamp is in it
        u32 frame = 0;      // last used
        float reach = 0.0f; // how far it lights
        bool faint = false; // near the least a frame full of glows lights by: it comes and goes unannounced
    };
    struct Pick {
        u32 at;
        double score;
        u64 key; // into m_seen
    };
    struct Merged {
        LocalLight light;
        DVec3 place{}; // by weight
        double weight = 0.0;
        float area = 0.0f;
        Vec3 sent{};
        float source = 0.0f;
        u32 count = 0;
    };
    static bool body_of(const Instance& in, const GlowShape& shape, bool two_sided, Body& out);
    void look(Seen& s, u32 at, const Body& body, std::span<const Instance> instances, std::span<const Material> materials,
              std::span<const LocalLight> lamps, const MeshLookup& meshes, const Near& touching);
    const GlowShape* shape_of(MeshId mesh, const MeshLookup& meshes);
    void put(const LocalLight& light, float area, const DVec3& camera);
    void changed(const DVec3& at, float reach);

    std::vector<u32> m_glowing; // rising
    std::vector<u8> m_glows;    // per material
    std::vector<CellRange> m_seen_cells, m_changed_cells;
    struct Known {
        GlowShape shape;
        std::weak_ptr<const geometry::ClusterMesh> of;
        u64 checked = ~u64{0}; // the meshes_version its id was looked up at
    };
    std::unordered_map<MeshId, Known> m_shapes;
    u32 m_measured = 0;
    u64 m_meshes_version = ~u64{0};
    std::unordered_map<u64, Seen> m_seen; // by place and mesh (one that moves: by index)
    std::vector<u32> m_near;
    std::vector<Pick> m_picks;
    std::unordered_map<u64, u32> m_cells; // into m_merged
    std::vector<Merged> m_merged;
    std::vector<LocalLight> m_lights;
    std::vector<GlowChange> m_changes;
    u32 m_frame = 0;
};

} // namespace giant::render
