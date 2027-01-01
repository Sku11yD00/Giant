#include "far_scatter.h"

#include "giant/world/far_ground.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace giant::editor {

namespace {

u64 mix(u64 x) { // splitmix64's finaliser
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

constexpr double k_half_diagonal = world::k_cell_size * 0.70710678118654752 + 1.0; // of a cell, and a little
// Groups past the radius the sweep still visits (so those left behind are let go).
constexpr i32 k_sweep_margin = 2;
constexpr float k_top_room = 16.0f;    // metres over a tile's canopy its voxels may reach (they are that coarse where it is far)
constexpr double k_limit_reach = 4096.0; // the far field's limit is worked out from the tiles this near, and is never more
constexpr double k_budget_band = 128.0; // metres past the nearest cell the placer left out, looked at every frame
constexpr u32 k_shape_frames = 30; // between looks at the items' shapes (a texture read since changes a colour)
constexpr u32 k_shape_tries = 20;  // looks that wait for a colour still being read (ten seconds), then without it
constexpr usize k_walk_vertices = 1u << 14; // a mesh of more is measured by its clusters' bounds

u64 hash_of(const world::Canopy& canopy) {
    u64 h = mix(canopy.points);
    for (const world::CanopyColumn& c : canopy.columns) {
        const auto bits = [](float v) { return u64{std::bit_cast<u32>(v)}; };
        h = mix(h ^ (bits(c.ground) | bits(c.height) << 32));
        h = mix(h ^ (bits(c.color.x) | bits(c.color.y) << 32));
        h = mix(h ^ (bits(c.color.z) | bits(c.cover) << 32));
        h = mix(h ^ (bits(c.stays) | bits(c.grass) << 32));
    }
    return h;
}

world::CellCoord cell_at(world::CellCoord group, u32 bit) {
    return {group.x * FarScatter::k_group + static_cast<i32>(bit % FarScatter::k_group),
            group.z * FarScatter::k_group + static_cast<i32>(bit / FarScatter::k_group)};
}

render::FarTile tile_of(world::CellCoord cell, const world::Canopy& canopy) {
    static_assert(render::k_far_tile_columns == world::k_canopy_columns, "a canopy's squares are a far tile's columns");
    render::FarTile tile;
    tile.key = {cell.x, cell.z};
    for (usize k = 0; k < canopy.columns.size(); ++k) {
        const world::CanopyColumn& from = canopy.columns[k];
        render::FarTileColumn& to = tile.columns[k];
        to.ground = from.ground;
        to.height = from.height;
        to.color = from.color;
        to.cover = from.cover;
        to.stays = from.stays;
        to.grass = from.grass;
    }
    return tile;
}

} // namespace

ScatterShapeMaker::Extent ScatterShapeMaker::extent(render::MeshId mesh, const render::Renderer& renderer) {
    const geometry::ClusterMesh* data = renderer.mesh(mesh);
    if (data == nullptr || data->vertices.empty()) return {};
    const auto it = m_extents.find(mesh);
    if (it != m_extents.end() && it->second.vertices == data->vertices.size() && it->second.reach == data->bounds.radius)
        return it->second.extent;
    // How far it reaches from its own axis and how high: a small mesh by its vertices, a large one by its
    // clusters' bounds (a tree of a million vertices is 48 MB to walk: not in a frame).
    float reach = 0.0f, top = 0.0f;
    if (data->vertices.size() <= k_walk_vertices) {
        for (const geometry::Vertex& v : data->vertices) {
            reach = std::max(reach, v.position.x * v.position.x + v.position.z * v.position.z);
            top = std::max(top, v.position.y);
        }
        reach = std::sqrt(reach);
    } else {
        for (const geometry::Cluster& c : data->clusters) {
            if (c.refined >= 0) continue; // (the original triangles' only)
            reach = std::max(reach, std::hypot(c.bounds.center.x, c.bounds.center.z) + c.bounds.radius);
            top = std::max(top, c.bounds.center.y + c.bounds.radius);
        }
    }
    Measured m;
    // (A crown is round, a box is not: its corners reach further than most of it.)
    m.extent.radius = std::isfinite(reach) ? reach * 0.8f : 0.0f;
    m.extent.height = std::isfinite(top) ? top : 0.0f;
    m.vertices = data->vertices.size();
    m.reach = data->bounds.radius;
    m_extents[mesh] = m;
    return m.extent;
}

ScatterShapes ScatterShapeMaker::shapes(const world::Scene& scene, const render::Renderer* renderer,
                                        const MeshLibrary* meshes, TextureLibrary* textures) {
    m_waiting = false;
    const auto extent_of = [&](world::Shape shape, const std::string& mesh) -> Extent {
        switch (shape) {
        case world::Shape::cube:
        case world::Shape::sphere: return {0.5f, 0.5f}; // (about their middle: half stands over the ground)
        case world::Shape::mesh:
            if (renderer != nullptr && meshes != nullptr) {
                if (const MeshLibrary::Mesh* found = meshes->find_normalized(mesh)) return extent(found->id, *renderer);
            }
            return {};
        default: return {};
        }
    };
    const auto color_of = [&](const world::Material& m) -> Vec3 {
        Vec3 average{1.0f, 1.0f, 1.0f};
        if (textures != nullptr && !m.maps.base_color.empty()) {
            // (By its shade too: the same image shaded otherwise is another colour.)
            const std::string key = m.maps.base_color + '|' + m.maps.opacity + '|' + std::to_string(m.alpha_cutoff) + '|' +
                                    std::to_string(TextureLibrary::KeyHash{}(TextureLibrary::colour_key(m.maps)));
            if (const auto it = m_averages.find(key); it != m_averages.end()) {
                average = it->second;
            } else {
                // (Asked for once, as the item drawn near asks: kept once read, never asked again.)
                const TextureLibrary::Entry* e = textures->entry(textures->request(m.maps, m.skin && !m.eye ? &*m.skin : nullptr)[0]);
                if (e != nullptr && e->status != TextureLibrary::Status::cooking) {
                    if (e->status != TextureLibrary::Status::failed) average = e->summary.average_at(m.alpha_cutoff);
                    m_averages.emplace(key, average);
                } else if (e != nullptr) {
                    m_waiting = true;
                }
            }
        }
        const auto clean = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
        return {clean(m.base_color.x * average.x), clean(m.base_color.y * average.y), clean(m.base_color.z * average.z)};
    };
    // How it turns with the year: as it does drawn near. (A file in parts by the part that turns, its leaves':
    // from afar it is those. Its trunk's look is the first, the material's own.)
    const auto turn_of = [&](const world::Material& m, world::Shape shape, const std::string& mesh) {
        world::SeasonTurn turn = world::turns_as(m, mesh);
        if (turn != world::SeasonTurn::evergreen || m.season != world::SeasonTurn::automatic || shape != world::Shape::mesh || meshes == nullptr) return turn;
        if (const MeshLibrary::Mesh* found = meshes->find_normalized(mesh)) {
            for (const MeshLibrary::Part& part : found->parts) {
                if (!part.material) continue;
                const world::SeasonTurn one = world::turns_as(*part.material, mesh);
                if (one == world::SeasonTurn::leaves) return one;
                if (one == world::SeasonTurn::grass) turn = one;
            }
        }
        return turn;
    };
    // The leaves' images of what is seen from afar, asked for before it is drawn near: a cut-out draws
    // nothing until its image is there, and trees come near bare otherwise.
    const auto ask_cut_outs = [&](const world::Material& m, world::Shape shape, const std::string& mesh) {
        if (textures == nullptr) return;
        const MeshLibrary::Mesh* file = shape == world::Shape::mesh && meshes != nullptr ? meshes->find_normalized(mesh) : nullptr;
        if (shape == world::Shape::mesh && (file == nullptr || !file->has_uvs)) return; // (not loaded yet: asked again later)
        std::string key = (file != nullptr ? mesh + '|' + std::to_string(file->id) : std::string()) + '|' + std::to_string(m.alpha_cutoff) + '|';
        const bool own = m.alpha_cutoff > 0.0f && !m.glass && !m.maps.base_color.empty();
        if (own) key += m.maps.base_color + '|' + m.maps.opacity + '|' + std::to_string(TextureLibrary::KeyHash{}(TextureLibrary::colour_key(m.maps)));
        if (!m_asked.insert(std::move(key)).second) return;
        if (own) textures->keep(textures->request(TextureLibrary::colour_key(m.maps)));
        // (Its other parts, where scattered it is drawn in them; cut out by the item's look where that says so.)
        for (usize p = 1; file != nullptr && file->scattered_parts > 0 && p < file->parts.size(); ++p) {
            const MeshLibrary::Part& part = file->parts[p];
            if (part.hidden || !part.material || part.material->glass || part.material->maps.base_color.empty()) continue;
            world::Material surface;
            const float cutoff = part.surface_on(m, surface) ? surface.alpha_cutoff : part.material->alpha_cutoff;
            if (cutoff > 0.0f) textures->keep(textures->request(TextureLibrary::colour_key(part.material->maps)));
        }
    };
    ScatterShapes out(scene.scatter.size());
    for (usize l = 0; l < scene.scatter.size(); ++l) {
        const world::ScatterLayer& layer = scene.scatter[l];
        out[l].resize(layer.items.size());
        for (usize k = 0; k < layer.items.size(); ++k) {
            const world::ScatterItem& item = layer.items[k];
            world::ScatterShape& shape = out[l][k];
            if (item.shape == world::Shape::kit) {
                const world::Kit* kit = scene.find_kit(item.kit);
                if (kit == nullptr) continue;
                double weight = 0.0, stays = 0.0, grass = 0.0;
                Vec3 color{};
                // From afar and from above a tree is its leaves: where a kit has leaves made as
                // triangles (two-sided, with `canopy`; not a closed crown or cards), the others (a trunk and branches as wide
                // as the crown) count for a tenth, or a wood of such trees would be half bark's colour.
                // And such a crown shades itself, leaf over leaf with dark between, which a far
                // tile's lit top does not: darker and deeper in colour by what the drawn trees were
                // beside their tiles (render::leaves_from_afar, as the voxel world's stand-ins take).
                const auto leafy = [](const world::KitPiece& piece) { return piece.material.canopy > 0.0f && piece.material.two_sided; };
                const bool any_leafy = std::any_of(kit->pieces.begin(), kit->pieces.end(), leafy);
                for (const world::KitPiece& piece : kit->pieces) {
                    ask_cut_outs(piece.material, piece.shape, piece.mesh);
                    const Extent e = extent_of(piece.shape, piece.mesh);
                    if (!(e.radius > 0.0f)) continue;
                    const world::Transform& t = piece.transform;
                    const float wide = std::max(std::fabs(t.scale.x), std::fabs(t.scale.z));
                    const float reach = static_cast<float>(std::hypot(t.position.x, t.position.z)) + e.radius * wide;
                    const float top = static_cast<float>(t.position.y) + e.height * std::fabs(t.scale.y);
                    if (!std::isfinite(reach) || !std::isfinite(top)) continue;
                    shape.radius = std::max(shape.radius, reach);
                    shape.height = std::max(shape.height, top);
                    const float w = e.radius * wide * e.radius * wide * (any_leafy && !leafy(piece) ? 0.1f : 1.0f);
                    color = color + color_of(piece.material) * w;
                    weight += static_cast<double>(w);
                    const world::SeasonTurn turn = turn_of(piece.material, piece.shape, piece.mesh);
                    if (turn == world::SeasonTurn::evergreen) stays += static_cast<double>(w);
                    if (turn == world::SeasonTurn::grass) grass += static_cast<double>(w);
                }
                if (weight > 0.0) shape.stays = static_cast<float>(stays / weight);
                if (weight > 0.0) shape.grass = static_cast<float>(grass / weight);
                if (weight > 0.0) shape.color = color * static_cast<float>(1.0 / weight);
                if (any_leafy) shape.color = render::leaves_from_afar(shape.color);
            } else {
                ask_cut_outs(item.material, item.shape, item.mesh);
                const Extent e = extent_of(item.shape, item.mesh);
                shape.radius = e.radius;
                shape.height = e.height;
                shape.color = color_of(item.material);
                const world::SeasonTurn turn = turn_of(item.material, item.shape, item.mesh);
                shape.stays = turn == world::SeasonTurn::evergreen ? 1.0f : 0.0f;
                shape.grass = turn == world::SeasonTurn::grass ? 1.0f : 0.0f;
                if (item.material.two_sided && item.material.canopy > 0.0f) shape.color = render::leaves_from_afar(shape.color);
            }
            // A tree's crown lets light through; so does anything cut out.
            shape.coverage = item.tree || item.material.alpha_cutoff > 0.0f ? 0.7f : 1.0f;
        }
    }
    return out;
}

FarScatter::FarScatter(render::Renderer* renderer) : m_renderer(renderer) {}

FarScatter::~FarScatter() { m_jobs.wait(m_jobs_done); }

world::CellCoord FarScatter::group_of(world::CellCoord cell) {
    const auto down = [](i32 v) { return v >= 0 ? v / k_group : -((-v + k_group - 1) / k_group); };
    return {down(cell.x), down(cell.z)};
}

const world::Terrain* FarScatter::source(const world::Scene& scene, const FarGround* far_ground, world::CellCoord group,
                                         u64& hash, Group* g) const {
    hash = 0;
    const world::CellCoord corner{group.x * k_group, group.z * k_group};
    const auto versions = [&](const world::Terrain& terrain, world::CellCoord tile, u64 seed) {
        u64 h = seed;
        for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) h = mix(h ^ terrain.version({tile.x + dx, tile.z + dz}));
        }
        return h;
    };
    if (far_ground != nullptr) {
        const world::Terrain& chunks = far_ground->chunks(1);
        const world::CellCoord chunk = world::far_chunk_of_cell(corner, 1);
        if (chunks.find(chunk) != nullptr) {
            hash = versions(chunks, chunk, 1);
            return &chunks;
        }
    }
    if (!scene.terrain.empty()) {
        // (Its own tiles: every cell of the group and the ring about it; hashed again only once one changed.)
        const u64 edits = scene.terrain.edits() + 1;
        u64 h = 0;
        if (g != nullptr && g->scene_edits == edits) {
            h = g->scene_hash;
        } else {
            h = 3;
            bool any = false;
            for (i32 dz = -1; dz <= k_group; ++dz) {
                for (i32 dx = -1; dx <= k_group; ++dx) {
                    const u64 v = scene.terrain.version({corner.x + dx, corner.z + dz});
                    any = any || (v != 0 && dx >= 0 && dz >= 0 && dx < k_group && dz < k_group);
                    h = mix(h ^ v);
                }
            }
            h = any ? (h != 0 ? h : 1) : 0;
            if (g != nullptr) {
                g->scene_edits = edits;
                g->scene_hash = h;
            }
        }
        if (h != 0) {
            hash = h;
            return &scene.terrain;
        }
    }
    if (far_ground != nullptr) {
        const world::Terrain& chunks = far_ground->chunks(2);
        const world::CellCoord chunk = world::far_chunk_of_cell(corner, 2);
        if (chunks.find(chunk) != nullptr) {
            hash = versions(chunks, chunk, 2);
            return &chunks;
        }
    }
    return nullptr;
}

void FarScatter::let_go(world::CellCoord group, Group& g, u64 cells) {
    for (u64 bits = cells & g.held; bits != 0; bits &= bits - 1) {
        const world::CellCoord cell = cell_at(group, static_cast<u32>(std::countr_zero(bits)));
        if (const auto it = m_held.find(cell); it != m_held.end()) {
            m_points -= it->second.points;
            m_held.erase(it);
        }
        m_canopies.erase(cell);
        // (One handed over this very frame and not yet sent is not sent.)
        if (!m_set.empty()) std::erase_if(m_set, [&](const render::FarTile& t) { return t.key.x == cell.x && t.key.z == cell.z; });
        m_removed.push_back({cell.x, cell.z});
    }
    for (u64 bits = cells & g.ready; bits != 0; bits &= bits - 1) {
        m_ready.erase(cell_at(group, static_cast<u32>(std::countr_zero(bits))));
    }
    g.held &= ~cells;
    g.ready &= ~cells;
    if (g.held == 0) g.top = -std::numeric_limits<float>::infinity();
    g.current &= ~cells; // (wanted again, they are made again)
}

void FarScatter::hand(world::CellCoord cell, const world::Canopy& canopy) {
    if (const auto g = m_groups.find(group_of(cell)); g != m_groups.end()) {
        for (const world::CanopyColumn& c : canopy.columns) {
            // (A column's height is its mean: half again for its tallest.)
            if (c.cover > 0.0f) g->second.top = std::max(g->second.top, c.ground + c.height * 1.5f + k_top_room);
        }
    }
    Held& held = m_held[cell];
    m_points += canopy.points;
    m_points -= held.points;
    held.points = canopy.points;
    const u64 hash = hash_of(canopy) | 1;
    if (held.hash == hash) return; // made again the same: the renderer's is it
    held.hash = hash;
    if (m_renderer != nullptr) {
        m_set.push_back(tile_of(cell, canopy));
    } else {
        m_canopies[cell] = canopy;
    }
}

void FarScatter::look(const world::Scene& scene, const ScatterPlacer& placer, const FarGround* far_ground,
                      world::CellCoord group, bool edge) {
    const auto it = m_groups.find(group);
    const u64 was_shown = it != m_groups.end() ? it->second.show : 0;
    u64 wanted = 0, show = 0;
    if (on && can_show && !m_layers->empty()) {
        const double reach2 = radius * radius, placed2 = placer.radius * placer.radius;
        const double inner = std::max(placer.radius - k_ring, 0.0), inner2 = inner * inner;
        for (u32 bit = 0; bit < 64; ++bit) {
            const u64 mask = u64{1} << bit;
            const world::CellCoord cell = cell_at(group, bit);
            const double d2 = placer.distance2(cell);
            if (d2 > reach2) continue;
            if (d2 > placed2) {
                wanted |= mask;
                show |= mask;
                continue;
            }
            const bool drawn = placer.find(cell) != nullptr;
            const bool left_out = !drawn && placer.left_out_bare(cell);
            bool shown = false;
            if (d2 > inner2) {
                // The ring: made ahead; shown while the placer draws nothing there (one it was shown for until
                // its placements arrive, one it left out, or once it has nothing left to place).
                wanted |= mask;
                shown = !drawn && ((was_shown & mask) != 0 || left_out || m_placer_idle);
            } else {
                // Nearer: the placer's, but for a cell it left out over its budget (the canopy stands in), and
                // one shown before that it has not drawn yet (let go once it has nothing left to place). Those
                // it draws within a ring of where its budget ends are made ahead as well: the budget's edge
                // moves with the camera, and a cell it gives up there is a tile the same frame.
                shown = left_out || (!drawn && (was_shown & mask) != 0 && (edge || !m_placer_idle));
                const double ahead = m_budget_edge - k_ring;
                if (shown || (drawn && (ahead < 0.0 || d2 > ahead * ahead))) wanted |= mask;
            }
            if (shown) show |= mask;
        }
    }
    if (wanted == 0 && it == m_groups.end()) return;
    Group& g = it != m_groups.end() ? it->second : m_groups[group];
    g.wanted = wanted;
    g.show = show;
    if (const u64 gone = (g.held | g.ready) & ~wanted; gone != 0) let_go(group, g, gone);
    g.current &= wanted;
    // The placer draws it now: its tile goes (its canopy is made again, to be ready).
    if (const u64 hidden = g.held & ~show; hidden != 0) let_go(group, g, hidden);
    // The placer let it go: the canopy made ahead is the renderer's, this frame.
    for (u64 bits = g.ready & show; bits != 0; bits &= bits - 1) {
        const u32 bit = static_cast<u32>(std::countr_zero(bits));
        const world::CellCoord cell = cell_at(group, bit);
        if (const auto ready = m_ready.find(cell); ready != m_ready.end()) {
            hand(cell, ready->second);
            m_ready.erase(ready);
            g.held |= u64{1} << bit;
        }
        g.ready &= ~(u64{1} << bit);
    }
    if (wanted == 0) {
        if (g.serial == 0 && !g.queued) m_groups.erase(group);
        return;
    }
    u64 hash = 0;
    if (source(scene, far_ground, group, hash, &g) == nullptr) {
        // No ground read there (yet, or any more: what stood on it goes with it).
        if ((g.held | g.ready) != 0) let_go(group, g, g.held | g.ready);
        return;
    }
    const u64 key = group_key(hash, group);
    if (key != g.key && g.serial == 0) {
        g.current = 0; // (what is held shows on until its new one comes)
    }
    if ((wanted & ~g.current) != 0 && g.serial == 0 && !g.queued) {
        g.queued = true;
        m_queue.push_back(group);
    }
}

// What a group's canopies are made from: its ground, the layers and shapes, and where the world the
// graphs read changed near it.
u64 FarScatter::group_key(u64 hash, world::CellCoord group) const {
    u64 key = hash ^ mix(m_inputs);
    if (m_world != nullptr) {
        const double side = k_group * world::k_cell_size;
        const double x0 = group.x * side, z0 = group.z * side;
        key ^= mix(m_world->stamp(x0, z0, x0 + side, z0 + side) + 0x3C6EF372u);
    }
    return mix(key);
}

bool FarScatter::start(const world::Scene& scene, const FarGround* far_ground, world::CellCoord group) {
    const auto it = m_groups.find(group);
    if (it == m_groups.end()) return false;
    Group& g = it->second;
    const bool queued = g.queued;
    g.queued = false;
    if (!queued || g.serial != 0) return false; // (left over from a group since let go and found again)
    u64 hash = 0;
    const world::Terrain* from = source(scene, far_ground, group, hash, &g);
    if (from == nullptr || g.wanted == 0) return false;
    const u64 key = group_key(hash, group);
    if (key != g.key) g.current = 0;
    const u64 cells = g.wanted & ~g.current;
    if (cells == 0) return false;
    // The ground under the group and a little past it (a normal reads a sample either side), copied for the thread.
    auto ground = std::make_shared<world::Terrain>(from->tile_size(), from->holes());
    ground->set_samples(from->samples());
    const double x0 = group.x * k_group * world::k_cell_size, z0 = group.z * k_group * world::k_cell_size;
    const double side = k_group * world::k_cell_size, past = from->spacing() * 2.0;
    const world::CellCoord lo = from->tile_of(x0 - past, z0 - past), hi = from->tile_of(x0 + side + past, z0 + side + past);
    for (i32 z = lo.z; z <= hi.z; ++z) {
        for (i32 x = lo.x; x <= hi.x; ++x) {
            if (const world::Terrain::Heights* heights = from->find({x, z})) ground->set({x, z}, *heights);
        }
    }
    g.serial = ++m_serial;
    ++m_in_flight;
    m_jobs.submit(m_jobs_done, [this, group, key, cells, serial = g.serial, ground, layers = m_layers, features = m_world->features(), shapes = m_shapes] {
        Result r;
        r.group = group;
        r.serial = serial;
        r.key = key;
        r.cells = cells;
        for (u64 bits = cells; bits != 0; bits &= bits - 1) {
            const u32 bit = static_cast<u32>(std::countr_zero(bits));
            world::Canopy canopy = world::scatter_canopy(*layers, *shapes, *ground, cell_at(group, bit), features.get());
            if (!canopy.empty()) r.canopies.emplace_back(bit, canopy);
        }
        const std::lock_guard lock(m_mutex);
        m_done.push_back(std::move(r));
    });
    return from == &scene.terrain;
}

void FarScatter::take_results() {
    std::vector<Result> done;
    {
        const std::lock_guard lock(m_mutex);
        done.swap(m_done);
    }
    for (Result& r : done) {
        --m_in_flight;
        m_arrived.push_back(std::move(r));
    }
}

void FarScatter::hand_over() {
    u32 budget = tiles_per_frame;
    for (bool first = true; !m_arrived.empty(); first = false) {
        Result& r = m_arrived.front();
        const auto it = m_groups.find(r.group);
        if (it == m_groups.end() || it->second.serial != r.serial) {
            m_arrived.pop_front(); // let go meanwhile
            continue;
        }
        Group& g = it->second;
        // A group whole or not at all this frame (its cells share their coarse bricks: built again once, not
        // once a cell), the first whatever its size.
        if (budget < r.canopies.size() && !first) break;
        budget -= static_cast<u32>(std::min<usize>(budget, r.canopies.size()));
        u64 fed = 0;
        for (const auto& [bit, canopy] : r.canopies) {
            const u64 mask = u64{1} << bit;
            if ((g.wanted & mask) == 0) continue; // no longer its to make
            fed |= mask;
            const world::CellCoord cell = cell_at(r.group, bit);
            if ((g.show & mask) != 0) {
                hand(cell, canopy);
                g.held |= mask;
            } else {
                m_ready[cell] = canopy; // the placer draws it still: kept for the frame it lets go
                g.ready |= mask;
            }
        }
        // Cells made with nothing on them: what was held or kept for one, if any, goes.
        if (const u64 bare = r.cells & ~fed & (g.held | g.ready); bare != 0) let_go(r.group, g, bare);
        g.key = r.key;
        g.current |= r.cells & g.wanted;
        g.serial = 0;
        ++m_made;
        m_arrived.pop_front();
    }
}

void FarScatter::drop_all() {
    m_groups.clear(); // (results on their way find no group: not wanted)
    m_queue.clear();
    m_arrived.clear();
    m_held.clear();
    m_ready.clear();
    m_canopies.clear();
    m_points = 0;
    m_set.clear();
    m_removed.clear();
    if (m_renderer != nullptr) m_renderer->clear_far_tiles();
}

void FarScatter::update(const world::Scene& scene, const ScatterPlacer& placer, const FarGround* far_ground,
                        const DVec3& camera, const MeshLibrary* meshes, TextureLibrary* textures) {
    radius = std::isfinite(radius) ? std::clamp(radius, 0.0, k_max_radius) : 0.0;
    // Another scene's ground, other rules, other shapes: all made again.
    if (scene.terrain.identity() != m_terrain) {
        m_terrain = scene.terrain.identity();
        drop_all();
    }
    // The world the graphs read is the placer's (made on its worker); where it changed, a group's key
    // takes its stamp.
    m_world = &placer.world();
    if (!world::same_placed_layers(scene.scatter, scene.scatter_graphs, *m_layers)) {
        // Brush strokes alone: the placer marked where (its world's stamp), and the groups there are made again.
        const bool brushed = world::brushed_areas(scene.scatter, scene.scatter_graphs, *m_layers).has_value();
        m_layers = std::make_shared<const std::vector<world::ScatterLayer>>(
            world::placed_layers(scene.scatter, scene.scatter_graphs));
        if (!brushed) {
            ++m_inputs;
            m_shape_wait = 0;
            m_shape_tries = 0;
            m_shapes_known = false;
        }
    }
    if (!on || !can_show || m_layers->empty()) {
        if (!m_groups.empty() || !m_held.empty()) drop_all();
        take_results();
        m_arrived.clear();
        m_limit = m_budget_edge = std::numeric_limits<double>::infinity();
        return;
    }
    if (m_shape_wait == 0) {
        m_shape_wait = k_shape_frames;
        ScatterShapes shapes = m_maker.shapes(scene, m_renderer, meshes, textures);
        // A colour still being read: wait for it (each that came in alone would make every canopy again).
        if (!m_maker.waiting() || ++m_shape_tries > k_shape_tries) {
            m_shape_tries = 0;
            m_shapes_known = true;
            if (shapes != *m_shapes) {
                m_shapes = std::make_shared<const ScatterShapes>(std::move(shapes));
                ++m_inputs;
            }
        }
    } else {
        --m_shape_wait;
    }
    m_placer_idle = placer.stats().building == 0;
    m_budget_edge = placer.left_out_from();

    // The sweep: a square of groups about the camera, a few looked at a frame.
    const world::CellCoord here = group_of(world::cell_of({camera.x, 0.0, camera.z}));
    const double group_size = k_group * world::k_cell_size;
    const i32 half = static_cast<i32>(std::ceil(radius / group_size)) + k_sweep_margin;
    const i64 across = 2 * i64{half} + 1;
    if (!m_placed || half < m_half || std::abs(here.x - m_camera_group.x) > k_sweep_margin - 1 ||
        std::abs(here.z - m_camera_group.z) > k_sweep_margin - 1) {
        // Far from where it was a frame ago, the first frame, or a smaller radius: the groups left outside the
        // square are let go at once (the sweep never comes to them). Most of them: all, as one (the renderer
        // builds its voxels again once, not tile by tile).
        std::vector<world::CellCoord> outside;
        for (const auto& entry : m_groups) {
            const world::CellCoord group = entry.first;
            if (std::abs(group.x - here.x) > half || std::abs(group.z - here.z) > half) outside.push_back(group);
        }
        if (outside.size() > 16 && outside.size() * 2 >= m_groups.size()) {
            drop_all();
        } else {
            for (const world::CellCoord group : outside) {
                Group& g = m_groups[group];
                let_go(group, g, g.held | g.ready);
                m_groups.erase(group);
            }
        }
        m_cursor = 0;
    }
    m_camera_group = here;
    m_placed = true;
    m_half = half;
    {
        // (Also while the shapes wait for a colour: cells still change hands with the placer; nothing new is made.)
        const i64 looks = std::min<i64>(groups_per_frame, across * across);
        for (i64 k = 0; k < looks; ++k) {
            const i64 at = m_cursor % (across * across);
            m_cursor = at + 1;
            look(scene, placer, far_ground, {here.x + static_cast<i32>(at % across) - half, here.z + static_cast<i32>(at / across) - half},
                 false);
        }
        // The groups about the placer's radius, every frame: a cell it lets go or places changes hands at once.
        // And those about the nearest cell it left out, where its budget ends before its radius (each group
        // once, though it be in both).
        const double edge_lo = std::max(placer.radius - k_ring - k_half_diagonal, 0.0), edge_hi = placer.radius + k_half_diagonal;
        const bool budget = m_budget_edge < placer.radius;
        const double budget_lo = std::max(m_budget_edge - k_ring - k_half_diagonal * 2.0, 0.0);
        const double budget_hi = m_budget_edge + k_budget_band;
        {
            const i32 reach = std::min(static_cast<i32>(std::ceil(edge_hi / group_size)) + 1, half);
            for (i32 dz = -reach; dz <= reach; ++dz) {
                for (i32 dx = -reach; dx <= reach; ++dx) {
                    // (The nearest and farthest the group's square can be from the camera.)
                    const double x0 = (here.x + dx) * group_size - camera.x, z0 = (here.z + dz) * group_size - camera.z;
                    const double nx = std::max({x0, -(x0 + group_size), 0.0}), nz = std::max({z0, -(z0 + group_size), 0.0});
                    const double fx = std::max(-x0, x0 + group_size), fz = std::max(-z0, z0 + group_size);
                    const double n2 = nx * nx + nz * nz, f2 = fx * fx + fz * fz;
                    const bool at_edge = n2 <= edge_hi * edge_hi && f2 >= edge_lo * edge_lo;
                    if (at_edge || (budget && n2 <= budget_hi * budget_hi && f2 >= budget_lo * budget_lo))
                        look(scene, placer, far_ground, {here.x + dx, here.z + dz}, at_edge);
                }
            }
        }
    }

    take_results();
    // Results made and not yet handed over count as in flight (megabytes each: they do not pile up).
    while (m_shapes_known && !m_queue.empty() && m_in_flight + m_arrived.size() < groups_in_flight) {
        // The nearest waiting group first.
        usize nearest = 0;
        i64 least = std::numeric_limits<i64>::max();
        for (usize k = 0; k < m_queue.size(); ++k) {
            const i64 dx = i64{m_queue[k].x} - here.x, dz = i64{m_queue[k].z} - here.z;
            if (dx * dx + dz * dz < least) {
                least = dx * dx + dz * dz;
                nearest = k;
            }
        }
        const world::CellCoord group = m_queue[nearest];
        m_queue[nearest] = m_queue.back();
        m_queue.pop_back();
        // (The scene's own tiles copied for the thread, a megabyte and more: one a frame in play.)
        if (start(scene, far_ground, group) && groups_in_flight <= k_groups_in_flight) break;
    }
    hand_over();
    if (m_renderer != nullptr && (!m_set.empty() || !m_removed.empty())) {
        const u32 left_out = m_renderer->set_far_tiles(m_set, m_removed);
        m_left_out += left_out;
        if (left_out != 0) {
            // (Which, it does not say: each of these is offered again when next made.)
            for (const render::FarTile& t : m_set) {
                if (const auto it = m_held.find({t.key.x, t.key.z}); it != m_held.end()) it->second.hash = 0;
            }
        }
    }
    m_set.clear();
    m_removed.clear();
    // Where the far field must begin by: no tile nearer than this, level (the placer's radius, or the nearest
    // cell its budget left out), and from over the tiles their tops' depth below the camera counts as well, so
    // looking down from high up the trees drawn stay trees (the far field leaves what is nearer to meshes).
    if (m_held.empty()) {
        m_limit = std::numeric_limits<double>::infinity();
    } else {
        const double level = std::max(std::min(placer.radius, m_budget_edge) - k_half_diagonal, 0.0);
        // The camera's height over the highest tile within `reach` (level); 0 under it.
        const auto over = [&](double reach) {
            const i32 n = std::min(static_cast<i32>(std::ceil(std::min(reach, k_limit_reach) / group_size)) + 1, half);
            float top = -std::numeric_limits<float>::infinity();
            for (i32 dz = -n; dz <= n; ++dz) {
                for (i32 dx = -n; dx <= n; ++dx) {
                    if (const auto g = m_groups.find({here.x + dx, here.z + dz}); g != m_groups.end()) top = std::max(top, g->second.top);
                }
            }
            return std::max(camera.y - static_cast<double>(top), 0.0);
        };
        // (Twice: the tiles within the first answer are all that could be nearer than it, and those are
        // asked again; the lesser of the two, as the second asks no farther than the first's reach.)
        const double first = std::min(std::hypot(level, over(level + group_size)), k_limit_reach);
        m_limit = first > level ? std::min(first, std::hypot(level, over(first))) : level;
    }
}

void FarScatter::finish(const world::Scene& scene, const ScatterPlacer& placer, const FarGround* far_ground,
                        const DVec3& camera, const MeshLibrary* meshes, TextureLibrary* textures) {
    const u32 looks = groups_per_frame, flights = groups_in_flight, tiles = tiles_per_frame;
    groups_per_frame = tiles_per_frame = std::numeric_limits<u32>::max();
    groups_in_flight = 64;
    for (int pass = 0; pass < 100000; ++pass) {
        m_shape_wait = 0;
        m_shape_tries = k_shape_tries; // (with the colours read so far)
        update(scene, placer, far_ground, camera, meshes, textures);
        m_jobs.wait(m_jobs_done);
        if (m_queue.empty() && m_in_flight == 0 && m_arrived.empty()) {
            take_results();
            if (m_arrived.empty() && pass > 0) {
                bool settled = true;
                for (const auto& [group, g] : m_groups) settled = settled && g.serial == 0 && !g.queued;
                if (settled) break;
            }
        }
    }
    groups_per_frame = looks;
    groups_in_flight = flights;
    tiles_per_frame = tiles;
}

FarScatterStats FarScatter::stats() const {
    FarScatterStats s;
    s.tiles = static_cast<u32>(m_held.size());
    s.groups = static_cast<u32>(m_groups.size());
    s.building = static_cast<u32>(m_queue.size()) + m_in_flight + static_cast<u32>(m_arrived.size());
    s.made = m_made;
    s.left_out = m_left_out;
    s.points = m_points;
    return s;
}

const world::Canopy* FarScatter::find(world::CellCoord cell) const {
    const auto it = m_canopies.find(cell);
    return it != m_canopies.end() ? &it->second : nullptr;
}

const world::Canopy* FarScatter::find_ready(world::CellCoord cell) const {
    const auto it = m_ready.find(cell);
    return it != m_ready.end() ? &it->second : nullptr;
}

} // namespace giant::editor
