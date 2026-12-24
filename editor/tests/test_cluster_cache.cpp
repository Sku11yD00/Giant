#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "../src/cluster_cache.h"

#include "giant_test.h"

using namespace giant;
using namespace giant::editor;

namespace {

// A bumpy sheet of `side` x `side` squares.
geometry::TriangleMesh sheet(u32 side, float bump) {
    geometry::TriangleMesh m;
    for (u32 z = 0; z <= side; ++z) {
        for (u32 x = 0; x <= side; ++x) {
            geometry::Vertex v;
            v.position = {static_cast<float>(x) * 0.1f, bump * std::sin(static_cast<float>(x) * 0.7f) * std::cos(static_cast<float>(z) * 0.5f),
                          static_cast<float>(z) * 0.1f};
            v.normal = {0.0f, 1.0f, 0.0f};
            v.uv = {static_cast<float>(x) / static_cast<float>(side), static_cast<float>(z) / static_cast<float>(side)};
            m.vertices.push_back(v);
        }
    }
    for (u32 z = 0; z < side; ++z) {
        for (u32 x = 0; x < side; ++x) {
            const u32 a = z * (side + 1) + x, b = a + 1, c = a + side + 1, d = c + 1;
            m.indices.insert(m.indices.end(), {a, c, b, b, c, d});
        }
    }
    return m;
}

bool same(const geometry::ClusterMesh& a, const geometry::ClusterMesh& b) {
    return ClusterCache::pack(a) == ClusterCache::pack(b);
}

std::filesystem::path fresh(const char* name) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / name;
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    return folder;
}

std::vector<std::filesystem::path> files(const std::filesystem::path& folder) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) out.push_back(it->path());
    return out;
}

} // namespace

GIANT_TEST("cluster cache: a big mesh's clusters are built once and read back the same") {
    const std::filesystem::path folder = fresh("giant_test_cluster_cache_a");
    const geometry::TriangleMesh big = sheet(170, 0.05f); // 57,800 triangles
    GIANT_CHECK(big.indices.size() / 3 >= ClusterCache::k_least_triangles);
    const geometry::ClusterMesh plain = geometry::build_clusters(big);
    {
        ClusterCache cache(folder);
        const geometry::ClusterMesh first = cache.build(big, {});
        GIANT_CHECK(cache.stats().built == 1 && cache.stats().read == 0);
        GIANT_CHECK(same(first, plain));
        const geometry::ClusterMesh second = cache.build(big, {});
        GIANT_CHECK(cache.stats().built == 1 && cache.stats().read == 1);
        GIANT_CHECK(same(second, plain));
    }
    // Another session reads it; other triangles, other locks and leaves are builds of their own.
    ClusterCache cache(folder);
    GIANT_CHECK(same(cache.build(big, {}), plain));
    GIANT_CHECK(cache.stats().read == 1 && cache.stats().built == 0);
    geometry::TriangleMesh moved = big;
    moved.vertices[1234].position.y += 0.01f;
    GIANT_CHECK(same(cache.build(moved, {}), geometry::build_clusters(moved)));
    GIANT_CHECK(cache.stats().built == 1);
    std::vector<u8> locks(big.vertices.size(), 0);
    for (usize i = 0; i < 171; ++i) locks[i] = geometry::k_vertex_locked;
    GIANT_CHECK(same(cache.build(big, locks), geometry::build_clusters(big, locks)));
    GIANT_CHECK(cache.stats().built == 2);
    GIANT_CHECK(same(cache.build(big, {}, 2), geometry::build_piece_clusters(big, 2)));
    GIANT_CHECK(cache.stats().built == 3 && cache.stats().read == 1);
    GIANT_CHECK(files(folder).size() == 4);
    // A small mesh is not worth a file; no folder keeps nothing.
    const geometry::TriangleMesh small = sheet(20, 0.05f);
    GIANT_CHECK(same(cache.build(small, {}), geometry::build_clusters(small)));
    GIANT_CHECK(cache.stats().built == 3 && files(folder).size() == 4);
    ClusterCache none;
    GIANT_CHECK(same(none.build(big, {}), plain));
    GIANT_CHECK(none.stats().built == 0 && none.stats().read == 0);
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("cluster cache: a file cut off or altered is refused and built again") {
    const std::filesystem::path folder = fresh("giant_test_cluster_cache_b");
    const geometry::TriangleMesh big = sheet(170, 0.08f);
    const geometry::ClusterMesh plain = geometry::build_clusters(big);
    {
        ClusterCache cache(folder);
        cache.build(big, {});
    }
    const std::vector<std::filesystem::path> kept = files(folder);
    GIANT_CHECK(kept.size() == 1);
    if (kept.size() != 1) return;
    std::vector<u8> bytes;
    {
        std::ifstream in(kept[0], std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    geometry::ClusterMesh read;
    GIANT_CHECK(ClusterCache::unpack(bytes, read) && same(read, plain));
    // Every way of spoiling it reads as nothing.
    std::vector<u8> cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(bytes.size() / 2));
    GIANT_CHECK(!ClusterCache::unpack(cut, read));
    GIANT_CHECK(!ClusterCache::unpack({}, read));
    for (const usize at : {usize{0}, usize{5}, usize{9}, usize{16}, bytes.size() / 3, bytes.size() - 1}) {
        std::vector<u8> bad = bytes;
        bad[at] ^= 0x40;
        GIANT_CHECK(!ClusterCache::unpack(bad, read));
    }
    // A count that claims more than the file holds, with the sum made to fit, is still refused
    // (the lists are measured against the bytes left, and the numbers against each other).
    {
        std::ofstream out(kept[0], std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(cut.data()), static_cast<std::streamsize>(cut.size()));
    }
    ClusterCache cache(folder);
    GIANT_CHECK(same(cache.build(big, {}), plain));
    GIANT_CHECK(cache.stats().refused == 1 && cache.stats().built == 1 && cache.stats().read == 0);
    GIANT_CHECK(same(cache.build(big, {}), plain));
    GIANT_CHECK(cache.stats().read == 1);
    GIANT_CHECK(files(folder).size() == 1); // (no .part left behind)
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}
