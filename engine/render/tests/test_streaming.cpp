// The cluster streamer on its own (src/streaming.h), on the null device:
// pool bookkeeping, loading order, budgets and eviction.
#include "giant/geometry/clusters.h"
#include "giant/geometry/mesh.h"
#include "giant/rhi/rhi.h"
#include "giant_test.h"
#include "streaming.h"

#include <algorithm>
#include <numeric>
#include <random>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::render;

GIANT_TEST("streaming: the pool allocator fits, merges and refuses") {
    PoolAllocator a(100);
    const u64 x = a.allocate(10);
    const u64 y = a.allocate(20);
    const u64 z = a.allocate(30);
    GIANT_CHECK(x == 0 && y == 10 && z == 30 && a.used() == 60);
    GIANT_CHECK(a.allocate(41) == PoolAllocator::k_none); // 40 left
    a.free(y, 20);
    GIANT_CHECK(a.allocate(15) == y); // best fit: the 20-unit hole, not the 40 at the end
    a.free(y, 15);
    a.free(x, 10);
    a.free(z, 30);
    GIANT_CHECK(a.used() == 0 && a.free_ranges() == 1 && a.largest_free() == 100); // all merged back
    GIANT_CHECK(a.allocate(0) == PoolAllocator::k_none);

    // Random churn keeps the books straight.
    PoolAllocator b(1 << 16);
    std::mt19937 rng(7);
    std::vector<std::pair<u64, u64>> live;
    u64 used = 0;
    bool ok = true;
    for (int i = 0; i < 4000; ++i) {
        if (live.empty() || rng() % 3 != 0) {
            const u64 n = 1 + rng() % 300;
            const u64 at = b.allocate(n);
            if (at != PoolAllocator::k_none) {
                for (const auto& [o, s] : live) ok = ok && (at + n <= o || o + s <= at); // no overlap
                live.push_back({at, n});
                used += n;
            }
        } else {
            const usize k = rng() % live.size();
            b.free(live[k].first, live[k].second);
            used -= live[k].second;
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(k));
        }
        ok = ok && b.used() == used;
    }
    GIANT_CHECK(ok);
    for (const auto& [o, s] : live) b.free(o, s);
    GIANT_CHECK(b.used() == 0 && b.free_ranges() == 1);
}

namespace {

struct Bench {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<GeometryStreamer> streamer;
    geometry::ClusterMesh mesh = geometry::build_clusters(geometry::make_sphere(128, 64));
    geometry::GroupLinks links = geometry::link_groups(mesh);
    u32 frame = 0;

    explicit Bench(u64 pool_bytes) {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        streamer = std::make_unique<GeometryStreamer>(*device, pool_bytes);
    }
    bool add(u32 id) {
        std::vector<gpu::Cluster> clusters(mesh.clusters.size());
        return streamer->add(id, mesh, clusters);
    }
    void step() {
        ++frame;
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        streamer->update(*cmd, frame);
        device->end_frame();
    }
    std::vector<u32> all_groups() const {
        std::vector<u32> g(mesh.groups.size());
        std::iota(g.begin(), g.end(), 0u);
        return g;
    }
    u64 bytes_of_all() const {
        // Every group's geometry, as laid out (a lower bound: rounding to units).
        u64 total = 0;
        for (const geometry::Cluster& c : mesh.clusters) total += c.vertex_count * u64{geometry::k_packed_vertex_bytes} + c.triangle_count * 4ull;
        return total;
    }
    // Every loaded group's parents are loaded (the cut stays whole).
    bool closed(u32 id) const {
        const std::vector<u8>& r = streamer->resident(id);
        for (u32 g = 0; g < r.size(); ++g) {
            if (r[g] == 0) continue;
            for (const u32 p : links.parents_of(g)) {
                if (r[p] == 0) return false;
            }
        }
        return true;
    }
    u32 loaded(u32 id) const {
        const std::vector<u8>& r = streamer->resident(id);
        return static_cast<u32>(std::count(r.begin(), r.end(), u8{1}));
    }
};

} // namespace

GIANT_TEST("streaming: the coarsest level loads first, then what is asked for") {
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init());
    GIANT_CHECK(b.add(0));
    GIANT_CHECK(!b.streamer->ready(0)); // nothing loaded before the first frame
    b.step();
    GIANT_CHECK(b.streamer->ready(0));
    u32 roots = 0;
    for (const geometry::ClusterGroup& g : b.mesh.groups) roots += geometry::is_root_group(g) ? 1u : 0u;
    GIANT_CHECK(b.loaded(0) == roots && b.streamer->stats().loaded == roots);

    // Ask for the finest groups only: their parents come along, coarse first.
    std::vector<u32> finest;
    for (u32 g = 0; g < b.mesh.groups.size(); ++g) {
        if (b.mesh.groups[g].depth == 0) finest.push_back(g);
    }
    b.streamer->want(0, finest);
    b.step();
    GIANT_CHECK(b.closed(0));
    GIANT_CHECK(b.loaded(0) == b.mesh.groups.size()); // everything is an ancestor of some finest group
    GIANT_CHECK(b.streamer->stats().waiting == 0);
    GIANT_CHECK(b.streamer->stats().used_bytes >= b.bytes_of_all());
    // Asking again loads nothing; bad requests are ignored.
    b.streamer->want(0, finest);
    const u32 bad[] = {1u << 30};
    b.streamer->want(0, bad);
    b.streamer->want(7, bad);
    b.step();
    GIANT_CHECK(b.streamer->stats().loaded == 0);
}

GIANT_TEST("streaming: groups coming to show are reported once, with the error of what stood in") {
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init());
    GIANT_CHECK(b.add(0));
    GIANT_CHECK(b.streamer->take_shown().empty()); // nothing loaded yet
    b.step();
    // The first groups: nothing finer stood in for them, and they never showed before.
    {
        const std::vector<GeometryStreamer::Shown>& shown = b.streamer->take_shown();
        GIANT_CHECK(shown.size() == 1 && shown[0].mesh == 0 && shown[0].error == geometry::k_terminal_error &&
                    shown[0].since == 0);
    }
    GIANT_CHECK(b.streamer->take_shown().empty()); // taken once
    b.step();
    GIANT_CHECK(b.streamer->take_shown().empty()); // nothing new came
    // One finest group asked for: it and its missing ancestors come; the largest error that stood
    // in for them is reported.
    u32 finest = 0;
    while (b.mesh.groups[finest].depth != 0) ++finest;
    const std::vector<u8> before = b.streamer->resident(0);
    const u32 one[] = {finest};
    b.streamer->want(0, one);
    b.step();
    float largest = -1.0f;
    const std::vector<u8>& after = b.streamer->resident(0);
    for (u32 g = 0; g < after.size(); ++g) {
        if (after[g] != 0 && before[g] == 0) largest = std::max(largest, b.mesh.groups[g].simplified.error);
    }
    GIANT_CHECK(largest > 0.0f && largest < geometry::k_terminal_error);
    const std::vector<GeometryStreamer::Shown>& shown = b.streamer->take_shown();
    GIANT_CHECK(shown.size() == 1 && shown[0].mesh == 0 && shown[0].error == largest && shown[0].since == 0);
}

GIANT_TEST("streaming: groups shown again after eviction say when they went") {
    // A pool with room for the coarsest level and about half the rest (as below).
    Bench probe(64ull << 20);
    GIANT_CHECK(probe.streamer->init() && probe.add(0));
    probe.step();
    const u64 roots_bytes = probe.streamer->stats().used_bytes;
    probe.streamer->want(0, probe.all_groups());
    probe.step();
    const u64 all_bytes = probe.streamer->stats().used_bytes;
    Bench b(2 * roots_bytes + (all_bytes - roots_bytes) / 2);
    GIANT_CHECK(b.streamer->init() && b.add(0) && b.add(1));
    b.step();
    for (int i = 0; i < 4; ++i) {
        b.streamer->want(0, b.all_groups());
        b.streamer->touch(0, b.all_groups(), b.frame + 1);
        b.step();
    }
    (void)b.streamer->take_shown();
    // Mesh 1 takes the room of mesh 0's unused detail.
    u32 first_evicted = 0;
    for (u32 i = 0; i < GeometryStreamer::k_keep_frames + 40; ++i) {
        b.streamer->want(1, b.all_groups());
        b.streamer->touch(1, b.all_groups(), b.frame + 1);
        b.step();
        if (first_evicted == 0 && b.streamer->stats().evicted > 0) first_evicted = b.frame;
    }
    GIANT_CHECK(first_evicted > 0);
    (void)b.streamer->take_shown();
    // Mesh 1 removed, mesh 0's detail asked for again: it comes back, reported as gone since
    // the frame it was first evicted at the earliest.
    b.streamer->remove(1);
    b.streamer->want(0, b.all_groups());
    b.step();
    const std::vector<GeometryStreamer::Shown>& shown = b.streamer->take_shown();
    GIANT_CHECK(shown.size() == 1 && shown[0].mesh == 0);
    if (shown.size() == 1) {
        GIANT_CHECK(shown[0].since >= first_evicted && shown[0].since < b.frame);
        GIANT_CHECK(shown[0].error > 0.0f && shown[0].error < geometry::k_terminal_error);
    }
}

GIANT_TEST("streaming: the per-frame budget spreads loading over frames") {
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init());
    GeometryStreamer::Budget budget;
    budget.groups_per_frame = 3;
    b.streamer->set_budget(budget);
    GIANT_CHECK(b.add(0));
    b.step(); // roots first, within the budget too
    const u32 total = static_cast<u32>(b.mesh.groups.size());
    u32 frames = 0;
    bool within = true;
    bool closed = true;
    while (b.loaded(0) < total && frames < 1000) {
        b.streamer->want(0, b.all_groups());
        b.step();
        within = within && b.streamer->stats().loaded <= 3;
        closed = closed && b.closed(0);
        ++frames;
    }
    GIANT_CHECK(within && closed);
    GIANT_CHECK(b.loaded(0) == total);
    GIANT_CHECK(frames >= (total - 1) / 3);
}

GIANT_TEST("streaming: a small pool evicts what went unused, never the coarsest level") {
    Bench probe(64ull << 20);
    GIANT_CHECK(probe.streamer->init() && probe.add(0));
    probe.step();
    const u64 roots_bytes = probe.streamer->stats().used_bytes;
    probe.streamer->want(0, probe.all_groups());
    probe.step();
    const u64 all_bytes = probe.streamer->stats().used_bytes;
    GIANT_CHECK(all_bytes > roots_bytes);

    // Room for two meshes' coarsest levels and about half of one mesh more.
    Bench b(2 * roots_bytes + (all_bytes - roots_bytes) / 2);
    GIANT_CHECK(b.streamer->init() && b.add(0) && b.add(1));
    b.step();
    GIANT_CHECK(b.streamer->ready(0) && b.streamer->ready(1));
    // Mesh 0 fills the pool; it stays in use, so mesh 1 waits.
    for (int i = 0; i < 4; ++i) {
        b.streamer->want(0, b.all_groups());
        b.streamer->touch(0, b.all_groups(), b.frame + 1);
        b.step();
    }
    const u32 kept = b.loaded(0);
    GIANT_CHECK(kept > 0 && b.closed(0));
    b.streamer->want(1, b.all_groups());
    b.step();
    GIANT_CHECK(b.streamer->stats().evicted == 0 && b.streamer->stats().waiting > 0);
    // Mesh 0 goes unused: once old enough its detail makes room for mesh 1.
    bool closed = true;
    u32 evicted = 0;
    for (u32 i = 0; i < GeometryStreamer::k_keep_frames + 40; ++i) {
        b.streamer->want(1, b.all_groups());
        b.streamer->touch(1, b.all_groups(), b.frame + 1);
        b.step();
        evicted += b.streamer->stats().evicted;
        closed = closed && b.closed(0) && b.closed(1);
        GIANT_CHECK(b.streamer->stats().used_bytes <= b.streamer->stats().pool_bytes);
    }
    GIANT_CHECK(evicted > 0 && closed);
    GIANT_CHECK(b.loaded(1) > b.loaded(0));
    GIANT_CHECK(b.streamer->ready(0)); // its coarsest level stays
    // Removing a mesh frees its share.
    const u64 before = b.streamer->stats().used_bytes;
    b.streamer->remove(1);
    GIANT_CHECK(b.streamer->stats().used_bytes < before);
    GIANT_CHECK(!b.streamer->ready(1) && b.streamer->resident(1).empty());
}

GIANT_TEST("streaming: a pool too small for the coarsest level leaves the mesh undrawn") {
    Bench b(1024);
    GIANT_CHECK(b.streamer->init() && b.add(0));
    b.step();
    GIANT_CHECK(!b.streamer->ready(0));
    GIANT_CHECK(b.closed(0));
}

GIANT_TEST("streaming: making room never evicts the parent of what loads") {
    // Everything but the finest level loaded, filling the pool exactly, then
    // left unused long enough to be evictable. Asking for one finest group
    // must keep its (old) parents: culling went through them. Room is made
    // from the other groups when they are enough; otherwise it waits.
    Bench probe(64ull << 20);
    GIANT_CHECK(probe.streamer->init() && probe.add(0));
    probe.step();
    std::vector<u32> coarse;
    for (u32 g = 0; g < probe.mesh.groups.size(); ++g) {
        if (probe.mesh.groups[g].depth >= 1) coarse.push_back(g);
    }
    probe.streamer->want(0, coarse);
    probe.step();
    const u64 coarse_bytes = probe.streamer->stats().used_bytes;

    u32 loaded = 0;
    for (u32 target = 0; target < 7; ++target) {
        Bench b(coarse_bytes);
        GIANT_CHECK(b.streamer->init() && b.add(0));
        b.step();
        b.streamer->want(0, coarse);
        b.step();
        for (u32 i = 0; i < GeometryStreamer::k_keep_frames + 10; ++i) b.step();
        // The target-th finest group.
        u32 seen = 0;
        for (u32 g = 0; g < b.mesh.groups.size(); ++g) {
            if (b.mesh.groups[g].depth != 0) continue;
            if (seen++ != target * 3) continue;
            const u32 one[] = {g};
            for (int k = 0; k < 4; ++k) {
                b.streamer->want(0, one);
                b.step();
                GIANT_CHECK(b.closed(0));
                for (const u32 p : b.links.parents_of(g)) {
                    GIANT_CHECK(b.streamer->resident(0)[p] != 0);
                }
            }
            if (b.streamer->resident(0)[g] != 0) {
                ++loaded;
            } else {
                GIANT_CHECK(b.streamer->stats().waiting == 1);
            }
            break;
        }
    }
    GIANT_CHECK(loaded > 0); // room was made elsewhere at least once
}

GIANT_TEST("streaming: many meshes added in one frame load their coarsest levels within the budget") {
    Bench probe(64ull << 20);
    GIANT_CHECK(probe.streamer->init() && probe.add(0));
    probe.step();
    const u64 roots_bytes = probe.streamer->stats().used_bytes;
    const u32 roots = probe.streamer->stats().loaded;
    GIANT_CHECK(roots_bytes > 0 && roots > 0);

    // 64 meshes at once, with a budget of about two and a half meshes'
    // coarsest levels per frame.
    constexpr u32 k_meshes = 64;
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init());
    GeometryStreamer::Budget budget;
    budget.bytes_per_frame = roots_bytes * 5 / 2;
    b.streamer->set_budget(budget);
    for (u32 i = 0; i < k_meshes; ++i) GIANT_CHECK(b.add(i));
    u32 frames = 0;
    bool within = true;
    bool whole = true;   // a ready mesh has every terminal group in
    bool ordered = true; // meshes become ready in the order they were added
    u64 used = 0;
    u32 ready = 0;
    while (ready < k_meshes && frames < 200) {
        // Culling asks for detail of the ready meshes too: it must wait its turn.
        for (u32 i = 0; i < ready; ++i) b.streamer->want(i, b.all_groups());
        b.step();
        ++frames;
        const StreamingStats& s = b.streamer->stats();
        within = within && s.used_bytes - used <= budget.bytes_per_frame && s.evicted == 0;
        within = within && b.device->last_frame_stats().transient_bytes <=
                               budget.bytes_per_frame + k_meshes * 4096; // plus residency tables
        used = s.used_bytes;
        u32 now = 0;
        for (u32 i = 0; i < k_meshes; ++i) {
            if (!b.streamer->ready(i)) continue;
            ++now;
            ordered = ordered && (i == 0 || b.streamer->ready(i - 1));
            u32 in = 0;
            for (u32 g = 0; g < b.mesh.groups.size(); ++g) {
                in += geometry::is_root_group(b.mesh.groups[g]) && b.streamer->resident(i)[g] != 0 ? 1u : 0u;
            }
            whole = whole && in == roots;
        }
        GIANT_CHECK(now >= ready); // forward progress, never back
        ready = now;
    }
    GIANT_CHECK(within && whole && ordered);
    GIANT_CHECK(ready == k_meshes);
    // At most about 2.5 meshes a frame: the 64 took many frames.
    GIANT_CHECK(frames >= k_meshes * 2 / 5);
}

GIANT_TEST("streaming: a posed mesh shows its depths from a floor that follows what is asked for") {
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init());
    GIANT_CHECK(b.mesh.levels >= 3);
    const u32 coarsest = b.mesh.levels - 1;
    std::vector<gpu::Cluster> clusters(b.mesh.clusters.size());
    GIANT_CHECK(b.streamer->add(0, b.mesh, clusters, true));
    GIANT_CHECK(b.add(1)); // the same, not posed
    // Parents are always deeper (coarser): a floor by depth keeps every
    // shown group's parents shown, so the cut stays whole.
    for (u32 g = 0; g < b.mesh.groups.size(); ++g) {
        for (const u32 p : b.links.parents_of(g)) GIANT_CHECK(b.mesh.groups[p].depth > b.mesh.groups[g].depth);
    }
    const auto shown_closed = [&](u32 id) {
        const std::vector<u8>& s = b.streamer->shown(id);
        for (u32 g = 0; g < s.size(); ++g) {
            if (s[g] == 0) continue;
            for (const u32 p : b.links.parents_of(g)) {
                if (s[p] == 0) return false;
            }
        }
        return true;
    };
    const auto shown_finest = [&](u32 id) {
        const std::vector<u8>& s = b.streamer->shown(id);
        u32 finest = ~0u;
        for (u32 g = 0; g < s.size(); ++g) {
            if (s[g] != 0 && !geometry::is_root_group(b.mesh.groups[g])) finest = std::min(finest, b.mesh.groups[g].depth);
        }
        return finest;
    };
    b.step();
    GIANT_CHECK(b.streamer->ready(0) && b.streamer->ready(1));
    GIANT_CHECK(b.streamer->floor(0) == coarsest && b.streamer->floor(1) == 0);

    // Asked for the finest groups: they load, the floor drops to them, and
    // they show (the shown version moves: the pose pass poses them).
    std::vector<u32> finest;
    for (u32 g = 0; g < b.mesh.groups.size(); ++g) {
        if (b.mesh.groups[g].depth == 0) finest.push_back(g);
    }
    const u32 version = b.streamer->shown_version(0);
    b.streamer->want(0, finest);
    b.streamer->want(1, finest);
    b.step();
    GIANT_CHECK(b.loaded(0) == b.mesh.groups.size());
    GIANT_CHECK(b.streamer->floor(0) == 0 && shown_finest(0) == 0 && shown_closed(0));
    GIANT_CHECK(b.streamer->shown_version(0) != version);
    GIANT_CHECK(b.streamer->shown(1) == b.streamer->resident(1)); // unposed: shown is loaded

    // The renderer's aim is coarse, but the finest groups stay in use: the
    // floor stays.
    for (u32 i = 0; i < GeometryStreamer::k_keep_frames + 20; ++i) {
        b.streamer->aim_floor(0, coarsest);
        b.streamer->touch(0, finest, b.frame + 1);
        b.step();
    }
    GIANT_CHECK(b.streamer->floor(0) == 0);
    // Used no more: after a while the floor rises to the aim; the groups
    // stay loaded but hide (raising moves no version: nothing new to pose).
    const u32 before_rise = b.streamer->shown_version(0);
    for (u32 i = 0; i < GeometryStreamer::k_keep_frames + 2 * GeometryStreamer::k_usage_interval; ++i) {
        b.streamer->aim_floor(0, 1);
        b.step();
    }
    GIANT_CHECK(b.streamer->floor(0) == 1);
    GIANT_CHECK(shown_finest(0) == 1 && shown_closed(0));
    GIANT_CHECK(b.loaded(0) == b.mesh.groups.size());
    GIANT_CHECK(b.streamer->shown_version(0) == before_rise);
    for (const u32 g : finest) GIANT_CHECK(b.streamer->resident(0)[g] != 0 && b.streamer->shown(0)[g] == 0);
    // An aim below the floor lowers it at the next update.
    b.streamer->aim_floor(0, 0);
    b.step();
    GIANT_CHECK(b.streamer->floor(0) == 0 && shown_finest(0) == 0 && b.streamer->shown_version(0) != before_rise);
    // Terminal groups always show, whatever the floor.
    for (u32 i = 0; i < GeometryStreamer::k_keep_frames + 2 * GeometryStreamer::k_usage_interval; ++i) {
        b.streamer->aim_floor(0, coarsest);
        b.step();
    }
    GIANT_CHECK(b.streamer->floor(0) == coarsest);
    for (u32 g = 0; g < b.mesh.groups.size(); ++g) {
        if (geometry::is_root_group(b.mesh.groups[g])) GIANT_CHECK(b.streamer->shown(0)[g] != 0);
    }
    // A usage mark on a hidden group (loaded), as a shadow cull leaves
    // one (it asks for no loads), lowers the floor at the next update.
    const u32 before_mark = b.streamer->shown_version(0);
    b.streamer->aim_floor(0, coarsest); // (the renderer aims before the update, which reads the marks)
    b.streamer->mark_used(0, finest[0], b.frame + 1);
    b.step();
    GIANT_CHECK(b.streamer->floor(0) == 0 && shown_finest(0) == 0 && shown_closed(0));
    GIANT_CHECK(b.streamer->shown_version(0) != before_mark);
    for (u32 i = 0; i < GeometryStreamer::k_keep_frames + 2 * GeometryStreamer::k_usage_interval; ++i) {
        b.streamer->aim_floor(0, coarsest);
        b.step();
    }
    GIANT_CHECK(b.streamer->floor(0) == coarsest);
    // A request for a hidden group (loaded) lowers the floor too.
    b.streamer->want(0, finest);
    b.step();
    GIANT_CHECK(b.streamer->floor(0) == 0 && shown_finest(0) == 0 && shown_closed(0));
    // Unposed meshes ignore aims.
    b.streamer->aim_floor(1, coarsest);
    b.step();
    GIANT_CHECK(b.streamer->floor(1) == 0);
}

GIANT_TEST("streaming: a copy shares the geometry's layout but loads, shows and is removed on its own") {
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init());
    std::vector<gpu::Cluster> clusters(b.mesh.clusters.size());
    GIANT_CHECK(b.streamer->add(0, b.mesh, clusters, true));
    GIANT_CHECK(!b.streamer->add_copy(1, 5)); // no such mesh
    GIANT_CHECK(!b.streamer->add_copy(0, 0)); // itself
    GIANT_CHECK(b.streamer->add_copy(1, 0));
    GIANT_CHECK(b.streamer->add_copy(2, 1)); // a copy of a copy
    b.step();
    GIANT_CHECK(b.streamer->ready(0) && b.streamer->ready(1) && b.streamer->ready(2));
    GIANT_CHECK(b.streamer->floor(1) == b.mesh.levels - 1); // posed, as the original
    GIANT_CHECK(b.streamer->group_base(1) != b.streamer->group_base(0));
    // The copy asks for detail: only it loads it.
    std::vector<u32> finest;
    for (u32 g = 0; g < b.mesh.groups.size(); ++g) {
        if (b.mesh.groups[g].depth == 0) finest.push_back(g);
    }
    const u32 roots = b.loaded(0);
    b.streamer->want(1, finest);
    b.step();
    GIANT_CHECK(b.loaded(1) == b.mesh.groups.size() && b.loaded(0) == roots && b.loaded(2) == roots);
    GIANT_CHECK(b.closed(1));
    // The original goes; the copies keep the layout and go on loading.
    b.streamer->remove(0);
    b.streamer->want(2, finest);
    b.step();
    GIANT_CHECK(b.loaded(2) == b.mesh.groups.size() && b.closed(2));
    GIANT_CHECK(!b.streamer->add_copy(3, 0)); // removed
    b.streamer->remove(1);
    b.streamer->remove(2);
    b.step();
    GIANT_CHECK(b.streamer->stats().used_bytes == 0 && b.streamer->stats().resident_groups == 0);
}

GIANT_TEST("streaming: a slow copy holds a frame's loads to its milliseconds, never under the least") {
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init());
    GeometryStreamer::Budget budget;
    budget.bytes_per_frame = 32ull << 20;
    budget.ms_per_frame = 1.0;
    budget.least_bytes_per_frame = 4096;
    b.streamer->set_budget(budget);
    // Fast enough: the bytes alone.
    for (int i = 0; i < 20; ++i) b.streamer->note_copy(64ull << 20, 1.0);
    GIANT_CHECK(b.streamer->bytes_this_frame() == budget.bytes_per_frame);
    // A slow PC: 8 KB a millisecond (seen over a few frames, not one).
    b.streamer->note_copy(8192, 1.0);
    GIANT_CHECK(b.streamer->bytes_this_frame() > 8192);
    for (int i = 0; i < 60; ++i) b.streamer->note_copy(8192, 1.0);
    // (Rates are taken as at least 100 KB a millisecond: the least then decides, not the rate.)
    GIANT_CHECK(b.streamer->bytes_this_frame() >= 100000 && b.streamer->bytes_this_frame() < 100100);
    budget.least_bytes_per_frame = 200000;
    b.streamer->set_budget(budget);
    GIANT_CHECK(b.streamer->bytes_this_frame() == 200000);
    // A frame's loads stay within it (the first always goes).
    budget.least_bytes_per_frame = 4096;
    b.streamer->set_budget(budget);
    for (int i = 0; i < 60; ++i) b.streamer->note_copy(8192, 1.0);
    GIANT_CHECK(b.add(0));
    u32 frames = 0;
    bool within = true;
    while (b.loaded(0) < b.mesh.groups.size() && frames < 2000) {
        b.streamer->want(0, b.all_groups());
        b.streamer->note_copy(8192, 1.0); // (the real copies here are timed too: held slow)
        b.step();
        const StreamingStats& s = b.streamer->stats();
        within = within && (s.loaded <= 1 || s.loaded_bytes <= s.budget_bytes) && s.budget_bytes <= 100000;
        ++frames;
    }
    GIANT_CHECK(within && b.closed(0) && b.loaded(0) == b.mesh.groups.size());
    // Off (0 ms): the bytes alone, however slow.
    budget.ms_per_frame = 0.0;
    b.streamer->set_budget(budget);
    GIANT_CHECK(b.streamer->bytes_this_frame() == budget.bytes_per_frame);
}

GIANT_TEST("streaming: a mesh removed and added again at its id between updates gets its own table") {
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init() && b.add(0) && b.add(1));
    b.step();
    b.streamer->want(0, b.all_groups());
    b.step();
    GIANT_CHECK(b.loaded(0) == b.mesh.groups.size());
    const u32 roots = b.loaded(1);
    // Dirty, then gone and back before the update: it starts again, coarsest first.
    b.streamer->want(0, b.all_groups());
    b.streamer->remove(0);
    GIANT_CHECK(b.add(0));
    GIANT_CHECK(!b.streamer->ready(0));
    b.step();
    GIANT_CHECK(b.streamer->ready(0) && b.loaded(0) == roots && b.closed(0));
    // Added twice without a remove (a caller's slip): the lists stay whole.
    GIANT_CHECK(b.add(1));
    b.step();
    GIANT_CHECK(b.streamer->ready(1));
    b.streamer->remove(0);
    b.streamer->remove(1);
    b.step();
    GIANT_CHECK(b.streamer->stats().resident_groups == 0);
}

GIANT_TEST("streaming: culling's requests read back after a mesh's id was handed on are dropped") {
    // The null device's request list reads back as zeros: one request is
    // mesh 0's group 0 (a finest group, not loaded).
    Bench b(64ull << 20);
    GIANT_CHECK(b.streamer->init() && b.add(0));
    b.step();
    GIANT_CHECK(b.mesh.groups[0].depth == 0 && b.streamer->resident(0)[0] == 0);
    const auto cull = [&] {
        rhi::CommandList* cmd = b.device->begin_frame(nullptr);
        b.streamer->after_cull(*cmd, 0, 0);
        b.device->end_frame();
    };
    // Asked of this mesh: it loads.
    cull();
    b.streamer->take_gpu_requests(0, 1);
    b.step();
    GIANT_CHECK(b.streamer->resident(0)[0] != 0);
    // Asked of the mesh before, whose id another took since: not loaded.
    cull();
    b.streamer->remove(0);
    GIANT_CHECK(b.add(0));
    b.step();
    GIANT_CHECK(b.streamer->ready(0) && b.streamer->resident(0)[0] == 0);
    b.streamer->take_gpu_requests(0, 1);
    b.step();
    GIANT_CHECK(b.streamer->resident(0)[0] == 0);
    // Asked of it after: it loads.
    cull();
    b.streamer->take_gpu_requests(0, 1);
    b.step();
    GIANT_CHECK(b.streamer->resident(0)[0] != 0 && b.closed(0));
}
