#include "road_props.h"

#include "road_edit.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>

namespace giant::editor {

namespace {

bool has_props(const world::RecipeStep& s) {
    return s.enabled && s.kind == world::RecipeStepKind::path && s.surface != world::PathSurface::plain && !s.props.empty() &&
           s.path.size() >= 2;
}

u64 stir(u64 h, u64 v) {
    h = (h ^ v) * 0x9e3779b97f4a7c15ull;
    return h ^ (h >> 29);
}
u64 stir(u64 h, double v) { return stir(h, std::bit_cast<u64>(v)); }
u64 two(float a, float b) { return (u64{std::bit_cast<u32>(a)} << 32) | std::bit_cast<u32>(b); }

u64 look_of(const RoadProp& p) {
    u64 h = stir(stir(stir(u64{1}, p.x), p.z), two(p.yaw, p.stretch));
    h = stir(stir(h, (u64{p.kit} << 32) | p.path), (u64{p.rule} << 32) | p.slot);
    return stir(h, u64{std::bit_cast<u32>(p.span)});
}
u64 look_of(const RoadPropWire& w) {
    const u64 h = stir(stir(stir(stir(u64{2}, w.ax), w.az), w.bx), w.bz);
    return stir(stir(stir(h, two(w.aox, w.aoz)), two(w.box, w.boz)), two(w.height, w.sag));
}

world::CellCoord cell_at(double x, double z) { return world::cell_of(DVec3{x, 0.0, z}); }
bool reads(const world::RoadPropRule& r) {
    return r.placing == world::RoadPropPlacing::drops || r.placing == world::RoadPropPlacing::guards;
}

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

} // namespace

void RoadProps::Box::add(double x, double z, double reach) {
    x0 = std::min(x0, x - reach);
    x1 = std::max(x1, x + reach);
    z0 = std::min(z0, z - reach);
    z1 = std::max(z1, z + reach);
}

void RoadProps::Box::add(const Box& o) {
    x0 = std::min(x0, o.x0);
    x1 = std::max(x1, o.x1);
    z0 = std::min(z0, o.z0);
    z1 = std::max(z1, o.z1);
}

double RoadProps::Box::distance2(double x, double z) const {
    const double dx = std::max({x0 - x, 0.0, x - x1}), dz = std::max({z0 - z, 0.0, z - z1});
    return dx * dx + dz * dz;
}

u32 RoadProps::kit_index(std::string_view name) {
    for (u32 k = 0; k < m_kits.size(); ++k) {
        if (m_kits[k] == name) return k;
    }
    m_kits.emplace_back(name);
    return static_cast<u32>(m_kits.size() - 1);
}

void RoadProps::queue(Chunk& chunk) {
    if (chunk.queued) return;
    chunk.queued = true;
    m_queue.push_back(&chunk);
}

// What a chunk's rules, its props' feet and its wires' far ends may read of the ground, from its
// line (not from what stands there now: a cliff coming in where nothing stands is seen too).
void RoadProps::ground_box(Chunk& chunk) {
    const Path& path = *chunk.path;
    double aside = 0.0, on = 0.0;
    for (const world::RoadPropRule& r : path.rules) {
        aside = std::max(aside, std::abs(static_cast<double>(r.offset)) + static_cast<double>(reads(r) ? r.drop_reach : 0.0f));
        on = std::max(on, static_cast<double>(r.placing == world::RoadPropPlacing::spaced ? (r.wires ? 2.0f * r.spacing : 0.0f) : r.lead));
    }
    // (Changed by hand: up to 64 m aside.)
    if (!path.changes.empty()) aside += 64.0;
    chunk.ground = Box{};
    const double from = chunk.from - on - 32.0, to = chunk.to + on + 32.0;
    auto s = std::lower_bound(path.line.begin(), path.line.end(), from,
                              [](const world::RecipePathSample& a, double along) { return a.along < along; });
    for (; s != path.line.end() && s->along <= to; ++s) {
        chunk.ground.add(s->x, s->z, 0.5 * static_cast<double>(s->width) + aside + 2.0);
    }
}

void RoadProps::lay_out(Path& path) {
    path.line = world::recipe_path_spline(path.points);
    path.chunks.clear();
    if (path.line.size() < 2) return;
    const double total = path.line.back().along;
    const usize count = static_cast<usize>(std::floor(total / k_chunk)) + 1;
    for (usize k = 0; k < count; ++k) {
        Chunk& c = *path.chunks.emplace_back(std::make_unique<Chunk>());
        c.path = &path;
        c.from = static_cast<double>(k) * k_chunk;
        c.to = c.from + k_chunk;
        ground_box(c);
        queue(c);
    }
}

void RoadProps::unlist(const Chunk& chunk, world::CellCoord cell) {
    const auto it = m_cells.find(cell);
    if (it == m_cells.end()) return;
    std::erase(it->second.chunks, &chunk);
    if (it->second.chunks.empty()) m_cells.erase(it);
}

void RoadProps::drop(Path& path) {
    for (const std::unique_ptr<Chunk>& c : path.chunks) {
        for (const auto& [cell, look] : c->looks) {
            unlist(*c, cell);
            m_changed.push_back(cell);
        }
        m_stats.props -= c->props.size();
        m_stats.wires -= c->wires.size();
        for (const RoadProp& p : c->props) m_stats.changed -= p.changed ? 1 : 0;
        if (c->queued) std::erase(m_queue, c.get());
    }
    path.chunks.clear();
}

void RoadProps::make(Chunk& chunk, const world::Terrain& terrain) {
    const Path& path = *chunk.path;
    chunk.stale = false;
    ++m_stats.makes;
    m_stats.props -= chunk.props.size();
    m_stats.wires -= chunk.wires.size();
    for (const RoadProp& p : chunk.props) m_stats.changed -= p.changed ? 1 : 0;
    chunk.props.clear();
    chunk.wires.clear();
    const world::RoadPropGround ground =
        path.reads_ground ? world::RoadPropGround([&](double x, double z) { return terrain.height_at(x, z); }) : world::RoadPropGround{};
    const world::RoadPropTaken taken = [&](double x, double z, double along) { return m_taken->taken(path.points, x, z, along); };
    for (const world::RoadPropPlace& p :
         world::road_prop_places(path.line, path.rules, path.changes, ground, taken, {chunk.from, chunk.to, ~0u})) {
        RoadProp& prop = chunk.props.emplace_back();
        prop.x = p.x;
        prop.z = p.z;
        prop.yaw = p.yaw;
        prop.kit = kit_index(p.kit);
        prop.path = path.id;
        prop.rule = p.rule;
        prop.slot = p.slot;
        prop.id = road_prop_id(path.name, p.rule, p.slot);
        prop.along = p.along;
        prop.left = p.left;
        prop.changed = p.changed;
        const world::RoadPropRule& of = path.rules[p.rule];
        if (of.placing != world::RoadPropPlacing::spaced && of.spacing <= 6.0f) { // (a rail, not a bend's signs)
            // (Its neighbours stand further apart round a bend's outside, nearer inside.)
            bool turns_left = false;
            const double radius = world::road_line_radius(path.line, static_cast<double>(p.along), turns_left);
            prop.span = of.spacing;
            prop.stretch = static_cast<float>(std::clamp(1.0 + (p.left != turns_left ? 1.0 : -1.0) * p.aside / radius, 0.5, 2.0));
        }
    }
    for (u32 r = 0; r < path.rules.size(); ++r) {
        const world::RoadPropRule& rule = path.rules[r];
        if (!rule.wires || rule.placing != world::RoadPropPlacing::spaced) continue;
        // (Past the chunk's end too: a wire belongs to the chunk of the prop it starts at.)
        const double spacing = static_cast<double>(rule.spacing);
        const std::vector<world::RoadPropPlace> places = world::road_prop_places(
            path.line, path.rules, path.changes, {}, taken, {chunk.from, chunk.to + 2.0 * spacing, r});
        for (const world::RoadPropWire& w : world::road_prop_wires(places, path.rules)) {
            const world::RoadPropPlace& a = places[w.from];
            const world::RoadPropPlace& b = places[w.to];
            for (const world::RoadPropPlace* of : {&a, &b}) {
                const u32 k = kit_index(of->kit);
                if (m_wired_kits.size() <= k) m_wired_kits.resize(k + 1, 0);
                m_wired_kits[k] = 1;
            }
            if (static_cast<double>(rule.start) + static_cast<double>(a.slot / 2) * spacing >= chunk.to - 1e-6) continue;
            // Side by side along each prop's z (an arm across the road's way); props facing opposite
            // ways (sides alternating) have theirs the other way round, so no two wires cross.
            const float flip = std::cos(a.yaw - b.yaw) < 0.0f ? -1.0f : 1.0f;
            for (u32 k = 0; k < rule.wire_count; ++k) {
                const float off = rule.wire_count < 2 ? 0.0f
                                                      : rule.wire_spread * (static_cast<float>(k) / static_cast<float>(rule.wire_count - 1) - 0.5f);
                RoadPropWire& wire = chunk.wires.emplace_back();
                wire = {a.x, a.z, b.x, b.z, -std::sin(a.yaw) * off, std::cos(a.yaw) * off, -std::sin(b.yaw) * off * flip,
                        std::cos(b.yaw) * off * flip, rule.wire_height, rule.wire_sag,
                        road_prop_id(path.name, r, a.slot), road_prop_id(path.name, r, b.slot), k};
            }
        }
    }
    m_stats.props += chunk.props.size();
    m_stats.wires += chunk.wires.size();
    for (const RoadProp& p : chunk.props) m_stats.changed += p.changed ? 1 : 0;
    // Its cells: those whose look differs are drawn again.
    std::vector<std::pair<world::CellCoord, u64>> looks;
    const auto look = [&](world::CellCoord cell, u64 h) {
        for (usize k = looks.size(); k-- > 0;) { // (along the road: the newest cell mostly)
            if (looks[k].first == cell) {
                looks[k].second += h;
                return;
            }
        }
        looks.emplace_back(cell, h);
    };
    for (const RoadProp& p : chunk.props) look(cell_at(p.x, p.z), look_of(p));
    for (const RoadPropWire& w : chunk.wires) look(cell_at(w.ax, w.az), look_of(w));
    for (const auto& [cell, h] : looks) {
        const auto was = std::find_if(chunk.looks.begin(), chunk.looks.end(), [&](const auto& l) { return l.first == cell; });
        if (was == chunk.looks.end()) {
            const auto [it, fresh] = m_cells.try_emplace(cell);
            it->second.chunks.push_back(&chunk);
            if (fresh) it->second.level = level_at(cell, m_camera_now, ~0u);
        }
        if (was == chunk.looks.end() || was->second != h) m_changed.push_back(cell);
    }
    for (const auto& [cell, h] : chunk.looks) {
        if (std::any_of(looks.begin(), looks.end(), [&](const auto& l) { return l.first == cell; })) continue;
        unlist(chunk, cell);
        m_changed.push_back(cell);
    }
    chunk.looks = std::move(looks);
}

bool RoadProps::follow(const world::GroundRecipe& recipe, const world::Terrain& terrain) {
    // Which paths differ (no allocation when none does).
    usize count = 0;
    bool differ = false;
    for (u32 k = 0; k < recipe.steps.size(); ++k) {
        const world::RecipeStep& s = recipe.steps[k];
        if (!has_props(s)) continue;
        if (count >= m_paths.size()) {
            differ = true;
        } else if (!differ) {
            const Path& p = *m_paths[count];
            differ = p.step != k || p.points != s.path || p.rules != s.props || p.changes != s.prop_changes || p.called != s.name;
        }
        ++count;
    }
    differ = differ || count != m_paths.size();
    if (count == 0 && !differ) return false; // (no props: the roads are not kept)
    const bool roads_differ = !m_taken || !world::same_surfaced_paths(m_roads, recipe);
    if (!differ && !roads_differ) return false;
    // Another road laid, moved or taken away: the chunks it passes are made again (their props
    // keep off it). (A road's paint or edge alone is no other road.)
    std::vector<Box> passed;
    if (roads_differ) {
        const auto pass = [&](const world::SurfacedPath& p) {
            Box& b = passed.emplace_back();
            for (const world::RecipePathSample& s : p.line) b.add(s.x, s.z, 0.5 * static_cast<double>(s.width) + 2.0);
        };
        const auto not_in = [&](const std::vector<world::SurfacedPath>& those, const std::vector<world::SurfacedPath>& these) {
            for (const world::SurfacedPath& p : those) {
                if (std::any_of(these.begin(), these.end(), [&](const world::SurfacedPath& o) { return o.points == p.points; })) continue;
                pass(p);
            }
        };
        std::vector<world::SurfacedPath> before = m_roads;
        const world::PathsChange change = world::follow_surfaced_paths(m_roads, recipe);
        if (change.renumbered) {
            not_in(before, m_roads);
            not_in(m_roads, before);
        } else {
            for (usize i = 0; i < change.changed.size(); ++i) {
                const world::SurfacedPath& now = m_roads[change.changed[i]];
                if (now.points == change.was[i].points) continue;
                pass(change.was[i]);
                pass(now);
            }
        }
        if (m_taken) m_taken->follow(m_roads, change); else m_taken.emplace(m_roads);
    }
    if (differ) {
        const std::vector<std::string> names = path_names(recipe);
        std::vector<std::unique_ptr<Path>> old = std::move(m_paths);
        m_paths.clear();
        for (u32 k = 0; k < recipe.steps.size(); ++k) {
            const world::RecipeStep& s = recipe.steps[k];
            if (!has_props(s)) continue;
            // The same line among the old keeps its chunks: what differs in it is made again in
            // place (the rest, and what stood there until then, stays drawn).
            const auto same = std::find_if(old.begin(), old.end(), [&](const std::unique_ptr<Path>& o) { return o && o->points == s.path; });
            if (same == old.end()) {
                Path& p = *m_paths.emplace_back(std::make_unique<Path>());
                p.id = m_next_id++;
                p.step = k;
                p.name = road_name_key(names[k]);
                p.called = s.name;
                p.points = s.path;
                p.rules = s.props;
                p.changes = s.prop_changes;
                p.reads_ground = std::any_of(p.rules.begin(), p.rules.end(), reads);
                lay_out(p);
                continue;
            }
            Path& p = *m_paths.emplace_back(std::move(*same));
            p.step = k;
            p.called = s.name;
            if (const u64 name = road_name_key(names[k]); name != p.name) { // (its props go by other ids)
                p.name = name;
                for (const std::unique_ptr<Chunk>& c : p.chunks) queue(*c);
            }
            const bool rules = p.rules != s.props;
            if (!rules && p.changes == s.prop_changes) continue;
            if (rules) {
                p.rules = s.props;
                p.reads_ground = std::any_of(p.rules.begin(), p.rules.end(), reads);
                for (const std::unique_ptr<Chunk>& c : p.chunks) queue(*c);
            } else {
                // Only the chunks holding a prop whose change differs (and the one before it, whose
                // wire may end there).
                const auto differs = [&](const std::vector<world::RoadPropChange>& those, const std::vector<world::RoadPropChange>& these) {
                    for (const world::RoadPropChange& c : those) {
                        if (std::find(these.begin(), these.end(), c) != these.end() || c.rule >= p.rules.size()) continue;
                        const world::RoadPropRule& r = p.rules[c.rule];
                        const double along = static_cast<double>(r.start) + static_cast<double>(c.slot / 2) * static_cast<double>(r.spacing);
                        for (const double at : {along - (r.wires ? 2.0 * static_cast<double>(r.spacing) : 0.0), along}) {
                            const usize i = static_cast<usize>(std::max(0.0, at) / k_chunk);
                            if (i < p.chunks.size()) queue(*p.chunks[i]);
                        }
                    }
                };
                differs(p.changes, s.prop_changes);
                differs(s.prop_changes, p.changes);
            }
            p.changes = s.prop_changes;
            for (const std::unique_ptr<Chunk>& c : p.chunks) ground_box(*c);
        }
        for (const std::unique_ptr<Path>& o : old) {
            if (o) drop(*o);
        }
    }
    for (const Box& b : passed) {
        for (const std::unique_ptr<Path>& p : m_paths) {
            for (const std::unique_ptr<Chunk>& c : p->chunks) {
                if (c->ground.touches(b)) queue(*c);
            }
        }
    }
    // The ground there now, so ground coming in later is told from ground dented.
    for (const std::unique_ptr<Path>& p : m_paths) {
        if (!p->reads_ground) continue;
        for (const std::unique_ptr<Chunk>& c : p->chunks) {
            if (!c->queued) continue;
            const world::CellCoord lo = cell_at(c->ground.x0, c->ground.z0), hi = cell_at(c->ground.x1, c->ground.z1);
            for (i32 z = lo.z; z <= hi.z; ++z) {
                for (i32 x = lo.x; x <= hi.x; ++x) {
                    if (terrain.find({x, z}) != nullptr) m_present.insert({x, z});
                }
            }
        }
    }
    return true;
}

void RoadProps::read_changes(const world::Terrain& terrain, const world::TerrainChanges& changed, bool simulating) {
    if (changed.all) {
        for (const auto& [c, cell] : m_cells) m_changed.push_back(c);
        m_present.clear();
        for (const std::unique_ptr<Path>& p : m_paths) {
            for (const std::unique_ptr<Chunk>& c : p->chunks) {
                if (p->reads_ground) queue(*c);
            }
        }
        for (const auto& [c, heights] : terrain.tiles()) {
            if (!m_paths.empty()) m_present.insert(c);
        }
    } else {
        for (const world::CellCoord t : changed.tiles) {
            const bool there = terrain.find(t) != nullptr, was = m_present.count(t) != 0;
            Box tile;
            tile.add((static_cast<double>(t.x) + 0.5) * world::k_cell_size, (static_cast<double>(t.z) + 0.5) * world::k_cell_size,
                     0.5 * world::k_cell_size);
            for (const std::unique_ptr<Path>& p : m_paths) {
                for (const std::unique_ptr<Chunk>& c : p->chunks) {
                    if (!c->ground.touches(tile)) continue;
                    // What stands on it, or reaches over it from the next cell (a wire's far end, a
                    // rail's), is stood on it again.
                    for (const auto& [cell, look] : c->looks) {
                        if (cell == t) m_changed.push_back(t);
                    }
                    for (const RoadPropWire& w : c->wires) {
                        if (cell_at(w.bx, w.bz) == t) m_changed.push_back(cell_at(w.ax, w.az));
                    }
                    for (const RoadProp& r : c->props) {
                        if (r.span <= 0.0f) continue;
                        const double e = 0.5 * static_cast<double>(r.span * r.stretch), ux = std::cos(static_cast<double>(r.yaw)) * e,
                                     uz = std::sin(static_cast<double>(r.yaw)) * e;
                        if (cell_at(r.x + ux, r.z + uz) == t || cell_at(r.x - ux, r.z - uz) == t) m_changed.push_back(cell_at(r.x, r.z));
                    }
                    if (!p->reads_ground || !there) continue; // (ground gone: what stood there is kept for when it is back)
                    if (!was || !simulating) {
                        queue(*c);
                    } else {
                        c->stale = m_any_stale = true;
                    }
                }
            }
            if (there && !m_paths.empty()) {
                m_present.insert(t);
            } else {
                m_present.erase(t);
            }
        }
    }
    if (m_any_stale && !simulating) {
        m_any_stale = false;
        for (const std::unique_ptr<Path>& p : m_paths) {
            for (const std::unique_ptr<Chunk>& c : p->chunks) {
                if (c->stale) queue(*c);
            }
        }
    }
}

u32 RoadProps::level_at(world::CellCoord cell, const DVec3& camera, u32 now) const {
    const double half = 0.5 * world::k_cell_size;
    const double dx = std::max(0.0, std::abs((static_cast<double>(cell.x) + 0.5) * world::k_cell_size - camera.x) - half);
    const double dz = std::max(0.0, std::abs((static_cast<double>(cell.z) + 0.5) * world::k_cell_size - camera.z) - half);
    const double d = std::sqrt(dx * dx + dz * dz);
    // (Back to the nearer one 24 m sooner than it left it: a camera on the line does not flip it.)
    const auto past = [&](double line, u32 level) { return d > line - (now != ~0u && now >= level ? 24.0 : 0.0); };
    return past(k_middle, 2) ? 2 : past(k_near, 1) ? 1 : 0;
}

u32 RoadProps::level(world::CellCoord cell) const {
    const auto it = m_cells.find(cell);
    return it == m_cells.end() ? 0 : it->second.level;
}

void RoadProps::levels(const DVec3& camera, bool all) {
    const double dx = camera.x - m_camera.x, dz = camera.z - m_camera.z;
    if (dx * dx + dz * dz < 8.0 * 8.0) return;
    usize done = 0;
    for (auto& [c, cell] : m_cells) {
        const u32 level = level_at(c, camera, cell.level);
        if (level == cell.level) continue;
        if (!all && done >= k_levels_a_frame) return; // (the rest next frame)
        cell.level = level;
        m_changed.push_back(c);
        ++done;
    }
    m_camera = camera;
}

void RoadProps::update(const world::GroundRecipe& recipe, const world::Terrain& terrain, const world::TerrainChanges& changed,
                       bool simulating, const DVec3& camera, double budget_ms) {
    m_camera_now = camera;
    const Clock::time_point t0 = Clock::now();
    const bool edited = follow(recipe, terrain);
    read_changes(terrain, changed, simulating);
    if (!m_cells.empty()) levels(camera, budget_ms <= 0.0);
    if (!m_queue.empty()) {
        const double most = budget_ms <= 0.0 ? 0.0 : edited ? std::max(budget_ms, k_edit_budget_ms) : budget_ms;
        // The nearest the camera last, taken off the end.
        std::sort(m_queue.begin(), m_queue.end(), [&](const Chunk* a, const Chunk* b) {
            return a->ground.distance2(camera.x, camera.z) > b->ground.distance2(camera.x, camera.z);
        });
        do {
            Chunk& c = *m_queue.back();
            m_queue.pop_back();
            c.queued = false;
            make(c, terrain);
        } while (!m_queue.empty() && (most <= 0.0 || ms_since(t0) < most));
        m_stats.make_ms = ms_since(t0);
    }
    m_stats.cells = m_cells.size();
    m_stats.waiting = m_queue.size();
}

void RoadProps::on(world::CellCoord cell, std::vector<const RoadProp*>& props, std::vector<const RoadPropWire*>& wires) const {
    const auto it = m_cells.find(cell);
    if (it == m_cells.end()) return;
    for (const Chunk* c : it->second.chunks) {
        for (const RoadProp& p : c->props) {
            if (cell_at(p.x, p.z) == cell) props.push_back(&p);
        }
        for (const RoadPropWire& w : c->wires) {
            if (cell_at(w.ax, w.az) == cell) wires.push_back(&w);
        }
    }
}

void RoadProps::wired_from(world::CellCoord cell, world::EntityId id, std::vector<world::CellCoord>& out) const {
    // (A rule's props are under a cell apart, one missing between: two cells round.)
    for (i32 dz = -2; dz <= 2; ++dz) {
        for (i32 dx = -2; dx <= 2; ++dx) {
            const world::CellCoord from{cell.x + dx, cell.z + dz};
            const auto it = m_cells.find(from);
            if (it == m_cells.end()) continue;
            const bool any = std::any_of(it->second.chunks.begin(), it->second.chunks.end(), [&](const Chunk* c) {
                return std::any_of(c->wires.begin(), c->wires.end(), [&](const RoadPropWire& w) { return w.b == id && cell_at(w.ax, w.az) == from; });
            });
            if (any) out.push_back(from);
        }
    }
}

bool RoadProps::carries_wires(const std::string& kit) const {
    for (usize k = 0; k < m_wired_kits.size(); ++k) {
        if (m_wired_kits[k] != 0 && m_kits[k] == kit) return true;
    }
    return false;
}

bool RoadProps::uses(std::span<const std::string> kits) const {
    // (Kits a prop stood once count too: asked again by cell.)
    return std::any_of(m_kits.begin(), m_kits.end(), [&](const std::string& k) { return std::find(kits.begin(), kits.end(), k) != kits.end(); }) &&
           std::any_of(m_cells.begin(), m_cells.end(), [&](const auto& c) { return uses(c.first, kits); });
}

bool RoadProps::uses(world::CellCoord cell, std::span<const std::string> kits) const {
    const auto it = m_cells.find(cell);
    if (it == m_cells.end()) return false;
    for (const Chunk* c : it->second.chunks) {
        for (const RoadProp& p : c->props) {
            if (cell_at(p.x, p.z) == cell && std::find(kits.begin(), kits.end(), m_kits[p.kit]) != kits.end()) return true;
        }
    }
    return false;
}

std::vector<world::CellCoord> RoadProps::take_changed() {
    std::vector<world::CellCoord> out = std::move(m_changed);
    m_changed.clear();
    std::sort(out.begin(), out.end(), [](world::CellCoord a, world::CellCoord b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

u64 road_name_key(std::string_view name) {
    u64 h = 14695981039346656037ull;
    for (const char c : name) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return h;
}

world::EntityId road_prop_id(u64 road, u32 rule, u32 slot) {
    // (splitmix64's last steps: slots one apart end far apart.)
    u64 h = road ^ ((u64{rule} << 32 | slot) * 0x9e3779b97f4a7c15ull);
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
    h ^= h >> 31;
    return world::k_guest_entity_base + (h & ((u64{1} << 51) - 1));
}

world::EntityId road_wire_id(const RoadPropWire& wire) { return road_prop_id(wire.a * 0x9e3779b97f4a7c15ull ^ wire.b, ~0u, wire.strand); }

std::optional<std::pair<DVec3, DVec3>> road_wire_ends(const RoadPropWire& w, const world::Terrain& terrain) {
    const std::optional<double> ha = terrain.height_at(w.ax, w.az), hb = terrain.height_at(w.bx, w.bz);
    if (!ha || !hb) return std::nullopt;
    // (Its height from the prop's own foot: it hangs from the level arm, not over the slope.)
    return std::pair{DVec3{w.ax + static_cast<double>(w.aox), *ha + static_cast<double>(w.height), w.az + static_cast<double>(w.aoz)},
                     DVec3{w.bx + static_cast<double>(w.box), *hb + static_cast<double>(w.height), w.bz + static_cast<double>(w.boz)}};
}

geometry::TriangleMesh road_wire_mesh(float sag, float thin) {
    // A six-sided tube, lit as round, along a parabola (as a taut wire's hang is to the eye).
    constexpr u32 k_pieces = 10, k_sides = 6; // (120 triangles: one cluster)
    geometry::TriangleMesh out;
    out.vertices.reserve((k_pieces + 1) * k_sides);
    for (u32 r = 0; r <= k_pieces; ++r) {
        const float x = static_cast<float>(r) / static_cast<float>(k_pieces) - 0.5f;
        const Vec3 along = normalize_or_zero(Vec3{1.0f, 8.0f * sag * x, 0.0f});
        const Vec3 up{-along.y, along.x, 0.0f};
        const Vec3 middle{x, -4.0f * sag * (0.25f - x * x), 0.0f};
        for (u32 k = 0; k < k_sides; ++k) {
            const float turn = 2.0f * k_pi * static_cast<float>(k) / static_cast<float>(k_sides);
            const Vec3 from = up * std::cos(turn) + Vec3{0.0f, 0.0f, 1.0f} * std::sin(turn);
            geometry::Vertex v;
            v.position = middle + from * (0.5f * thin);
            v.normal = from;
            out.vertices.push_back(v);
        }
    }
    for (u32 r = 0; r < k_pieces; ++r) {
        for (u32 k = 0; k < k_sides; ++k) {
            const u32 n = (k + 1) % k_sides, a = r * k_sides, b = a + k_sides;
            out.indices.insert(out.indices.end(), {a + k, a + n, b + n, a + k, b + n, b + k});
        }
    }
    return out;
}

render::MeshId RoadWireMeshes::of(float sag, double span) {
    if (m_renderer == nullptr || !(span > 0.0)) return render::k_no_mesh;
    // (Sag in four hundredths of the span; thickness, a share of the span too, in fifths of a doubling.)
    const i32 s = static_cast<i32>(std::lround(std::clamp(sag, 0.0f, 0.2f) * 400.0f));
    const i32 t = static_cast<i32>(std::lround(5.0 * std::log2(std::clamp(static_cast<double>(RoadProps::k_wire_width) / span, 1e-6, 1.0))));
    const auto it = m_made.find({s, t});
    if (it != m_made.end()) return it->second;
    if (m_made.size() >= k_most) {
        const auto near = m_made.lower_bound({s, t});
        return near != m_made.end() ? near->second : m_made.rbegin()->second;
    }
    const float hung = static_cast<float>(s) / 400.0f, thin = static_cast<float>(std::exp2(0.2 * static_cast<double>(t)));
    // (Straight, it has no depth to swing by.)
    const render::MeshId mesh = m_renderer->add_mesh(render::Renderer::prepare_mesh(geometry::build_clusters(road_wire_mesh(hung, thin)), -hung));
    m_made.emplace(std::pair{s, t}, mesh);
    return mesh;
}

std::optional<world::Transform> road_prop_transform(const RoadProp& prop, const world::Terrain& terrain) {
    const std::optional<double> ground = terrain.height_at(prop.x, prop.z);
    if (!ground) return std::nullopt;
    world::Transform at;
    at.position = {prop.x, *ground, prop.z};
    at.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -prop.yaw);
    if (prop.span > 0.0f) {
        // (A guard: tipped with the ground under its two ends.)
        at.scale.x = prop.stretch;
        const double e = 0.5 * static_cast<double>(prop.span * prop.stretch), ux = std::cos(static_cast<double>(prop.yaw)) * e,
                     uz = std::sin(static_cast<double>(prop.yaw)) * e;
        const std::optional<double> back = terrain.height_at(prop.x - ux, prop.z - uz),
                                    fore = terrain.height_at(prop.x + ux, prop.z + uz);
        if (back && fore) {
            const double tip = std::clamp(std::atan2(*fore - *back, 2.0 * e), -0.6, 0.6);
            at.rotation = normalize(at.rotation * quat_from_axis_angle({0.0f, 0.0f, 1.0f}, static_cast<float>(tip)));
            at.position.y = 0.5 * (*back + *fore);
        }
    }
    return at;
}

std::optional<u32> RoadProps::step_of(u32 path) const {
    for (const std::unique_ptr<Path>& p : m_paths) {
        if (p->id == path) return p->step;
    }
    return std::nullopt;
}

std::vector<RoadProp> RoadProps::of_step(u32 step) const {
    std::vector<RoadProp> out;
    for (const std::unique_ptr<Path>& p : m_paths) {
        if (p->step != step) continue;
        for (const std::unique_ptr<Chunk>& c : p->chunks) out.insert(out.end(), c->props.begin(), c->props.end());
    }
    return out;
}

} // namespace giant::editor
