// Stress of the cluster streamer (src/streaming.h) on the null device: what a
// streamed world does to it (thousands of meshes, tiles coming and going, a
// pool too small for what a flight asks for, mixed sizes), timed.
//
// In CI these run small and check the books. With GIANT_STREAM_STRESS=1 in
// the environment they run at world scale and print their numbers (the mesh
// streaming stress probe). Timings on the null device overstate copying: it
// zero-fills each new staging buffer, which a real device does not.
#include "giant/core/text_files.h"
#include "giant/geometry/clusters.h"
#include "giant/geometry/mesh.h"
#include "giant/rhi/rhi.h"
#include "giant_test.h"
#include "streaming.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

bool big_run() {
    // (environment_path: MSVC refuses the CRT's getenv as unsafe.)
    return environment_path("GIANT_STREAM_STRESS") == "1";
}

double mib(u64 bytes) { return static_cast<double>(bytes) / 1048576.0; }

double now_ms() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::milli>(clock::now().time_since_epoch()).count();
}

struct Shape {
    geometry::ClusterMesh mesh;
    std::shared_ptr<const GeometryStreamer::Layout> lay;
    std::vector<u32> all;
    explicit Shape(u32 segments) {
        mesh = geometry::build_clusters(geometry::make_sphere(segments, segments / 2));
        std::vector<gpu::Cluster> clusters(mesh.clusters.size());
        lay = GeometryStreamer::lay_out(mesh, clusters);
        all.resize(mesh.groups.size());
        std::iota(all.begin(), all.end(), 0u);
    }
};

struct World {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<GeometryStreamer> streamer;
    u32 frame = 0;
    double worst_ms = 0.0;
    double total_ms = 0.0;
    u32 frames = 0;
    u64 worst_transient = 0;

    // `ms`: the copying a frame may take, as the renderer's default (0: the bytes alone).
    explicit World(u64 pool_bytes, double ms = 1.0) {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        streamer = std::make_unique<GeometryStreamer>(*device, pool_bytes);
        GeometryStreamer::Budget budget;
        budget.ms_per_frame = ms;
        streamer->set_budget(budget);
    }
    void step() {
        ++frame;
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        const double t = now_ms();
        streamer->update(*cmd, frame);
        // As the renderer: culling's requests and (every few frames) the usage marks go back.
        streamer->after_cull(*cmd, frame % 3, device->frames_completed());
        const double ms = now_ms() - t;
        device->end_frame();
        worst_ms = std::max(worst_ms, ms);
        total_ms += ms;
        ++frames;
        worst_transient = std::max<u64>(worst_transient, device->last_frame_stats().transient_bytes);
    }
    void reset_timing() {
        worst_ms = total_ms = 0.0;
        frames = 0;
        worst_transient = 0;
    }
};

} // namespace

// A world opening: thousands of meshes handed over at once, all wanted whole.
GIANT_TEST("streaming stress: thousands of meshes added at once come in within the budget") {
    const bool big = big_run();
    const u32 count = big ? 20000 : 600;
    Shape prop(24);
    Shape tile(64);
    for (const double ms : {0.0, 1.0}) { // the bytes alone, then held to a millisecond of copying
        World w(256ull << 20, ms);
        GIANT_CHECK(w.streamer->init());
        for (u32 i = 0; i < count; ++i) GIANT_CHECK(w.streamer->add(i, (i % 8 == 0) ? tile.lay : prop.lay));
        u32 ready = 0;
        u32 frames = 0;
        while (ready < count && frames < 5000) {
            // (Everything asked of the ready meshes each frame: far more than culling's 16384 requests.)
            for (u32 i = 0; i < count; ++i) {
                if (w.streamer->ready(i)) w.streamer->want(i, (i % 8 == 0) ? tile.all : prop.all);
            }
            w.step();
            ++frames;
            ready = 0;
            for (u32 i = 0; i < count; ++i) ready += w.streamer->ready(i) ? 1u : 0u;
        }
        GIANT_CHECK(ready == count);
        if (big) {
            std::printf("[stress A, %.0f ms budget] %u meshes: all ready in %u frames; update worst %.2f ms, mean %.3f ms; "
                        "staged worst %.1f MiB a frame; pool %.1f of %.1f MiB\n",
                        ms, count, frames, w.worst_ms, w.total_ms / std::max(1u, w.frames), mib(w.worst_transient),
                        mib(w.streamer->stats().used_bytes), mib(w.streamer->stats().pool_bytes));
        }
        // Idle: everything in, nothing asked. An update should cost next to nothing.
        w.reset_timing();
        for (int i = 0; i < 64; ++i) w.step();
        if (big) {
            std::printf("[stress A] idle with %u meshes: update worst %.3f ms, mean %.3f ms\n", count, w.worst_ms,
                        w.total_ms / std::max(1u, w.frames));
        }
    }
}

// Terrain tiles and relief rebuilt all the time: meshes removed and added
// every frame, ids reused. Nothing may leak: pool, group numbers, free ranges.
GIANT_TEST("streaming stress: meshes coming and going every frame leave nothing behind") {
    const bool big = big_run();
    const u32 live = big ? 2000 : 200;
    const u32 frames = big ? 3000 : 300;
    Shape a(32);
    Shape b(48);
    World w(64ull << 20);
    GIANT_CHECK(w.streamer->init());
    std::vector<u32> ids(live);
    std::iota(ids.begin(), ids.end(), 0u);
    std::vector<u32> free_ids;
    for (const u32 id : ids) GIANT_CHECK(w.streamer->add(id, (id & 1) ? a.lay : b.lay));
    w.step();
    w.reset_timing(); // (the first frame took every coarsest level)
    const u32 groups_at_start = w.streamer->stats().total_groups;
    std::mt19937 rng(11);
    u32 most_groups = 0;
    for (u32 f = 0; f < frames; ++f) {
        for (int k = 0; k < 8; ++k) {
            const usize at = rng() % ids.size();
            w.streamer->remove(ids[at]);
            free_ids.push_back(ids[at]);
            const u32 id = free_ids.front(); // as the renderer: removed ids handed out again
            free_ids.erase(free_ids.begin());
            ids[at] = id;
            GIANT_CHECK(w.streamer->add(id, (rng() & 1) ? a.lay : b.lay));
        }
        for (const u32 id : ids) {
            if (w.streamer->ready(id) && rng() % 4 == 0) w.streamer->want(id, (id & 1) ? a.all : b.all);
        }
        w.step();
        most_groups = std::max(most_groups, w.streamer->stats().total_groups);
    }
    const StreamingStats s = w.streamer->stats();
    GIANT_CHECK(s.used_bytes <= s.pool_bytes);
    // The group numbers in use stay about what the live meshes hold.
    GIANT_CHECK(most_groups <= groups_at_start * 2);
    for (const u32 id : ids) w.streamer->remove(id);
    w.step();
    GIANT_CHECK(w.streamer->stats().used_bytes == 0 && w.streamer->stats().resident_groups == 0 &&
                w.streamer->stats().total_groups == 0);
    if (big) {
        std::printf("[stress B] %u live meshes, 8 swapped a frame for %u frames: update worst %.2f ms, mean %.3f ms\n",
                    live, frames, w.worst_ms, w.total_ms / std::max(1u, w.frames));
    }
}

// A flight over more detail than the pool holds: a window of meshes moves
// along a row, all of its detail wanted; behind it meshes go unused. The
// pool must keep up (what is in view converges) without evicting what is in
// view, and the cost of making room must stay small.
GIANT_TEST("streaming stress: a flight over more detail than the pool holds keeps up") {
    const bool big = big_run();
    const u32 count = big ? 4000 : 400;
    const u32 window = big ? 120 : 24;
    Shape shape(64);
    // Probe one mesh's sizes.
    u64 roots = 0;
    u64 whole = 0;
    {
        World p(64ull << 20);
        GIANT_CHECK(p.streamer->init() && p.streamer->add(0, shape.lay));
        p.step();
        roots = p.streamer->stats().used_bytes;
        p.streamer->want(0, shape.all);
        p.step();
        whole = p.streamer->stats().used_bytes;
    }
    // Room for every coarsest level and detail for three windows.
    const u64 pool = roots * count + (whole - roots) * window * 3;
    World w(pool);
    GIANT_CHECK(w.streamer->init());
    for (u32 i = 0; i < count; ++i) GIANT_CHECK(w.streamer->add(i, shape.lay));
    for (int i = 0; i < 400 && w.streamer->stats().waiting > 0; ++i) w.step();
    w.step();
    w.reset_timing();
    u32 loads = 0;
    u32 evictions = 0;
    u32 lagging = 0; // frames where the window was not whole 60 frames after it arrived
    std::vector<u32> arrived(count, 0);
    const u32 frames = big ? 6000 : 800;
    for (u32 f = 0; f < frames; ++f) {
        const u32 first = (f / 4) % (count - window); // a mesh further every 4 frames
        for (u32 i = first; i < first + window; ++i) {
            if (arrived[i] == 0 || arrived[i] + 200 < w.frame) arrived[i] = w.frame + 1;
            w.streamer->want(i, shape.all);
            w.streamer->touch(i, shape.all, w.frame + 1); // culling used what it has
        }
        w.step();
        loads += w.streamer->stats().loaded;
        evictions += w.streamer->stats().evicted;
        // The oldest in the window had 60 frames: is it whole?
        u32 in = 0;
        const std::vector<u8>& r = w.streamer->resident(first);
        for (const u8 x : r) in += x;
        if (w.frame > arrived[first] + 60 && in != r.size()) ++lagging;
    }
    GIANT_CHECK(w.streamer->stats().used_bytes <= w.streamer->stats().pool_bytes);
    GIANT_CHECK(lagging == 0);
    // Each mesh's detail loads about once as the window passes (not again and again).
    const u32 passes = frames / 4 / (count - window) + 1;
    const u32 detail = static_cast<u32>(shape.all.size());
    if (big) {
        std::printf("[stress C] %u meshes, window %u, pool %.1f MiB: %u loads (%.2f per group per pass), %u evictions, "
                    "lagging frames %u; update worst %.2f ms, mean %.3f ms\n",
                    count, window, mib(pool), loads,
                    static_cast<double>(loads) / (static_cast<double>(passes) * count * detail), evictions, lagging, w.worst_ms,
                    w.total_ms / std::max(1u, w.frames));
    }
}

// Mixed sizes in a pool that has to make room: small holes left by small
// groups must not keep big ones out while plenty is free.
GIANT_TEST("streaming stress: mixed sizes in a pool smaller than the view stay within it") {
    const bool big = big_run();
    Shape small(16);
    Shape large(256);
    const u32 count = big ? 3000 : 300;
    u64 small_all = 0;
    u64 large_all = 0;
    {
        World p(256ull << 20);
        GIANT_CHECK(p.streamer->init() && p.streamer->add(0, small.lay) && p.streamer->add(1, large.lay));
        p.step();
        p.streamer->want(0, small.all);
        p.step();
        small_all = p.streamer->stats().used_bytes;
        p.streamer->want(1, large.all);
        p.step();
        p.step();
        large_all = p.streamer->stats().used_bytes - small_all;
    }
    const u64 pool = small_all * count / 2 + large_all * 4;
    World w(pool);
    GIANT_CHECK(w.streamer->init());
    for (u32 i = 0; i < count; ++i) GIANT_CHECK(w.streamer->add(i, (i % 50 == 0) ? large.lay : small.lay));
    for (int i = 0; i < 400 && w.streamer->stats().waiting > 0; ++i) w.step();
    w.reset_timing();
    u32 waits = 0;
    const u32 frames = big ? 3000 : 600;
    for (u32 f = 0; f < frames; ++f) {
        // A random tenth of the meshes in view, changing every 30 frames.
        std::mt19937 pick(static_cast<u32>(f / 30));
        for (u32 k = 0; k < count / 10; ++k) {
            const u32 i = static_cast<u32>(pick() % count);
            const std::vector<u32>& all = (i % 50 == 0) ? large.all : small.all;
            if (w.streamer->ready(i)) {
                w.streamer->want(i, all);
                w.streamer->touch(i, all, w.frame + 1);
            }
        }
        w.step();
        waits += w.streamer->stats().waiting;
    }
    const StreamingStats& s = w.streamer->stats();
    GIANT_CHECK(s.used_bytes <= s.pool_bytes);
    if (big) {
        std::printf("[stress D] %u mixed meshes, pool %.1f MiB: used %.1f MiB, %u waits over %u frames; "
                    "update worst %.2f ms, mean %.3f ms\n",
                    count, mib(pool), mib(s.used_bytes), waits, frames, w.worst_ms,
                    w.total_ms / std::max(1u, w.frames));
    }
}

// What a mesh costs while it is in the world, whether seen or not: the CPU
// keeps its cluster copy and its laid-out geometry; the GPU keeps its
// cluster tables and its coarsest level.
GIANT_TEST("streaming stress: what a mesh holds in memory") {
    std::vector<u32> sizes{32u, 128u};
    if (big_run()) sizes.push_back(512u); // (half a million triangles: world-scale runs only)
    for (const u32 segments : sizes) {
        Shape shape(segments);
        const geometry::ClusterMesh& m = shape.mesh;
        const u64 cpu_copy = m.vertices.size() * sizeof(geometry::Vertex) + m.indices.size() * 4 +
                             m.clusters.size() * sizeof(geometry::Cluster) + m.groups.size() * sizeof(geometry::ClusterGroup);
        const u64 laid = shape.lay->blob.size();
        // Laying a mesh out again (what keeping only one CPU copy would cost at each load).
        std::vector<gpu::Cluster> relaid(m.clusters.size());
        const double lay_began = now_ms();
        const bool lay_ok = GeometryStreamer::lay_out(m, relaid) != nullptr;
        const double lay_ms = now_ms() - lay_began;
        GIANT_CHECK(lay_ok);
        World w(laid + (1u << 20));
        GIANT_CHECK(w.streamer->init() && w.streamer->add(0, shape.lay));
        w.step();
        const u64 roots = w.streamer->stats().used_bytes;
        GIANT_CHECK(roots > 0 && laid >= roots);
        if (big_run()) {
            std::printf("[stress E] %u triangles: CPU copy %.2f MiB + laid out %.2f MiB (always in RAM); "
                        "GPU cluster tables %.2f MiB + coarsest %.3f MiB (always), all detail %.2f MiB; laying out again %.1f ms\n",
                        static_cast<u32>(m.indices.size() / 3), mib(cpu_copy), mib(laid),
                        mib(m.clusters.size() * sizeof(gpu::Cluster) + m.groups.size() * 64), mib(roots), mib(laid), lay_ms);
        }
    }
}
