// What meshes collide with (sim::MeshShapes): made from the triangles the
// renderer holds of them, on a worker, once a mesh and way (world::Collision),
// shared by all that stand there at whatever size.
//
//   MeshCollision shapes(library, renderer, physics.world());
//   physics.set_mesh_shapes(&shapes);
//
// What stands still collides by its triangles: all of them up to
// k_exact_triangles, and of a finer mesh its level of detail just coarse
// enough (a scan of ten million collides by a few hundred thousand, within
// k_most_off of its size of where it is drawn). What moves collides by up to
// k_hulls hulls that follow it (geometry::convex_parts). Leaves, grass and
// hair do not collide (soft): one walks through a bush and stands on a
// rock. Nor does a skinned mesh, by itself: it moves otherwise than it stands
// (hit_targets, ragdolls and limbs are its shapes). Both do when their
// entity asks for a way of its own.
#pragma once

#include "giant/core/jobs.h"
#include "giant/geometry/clusters.h"
#include "giant/nav/nav.h"
#include "giant/sim/scene_physics.h"
#include "mesh_library.h"

#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::render {
class Renderer;
}

namespace giant::editor {

// Whether a part of a mesh gives way (leaves, grass, hair), by its file's look and name.
bool soft_part(std::string_view name, const world::Material* look, bool cut_out);

// The triangles of `mesh` with nothing coarser than `error` (mesh units): one whole level of detail,
// without cracks. Appended, three points' indices each.
void collision_triangles(const geometry::ClusterMesh& mesh, float error, sim::TriangleShape& out);

// A mesh of the library's as what it collides with.
struct SolidParts {
    // Its parts that do not give way, and all; of each the first so many drawn from outside only, the rest from both sides.
    std::vector<std::shared_ptr<const geometry::ClusterMesh>> solid, all;
    usize solid_one_sided = 0, all_one_sided = 0;
    bool skinned = false;
    bool operator==(const SolidParts&) const = default;
};
SolidParts solid_parts(const std::string& path, const MeshLibrary::Mesh& mesh, const render::Renderer& renderer);

// The same for who finds the way (nav.h's Solid), each mesh's made once and shared. Main thread; what it
// gives is read from any.
class MeshSolids {
public:
    MeshSolids(const MeshLibrary& library, const render::Renderer& renderer) : m_library(library), m_renderer(renderer) {}
    struct Solid final : nav::Solid {
        std::vector<std::shared_ptr<const geometry::ClusterMesh>> parts;
        usize one_sided = 0; // of the parts (SolidParts')
        Vec3 lo{}, hi{};     // holds it whole
        usize triangles(const Vec3& from, const Vec3& to, float error, std::vector<Vec3>& out) const override;
    };
    // `known` false: not there (yet), or skinned: nobody knows what is in the way. `solid` null: nothing is.
    struct Found {
        bool known = false;
        std::shared_ptr<const Solid> solid;
        Vec3 lo{}, hi{}; // the box that holds it (asked for as a box or a hull: as tight as its body's)
    };
    Found find(const std::string& mesh, world::Collision collision);
    // Those nobody has any more let go.
    void tidy();

private:
    struct Entry {
        u64 seen = ~u64{0}; // the library's version when looked at
        u64 seen_kept = 0;  // and its rests_and_wakes
        u64 serial = 0;     // and the mesh's (MeshLibrary::Mesh::serial)
        bool there = false;
        SolidParts parts;
        std::shared_ptr<const Solid> solid, all;
        bool boxed = false; // the tight box is known (made when first asked for)
        Vec3 lo{}, hi{};
    };
    // The library's mesh as it is now, into `e`.
    void look(const std::string& mesh, Entry& e) const;
    const MeshLibrary& m_library;
    const render::Renderer& m_renderer;
    std::unordered_map<std::string, Entry> m_entries;
};

class MeshCollision final : public sim::MeshShapes {
public:
    static constexpr u32 k_exact_triangles = 1u << 18;
    static constexpr float k_most_off = 3.0e-4f; // of its bounding radius (finer than it is drawn from any distance)
    static constexpr u32 k_hull_triangles = 6000; // hulls are made from its level of about as many
    static constexpr usize k_hulls = 8; // (and as many again for its sheets: a table's top of one side)
    static constexpr float k_guess = 12.0f; // metres round a file being read that may be its ground: how large it is, nobody knows (ScenePhysics has what falls keep further off)

    MeshCollision(const MeshLibrary& library, const render::Renderer& renderer, const sim::PhysicsWorld& physics);
    ~MeshCollision() override;

    Found find(const std::string& mesh, world::Collision collision, bool moves) override;
    void take_changed(std::vector<std::string>& out, bool wait) override;

    struct Stats {
        u32 meshes = 0;      // asked for
        u32 waiting = 0;     // shapes on their way
        u32 shapes = 0;      // made
        u64 triangles = 0;   // in those of triangles
        u32 failed = 0;      // no shape could be made of it (all its triangles are slivers)
        float seconds = 0.0f;      // of a worker's time, all in all
        float longest = 0.0f;      // the longest one took
    };
    Stats stats() const;

private:
    // What is made of a mesh, one each when first asked for.
    enum Way : u8 { exact, exact_all, hulls, hull, box, ways };
    struct Made {
        std::vector<std::shared_ptr<const geometry::ClusterMesh>> of; // held while it is made
        bool both_sides = false;
        Way way = exact;
        sim::PreparedShape shape;
        u32 triangles = 0;
        float seconds = 0.0f;
        std::atomic<bool> done{false};
        std::atomic<bool> unwanted{false}; // its mesh was read again meanwhile, or all of this is going
    };
    struct Entry {
        bool there = false;    // the library has it
        u64 serial = 0;        // MeshLibrary::Mesh::serial
        bool coming = false;   // it is being read
        SolidParts parts;
        float reach = 0.0f; // of its origin
        std::array<std::shared_ptr<Made>, ways> made;
    };

    // The library's mesh as it is now, into `e`. False: as before.
    bool look(const std::string& mesh, Entry& e, bool being_read) const;
    static void make(Made& made, const sim::PhysicsWorld& physics);

    const MeshLibrary& m_library;
    const render::Renderer& m_renderer;
    const sim::PhysicsWorld& m_physics;
    std::unordered_map<std::string, Entry> m_entries;
    u64 m_seen = 0;         // the library's version
    u64 m_seen_made = 0;    // its made_version
    u64 m_seen_loading = 0; // and its loading_serial
    void count(const Entry& e) {
        m_coming += e.coming ? 1u : 0u;
        m_missing += !e.there && !e.coming ? 1u : 0u;
    }
    u32 m_coming = 0, m_missing = 0; // entries being read; neither there nor being read
    u64 m_seen_rested = 0; // MeshLibrary::rested_since
    std::vector<std::pair<std::string, std::shared_ptr<Made>>> m_making;
    float m_seconds = 0.0f, m_longest = 0.0f;
    WaitGroup m_jobs_done, m_moving_done; // (one each: who waits is woken by the jobs of the system waited on)
    // Last: their jobs end before the rest goes. (What moves has a worker of its own: a cutscene's platform
    // does not wait behind a scan's millions of triangles.)
    JobSystem m_jobs{1, JobSystem::Pace::deferred}, m_moving_jobs{1, JobSystem::Pace::deferred};
};

} // namespace giant::editor
