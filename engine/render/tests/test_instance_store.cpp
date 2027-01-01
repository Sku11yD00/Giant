// The instances kept on the GPU by cell: what is uploaded, and the layout
// the shaders read (common.slang load_instance, instance_drawn).
#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"
#include "giant_test.h"
#include "gpu_layout.h"
#include "terrain_paint.h"
#include "cells.h"
#include "instance_store.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {
struct Store {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<InstanceStore> store;
    explicit Store(rhi::Backend backend = rhi::Backend::null) {
        rhi::DeviceDesc desc;
        desc.backend = backend;
        desc.software_adapter = backend == rhi::Backend::d3d12;
        desc.debug_layer = backend == rhi::Backend::d3d12;
        device = rhi::create_device(desc);
        if (device != nullptr) store = std::make_unique<InstanceStore>(*device);
    }
    bool update(const std::vector<Instance>& in, const std::vector<CellRange>& cells, const DVec3& camera,
                const std::vector<u32>& drawn, u32 materials = 4) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        const bool ok = store->update(*cmd, in, cells, materials, camera, drawn);
        device->end_frame();
        return ok;
    }
    // What a shader's load_instance gives: the camera-relative translation.
    Vec3 translation(u32 index) {
        const std::vector<u8> b = device->read_buffer(store->buffer());
        gpu::Instance g;
        std::memcpy(&g, b.data() + index * sizeof(g), sizeof(g));
        float a[3];
        std::memcpy(a, b.data() + g.anchor, sizeof(a));
        return {g.model[3] + a[0], g.model[7] + a[1], g.model[11] + a[2]};
    }
    bool drawn(u32 index) {
        const std::vector<u8> b = device->read_buffer(store->buffer());
        u32 word;
        std::memcpy(&word, b.data() + store->skip_offset() + (index / 32) * 4, 4);
        return (word & (1u << (index % 32))) == 0;
    }
};

Instance at(double x, double z) {
    Instance i;
    i.position = {x, 0.0, z};
    return i;
}
} // namespace

GIANT_TEST("instance store: a copy's tone rides over its material's index, spread evenly by its seed") {
    // Ids counting up (entities) and arbitrary seeds alike fill the tones about evenly: no tone
    // more than twice or under half its share over 100,000 seeds.
    std::vector<u32> count(gpu::k_copy_tones, 0);
    GIANT_CHECK(copy_tone_of(0) == gpu::k_copy_tones / 2); // none given: the middle, drawn as without grime
    for (u32 seed = 1; seed <= 100000; ++seed) ++count[copy_tone_of(seed)];
    u32 least = ~0u, most = 0;
    for (const u32 n : count) {
        least = std::min(least, n);
        most = std::max(most, n);
    }
    const double share = 100000.0 / gpu::k_copy_tones;
    GIANT_CHECK(least > share * 0.5 && most < share * 2.0);
    // Neighbouring ids are not neighbouring tones (two walls side by side differ).
    u32 close = 0;
    constexpr int k_near = static_cast<int>(gpu::k_copy_tones / 32);
    for (u32 seed = 0; seed < 1000; ++seed) {
        const int d = static_cast<int>(copy_tone_of(seed)) - static_cast<int>(copy_tone_of(seed + 1));
        close += (d > -k_near && d < k_near) ? 1u : 0u;
    }
    GIANT_CHECK(close < 100);
    // On the GPU: the material's index under the tone, the flags over it, each read back whole,
    // the largest index (the default, past 2^20 - 2 materials) too.
    Store s;
    if (s.device == nullptr) return;
    Instance a = at(1.0, 1.0);
    a.material = 3;
    a.seed = 12345;
    a.laid = true;
    a.always_mesh = true;
    a.blotches = Blotches::own;
    Instance b = at(2.0, 1.0);
    b.material = 1;
    b.seed = 0xFFFFFFFFu;
    b.blotches = Blotches::none;
    const std::vector<Instance> in = {a, b};
    GIANT_CHECK(s.update(in, {}, DVec3{}, {0, 1}, gpu::k_material_index_mask));
    const std::vector<u8> bytes = s.device->read_buffer(s.store->buffer());
    gpu::Instance ga, gb;
    std::memcpy(&ga, bytes.data(), sizeof(ga));
    std::memcpy(&gb, bytes.data() + sizeof(ga), sizeof(gb));
    GIANT_CHECK((ga.material & gpu::k_material_index_mask) == 3u && (gb.material & gpu::k_material_index_mask) == 1u);
    GIANT_CHECK(((ga.material >> gpu::k_copy_tone_shift) & (gpu::k_copy_tones - 1u)) == copy_tone_of(12345));
    GIANT_CHECK(((gb.material >> gpu::k_copy_tone_shift) & (gpu::k_copy_tones - 1u)) == copy_tone_of(0xFFFFFFFFu));
    GIANT_CHECK((ga.material & gpu::k_laid_bit) != 0u && (ga.material & gpu::k_always_mesh_bit) != 0u);
    GIANT_CHECK((ga.material & gpu::k_blotches_own_bit) != 0u && (ga.material & gpu::k_blotches_none_bit) == 0u);
    GIANT_CHECK((gb.material & gpu::k_blotches_none_bit) != 0u);
    GIANT_CHECK((gb.material & (gpu::k_laid_bit | gpu::k_always_mesh_bit | gpu::k_blotches_own_bit)) == 0u);
    // On a road: both bits.
    b.blotches = Blotches::paved;
    GIANT_CHECK(s.update({a, b}, {}, DVec3{}, {0, 1}, gpu::k_material_index_mask));
    const std::vector<u8> paved = s.device->read_buffer(s.store->buffer());
    std::memcpy(&gb, paved.data() + sizeof(ga), sizeof(gb));
    GIANT_CHECK((gb.material & gpu::k_blotches_none_bit) != 0u && (gb.material & gpu::k_blotches_own_bit) != 0u);
    // Out of range: the default, the mask's whole value, with the tone untouched over it.
    Instance c = at(3.0, 1.0);
    c.material = gpu::k_material_index_mask + 5;
    c.seed = 7;
    GIANT_CHECK(s.update({c}, {}, DVec3{}, {0}, gpu::k_material_index_mask));
    const std::vector<u8> again = s.device->read_buffer(s.store->buffer());
    gpu::Instance gc;
    std::memcpy(&gc, again.data(), sizeof(gc));
    GIANT_CHECK((gc.material & gpu::k_material_index_mask) == gpu::k_material_index_mask);
    GIANT_CHECK(((gc.material >> gpu::k_copy_tone_shift) & (gpu::k_copy_tones - 1u)) == copy_tone_of(7));
}

GIANT_TEST("instance store: only cells that changed are uploaded; anchors follow the camera") {
    Store s;
    std::vector<Instance> in{at(1000.0, 0.0), at(1010.0, 5.0), at(-20000.0, 3.0)};
    std::vector<CellRange> cells{{0, 2, 1}, {2, 1, 2}};
    GIANT_CHECK(s.update(in, cells, {1000.0, 0.0, 0.0}, {0, 1, 2}));
    GIANT_CHECK(s.store->uploaded() == 3);
    GIANT_CHECK(std::fabs(s.translation(1).x - 10.0f) < 1e-4f && std::fabs(s.translation(1).z - 5.0f) < 1e-4f);
    // The camera moves: nothing uploaded, positions still right.
    GIANT_CHECK(s.update(in, cells, {-20000.0, 0.0, 0.0}, {0, 1, 2}));
    GIANT_CHECK(s.store->uploaded() == 0);
    GIANT_CHECK(std::fabs(s.translation(2).z - 3.0f) < 1e-4f && std::fabs(s.translation(2).x) < 1e-4f);
    GIANT_CHECK(std::fabs(s.translation(0).x - 21000.0f) < 1e-2f);
    // One cell changes.
    in[2].position.z = 7.0;
    cells[1].version = 3;
    GIANT_CHECK(s.update(in, cells, {-20000.0, 0.0, 0.0}, {0, 2}));
    GIANT_CHECK(s.store->uploaded() == 1);
    GIANT_CHECK(std::fabs(s.translation(2).z - 7.0f) < 1e-4f);
    GIANT_CHECK(s.drawn(0) && !s.drawn(1) && s.drawn(2));
    // Another layout, or a smaller material table: everything.
    cells = {{0, 3, 4}};
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}));
    GIANT_CHECK(s.store->uploaded() == 3);
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}, 3));
    GIANT_CHECK(s.store->uploaded() == 3);
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}, 3));
    GIANT_CHECK(s.store->uploaded() == 0);
    // A bigger one changes nothing uploaded (every material was in the table)...
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}, 6));
    GIANT_CHECK(s.store->uploaded() == 0);
    // ...unless one was past it (drawn with the default until then).
    in[1].material = 7;
    cells[0].version = 5;
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}, 6));
    GIANT_CHECK(s.store->uploaded() == 3);
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}, 8));
    GIANT_CHECK(s.store->uploaded() == 3);
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}, 9));
    GIANT_CHECK(s.store->uploaded() == 0);
}

namespace {
// Cells of `per` instances each, `count` of them, the instances spread along x from `x`.
void grid(std::vector<Instance>& in, std::vector<CellRange>& cells, u32 count, u32 per, double x, u64 version) {
    for (u32 c = 0; c < count; ++c) {
        cells.push_back({static_cast<u32>(in.size()), per, version + c});
        for (u32 i = 0; i < per; ++i) in.push_back(at(x + c * 100.0 + i, double(c)));
    }
}

// A store outgrowing its buffer (instances or cells) keeps what it held: copied on the GPU, not
// uploaded again; the new cells alone go up. `anchors`: the GPU ran the copy's anchor move (not the
// null device), so positions are checked too.
void grows_without_uploading(Store& s, bool anchors) {
    std::vector<Instance> in;
    std::vector<CellRange> cells;
    grid(in, cells, 4, 200, 1000.0, 1); // 800: the buffer has room for 1,200
    std::vector<u32> drawn;
    const auto all_drawn = [&] {
        drawn.resize(in.size());
        for (u32 i = 0; i < in.size(); ++i) drawn[i] = i;
    };
    all_drawn();
    const DVec3 camera{1000.0, 0.0, 0.0};
    GIANT_CHECK(s.update(in, cells, camera, drawn));
    GIANT_CHECK(s.store->uploaded() == 800 && s.store->carried() == 0);
    const rhi::BufferHandle first = s.store->buffer();
    // 600 more: past its room.
    grid(in, cells, 3, 200, 5000.0, 100);
    all_drawn();
    GIANT_CHECK(s.update(in, cells, camera, drawn));
    GIANT_CHECK(s.store->buffer() != first);
    GIANT_CHECK(s.store->uploaded() == 600);
    GIANT_CHECK(s.store->carried() == 800);
    GIANT_CHECK(s.drawn(0) && s.drawn(799) && s.drawn(1399));
    if (anchors) {
        GIANT_CHECK(std::fabs(s.translation(0).x) < 1e-3f);
        GIANT_CHECK(std::fabs(s.translation(799).x - 499.0f) < 1e-3f && std::fabs(s.translation(799).z - 3.0f) < 1e-4f);
        GIANT_CHECK(std::fabs(s.translation(1399).x - 4399.0f) < 1e-2f);
    }
    // Then 5,000 cells (past the anchors' room): one instance each.
    const u32 before = static_cast<u32>(in.size());
    grid(in, cells, 5000, 1, -3000.0, 1000);
    all_drawn();
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, drawn));
    GIANT_CHECK(s.store->uploaded() == 5000 && s.store->carried() == before);
    if (anchors) {
        GIANT_CHECK(std::fabs(s.translation(5).x - 1005.0f) < 1e-2f);
        GIANT_CHECK(std::fabs(s.translation(before + 7).x - (-3000.0f + 700.0f)) < 1e-2f);
    }
    // And on: nothing changed, nothing uploaded, the camera moved.
    GIANT_CHECK(s.update(in, cells, {1000.0, 0.0, 0.0}, drawn));
    GIANT_CHECK(s.store->uploaded() == 0 && s.store->carried() == 0);
    if (anchors) {
        GIANT_CHECK(std::fabs(s.translation(5).x - 5.0f) < 1e-3f);
    }
}
} // namespace

GIANT_TEST("instance store: a store outgrowing its buffer copies what it held over, uploading the new cells alone") {
    Store s;
    grows_without_uploading(s, false);
}

GIANT_TEST("render: d3d12 a store outgrowing its buffer keeps its instances where they were, anchors moved with it") {
    Store s(rhi::Backend::d3d12);
    if (s.device == nullptr) return; // not on Windows
    grows_without_uploading(s, true);
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("instance store: a cell changed in part uploads that part alone, from the anchor it has") {
    Store s;
    std::vector<Instance> in;
    for (int i = 0; i < 100; ++i) in.push_back(at(5000.0 + i, 0.0));
    std::vector<CellRange> cells{{0, 100, 1}};
    GIANT_CHECK(s.update(in, cells, {5000.0, 0.0, 0.0}, {}));
    GIANT_CHECK(s.store->uploaded() == 100);
    // Instances 40 and 41 move (a swinging lantern, say), the first too.
    in[0].position.z = 2.0;
    in[40].position.z = 3.0;
    in[41].position.z = 4.0;
    cells[0] = {0, 100, 2, 1, 40, 2};
    GIANT_CHECK(s.update(in, cells, {5000.0, 0.0, 0.0}, {}));
    GIANT_CHECK(s.store->uploaded() == 2);
    GIANT_CHECK(std::fabs(s.translation(40).z - 3.0f) < 1e-4f && std::fabs(s.translation(41).z - 4.0f) < 1e-4f);
    GIANT_CHECK(std::fabs(s.translation(41).x - 41.0f) < 1e-4f);
    GIANT_CHECK(std::fabs(s.translation(0).z) < 1e-4f); // outside the part: as uploaded
    // Seen at another version than the part was made from: all of it.
    cells[0] = {0, 100, 4, 3, 0, 1};
    GIANT_CHECK(s.update(in, cells, {5000.0, 0.0, 0.0}, {}));
    GIANT_CHECK(s.store->uploaded() == 100);
    GIANT_CHECK(std::fabs(s.translation(0).z - 2.0f) < 1e-4f);
}

GIANT_TEST("instance store: without cells everything goes up every frame; it grows") {
    Store s;
    std::vector<Instance> in{at(5.0, 0.0), at(6.0, 0.0)};
    GIANT_CHECK(s.update(in, {}, {5.0, 0.0, 0.0}, {0, 1}));
    GIANT_CHECK(s.update(in, {}, {5.0, 0.0, 0.0}, {0, 1}));
    GIANT_CHECK(s.store->uploaded() == 2);
    GIANT_CHECK(std::fabs(s.translation(1).x - 1.0f) < 1e-5f);
    // Cells that do not cover the instances are not used.
    GIANT_CHECK(s.update(in, {{0, 1, 1}}, {5.0, 0.0, 0.0}, {0, 1}));
    GIANT_CHECK(s.store->uploaded() == 2);
    in.assign(5000, at(1.0, 2.0));
    in[4999].position.x = 3.0;
    std::vector<u32> drawn(5000);
    for (u32 i = 0; i < 5000; ++i) drawn[i] = i;
    GIANT_CHECK(s.update(in, {{0, 5000, 9}}, {0.0, 0.0, 0.0}, drawn));
    GIANT_CHECK(s.store->uploaded() == 5000);
    GIANT_CHECK(std::fabs(s.translation(4999).x - 3.0f) < 1e-5f && s.drawn(4999));
}

GIANT_TEST("instance store: a changed cell after an empty one is found by its slot") {
    Store s;
    std::vector<Instance> in{at(1.0, 0.0), at(3.0, 0.0), at(4.0, 0.0)};
    // The middle cell holds nothing (decals only): it shares `first` with the next.
    std::vector<CellRange> cells{{0, 1, 1}, {1, 0, 2}, {1, 2, 3}};
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}));
    in[1].position.x = 50.0;
    cells[2].version = 4;
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}));
    GIANT_CHECK(s.store->uploaded() == 2);
    GIANT_CHECK(std::fabs(s.translation(1).x - 50.0f) < 1e-4f);
    // Two changed cells in a row, one of them empty.
    cells[1].version = 5;
    cells[2].version = 6;
    in[2].position.x = 60.0;
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2}));
    GIANT_CHECK(s.store->uploaded() == 2);
    GIANT_CHECK(std::fabs(s.translation(2).x - 60.0f) < 1e-4f);
}

GIANT_TEST("instance store: cells coming, going and moving upload only themselves") {
    Store s;
    std::vector<Instance> in{at(1.0, 0.0), at(2.0, 0.0), at(100.0, 0.0), at(200.0, 0.0)};
    std::vector<CellRange> cells{{0, 2, 1}, {2, 1, 2}, {3, 1, 3}};
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2, 3}));
    // The middle cell goes (a hole of its own), and a cell joins at the end.
    in[2] = Instance{};
    in[2].mesh = k_no_mesh;
    in.push_back(at(300.0, 0.0));
    in.push_back(at(301.0, 0.0));
    cells = {{0, 2, 1}, {2, 1, 7}, {3, 1, 3}, {4, 2, 8}};
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 3, 4, 5}));
    GIANT_CHECK(s.store->uploaded() == 2); // (the hole is never drawn: not sent)
    for (u32 i : {0u, 1u, 3u, 4u, 5u}) {
        GIANT_CHECK(std::fabs(s.translation(i).x - static_cast<float>(in[i].position.x)) < 1e-3f);
    }
    GIANT_CHECK(!s.drawn(2));
    // The camera moves: the kept cells' anchors still place them.
    GIANT_CHECK(s.update(in, cells, {50.0, 0.0, 0.0}, {0, 1, 3, 4, 5}));
    GIANT_CHECK(s.store->uploaded() == 0);
    for (u32 i : {0u, 1u, 3u, 4u, 5u}) {
        GIANT_CHECK(std::fabs(s.translation(i).x - static_cast<float>(in[i].position.x - 50.0)) < 1e-3f);
    }
    // Two cells join into one place (a hole and its neighbour): just it.
    in[2] = at(150.0, 0.0);
    cells = {{0, 2, 1}, {2, 2, 9}, {4, 2, 8}};
    in[3] = at(151.0, 0.0);
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, {0, 1, 2, 3, 4, 5}));
    GIANT_CHECK(s.store->uploaded() == 2);
    for (u32 i = 0; i < 6; ++i) {
        GIANT_CHECK(std::fabs(s.translation(i).x - static_cast<float>(in[i].position.x)) < 1e-3f);
    }
}

GIANT_TEST("changed cells: lists the cells not exactly as seen") {
    std::vector<CellRange> seen;
    std::vector<CellRange> changed;
    const std::vector<CellRange> a{{0, 2, 1}, {2, 0, 2}, {2, 3, 3}};
    GIANT_CHECK(!changed_cells(a, 5, seen, changed)); // nothing seen yet
    GIANT_CHECK(changed_cells(a, 5, seen, changed) && changed.empty());
    const std::vector<CellRange> b{{0, 2, 1}, {2, 0, 4}, {2, 3, 3}, {5, 2, 5}};
    GIANT_CHECK(changed_cells(b, 7, seen, changed) && changed.size() == 2);
    GIANT_CHECK(changed[0].version == 4 && changed[1].version == 5);
    const std::vector<CellRange> c{{0, 4, 1}, {4, 3, 6}};
    GIANT_CHECK(changed_cells(c, 7, seen, changed) && changed.size() == 2); // same versions, other places
    GIANT_CHECK(!changed_cells(a, 5, seen, changed)); // fewer instances: everything
    GIANT_CHECK(!changed_cells(std::vector<CellRange>{{0, 2, 1}, {3, 2, 2}}, 5, seen, changed)); // a gap
    GIANT_CHECK(seen.empty());
    // A cell changed only in part from the version seen: just that part.
    GIANT_CHECK(!changed_cells(b, 7, seen, changed));
    std::vector<CellRange> d = b;
    d[2] = {2, 3, 9, 3, 1, 1}; // from version 3, only its second instance
    GIANT_CHECK(changed_cells(d, 7, seen, changed) && changed.size() == 1);
    GIANT_CHECK(changed[0].first == 3 && changed[0].count == 1 && changed[0].version == 9);
    // Seen at another version (a frame skipped): the whole cell.
    std::vector<CellRange> e = d;
    e[2] = {2, 3, 10, 3, 1, 1}; // still "from 3", but 9 was seen
    GIANT_CHECK(changed_cells(e, 7, seen, changed) && changed.size() == 1);
    GIANT_CHECK(changed[0].first == 2 && changed[0].count == 3);
}

GIANT_TEST("terrain paint: the table's hash is pinned (terrain.slang's paint_hash computes the same)") {
    GIANT_CHECK(render::terrain_paint_hash(0, 0) == 0u);
    GIANT_CHECK(render::terrain_paint_hash(1, 0) == 0xc80d83e3u);
    GIANT_CHECK(render::terrain_paint_hash(-3, 7) == 0xea3eea76u);
    GIANT_CHECK(render::terrain_paint_hash(2147483647, -2147483647 - 1) == 0x190e577au);
}

GIANT_TEST("terrain paint: a full pool keeps new tiles waiting, in order, while painted ones still update") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    render::GroundTileStore store(*device, 2 * 8 * 8 * render::k_terrain_paint_channels); // two tiles' room
    store.set_grid(64.0, 8);
    const std::vector<u8> tile(8 * 8 * render::k_terrain_paint_channels, 3);
    const auto frame = [&](bool table) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        render::GroundTileStore::Frame out;
        const bool drawn = store.update(*cmd, 1u << 20, table, out);
        device->end_frame();
        return drawn;
    };
    GIANT_CHECK(store.set(0, 0, tile) && store.set(1, 0, tile));
    GIANT_CHECK(!frame(false) && store.waiting() == 0); // uploaded, no table asked for
    GIANT_CHECK(frame(true));
    GIANT_CHECK(store.set(5, 5, tile) && store.set(6, 5, tile)); // no room for these
    GIANT_CHECK(store.set(0, 0, tile));                          // a repaint behind them
    GIANT_CHECK(frame(true) && store.waiting() == 2);            // it went; they wait
    GIANT_CHECK(frame(true) && store.waiting() == 2);            // not tried again while full
    GIANT_CHECK(store.set(1, 0, {}));                            // a block freed: the first in line takes it
    GIANT_CHECK(frame(true) && store.waiting() == 1 && store.tiles() == 3);
    store.clear();
    GIANT_CHECK(!frame(true) && store.tiles() == 0 && store.waiting() == 0);
}

GIANT_TEST("ground tile store: uploaded tiles' bytes are kept for the next; thousands gone at once are freed a share a frame") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    render::GroundTileStore store(*device);
    store.set_grid(64.0, 8);
    const usize bytes = 8 * 8 * render::k_terrain_paint_channels;
    std::vector<u8> tile(bytes, 3);
    const auto frame = [&](u64 budget) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        render::GroundTileStore::Frame out;
        store.update(*cmd, budget, true, out);
        device->end_frame();
        return out.sent / bytes;
    };
    using Store = render::GroundTileStore;
    // A store only given vectors keeps none (the foliage's: nothing would take them).
    GIANT_CHECK(store.set(0, 9, tile) && frame(u64{1} << 20) == 1 && store.spare() == 0 && store.freeing() == 0);
    GIANT_CHECK(store.set(0, 9, {}));
    // Copies wait in their own buffers, which are kept once uploaded.
    for (i32 x = 0; x < 40; ++x) GIANT_CHECK(store.set_copy(x, 0, tile));
    GIANT_CHECK(!store.set_copy(0, 0, {}) && !store.set_copy(0, 0, std::span<const u8>(tile).first(8)));
    GIANT_CHECK(store.waiting() == 40 && store.spare() == 0);
    GIANT_CHECK(frame(u64{1} << 20) == 40 && store.waiting() == 0 && store.spare() == 40);
    // The next take those: as many kept again after.
    tile[5] = 9;
    for (i32 x = 0; x < 30; ++x) GIANT_CHECK(store.set_copy(x, 1, tile));
    GIANT_CHECK(store.spare() == 10);
    GIANT_CHECK(frame(u64{1} << 20) == 30 && store.spare() == 40 && store.tiles() == 70);

    // Tiles taken away while they wait are passed over, in any order, and one set again goes once.
    for (i32 x = 0; x < 20; ++x) GIANT_CHECK(store.set_copy(x, 2, tile));
    for (i32 x = 0; x < 20; x += 2) GIANT_CHECK(store.set(x, 2, {}));
    GIANT_CHECK(store.set_copy(4, 2, tile));
    GIANT_CHECK(store.waiting() == 11 && store.tiles() == 81);
    GIANT_CHECK(frame(4 * bytes) == 4 && store.waiting() == 7);
    GIANT_CHECK(store.set(19, 2, {}) && store.waiting() == 6);
    GIANT_CHECK(frame(u64{1} << 20) == 6 && store.waiting() == 0 && store.tiles() == 80);
    GIANT_CHECK(frame(u64{1} << 20) == 0);

    // Far more waiting than are kept: cleared, their bytes go a share an update.
    for (i32 x = 0; x < 1000; ++x) GIANT_CHECK(store.set(x, 3, tile));
    store.clear();
    GIANT_CHECK(store.tiles() == 0 && store.waiting() == 0 && store.spare() == Store::k_spare);
    const usize freeing = store.freeing();
    GIANT_CHECK(freeing == 1000 + 40 - Store::k_spare);
    frame(u64{1} << 20);
    GIANT_CHECK(store.freeing() == freeing - Store::k_frees_per_frame);
    // Another grid: none of the old size is kept.
    store.set_grid(64.0, 16);
    GIANT_CHECK(store.spare() == 0 && store.freeing() == freeing - Store::k_frees_per_frame + Store::k_spare);
}

GIANT_TEST("instance store: room for the GPU's own instances after the scene's, not drawn, anchored at the camera") {
    Store s;
    std::vector<Instance> in{at(1000.0, 0.0), at(1010.0, 5.0)};
    rhi::CommandList* cmd = s.device->begin_frame(nullptr);
    const std::vector<u32> drawn{0, 1};
    GIANT_CHECK(s.store->update(*cmd, in, {}, 4, {1000.0, 0.0, 0.0}, drawn, 100));
    s.device->end_frame();
    GIANT_CHECK(s.store->generated_first() == 2);
    GIANT_CHECK(s.drawn(0) && s.drawn(1));
    for (u32 i = 2; i < 102; ++i) GIANT_CHECK(!s.drawn(i)); // (the GPU clears what it writes)
    // Their anchor is the camera: zero.
    const std::vector<u8> b = s.device->read_buffer(s.store->buffer());
    float a[3];
    std::memcpy(a, b.data() + s.store->generated_anchor(), sizeof(a));
    GIANT_CHECK(a[0] == 0.0f && a[1] == 0.0f && a[2] == 0.0f);
    GIANT_CHECK(std::fabs(s.translation(1).x - 10.0f) < 1e-4f);
}

GIANT_TEST("ground tile store: samples of any size (GPU foliage's heights and crush, 4 bytes each)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    render::GroundTileStore store(*device, u64{1} << 20, 4, "test heights");
    store.set_grid(64.0, 16);
    GIANT_CHECK(!store.set(0, 0, std::vector<u8>(16 * 16, 1))); // a byte a sample: the wrong size
    GIANT_CHECK(store.set(0, 0, std::vector<u8>(16 * 16 * 4, 1)));
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    render::GroundTileStore::Frame out;
    GIANT_CHECK(store.update(*cmd, 1u << 20, true, out));
    device->end_frame();
    GIANT_CHECK(store.tiles() == 1 && store.waiting() == 0);
}

GIANT_TEST("ground tile store: a tile of heights has its highest in the table, also when it is set anew") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    render::GroundTileStore store(*device, u64{1} << 20, 4, "test heights", true);
    store.set_grid(64.0, 4);
    const auto set = [&](i32 x, float low, float high) {
        std::vector<float> heights(16, low);
        heights[11] = high;
        std::vector<u8> bytes(heights.size() * 4);
        std::memcpy(bytes.data(), heights.data(), bytes.size());
        GIANT_CHECK(store.set(x, -7, std::move(bytes)));
    };
    const auto top = [&](i32 x) { // of the tile's entry in the table a frame's shaders get
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        render::GroundTileStore::Frame out;
        float found = -1.0f;
        GIANT_CHECK(store.update(*cmd, 1u << 20, true, out));
        for (u32 e = 1; out.table.data != nullptr && e <= out.table_mask + 1; ++e) {
            u32 words[4];
            std::memcpy(words, static_cast<const u8*>(static_cast<const void*>(out.table.data)) + usize{e} * 16, 16);
            if (words[2] != ~0u && static_cast<i32>(words[0]) == x && static_cast<i32>(words[1]) == -7) {
                std::memcpy(&found, &words[3], 4);
            }
        }
        device->end_frame();
        return found;
    };
    set(2, -30.0f, -12.5f); // (all under 0: not taken for 0)
    set(3, 5.0f, 90.0f);
    GIANT_CHECK(top(2) == -12.5f && top(3) == 90.0f);
    set(3, 5.0f, 140.0f); // dug and heaped: the table made anew for it alone
    GIANT_CHECK(top(3) == 140.0f && top(2) == -12.5f);
    set(3, 5.0f, 6.0f);
    GIANT_CHECK(top(3) == 6.0f);
}

GIANT_TEST("ground tile store: GPU foliage's mask, 2 bytes a texel") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    render::GroundTileStore store(*device, u64{1} << 20, 2, "test mask");
    store.set_grid(64.0, render::k_foliage_mask_side);
    const usize texels = usize{render::k_foliage_mask_side} * render::k_foliage_mask_side;
    GIANT_CHECK(!store.set(0, 0, std::vector<u8>(texels * 4, 1)));
    GIANT_CHECK(store.set(0, 0, std::vector<u8>(texels * 2, 1)));
    GIANT_CHECK(store.set(1, 0, std::vector<u8>(texels * 2, 1)));
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    render::GroundTileStore::Frame out;
    GIANT_CHECK(store.update(*cmd, 1u << 20, true, out));
    device->end_frame();
    GIANT_CHECK(store.tiles() == 2 && store.waiting() == 0);
    GIANT_CHECK(out.sent == texels * 4); // (what it sent, for the stores sharing a budget)
    // Within a budget: one tile a frame at least, none past it after the first.
    for (i32 x = 2; x < 5; ++x) GIANT_CHECK(store.set(x, 0, std::vector<u8>(texels * 2, 1)));
    cmd = device->begin_frame(nullptr);
    GIANT_CHECK(store.update(*cmd, 1, true, out));
    device->end_frame();
    GIANT_CHECK(out.sent == texels * 2 && store.waiting() == 2);
    cmd = device->begin_frame(nullptr);
    GIANT_CHECK(store.update(*cmd, texels * 4, true, out));
    device->end_frame();
    GIANT_CHECK(out.sent == texels * 4 && store.waiting() == 0);
}

GIANT_TEST("instance store: holes (no mesh) are not uploaded, short runs of them inside a cell are") {
    Store s;
    std::vector<Instance> in(1000, at(1.0, 0.0));
    for (Instance& i : in) i.mesh = 0;
    // Cell 0: 100 instances, then 300 holes (its room to grow). Cell 1: 10 holes inside 200
    // instances. Cell 2: holes only (a place a cell left).
    for (u32 i = 100; i < 400; ++i) in[i].mesh = k_no_mesh;
    for (u32 i = 500; i < 510; ++i) in[i].mesh = k_no_mesh;
    for (u32 i = 600; i < 1000; ++i) in[i].mesh = k_no_mesh;
    in[50].position.x = 3.0;
    in[599].position.x = 4.0;
    const std::vector<CellRange> cells{{0, 400, 1}, {400, 200, 2}, {600, 400, 3}};
    std::vector<u32> drawn;
    for (u32 i = 0; i < 1000; ++i) {
        if (in[i].mesh != k_no_mesh) drawn.push_back(i);
    }
    GIANT_CHECK(s.update(in, cells, {0.0, 0.0, 0.0}, drawn));
    GIANT_CHECK(s.store->uploaded() == 300);
    GIANT_CHECK(std::fabs(s.translation(50).x - 3.0f) < 1e-5f && std::fabs(s.translation(599).x - 4.0f) < 1e-5f);
    GIANT_CHECK(s.drawn(50) && !s.drawn(100) && !s.drawn(505) && s.drawn(599) && !s.drawn(700));
}
