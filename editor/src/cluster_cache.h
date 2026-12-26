#pragma once

// Big meshes' cluster hierarchies kept on disk. Building one takes a few
// seconds per million triangles (an exported tree's trunk: three times over,
// whole and cut), every time its file is imported; with this the editor
// builds each once, and reads it back the next time the same triangles are
// asked for (the next session, or the kit made again). A file is named by
// what was built from: every vertex and index, the locks, how leaves merge
// and the builder's version (geometry::k_cluster_build_version), so an export made anew builds anew.

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "giant/core/types.h"
#include "giant/geometry/assembly.h"
#include "giant/geometry/clusters.h"
#include "giant/geometry/mesh.h"

namespace giant::editor {

class ClusterCache {
public:
    // Smaller meshes build faster than a file is worth.
    static constexpr usize k_least_triangles = 50'000;
    // The file's layout (what was built is geometry::k_cluster_build_version's to say).
    static constexpr u32 k_version = 1;
    // The folder's files may hold this much; the longest unread go first.
    static constexpr u64 k_most_bytes = 8ull << 30;

    // An empty folder: nothing kept (every build is made).
    explicit ClusterCache(std::filesystem::path folder = {});

    // geometry::build_clusters(mesh, locked), or with `leaf_triangles` above 0
    // geometry::build_piece_clusters(mesh, leaf_triangles): read back if kept.
    geometry::ClusterMesh build(const geometry::TriangleMesh& mesh, std::span<const u8> locked, u32 leaf_triangles = 0);

    // geometry::simplify_part(part, error, leaf_triangles, locked), kept the same way (an
    // assembly's far mesh simplifies its trunk each time it is made: assembly_far_mesh's `simplify`).
    geometry::TriangleMesh simplify(const geometry::TriangleMesh& part, float error, u32 leaf_triangles, std::span<const u8> locked);

    // Bytes kept under a name in the same folder and room (a cut mesh's pieces: MeshLibrary::cut):
    // `kept` gives them back, empty if there are none (what they hold is the caller's to check),
    // `keep` writes them, false if it could not (or nothing is kept: no folder).
    std::vector<u8> kept(const std::string& name) const;
    bool keep(const std::string& name, const std::vector<u8>& bytes);

    static u64 checksum(std::span<const u8> bytes);

    struct Stats {
        u64 read = 0;    // builds read back
        u64 built = 0;   // builds made and kept
        u64 refused = 0; // files that were not what their name said (made again)
    };
    Stats stats() const { return {m_read.load(), m_built.load(), m_refused.load()}; }
    // Whether anything is kept (a folder was given). build and simplify may be called from
    // several threads at once: a file is made by the first to ask, read by the rest.
    bool keeps() const { return !m_folder.empty(); }

    // The file as bytes and back (its own check: a cut-off or altered file reads as nothing).
    static std::vector<u8> pack(const geometry::ClusterMesh& mesh);
    static bool unpack(std::span<const u8> bytes, geometry::ClusterMesh& out);
    static std::vector<u8> pack_mesh(const geometry::TriangleMesh& mesh);
    static bool unpack_mesh(std::span<const u8> bytes, geometry::TriangleMesh& out);

private:
    // The files' names: hashes of all that is built from.
    static std::string clusters_name(const geometry::TriangleMesh& mesh, std::span<const u8> locked, u32 leaf_triangles);
    static std::string simple_name(const geometry::TriangleMesh& part, float error, u32 leaf_triangles, std::span<const u8> locked);
    // The file's bytes with its time moved to now; none: no such file.
    static std::vector<u8> read_file(const std::filesystem::path& file);
    // Written whole or not at all; then the folder kept within its room.
    bool write_file(const std::filesystem::path& file, const std::vector<u8>& bytes);

    // A file's name held by one thread at a time, from looking for it to having written it.
    class Turn {
    public:
        Turn(ClusterCache& cache, std::string name);
        ~Turn();
        Turn(const Turn&) = delete;
        Turn& operator=(const Turn&) = delete;

    private:
        ClusterCache& m_cache;
        std::string m_name;
    };

    std::filesystem::path m_folder;
    std::mutex m_turns;
    std::condition_variable m_turn_over;
    std::set<std::string> m_held;
    std::atomic<u64> m_read{0}, m_built{0}, m_refused{0};
    std::atomic<u64> m_parts{0}; // (part files written: no two share a name)
};

} // namespace giant::editor
