#include "cluster_cache.h"

#include <algorithm>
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

template <typename T>
u64 hash_span(u64 h, std::span<const T> items) {
    static_assert(std::has_unique_object_representations_v<T> || std::is_floating_point_v<T> || std::is_trivially_copyable_v<T>);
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

// What its numbers must hold for the renderer to walk it (a file from a bad disk is made again).
bool sound(const geometry::ClusterMesh& m) {
    if (m.clusters.empty() || m.groups.empty() || m.vertices.empty()) return false;
    if (!m.grow.empty() && m.grow.size() != m.vertices.size()) return false;
    if (m.levels == 0 || m.levels > m.nodes.size()) return false;
    for (const geometry::Cluster& c : m.clusters) {
        if (c.triangle_count == 0 || c.first_index > m.indices.size() || u64{c.triangle_count} * 3 > m.indices.size() - c.first_index) return false;
        if (c.group >= m.groups.size() || c.refined >= static_cast<i64>(m.groups.size())) return false;
    }
    for (const geometry::ClusterGroup& g : m.groups) {
        if (g.first_cluster > m.clusters.size() || g.cluster_count > m.clusters.size() - g.first_cluster) return false;
    }
    for (const geometry::ClusterNode& n : m.nodes) {
        if (n.group >= static_cast<i64>(m.groups.size())) return false;
        if (n.child_offset > m.nodes.size() || n.child_count > m.nodes.size() - n.child_offset) return false;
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

geometry::ClusterMesh ClusterCache::build(const geometry::TriangleMesh& mesh, std::span<const u8> locked, u32 leaf_triangles) {
    const auto make = [&] {
        return leaf_triangles > 0 ? geometry::build_piece_clusters(mesh, leaf_triangles) : geometry::build_clusters(mesh, locked);
    };
    if (m_folder.empty() || mesh.indices.size() / 3 < k_least_triangles) return make();
    u64 h = hash_bytes(k_fnv_basis, &k_version, sizeof(k_version));
    h = hash_bytes(h, &geometry::k_cluster_build_version, sizeof(u32));
    h = hash_span(h, std::span<const geometry::Vertex>(mesh.vertices));
    h = hash_span(h, std::span<const u32>(mesh.indices));
    h = hash_span(h, locked);
    h = hash_bytes(h, &leaf_triangles, sizeof(leaf_triangles));
    // (A second hash from another start: two meshes sharing a name by chance would need both to meet.)
    u64 h2 = hash_span(k_fnv_basis ^ 0x9E3779B97F4A7C15ull, std::span<const u32>(mesh.indices));
    h2 = hash_span(h2, std::span<const geometry::Vertex>(mesh.vertices));
    const std::filesystem::path file = m_folder / (hex(h) + hex(h2) + ".gclusters");
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
        std::vector<u8> bytes;
        if (std::ifstream in(file, std::ios::binary | std::ios::ate); in) {
            const std::streamoff size = in.tellg();
            if (size > 0) {
                bytes.resize(static_cast<usize>(size));
                in.seekg(0);
                in.read(reinterpret_cast<char*>(bytes.data()), size);
                if (!in) bytes.clear();
            }
        }
        geometry::ClusterMesh read;
        if (unpack(bytes, read) && read.source_triangles == mesh.indices.size() / 3) {
            ++m_stats.read;
            // (Read now: the last to go when the folder is full.)
            std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), ec);
            return read;
        }
        ++m_stats.refused;
        log_warning("editor", "the kept clusters in " + file.filename().string() + " could not be read: built again");
    }
    geometry::ClusterMesh made = make();
    if (made.empty()) return made;
    const std::vector<u8> bytes = pack(made);
    std::filesystem::create_directories(m_folder, ec);
    // Written beside and renamed: a file cut off (the editor closed) is never one read back.
    std::filesystem::path partial = file;
    partial += ".part";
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
        log_warning("editor", "could not keep built clusters in " + m_folder.string() + " (they are built again next time)");
        return made;
    }
    ++m_stats.built;
    // Over its room: the files longest unread go (and any of another version or cut off).
    struct Kept {
        std::filesystem::path path;
        std::filesystem::file_time_type time;
        u64 bytes = 0;
    };
    std::vector<Kept> kept;
    u64 total = 0;
    for (std::filesystem::directory_iterator it(m_folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".gclusters") continue;
        std::error_code e2;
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
    return made;
}

} // namespace giant::editor
