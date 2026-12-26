#include "cluster_cache.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <system_error>
#include <type_traits>
#include <vector>

#include "giant/core/log.h"

namespace giant::editor {

namespace {

constexpr u64 k_fnv_basis = 1469598103934665603ull;
constexpr u64 k_fnv_prime = 1099511628211ull;
constexpr u32 k_magic = 0x534C4347; // "GCLS"
constexpr u32 k_mesh_magic = 0x48534D47; // "GMSH"

// Eight bytes a step (a hundred megabytes of vertices in a tenth of a second).
u64 hash_bytes(u64 h, const void* data, usize bytes) {
    const u8* p = static_cast<const u8*>(data);
    usize i = 0;
    for (; i + 8 <= bytes; i += 8) {
        u64 v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * k_fnv_prime;
        h ^= h >> 29;
    }
    for (; i < bytes; ++i) h = (h ^ p[i]) * k_fnv_prime;
    return (h ^ bytes) * k_fnv_prime;
}

// (Every one of these is 4-byte fields end to end: no padding is hashed or written.)
static_assert(sizeof(geometry::Vertex) == 48 && sizeof(geometry::Cluster) == 36 && sizeof(geometry::ClusterGroup) == 32 &&
              sizeof(geometry::ClusterNode) == 32 && sizeof(geometry::Sphere) == 16 && sizeof(geometry::LodBounds) == 20);

template <typename T>
u64 hash_span(u64 h, std::span<const T> items) {
    return hash_bytes(h, items.data(), items.size_bytes());
}

std::string hex(u64 v) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string s(16, '0');
    for (usize i = 0; i < 16; ++i) s[15 - i] = digits[(v >> (i * 4)) & 0xF];
    return s;
}

template <typename T>
void put(std::vector<u8>& out, const std::vector<T>& items) {
    static_assert(std::is_trivially_copyable_v<T>);
    const u64 count = items.size();
    const usize at = out.size();
    out.resize(at + 8 + items.size() * sizeof(T));
    std::memcpy(out.data() + at, &count, 8);
    if (!items.empty()) std::memcpy(out.data() + at + 8, items.data(), items.size() * sizeof(T));
}

template <typename T>
bool take(std::span<const u8>& in, std::vector<T>& items) {
    if (in.size() < 8) return false;
    u64 count = 0;
    std::memcpy(&count, in.data(), 8);
    in = in.subspan(8);
    if (count > in.size() / sizeof(T)) return false;
    items.resize(static_cast<usize>(count));
    if (count > 0) std::memcpy(items.data(), in.data(), static_cast<usize>(count) * sizeof(T));
    in = in.subspan(static_cast<usize>(count) * sizeof(T));
    return true;
}

struct Tail {
    u32 levels = 0;
    u32 source_triangles = 0;
    geometry::Sphere bounds;
};
static_assert(sizeof(Tail) == 24);

// What its numbers must hold for the renderer to walk it (a file from a bad disk is made again).
bool sound(const geometry::ClusterMesh& m) {
    if (m.clusters.empty() || m.groups.empty() || m.vertices.empty()) return false;
    if (!m.grow.empty() && m.grow.size() != m.vertices.size()) return false;
    if (m.levels == 0 || m.levels > m.nodes.size()) return false;
    for (const geometry::Cluster& c : m.clusters) {
        if (c.triangle_count == 0 || c.triangle_count > geometry::k_cluster_max_triangles ||
            c.vertex_count > geometry::k_cluster_max_vertices) {
            return false;
        }
        if (c.first_index > m.indices.size() || u64{c.triangle_count} * 3 > m.indices.size() - c.first_index) return false;
        if (c.group >= m.groups.size() || c.refined >= static_cast<i64>(m.groups.size())) return false;
        if (!std::isfinite(c.bounds.radius)) return false;
    }
    // Groups lie one after another over all the clusters, in increasing depth, each holding
    // the clusters that name it.
    u32 next = 0, depth = 0;
    for (usize g = 0; g < m.groups.size(); ++g) {
        const geometry::ClusterGroup& group = m.groups[g];
        if (group.first_cluster != next || group.cluster_count == 0 || group.cluster_count > m.clusters.size() - next) return false;
        if (group.depth < depth || group.depth >= m.levels) return false;
        for (u32 c = 0; c < group.cluster_count; ++c) {
            if (m.clusters[next + c].group != g) return false;
        }
        depth = group.depth;
        next += group.cluster_count;
    }
    if (next != m.clusters.size()) return false;
    // Each node is the child of one node at most, and the roots of none: a walk down from a
    // root never comes round again, nor to a node twice.
    std::vector<u8> child(m.nodes.size(), 0);
    for (const geometry::ClusterNode& node : m.nodes) {
        if (node.group >= static_cast<i64>(m.groups.size())) return false;
        if (node.child_offset > m.nodes.size() || node.child_count > m.nodes.size() - node.child_offset) return false;
        for (u32 c = 0; c < node.child_count; ++c) {
            const usize at = usize{node.child_offset} + c;
            if (at < m.levels || child[at] != 0) return false;
            child[at] = 1;
        }
    }
    for (const u32 i : m.indices) {
        if (i >= m.vertices.size()) return false;
    }
    return true;
}

} // namespace

std::vector<u8> ClusterCache::pack(const geometry::ClusterMesh& mesh) {
    std::vector<u8> out;
    out.reserve(64 + mesh.vertices.size() * sizeof(geometry::Vertex) + mesh.indices.size() * 4 + mesh.grow.size() * 4 +
                mesh.clusters.size() * sizeof(geometry::Cluster));
    out.resize(16); // the magic, the version, and the hash of what follows
    put(out, mesh.vertices);
    put(out, mesh.grow);
    put(out, mesh.indices);
    put(out, mesh.clusters);
    put(out, mesh.groups);
    put(out, mesh.nodes);
    Tail tail;
    tail.levels = mesh.levels;
    tail.source_triangles = mesh.source_triangles;
    tail.bounds = mesh.bounds;
    const usize at = out.size();
    out.resize(at + sizeof(Tail));
    std::memcpy(out.data() + at, &tail, sizeof(Tail));
    const u64 sum = hash_bytes(k_fnv_basis, out.data() + 16, out.size() - 16);
    const u32 version = k_version;
    std::memcpy(out.data(), &k_magic, 4);
    std::memcpy(out.data() + 4, &version, 4);
    std::memcpy(out.data() + 8, &sum, 8);
    return out;
}

bool ClusterCache::unpack(std::span<const u8> bytes, geometry::ClusterMesh& out) {
    if (bytes.size() < 16 + sizeof(Tail)) return false;
    u32 magic = 0, version = 0;
    u64 sum = 0;
    std::memcpy(&magic, bytes.data(), 4);
    std::memcpy(&version, bytes.data() + 4, 4);
    std::memcpy(&sum, bytes.data() + 8, 8);
    if (magic != k_magic || version != k_version) return false;
    std::span<const u8> in = bytes.subspan(16);
    if (hash_bytes(k_fnv_basis, in.data(), in.size()) != sum) return false;
    geometry::ClusterMesh m;
    if (!take(in, m.vertices) || !take(in, m.grow) || !take(in, m.indices) || !take(in, m.clusters) || !take(in, m.groups) ||
        !take(in, m.nodes) || in.size() != sizeof(Tail)) {
        return false;
    }
    Tail tail;
    std::memcpy(&tail, in.data(), sizeof(Tail));
    m.levels = tail.levels;
    m.source_triangles = tail.source_triangles;
    m.bounds = tail.bounds;
    if (!sound(m)) return false;
    out = std::move(m);
    return true;
}

ClusterCache::ClusterCache(std::filesystem::path folder) : m_folder(std::move(folder)) {}

u64 ClusterCache::checksum(std::span<const u8> bytes) { return hash_bytes(k_fnv_basis, bytes.data(), bytes.size()); }

std::vector<u8> ClusterCache::kept(const std::string& name) const {
    return m_folder.empty() ? std::vector<u8>{} : read_file(m_folder / (name + ".gclusters"));
}

bool ClusterCache::keep(const std::string& name, const std::vector<u8>& bytes) {
    return !m_folder.empty() && write_file(m_folder / (name + ".gclusters"), bytes);
}

std::string ClusterCache::clusters_name(const geometry::TriangleMesh& mesh, std::span<const u8> locked, u32 leaf_triangles) {
    u64 h = hash_bytes(k_fnv_basis, &k_version, sizeof(k_version));
    h = hash_bytes(h, &geometry::k_cluster_build_version, sizeof(u32));
    h = hash_span(h, std::span<const geometry::Vertex>(mesh.vertices));
    h = hash_span(h, std::span<const u32>(mesh.indices));
    h = hash_span(h, locked);
    h = hash_bytes(h, &leaf_triangles, sizeof(leaf_triangles));
    // (The numbers the builders work to: tuned, they build anew without a thought for the version.)
    const float tuned[] = {geometry::k_piece_error_per_radius, geometry::k_piece_error_per_move, geometry::k_piece_area_kept,
                           static_cast<float>(geometry::k_piece_fewest), static_cast<float>(geometry::k_piece_fewest_triangles),
                           static_cast<float>(geometry::k_cluster_max_triangles), static_cast<float>(geometry::k_cluster_max_vertices)};
    h = hash_bytes(h, tuned, sizeof(tuned));
    // (A second hash from another start: two meshes sharing a name by chance would need both to meet.)
    u64 h2 = hash_span(k_fnv_basis ^ 0x9E3779B97F4A7C15ull, std::span<const u32>(mesh.indices));
    h2 = hash_span(h2, std::span<const geometry::Vertex>(mesh.vertices));
    h2 = hash_span(h2, locked);
    h2 = hash_bytes(h2, &leaf_triangles, sizeof(leaf_triangles));
    h2 = hash_bytes(h2, &h, sizeof(h));
    return hex(h) + hex(h2) + ".gclusters";
}

geometry::ClusterMesh ClusterCache::build(const geometry::TriangleMesh& mesh, std::span<const u8> locked, u32 leaf_triangles) {
    const auto make = [&] {
        return leaf_triangles > 0 ? geometry::build_piece_clusters(mesh, leaf_triangles) : geometry::build_clusters(mesh, locked);
    };
    if (m_folder.empty() || mesh.indices.size() / 3 < k_least_triangles) return make();
    const std::string name = clusters_name(mesh, locked, leaf_triangles);
    const std::filesystem::path file = m_folder / name;
    const Turn turn(*this, name); // (the same asked for by two threads: made by one, read by the other)
    std::vector<u8> bytes = read_file(file);
    if (!bytes.empty()) {
        geometry::ClusterMesh read;
        if (unpack(bytes, read)) {
            ++m_read;
            return read;
        }
        ++m_refused;
        log_warning("editor", "the kept clusters in " + name + " could not be read: built again");
    }
    bytes = {};
    geometry::ClusterMesh made = make();
    if (made.empty()) return made;
    if (write_file(file, pack(made))) ++m_built;
    return made;
}

ClusterCache::Turn::Turn(ClusterCache& cache, std::string name) : m_cache(cache), m_name(std::move(name)) {
    std::unique_lock<std::mutex> lock(m_cache.m_turns);
    m_cache.m_turn_over.wait(lock, [this] { return !m_cache.m_held.contains(m_name); });
    m_cache.m_held.insert(m_name);
}

ClusterCache::Turn::~Turn() {
    {
        const std::lock_guard<std::mutex> lock(m_cache.m_turns);
        m_cache.m_held.erase(m_name);
    }
    m_cache.m_turn_over.notify_all();
}

std::string ClusterCache::simple_name(const geometry::TriangleMesh& part, float error, u32 leaf_triangles, std::span<const u8> locked) {
    u64 h = hash_bytes(k_fnv_basis, &k_version, sizeof(k_version));
    h = hash_bytes(h, &geometry::k_cluster_build_version, sizeof(u32));
    h = hash_span(h, std::span<const geometry::Vertex>(part.vertices));
    h = hash_span(h, std::span<const u32>(part.indices));
    h = hash_span(h, locked);
    h = hash_bytes(h, &leaf_triangles, sizeof(leaf_triangles));
    h = hash_bytes(h, &error, sizeof(error));
    const float tuned[] = {geometry::k_far_piece_error_per_radius, geometry::k_far_piece_error_per_move, geometry::k_piece_area_kept};
    h = hash_bytes(h, tuned, sizeof(tuned));
    u64 h2 = hash_span(k_fnv_basis ^ 0xC2B2AE3D27D4EB4Full, std::span<const u32>(part.indices));
    h2 = hash_span(h2, std::span<const geometry::Vertex>(part.vertices));
    h2 = hash_bytes(h2, &h, sizeof(h));
    return hex(h) + hex(h2) + ".gsimple";
}

geometry::TriangleMesh ClusterCache::simplify(const geometry::TriangleMesh& part, float error, u32 leaf_triangles,
                                              std::span<const u8> locked) {
    if (m_folder.empty() || part.indices.size() / 3 < k_least_triangles) {
        return geometry::simplify_part(part, error, leaf_triangles, locked);
    }
    const std::string name = simple_name(part, error, leaf_triangles, locked);
    const std::filesystem::path file = m_folder / name;
    const Turn turn(*this, name); // (the same asked for by two threads: made by one, read by the other)
    std::vector<u8> bytes = read_file(file);
    if (!bytes.empty()) {
        geometry::TriangleMesh read;
        if (unpack_mesh(bytes, read)) {
            ++m_read;
            return read;
        }
        ++m_refused;
        log_warning("editor", "the kept far part in " + name + " could not be read: made again");
    }
    bytes = {};
    geometry::TriangleMesh made = geometry::simplify_part(part, error, leaf_triangles, locked);
    if (made.indices.empty()) return made;
    // (A part that could not be made simpler comes back as it was: not worth a file its size.)
    if (made.indices.size() < part.indices.size() && write_file(file, pack_mesh(made))) ++m_built;
    return made;
}

std::vector<u8> ClusterCache::pack_mesh(const geometry::TriangleMesh& mesh) {
    std::vector<u8> out;
    out.reserve(32 + mesh.vertices.size() * sizeof(geometry::Vertex) + mesh.indices.size() * 4);
    out.resize(16);
    put(out, mesh.vertices);
    put(out, mesh.indices);
    const u64 sum = hash_bytes(k_fnv_basis, out.data() + 16, out.size() - 16);
    const u32 version = k_version;
    std::memcpy(out.data(), &k_mesh_magic, 4);
    std::memcpy(out.data() + 4, &version, 4);
    std::memcpy(out.data() + 8, &sum, 8);
    return out;
}

bool ClusterCache::unpack_mesh(std::span<const u8> bytes, geometry::TriangleMesh& out) {
    if (bytes.size() < 32) return false;
    u32 magic = 0, version = 0;
    u64 sum = 0;
    std::memcpy(&magic, bytes.data(), 4);
    std::memcpy(&version, bytes.data() + 4, 4);
    std::memcpy(&sum, bytes.data() + 8, 8);
    if (magic != k_mesh_magic || version != k_version) return false;
    std::span<const u8> in = bytes.subspan(16);
    if (hash_bytes(k_fnv_basis, in.data(), in.size()) != sum) return false;
    geometry::TriangleMesh m;
    if (!take(in, m.vertices) || !take(in, m.indices) || !in.empty()) return false;
    if (m.vertices.empty() || m.indices.empty() || m.indices.size() % 3 != 0) return false;
    for (const u32 i : m.indices) {
        if (i >= m.vertices.size()) return false;
    }
    out = std::move(m);
    return true;
}

std::vector<u8> ClusterCache::read_file(const std::filesystem::path& file) {
    std::vector<u8> bytes;
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return bytes;
    if (std::ifstream in(file, std::ios::binary | std::ios::ate); in) {
        const std::streamoff size = in.tellg();
        if (size > 0) {
            bytes.resize(static_cast<usize>(size));
            in.seekg(0);
            in.read(reinterpret_cast<char*>(bytes.data()), size);
            if (!in) bytes.clear();
        }
    }
    // (Read now: the last to go when the folder is full.)
    if (!bytes.empty()) std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), ec);
    // (A file there that cannot be read at all: one byte, so the caller counts it refused.)
    if (bytes.empty()) bytes.push_back(0);
    return bytes;
}

bool ClusterCache::write_file(const std::filesystem::path& file, const std::vector<u8>& bytes) {
    std::error_code ec;
    std::filesystem::create_directories(m_folder, ec);
    // Written beside and renamed: a file cut off (the editor closed) is never one read back.
    // (Named by this build too: two editors building the same mesh write no file together.)
    std::filesystem::path partial = file;
    partial += "." + hex((static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count()) ^ reinterpret_cast<std::uintptr_t>(this)) + m_parts.fetch_add(1)) + ".part";
    bool written = false;
    if (std::ofstream out(partial, std::ios::binary | std::ios::trunc); out) {
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        written = out.good();
    }
    if (written) {
        std::filesystem::rename(partial, file, ec);
        written = !ec;
    }
    if (!written) {
        std::filesystem::remove(partial, ec);
        log_warning("editor", "could not keep a mesh's prepared form on disk (it is made again next time)");
        return false;
    }
    // Over its room: the files longest unread go.
    struct Kept {
        std::filesystem::path path;
        std::filesystem::file_time_type time;
        u64 bytes = 0;
    };
    std::vector<Kept> kept;
    u64 total = 0;
    for (std::filesystem::directory_iterator it(m_folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        // (A part file left by an editor that closed mid-write, an hour old or more: gone.)
        if (it->path().extension() == ".part") {
            const auto written_at = it->last_write_time(e2);
            if (!e2 && std::filesystem::file_time_type::clock::now() - written_at > std::chrono::hours(1)) {
                std::filesystem::remove(it->path(), e2);
            }
            continue;
        }
        if (it->path().extension() != ".gclusters" && it->path().extension() != ".gsimple") continue;
        Kept k{it->path(), it->last_write_time(e2), 0};
        if (e2) continue;
        k.bytes = it->file_size(e2);
        if (e2) continue;
        total += k.bytes;
        kept.push_back(std::move(k));
    }
    if (total > k_most_bytes) {
        std::sort(kept.begin(), kept.end(), [](const Kept& a, const Kept& b) { return a.time < b.time; });
        for (const Kept& k : kept) {
            if (total <= k_most_bytes) break;
            if (k.path == file) continue;
            std::error_code e2;
            if (std::filesystem::remove(k.path, e2)) total -= k.bytes;
        }
    }
    return true;
}

} // namespace giant::editor
