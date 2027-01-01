#include "road_meshes.h"

#include "giant/geometry/clusters.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <unordered_map>
#include <cstring>
#include <limits>

namespace giant::editor {

namespace {

bool is_road(const world::RecipeStep& s) {
    return s.enabled && s.kind == world::RecipeStepKind::path && s.surface == world::PathSurface::road &&
           s.path.size() >= 2;
}

// A road's width (metres; its points' mean, to a decimetre, so roads of about one width share a
// material), 0 without an image to fit to it.
float width_of(const world::RecipeStep& s) {
    if (s.road_maps.empty() || s.road_image == world::RoadImageKind::tile) return 0.0f;
    float sum = 0.0f;
    for (const world::RecipePathPoint& p : s.path) sum += p.width;
    return std::max(std::round(sum / static_cast<float>(s.path.size()) * 10.0f) * 0.1f, 0.1f);
}

RoadLook look_of(const world::RecipeStep& s) {
    RoadImageLook image = road_image_look(s);
    image.width = width_of(s);
    return {s.road_color, s.road_roughness, s.road_maps, std::max(s.road_tiling, world::k_min_road_tiling), s.road_puddles,
            s.road_snow_tracks, s.road_dry_roughness, image};
}

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}
u64 bits_of(double v) {
    u64 b = 0;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}
u64 bits_of(float v) { return bits_of(static_cast<double>(v)); }

world::CellCoord cell_of(double x, double z) {
    return {static_cast<i32>(std::floor(x / world::k_cell_size)), static_cast<i32>(std::floor(z / world::k_cell_size))};
}

// Whether a strip's rows r and r + 1 are the two sides of one cut, a centimetre apart (strips_of: where
// a side meets another road): one place, as far as slopes, heights and fades go.
bool one_cut(const RoadStrip& s, usize r) { return s.along[r + 1] - s.along[r] < 0.02f; }

// Whether a strip's left (or right) edge lies on another road at row r, or over a cut from it: a
// cut's outer row with its inner one, so what a road's own section does (wheel tracks, puddles, its
// picture's lines) ends over the road before it, not in a line across it.
bool edge_joined(const RoadStrip& s, usize r, bool right) {
    const usize n = s.across;
    if (s.under.size() != s.points.size()) return false;
    const auto at = [&](usize row) { return s.under[row * n + (right ? n - 1 : 0)] != 0; };
    bool is = at(r);
    for (usize q = r; !is && q > 0 && one_cut(s, q - 1); --q) is = at(q - 1);
    for (usize q = r; !is && q + 1 < s.along.size() && one_cut(s, q); ++q) is = at(q + 1);
    return is;
}

} // namespace

float edge_near(const RoadStrip& strip, usize r, bool right) {
    if (edge_joined(strip, r, right)) return 1.0f;
    return strip.near.size() == strip.along.size() * 2 ? std::min(strip.near[r * 2 + (right ? 1 : 0)], 0.99f) : 0.0f;
}

geometry::TriangleMesh road_mesh(const std::vector<RoadStrip>& strips, float tiling, float skirt,
                                 std::vector<u8>* locked) {
    geometry::TriangleMesh mesh;
    std::vector<u8> ends; // per vertex: on a strip's first or last row
    const float per = 1.0f / std::max(tiling, world::k_min_road_tiling);
    for (const RoadStrip& s : strips) {
        const u32 n = s.across;
        if (n < 2 || s.along.size() < 2 || s.points.size() != s.along.size() * n) continue;
        const u32 rows = static_cast<u32>(s.along.size());
        // The top: rows * n, then each row's two wall bottoms (left, right) and two wall tops (the
        // edge points again, with the wall's own normal).
        const u32 top = static_cast<u32>(mesh.vertices.size());
        const bool soft = s.soft.size() == usize{rows} * 2;
        const bool feet = s.feet.size() == usize{rows} * 2;
        // (The two rows between which it comes to lie on another road stay whole at every level of
        // detail: drawn out over a longer stretch, a picture's lines would end metres sooner from afar.)
        const auto turns = [&](u32 a, u32 b) {
            return edge_joined(s, a, false) != edge_joined(s, b, false) || edge_joined(s, a, true) != edge_joined(s, b, true);
        };
        for (u32 r = 0; r < rows; ++r) {
            const bool turn = (r > 0 && turns(r - 1, r)) || (r + 1 < rows && turns(r, r + 1));
            for (u32 c = 0; c < n; ++c) {
                geometry::Vertex v;
                v.position = s.points[usize{r} * n + c];
                const float t = static_cast<float>(c) / static_cast<float>(n - 1) * 2.0f - 1.0f; // -1 left, 1 right
                v.uv = {t * s.half[r] * per, s.along[r] * per};
                if ((c == 0 || c + 1 == n) && soft) {
                    // (A soft edge's mark: road_meshes.h.)
                    const float level = static_cast<float>(std::min<u32>(s.soft[usize{r} * 2 + (c == 0 ? 0 : 1)], k_road_soft_levels));
                    v.uv.u += (c == 0 ? -1.0f : 1.0f) * level * k_road_soft_shift;
                }
                v.normal = {0.0f, 0.0f, 0.0f};
                mesh.vertices.push_back(v);
                // (A soft edge and the points next in from it stay at every level of detail: the
                // fray is as wide as the strip between them.)
                const bool soft_left = soft && s.soft[usize{r} * 2] != 0 && c <= 1;
                const bool soft_right = soft && s.soft[usize{r} * 2 + 1] != 0 && c + 2 >= n;
                // (So do an edge dipped under another road and the point next in: a coarser level
                // must not spread the dip inward, or drop it.)
                const bool dips = s.under.size() == s.points.size();
                const bool under_left = dips && s.under[usize{r} * n] != 0 && c <= 1;
                const bool under_right = dips && s.under[usize{r} * n + n - 1] != 0 && c + 2 >= n;
                // (And an edge near one, whose tone changes from row to row: RoadStrip::near.)
                const bool nears = s.near.size() == usize{rows} * 2 && ((c <= 1 && s.near[usize{r} * 2] > 0.0f) || (c + 2 >= n && s.near[usize{r} * 2 + 1] > 0.0f));
                ends.push_back(r == 0 || r + 1 == rows || turn || soft_left || soft_right || under_left || under_right || nears ? 1 : 0);
            }
        }
        for (u32 r = 0; r + 1 < rows; ++r) {
            for (u32 c = 0; c + 1 < n; ++c) {
                const u32 a = top + r * n + c, b = a + 1, d = a + n, e = d + 1;
                // (Wound face up below, whichever way the strip runs.)
                mesh.indices.insert(mesh.indices.end(), {a, d, b, b, d, e});
            }
        }
        // Normals from the faces (each triangle's area-weighted), then flipped up where the rows'
        // order wound them down (the same whole strip, so one test does).
        float up = 0.0f;
        const usize first_index = mesh.indices.size() - usize{rows - 1} * (n - 1) * 6;
        for (usize k = first_index; k < mesh.indices.size(); k += 3) {
            // (Not a cut's own: the few millimetres its side dips there, over a centimetre, are no slope to light.)
            if (one_cut(s, (k - first_index) / (usize{n - 1} * 6))) continue;
            geometry::Vertex& a = mesh.vertices[mesh.indices[k]];
            geometry::Vertex& b = mesh.vertices[mesh.indices[k + 1]];
            geometry::Vertex& c = mesh.vertices[mesh.indices[k + 2]];
            const Vec3 f = cross(b.position - a.position, c.position - a.position);
            up += f.y;
            a.normal = a.normal + f;
            b.normal = b.normal + f;
            c.normal = c.normal + f;
        }
        if (up < 0.0f) {
            for (usize k = first_index; k < mesh.indices.size(); k += 3) std::swap(mesh.indices[k + 1], mesh.indices[k + 2]);
        }
        // (A row with a cut on both sides has no slope of its own: its neighbour's, not level.)
        for (u32 k = top + n; k < mesh.vertices.size(); ++k) {
            if (length(mesh.vertices[k].normal) <= 1e-12f) mesh.vertices[k].normal = mesh.vertices[k - n].normal;
        }
        for (u32 k = static_cast<u32>(mesh.vertices.size()) - n; k-- > top;) {
            if (length(mesh.vertices[k].normal) <= 1e-12f) mesh.vertices[k].normal = mesh.vertices[k + n].normal;
        }
        const float sign = up < 0.0f ? -1.0f : 1.0f;
        for (u32 k = top; k < mesh.vertices.size(); ++k) {
            const Vec3 nrm = mesh.vertices[k].normal * sign;
            const float len = length(nrm);
            mesh.vertices[k].normal = len > 1e-12f ? nrm * (1.0f / len) : Vec3{0.0f, 1.0f, 0.0f};
        }
        if (!(skirt > 0.0f)) continue;
        // Walls: down from each side, facing out.
        for (const u32 edge : {0u, n - 1}) {
            const float out = edge == 0 ? -1.0f : 1.0f;
            const u32 wall = static_cast<u32>(mesh.vertices.size());
            const auto soft_row = [&](u32 r) { return soft && s.soft[usize{r} * 2 + (edge == 0 ? 0 : 1)] != 0; };
            for (u32 r = 0; r < rows; ++r) {
                const geometry::Vertex& e = mesh.vertices[top + r * n + edge];
                geometry::Vertex hi;
                hi.position = e.position;
                hi.normal = s.side[r] * out;
                hi.uv = e.uv;
                geometry::Vertex lo = hi;
                lo.position.y -= skirt;
                if (feet) lo.position = s.feet[usize{r} * 2 + (edge == 0 ? 0 : 1)];
                lo.uv.u += out * length(lo.position - hi.position) * per;
                // (A bank lies as the road's edge does, so wet, snow and light run on over it to the
                // ground beside: by its own few degrees of slope a downpour drew it as a dark strip,
                // without the ground's film of water; the owner's PC, 2026-12-25. A steep one, over
                // a crater, is lit by its slope: between out and up.)
                const float run = dot(lo.position - hi.position, hi.normal), fall = hi.position.y - lo.position.y;
                if (run > 0.0f && fall > 0.0f) {
                    const Vec3 lean = hi.normal * fall + Vec3{0.0f, run, 0.0f};
                    const float steep = std::clamp(2.0f * fall / run - 1.0f, 0.0f, 1.0f); // (0 to 27 degrees, 1 from 45)
                    const Vec3 as = e.normal * (1.0f - steep) + lean * (steep / length(lean));
                    hi.normal = as * (1.0f / length(as));
                    lo.normal = hi.normal;
                } else if (feet && ((r > 0 && soft_row(r - 1)) || soft_row(r) || (r + 1 < rows && soft_row(r + 1)))) {
                    // (A bank narrowing to nothing at a sharp corner between two roads, and a soft edge
                    // too near another road to have one: under the ground, but drawn a little over it
                    // from afar, so lit as the road beside. Lit as an upright wall it was a black and
                    // a white fleck in the corner, and a coarser level drew that out along the whole
                    // bank; the owner's PC, 2026-12-25 and 26.)
                    hi.normal = e.normal;
                    lo.normal = hi.normal;
                }
                mesh.vertices.push_back(hi);
                mesh.vertices.push_back(lo);
                const u8 end = r == 0 || r + 1 == rows ? 1 : 0;
                ends.insert(ends.end(), {end, end});
            }
            const usize first_wall = mesh.indices.size();
            // (None between two rows whose edge lies under another road: it is buried in that
            // road, where it shows only to the voxel world, as a dark line of bounce light drawn
            // across the other road along this one's edge; the owner's PC, 2026-12-23.)
            const bool dips = s.under.size() == s.points.size();
            for (u32 r = 0; r + 1 < rows; ++r) {
                if (dips && s.under[usize{r} * n + edge] != 0 && s.under[usize{r + 1} * n + edge] != 0) continue;
                const u32 a = wall + r * 2, b = a + 1, d = a + 2, e = a + 3;
                mesh.indices.insert(mesh.indices.end(), {a, b, d, d, b, e});
            }
            // Wound to face out (as above: the whole wall's faces summed, so a row repeated, a
            // triangle with no area, cannot turn it.
            // Against the strip's own side: a soft edge's wall is lit as the road, straight up.)
            float outward = 0.0f;
            for (usize k = first_wall; k < mesh.indices.size(); k += 3) {
                const geometry::Vertex& a = mesh.vertices[mesh.indices[k]];
                const Vec3 f = cross(mesh.vertices[mesh.indices[k + 1]].position - a.position,
                                     mesh.vertices[mesh.indices[k + 2]].position - a.position);
                outward += dot(f, s.side[(mesh.indices[k] - wall) / 2]) * out;
            }
            if (outward < 0.0f) {
                for (usize k = first_wall; k < mesh.indices.size(); k += 3) {
                    std::swap(mesh.indices[k + 1], mesh.indices[k + 2]);
                }
            }
        }
    }
    if (mesh.indices.empty()) return mesh;
    std::vector<u32> split_from;
    geometry::generate_tangents(mesh, nullptr, {}, &split_from);
    if (locked != nullptr) {
        // (Copies split off a vertex at a mirrored uv seam keep its lock.)
        for (const u32 from : split_from) ends.push_back(ends[from]);
        locked->assign(ends.size(), 0);
        for (usize k = 0; k < ends.size(); ++k) (*locked)[k] = ends[k] != 0 ? geometry::k_vertex_locked : u8{0};
    }
    return mesh;
}

std::vector<u32> road_words(const std::vector<RoadStrip>& strips, const std::vector<geometry::Vertex>& vertices) {
    // (By place: the clusters keep the strips' points as they are, whatever their order, and a
    // wall's lower points are its feet, or have their height alone changed.)
    const auto place = [](const Vec3& p) {
        u32 x = 0, z = 0;
        std::memcpy(&x, &p.x, 4);
        std::memcpy(&z, &p.z, 4);
        return (static_cast<u64>(x) << 32) | z;
    };
    std::unordered_map<u64, u32> words;
    for (const RoadStrip& s : strips) {
        const usize n = s.across;
        if (n < 2 || s.points.size() != s.along.size() * n) continue;
        words.reserve(words.size() + s.points.size());
        for (usize r = 0; r < s.along.size(); ++r) {
            const u32 word = geometry::pack_laid(s.half[r], edge_near(s, r, false), edge_near(s, r, true));
            for (usize c = 0; c < n; ++c) words[place(s.points[r * n + c])] = word;
            if (s.feet.size() == s.along.size() * 2) words[place(s.feet[r * 2])] = words[place(s.feet[r * 2 + 1])] = word;
        }
    }
    std::vector<u32> out(vertices.size(), 0);
    for (usize k = 0; k < vertices.size(); ++k) {
        const auto w = words.find(place(vertices[k].position));
        if (w != words.end()) out[k] = w->second;
    }
    return out;
}

RoadMeshes::RoadMeshes(render::Renderer* renderer) : m_renderer(renderer) {}

RoadMeshes::~RoadMeshes() {
    for (Slot& slot : m_slots) m_jobs.wait(slot.done);
    for (auto& [c, t] : m_tiles) drop(t);
}

void RoadMeshes::drop(Tile& tile) {
    if (m_renderer != nullptr) {
        for (const Drawn& d : tile.drawn) {
            if (d.mesh != render::k_no_mesh) m_renderer->remove_mesh(d.mesh);
        }
        for (const Drawn& d : tile.pending) {
            if (d.mesh != render::k_no_mesh) m_renderer->remove_mesh(d.mesh);
        }
    }
    tile.drawn.clear();
    tile.pending.clear();
    tile.has_pending = false;
}

void RoadMeshes::mark(world::CellCoord cell) {
    const auto t = m_tiles.find(cell);
    if (t == m_tiles.end() || t->second.marked != 0) return; // (waiting already: keeps its place)
    t->second.marked = ++m_marks;
    m_marked.insert(cell);
}

void RoadMeshes::follow(const world::GroundRecipe& recipe) {
    // Each road step: the old road with the same line kept (its spline and stretches), else
    // worked out again.
    std::vector<Road> roads;
    std::vector<u8> taken(m_roads.size(), 0);
    bool same_lines = true;
    for (const world::RecipeStep& s : recipe.steps) {
        if (!is_road(s)) continue;
        const usize at = roads.size();
        usize found = m_roads.size();
        if (at < m_roads.size() && taken[at] == 0 && m_roads[at].points == s.path && m_roads[at].tiling == s.road_tiling &&
            m_roads[at].soft == s.road_soft_edge) {
            found = at;
        } else {
            for (usize k = 0; k < m_roads.size(); ++k) {
                if (taken[k] == 0 && m_roads[k].points == s.path && m_roads[k].tiling == s.road_tiling &&
                    m_roads[k].soft == s.road_soft_edge) {
                    found = k;
                    break;
                }
            }
        }
        same_lines = same_lines && found == at;
        if (found < m_roads.size()) {
            taken[found] = 1;
            roads.push_back(std::move(m_roads[found]));
            roads.back().look = look_of(s);
            continue;
        }
        Road r;
        r.points = s.path;
        r.tiling = s.road_tiling;
        r.soft = s.road_soft_edge;
        r.look = look_of(s);
        r.spline = world::recipe_path_spline(s.path);
        if (r.spline.size() < 2) continue; // (as surfaced_paths: nothing to lay)
        // Each piece goes to the tile its middle is over; consecutive pieces over one tile make a run.
        std::unordered_map<world::CellCoord, usize, world::CellCoordHash> index;
        const std::vector<world::RecipePathSample>& sp = r.spline;
        const u32 n = static_cast<u32>(sp.size());
        for (u32 i = 0; i + 1 < n; ++i) {
            const world::CellCoord c = cell_of(0.5 * (sp[i].x + sp[i + 1].x), 0.5 * (sp[i].z + sp[i + 1].z));
            const auto [it, added] = index.try_emplace(c, r.stretches.size());
            if (added) r.stretches.push_back({c, {}, 0, 0.0, 0.0, 0.0, 0.0});
            std::vector<std::pair<u32, u32>>& runs = r.stretches[it->second].runs;
            if (!runs.empty() && runs.back().second + 1 == i) {
                runs.back().second = i;
            } else {
                runs.emplace_back(i, i);
            }
        }
        for (Stretch& st : r.stretches) {
            u64 key = mix(mix(0x7a11u, bits_of(r.tiling)), bits_of(r.soft));
            st.x0 = st.z0 = std::numeric_limits<double>::max();
            st.x1 = st.z1 = std::numeric_limits<double>::lowest();
            for (const auto& [first, last] : st.runs) {
                // The rows read their direction from the samples either side, and a row past each
                // end is read for the raise of the rows shared with the next tiles (strips_of).
                for (u32 i = first > 1 ? first - 2 : 0; i <= std::min(last + 3, n - 1); ++i) {
                    const world::RecipePathSample& q = sp[i];
                    key = mix(mix(mix(mix(key, bits_of(q.x)), bits_of(q.z)), bits_of(q.width)), bits_of(q.along));
                }
                for (u32 i = first; i <= last + 1; ++i) {
                    const double half = 0.5 * static_cast<double>(sp[i].width) + (r.soft > 0.0f ? k_bank : 0.0);
                    st.x0 = std::min(st.x0, sp[i].x - half);
                    st.z0 = std::min(st.z0, sp[i].z - half);
                    st.x1 = std::max(st.x1, sp[i].x + half);
                    st.z1 = std::max(st.z1, sp[i].z + half);
                }
            }
            st.key = key;
        }
        roads.push_back(std::move(r));
    }
    const bool same = same_lines && roads.size() == m_roads.size();
    m_roads = std::move(roads);
    if (!same) {
        // The tiles: every road's stretches, gathered (the work is the tiles, not the samples).
        std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> now;
        for (u32 r = 0; r < m_roads.size(); ++r) {
            for (const Stretch& st : m_roads[r].stretches) {
                Tile& t = now[st.cell];
                if (t.runs.empty()) {
                    t.key = 0x5eedu;
                    t.x0 = t.z0 = std::numeric_limits<double>::max();
                    t.x1 = t.z1 = std::numeric_limits<double>::lowest();
                }
                for (const auto& [first, last] : st.runs) t.runs.push_back({r, first, last});
                t.key = mix(mix(t.key, r), st.key);
                t.x0 = std::min(t.x0, st.x0);
                t.z0 = std::min(t.z0, st.z0);
                t.x1 = std::max(t.x1, st.x1);
                t.z1 = std::max(t.z1, st.z1);
            }
        }
        // Tiles no longer under a road: their meshes go at once.
        for (auto it = m_tiles.begin(); it != m_tiles.end();) {
            if (now.count(it->first) == 0) {
                if (!it->second.drawn.empty() || it->second.has_pending) m_changed.push_back(it->first);
                drop(it->second);
                m_marked.erase(it->first);
                m_pending.erase(it->first);
                it = m_tiles.erase(it);
            } else {
                ++it;
            }
        }
        // An edge is hard, and dips, where it lies on another road (strips_of reads the tiles around), so a
        // tile is made again too when a road on a tile next to it, whose stretch there comes
        // within k_near of its own roads' box, changes. (Roads that pass each other clear stay apart.)
        std::unordered_map<world::CellCoord, std::vector<std::pair<u32, const Stretch*>>, world::CellCoordHash> on_cell;
        for (u32 r = 0; r < m_roads.size(); ++r) {
            for (const Stretch& st : m_roads[r].stretches) on_cell[st.cell].emplace_back(r, &st);
        }
        std::vector<std::pair<world::CellCoord, u64>> with_near;
        for (const auto& [c, fresh] : now) {
            u64 key = fresh.key;
            bool any = false;
            for (i32 dz = -1; dz <= 1; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dz == 0) continue;
                    const auto beside = on_cell.find(world::CellCoord{c.x + dx, c.z + dz});
                    if (beside == on_cell.end()) continue;
                    for (const auto& [r, st] : beside->second) {
                        if (st->x0 > fresh.x1 + k_near || st->x1 < fresh.x0 - k_near || st->z0 > fresh.z1 + k_near || st->z1 < fresh.z0 - k_near) continue;
                        // (Not a road's own next stretch, which never counts as another road: a
                        // point dragged remakes the tiles it moves, not the ones before them.)
                        bool carries_on = true;
                        for (const auto& [first, last] : st->runs) {
                            bool joined = false;
                            for (const Run& mine : fresh.runs) {
                                joined = joined || (mine.road == r && (mine.last + 1 == first || last + 1 == mine.first));
                            }
                            carries_on = carries_on && joined;
                        }
                        if (carries_on) continue;
                        key = mix(mix(mix(key, static_cast<u64>((dz + 1) * 3 + dx + 1)), r), st->key);
                        any = true;
                    }
                }
            }
            if (any) with_near.emplace_back(c, key);
        }
        for (const auto& [c, key] : with_near) now.at(c).key = key;
        for (auto& [c, fresh] : now) {
            Tile& tile = m_tiles[c];
            const bool remake = tile.key != fresh.key;
            tile.runs = std::move(fresh.runs);
            tile.key = fresh.key;
            tile.x0 = fresh.x0;
            tile.z0 = fresh.z0;
            tile.x1 = fresh.x1;
            tile.z1 = fresh.z1;
            if (remake) mark(c);
        }
    }
    // Looks: taken as drawn (no new mesh) where a tile's meshes are its roads' as they are now.
    for (auto& [c, tile] : m_tiles) {
        bool looks = false;
        for (std::vector<Drawn>* list : {&tile.drawn, &tile.pending}) {
            for (Drawn& d : *list) {
                if (d.road < m_roads.size() && !(d.look == m_roads[d.road].look)) {
                    d.look = m_roads[d.road].look;
                    looks = true;
                }
            }
        }
        if (looks) m_changed.push_back(c);
    }
}

namespace {

// (Both strips_of's own; inside it MSVC's compiler crashed on them.)
// A piece of a road near a run.
struct Near {
    u32 road = 0, at = 0;
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0; // the box round its surface
};

// A row's middle, the way across it, half its width and how far along the road it lies: at a
// sample of the spline, or at `t` of the way from one to the next (its points on the lines between theirs).
struct Row {
    double x = 0.0, z = 0.0, sx = 0.0, sz = 0.0, half = 0.0, along = 0.0;
};

// Points across a road, about a ground sample apart (the ground's crown and its triangles followed).
u32 points_across(double widest, double spacing) {
    const u32 n = static_cast<u32>(std::ceil(widest / std::max(spacing, 0.25))) + 1;
    return std::clamp<u32>(n | 1u, 3u, 33u);
}

// How far in from a road's side its soft edge has given way to the ground, on the whole (metres):
// it fades over one step between points, half gone at half its softness (laid_ground_share).
double frayed(double width, float soft, double spacing) {
    if (!(soft > 0.5f)) return 0.0;
    return width / static_cast<double>(points_across(width, spacing) - 1) * (1.0 - 0.5 / static_cast<double>(std::min(soft, 1.0f)));
}

} // namespace

std::vector<RoadStrip> RoadMeshes::strips_of(const world::Terrain& terrain, world::CellCoord cell, const Run& run) const {
    std::vector<RoadStrip> out;
    const Road& road = m_roads[run.road];
    const std::vector<world::RecipePathSample>& sp = road.spline;
    float widest = 0.0f;
    for (u32 i = run.first; i <= run.last + 1; ++i) widest = std::max(widest, sp[i].width);
    const u32 across = points_across(static_cast<double>(widest), terrain.spacing());
    const double ox = cell.x * world::k_cell_size, oz = cell.z * world::k_cell_size;
    RoadStrip strip;
    strip.across = across;
    // The ground between a strip's points is not the strip's own triangles: its squares lie another
    // way, and where it bends sharply (a footprint, a crater's wall and rim) it stood centimetres
    // over them, more than the lift: ground showed through the road in patches. The ground is flat
    // inside each of its own triangles, so it is highest over a road triangle at one of: the
    // road's own points (on the ground already), where a road edge crosses a line of the ground's
    // squares (x, z, or their (0, 0)-(1, 1) diagonal: world::Terrain::height_at), or a ground
    // sample inside the triangle. Those are read, and the road's points raised to clear them: by
    // no more than k_most_raise (a deeper crease shows through a road already cracked there,
    // sooner than the road floats over its walls).
    std::vector<std::array<double, 2>> at; // each of `strip`'s points in the world (metres)
    const double step = terrain.spacing();
    const auto clear_ground = [&](RoadStrip& made) {
        const usize rows = made.along.size();
        if (rows < 2 || !(step > 0.0)) return;
        std::vector<double> raise(made.points.size(), 0.0);
        const auto height = [&](usize k) { return static_cast<double>(made.points[k].y); };
        const auto over = [&](double x, double z, double top) {
            const std::optional<double> h = terrain.height_at(x, z);
            return h ? *h + static_cast<double>(k_lift) - top : 0.0;
        };
        const auto edge = [&](usize i0, usize i1) {
            const double x0 = at[i0][0], z0 = at[i0][1], x1 = at[i1][0], z1 = at[i1][1];
            const double f0[3] = {x0, z0, x0 - z0}, f1[3] = {x1, z1, x1 - z1};
            double most = 0.0;
            for (int f = 0; f < 3; ++f) {
                const double lo = std::min(f0[f], f1[f]), hi = std::max(f0[f], f1[f]);
                if (!(hi - lo > 1e-9)) continue;
                for (double k = std::ceil(lo / step); k * step <= hi; k += 1.0) {
                    const double t = std::clamp((k * step - f0[f]) / (f1[f] - f0[f]), 0.0, 1.0);
                    most = std::max(most, over(x0 + (x1 - x0) * t, z0 + (z1 - z0) * t, height(i0) + (height(i1) - height(i0)) * t));
                }
            }
            if (most > 0.0) {
                raise[i0] = std::max(raise[i0], most);
                raise[i1] = std::max(raise[i1], most);
            }
        };
        const auto inside = [&](usize i0, usize i1, usize i2) { // the ground's samples in a triangle
            const double x0 = at[i0][0], z0 = at[i0][1], x1 = at[i1][0], z1 = at[i1][1], x2 = at[i2][0], z2 = at[i2][1];
            const double area = (x1 - x0) * (z2 - z0) - (x2 - x0) * (z1 - z0);
            if (!(std::fabs(area) > 1e-9)) return;
            const double gx0 = std::ceil(std::min({x0, x1, x2}) / step), gx1 = std::floor(std::max({x0, x1, x2}) / step);
            const double gz0 = std::ceil(std::min({z0, z1, z2}) / step), gz1 = std::floor(std::max({z0, z1, z2}) / step);
            for (double gz = gz0; gz <= gz1; gz += 1.0) {
                for (double gx = gx0; gx <= gx1; gx += 1.0) {
                    const double x = gx * step, z = gz * step;
                    const double u = ((x - x0) * (z2 - z0) - (x2 - x0) * (z - z0)) / area;
                    const double v = ((x1 - x0) * (z - z0) - (x - x0) * (z1 - z0)) / area;
                    if (u < 0.0 || v < 0.0 || u + v > 1.0) continue;
                    const double most = over(x, z, height(i0) + (height(i1) - height(i0)) * u + (height(i2) - height(i0)) * v);
                    if (!(most > 0.0)) continue;
                    for (const usize k : {i0, i1, i2}) raise[k] = std::max(raise[k], most);
                }
            }
        };
        for (usize r = 0; r < rows; ++r) {
            for (u32 c = 0; c < across; ++c) {
                const usize ia = r * across + c, ib = ia + 1, id = ia + across, ie = id + 1;
                if (c + 1 < across) edge(ia, ib);
                if (r + 1 < rows) edge(ia, id);
                if (c + 1 < across && r + 1 < rows) {
                    edge(ib, id); // (road_mesh's triangles: a, d, b and b, d, e)
                    inside(ia, id, ib);
                    inside(ib, id, ie);
                }
            }
        }
        // (A cut's two rows alike, or each raised by its own side's squares they stood a step apart.)
        for (usize r = 0; r + 1 < rows; ++r) {
            if (!one_cut(made, r)) continue;
            for (usize k = r * across; k < (r + 1) * across; ++k) raise[k] = raise[k + across] = std::max(raise[k], raise[k + across]);
        }
        for (usize r = rows - 1; r-- > 0;) {
            if (!one_cut(made, r)) continue;
            for (usize k = r * across; k < (r + 1) * across; ++k) raise[k] = raise[k + across];
        }
        for (usize k = 0; k < raise.size(); ++k) made.points[k].y += static_cast<float>(std::min(raise[k], static_cast<double>(k_most_raise)));
    };
    // (A row past each end of the run is read too, then dropped: a row's raise comes from the
    // squares either side of it, so the next tile's strip, which shares the row, raises it the same.)
    const u32 from = run.first > 0 ? run.first - 1 : run.first;
    const u32 to = std::min<u32>(run.last + 2, static_cast<u32>(sp.size()) - 1);
    std::vector<u32> which; // the spline sample of each row of `strip`
    const auto drop_row = [&](usize r) {
        strip.points.erase(strip.points.begin() + static_cast<std::ptrdiff_t>(r * across),
                           strip.points.begin() + static_cast<std::ptrdiff_t>((r + 1) * across));
        strip.along.erase(strip.along.begin() + static_cast<std::ptrdiff_t>(r));
        strip.half.erase(strip.half.begin() + static_cast<std::ptrdiff_t>(r));
        strip.side.erase(strip.side.begin() + static_cast<std::ptrdiff_t>(r));
        strip.soft.erase(strip.soft.begin() + static_cast<std::ptrdiff_t>(r * 2), strip.soft.begin() + static_cast<std::ptrdiff_t>(r * 2 + 2));
        strip.near.erase(strip.near.begin() + static_cast<std::ptrdiff_t>(r * 2), strip.near.begin() + static_cast<std::ptrdiff_t>(r * 2 + 2));
        strip.feet.erase(strip.feet.begin() + static_cast<std::ptrdiff_t>(r * 2), strip.feet.begin() + static_cast<std::ptrdiff_t>(r * 2 + 2));
        at.erase(at.begin() + static_cast<std::ptrdiff_t>(r * across), at.begin() + static_cast<std::ptrdiff_t>((r + 1) * across));
        strip.under.erase(strip.under.begin() + static_cast<std::ptrdiff_t>(r * across),
                          strip.under.begin() + static_cast<std::ptrdiff_t>((r + 1) * across));
        which.erase(which.begin() + static_cast<std::ptrdiff_t>(r));
    };
    // (Where roads cross, the one given later lies on top: each a little over the one before, so
    // two surfaces never share a height and flicker.)
    const double stacked = static_cast<double>(run.road % k_over_roads) * static_cast<double>(k_over);
    const auto close = [&] {
        clear_ground(strip);
        // The ground cleared by the lift alone, each point then lies its road's share higher
        // (RoadMeshes::k_over); but one on another road dips just under the lowest a road lies
        // there, so the two meet as one surface, with no step or wall of the upper road's drawing
        // a line across the lower (and still most of the lift over the ground).
        for (usize k = 0; k < strip.points.size(); ++k) {
            strip.points[k].y += strip.under[k] != 0 ? -k_under : static_cast<float>(stacked);
        }
        // (The feet: at least the skirt under the edge as it came to lie.)
        for (usize k = 0; k < strip.feet.size(); ++k) {
            const Vec3& e = strip.points[k / 2 * across + (k % 2 == 0 ? 0 : across - 1)];
            strip.feet[k].y = std::min(strip.feet[k].y, e.y - k_skirt);
        }
        while (!which.empty() && which.back() > run.last + 1) drop_row(which.size() - 1);
        while (!which.empty() && which.front() < run.first) drop_row(0);
        if (strip.along.size() >= 2) out.push_back(std::move(strip));
        strip = RoadStrip{};
        strip.across = across;
        which.clear();
        at.clear();
    };
    std::vector<Vec3> row(across);
    std::vector<std::array<double, 2>> row_at(across);
    // A soft edge (road_meshes.h): none where the edge lies on another road's surface, or on a
    // far part of this road's own (a loop over itself), so roads join without a verge between.
    const u8 soft_level = static_cast<u8>(std::lround(std::clamp(road.soft, 0.0f, 1.0f) * static_cast<float>(k_road_soft_levels)));
    // The other roads' pieces near this run (and this road's own), found once: those of the tiles
    // around whose box comes within the run's.
    std::vector<Near> about;
    {
        double x0 = std::numeric_limits<double>::max(), z0 = x0, x1 = std::numeric_limits<double>::lowest(), z1 = x1;
        for (u32 i = from; i <= to; ++i) {
            const double half = 0.5 * static_cast<double>(sp[i].width) + k_near; // (its banks' feet with it, and what it is near)
            x0 = std::min(x0, sp[i].x - half), x1 = std::max(x1, sp[i].x + half);
            z0 = std::min(z0, sp[i].z - half), z1 = std::max(z1, sp[i].z + half);
        }
        for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) {
                const auto near = m_tiles.find(world::CellCoord{cell.x + dx, cell.z + dz});
                if (near == m_tiles.end()) continue;
                for (const Run& other : near->second.runs) {
                    const std::vector<world::RecipePathSample>& os = m_roads[other.road].spline;
                    for (u32 k = other.first; k <= other.last && k + 1 < os.size(); ++k) {
                        const double reach = 0.5 * static_cast<double>(std::max(os[k].width, os[k + 1].width));
                        const Near piece{other.road, k,
                                         std::min(os[k].x, os[k + 1].x) - reach, std::min(os[k].z, os[k + 1].z) - reach,
                                         std::max(os[k].x, os[k + 1].x) + reach, std::max(os[k].z, os[k + 1].z) + reach};
                        if (piece.x1 < x0 || piece.x0 > x1 || piece.z1 < z0 || piece.z0 > z1) continue;
                        about.push_back(piece);
                    }
                }
            }
        }
    }
    // `worn`: on what shows of it, its soft edge left out.
    const auto on_another = [&](double x, double z, double along, double width, bool worn = false) {
        for (const Near& piece : about) {
            if (x < piece.x0 || x > piece.x1 || z < piece.z0 || z > piece.z1) continue;
            const std::vector<world::RecipePathSample>& os = m_roads[piece.road].spline;
            const world::RecipePathSample &p = os[piece.at], &q = os[piece.at + 1];
            const double reach = 0.5 * static_cast<double>(std::max(p.width, q.width));
            // (Its own road: only parts well along from here, past where a bend brings them near.)
            if (piece.road == run.road && std::abs(0.5 * (p.along + q.along) - along) < 4.0 * reach + 2.0 * width) continue;
            const double ex = q.x - p.x, ez = q.z - p.z;
            const double length = ex * ex + ez * ez;
            double t = length > 0.0 ? ((x - p.x) * ex + (z - p.z) * ez) / length : 0.0;
            // (Past a road's very end there is no road: its surface ends square.)
            if ((piece.at == 0 && t < 0.0) || (usize{piece.at} + 2 == os.size() && t > 1.0)) continue;
            t = std::clamp(t, 0.0, 1.0);
            const double hx = x - (p.x + t * ex), hz = z - (p.z + t * ez);
            const double half_there = 0.5 * (static_cast<double>(p.width) + (static_cast<double>(q.width) - static_cast<double>(p.width)) * t);
            const double shows = half_there - (worn ? frayed(2.0 * half_there, m_roads[piece.road].soft, terrain.spacing()) : 0.0);
            if (hx * hx + hz * hz < shows * shows) return true;
        }
        return false;
    };
    // How near a place is to another road's surface, as on_another has it: 1 on what shows of it to 0
    // k_near off.
    const auto near_another = [&](double x, double z, double along, double width) {
        double least = k_near;
        for (const Near& piece : about) {
            if (x < piece.x0 - least || x > piece.x1 + least || z < piece.z0 - least || z > piece.z1 + least) continue;
            const std::vector<world::RecipePathSample>& os = m_roads[piece.road].spline;
            const world::RecipePathSample &p = os[piece.at], &q = os[piece.at + 1];
            const double reach = 0.5 * static_cast<double>(std::max(p.width, q.width));
            // (Its own road: nothing nearer along it than a bend's two sides are and the fade is long.)
            if (piece.road == run.road && std::abs(0.5 * (p.along + q.along) - along) < 4.0 * reach + 2.0 * width + 2.0 * k_near) continue;
            const double ex = q.x - p.x, ez = q.z - p.z;
            const double length = std::sqrt(ex * ex + ez * ez);
            if (!(length > 1e-9)) continue;
            const double on = ((x - p.x) * ex + (z - p.z) * ez) / length;
            const double t = std::clamp(on / length, 0.0, 1.0);
            const double half_there = 0.5 * (static_cast<double>(p.width) + (static_cast<double>(q.width) - static_cast<double>(p.width)) * t);
            const double shows = half_there - frayed(2.0 * half_there, m_roads[piece.road].soft, terrain.spacing());
            // (Square at the road's very end, round where two pieces meet.)
            const bool past_end = (piece.at == 0 && on < 0.0) || (usize{piece.at} + 2 == os.size() && on > length);
            const double off = std::abs((x - p.x) * ez - (z - p.z) * ex) / length, past = on - t * length;
            const double away = past_end ? std::hypot(std::max(off - shows, 0.0), past) : std::hypot(off, past) - shows;
            least = std::min(least, std::max(away, 0.0));
        }
        return static_cast<float>(1.0 - least / k_near);
    };
    const auto row_of = [&](u32 i) -> std::optional<Row> {
        // (The way along at the sample from its neighbours.)
        const u32 a = i > 0 ? i - 1 : i, b = i + 1 < sp.size() ? i + 1 : i;
        const double dx = sp[b].x - sp[a].x, dz = sp[b].z - sp[a].z;
        const double len = std::sqrt(dx * dx + dz * dz);
        if (!(len > 1e-9)) return std::nullopt;
        return Row{sp[i].x, sp[i].z, -dz / len, dx / len, 0.5 * static_cast<double>(sp[i].width), sp[i].along};
    };
    const auto between = [](const Row& a, const Row& b, double t) {
        const auto mix = [t](double u, double v) { return u + (v - u) * t; };
        Row o{mix(a.x, b.x), mix(a.z, b.z), mix(a.sx * a.half, b.sx * b.half), mix(a.sz * a.half, b.sz * b.half), 0.0, mix(a.along, b.along)};
        o.half = std::max(std::sqrt(o.sx * o.sx + o.sz * o.sz), 1e-6);
        o.sx /= o.half;
        o.sz /= o.half;
        return o;
    };
    // By what shows of the other road: in the corner between two, where both their soft edges have
    // given way to the ground, each edge turning hard at the other's full width left a sharp spike of
    // road standing in the grass (the owner's PC, 2026-12-31).
    const auto on_shown = [&](const Row& r, double side, double at_side) {
        return on_another(r.x + r.sx * side * at_side, r.z + r.sz * side * at_side, r.along, 2.0 * r.half, true);
    };
    const auto edge_joined = [&](const Row& r, double side) { return on_shown(r, side, r.half); };
    // How soft a row's edge is (`joined`: on another road). Hard once the edge and all of its fray
    // lie on the other road. At a slant one of the two comes first. The fray's inner side: the edge
    // is softer by as much as lies there, so what shows of it follows the other road's side out into
    // the corner. The edge itself: soft still, but dipped under the other road, which so covers just
    // what is on it. (Cut square, either was a step in the corner.)
    const double own_fray = frayed(static_cast<double>(widest), road.soft, terrain.spacing());
    const auto further = [&](const Row& r, double side) {
        return own_fray > 0.0 && !about.empty() && on_shown(r, side, std::max(r.half - own_fray, 0.0));
    };
    const auto softness = [&](const Row& r, double side, bool joined) -> u8 {
        if (!further(r, side)) return joined && !(own_fray > 0.0) ? u8{0} : soft_level;
        if (joined) return 0;
        double off = 0.0, on = own_fray; // metres in from the edge: not on the other road, and on it
        for (int k = 0; k < 8; ++k) {
            const double mid = 0.5 * (off + on);
            (on_shown(r, side, std::max(r.half - mid, 0.0)) ? on : off) = mid;
        }
        const double step_in = 2.0 * r.half / static_cast<double>(across - 1);
        const double level = 0.5 / std::max(1.0 - on / step_in, 0.5) * static_cast<double>(k_road_soft_levels);
        return static_cast<u8>(std::clamp<long>(std::lround(level), 1, soft_level));
    };
    // Puts a row down (`i`: the sample it counts as, for the run's ends); false where there is no ground.
    // `joined`: whether its two sides lie on another road.
    const auto add_row = [&](const Row& r, u32 i, bool road_end, std::array<bool, 2> joined_sides) {
        for (u32 c = 0; c < across; ++c) {
            const double t = static_cast<double>(c) / static_cast<double>(across - 1) * 2.0 - 1.0;
            const double x = r.x + r.sx * t * r.half, z = r.z + r.sz * t * r.half;
            const std::optional<double> h = terrain.height_at(x, z);
            if (!h) return false;
            row[c] = {static_cast<float>(x - ox), static_cast<float>(*h + k_lift), static_cast<float>(z - oz)};
            row_at[c] = {x, z};
        }
        strip.points.insert(strip.points.end(), row.begin(), row.end());
        at.insert(at.end(), row_at.begin(), row_at.end());
        which.push_back(i);
        strip.along.push_back(static_cast<float>(r.along));
        // (A road's very end lying on another road: the whole row, which has no wall to hide.)
        for (u32 c = 0; c < across; ++c) {
            const bool edge_point = c == 0 || c + 1 == across;
            const bool joined = edge_point ? joined_sides[c == 0 ? 0 : 1]
                                           : road_end && on_another(row_at[c][0], row_at[c][1], r.along, 2.0 * r.half);
            if (edge_point) {
                strip.soft.push_back(softness(r, c == 0 ? -1.0 : 1.0, joined));
                strip.near.push_back(near_another(row_at[c][0], row_at[c][1], r.along, 2.0 * r.half));
                // A soft edge's foot stands out from it, under the ground there; straight down
                // where it would come to lie on a road, or past the ground's end.
                Vec3 foot = row[c];
                if (!joined && soft_level > 0) {
                    const double bank = c == 0 ? -k_bank : k_bank;
                    const double x = row_at[c][0] + r.sx * bank, z = row_at[c][1] + r.sz * bank;
                    const std::optional<double> h = terrain.height_at(x, z);
                    if (h && !on_another(x, z, r.along, 2.0 * r.half)) {
                        foot = {static_cast<float>(x - ox), static_cast<float>(*h - k_bank_under), static_cast<float>(z - oz)};
                    }
                }
                strip.feet.push_back(foot);
            }
            strip.under.push_back(joined ? 1 : 0);
        }
        strip.half.push_back(static_cast<float>(r.half));
        strip.side.push_back({static_cast<float>(r.sx), 0.0f, static_cast<float>(r.sz)});
        return true;
    };
    std::optional<Row> last;
    std::array<bool, 2> last_joined{}; // its two sides (as the first and last points of its row)
    std::array<bool, 2> last_met{};    // and whether they are on another road further in (`further`)
    for (u32 i = from; i <= to; ++i) {
        const std::optional<Row> here = row_of(i);
        if (!here) {
            close();
            last.reset();
            continue;
        }
        // Where a side comes onto another road, or off it, between two samples: a row either side of
        // that place, so it dips at the other road's edge. From one sample to the next (metres) the
        // side's own verge lay across the other road's surface, a pale strip with dark flecks in it.
        std::array<bool, 2> joined{};
        if (!about.empty()) joined = {edge_joined(*here, -1.0), edge_joined(*here, 1.0)};
        std::array<bool, 2> met{};
        if (!about.empty() && own_fray > 0.0) met = {further(*here, -1.0), further(*here, 1.0)};
        if (last && (joined != last_joined || met != last_met)) {
            std::array<double, 8> cuts{};
            usize count = 0;
            for (const usize e : {usize{0}, usize{1}}) {
                const double side = e == 0 ? -1.0 : 1.0;
                const double fine = 0.01 / std::max(here->along - last->along, 0.01); // to a centimetre
                // (Where its fray's inner side comes onto the other road, or off it: a row either side too.)
                const auto cut_where = [&](bool was, const auto& is) {
                    double lo = 0.0, hi = 1.0;
                    while (hi - lo > fine) {
                        const double mid = 0.5 * (lo + hi);
                        (is(between(*last, *here, mid), side) == was ? lo : hi) = mid;
                    }
                    cuts[count++] = lo;
                    cuts[count++] = hi;
                };
                if (met[e] != last_met[e]) cut_where(last_met[e], further);
                if (joined[e] != last_joined[e]) cut_where(last_joined[e], edge_joined);
            }
            // (In order, eight at most. std::sort's code for longer lists is an error to GCC here.)
            for (usize k = 1; k < count; ++k) {
                for (usize j = k; j > 0 && cuts[j] < cuts[j - 1]; --j) std::swap(cuts[j], cuts[j - 1]);
            }
            // (They count as the sample outside the run, if one of the two is.)
            const u32 as = i > run.last + 1 ? i : i - 1;
            for (usize k = 0; k < count; ++k) {
                if (cuts[k] <= 0.0 || cuts[k] >= 1.0 || (k > 0 && cuts[k] - cuts[k - 1] < 1e-6)) continue;
                const Row cut = between(*last, *here, cuts[k]);
                if (!add_row(cut, as, false, {edge_joined(cut, -1.0), edge_joined(cut, 1.0)})) close();
            }
        }
        if (!add_row(*here, i, i == 0 || usize{i} + 1 == sp.size(), joined)) {
            close(); // (no ground under it: the road breaks there)
            last.reset();
            continue;
        }
        last = here;
        last_joined = joined;
        last_met = met;
    }
    close();
    return out;
}

std::vector<RoadStrip> RoadMeshes::strips(const world::Terrain& terrain, world::CellCoord cell) const {
    std::vector<RoadStrip> out;
    const auto t = m_tiles.find(cell);
    if (t == m_tiles.end()) return out;
    for (const Run& run : t->second.runs) {
        for (RoadStrip& one : strips_of(terrain, cell, run)) out.push_back(std::move(one));
    }
    return out;
}

void RoadMeshes::take_made() {
    for (Slot& slot : m_slots) {
        if (slot.job == nullptr || !slot.done.done()) continue;
        const std::shared_ptr<Job> job = std::move(slot.job);
        slot.job = nullptr;
        for (Job::Item& item : job->items) {
            const auto t = m_tiles.find(item.cell);
            if (t == m_tiles.end() || t->second.started != item.mark) continue; // (gone since)
            Tile& tile = t->second;
            for (const Drawn& d : tile.pending) {
                if (m_renderer != nullptr && d.mesh != render::k_no_mesh) m_renderer->remove_mesh(d.mesh);
            }
            tile.pending.clear();
            for (usize k = 0; k < item.roads.size(); ++k) {
                Drawn d;
                d.road = item.roads[k];
                d.look = item.roads[k] < m_roads.size() ? m_roads[item.roads[k]].look : RoadLook{};
                d.triangles = item.triangles[k];
                if (item.prepared[k] == nullptr || d.triangles == 0) continue;
                if (m_renderer != nullptr) {
                    d.mesh = m_renderer->add_mesh(std::move(item.prepared[k]));
                    if (d.mesh == render::k_no_mesh) continue;
                }
                tile.pending.push_back(std::move(d));
            }
            tile.has_pending = true;
            tile.started = 0;
            m_pending.insert(item.cell);
            ++m_built;
        }
    }
}

void RoadMeshes::swap_ready() {
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        Tile& tile = m_tiles.at(*it);
        bool ready = true;
        for (const Drawn& d : tile.pending) {
            if (m_renderer != nullptr && !m_renderer->mesh_ready(d.mesh)) ready = false;
        }
        if (!ready) {
            ++it;
            continue;
        }
        for (const Drawn& d : tile.drawn) {
            if (m_renderer != nullptr && d.mesh != render::k_no_mesh) m_renderer->remove_mesh(d.mesh);
        }
        tile.drawn = std::move(tile.pending);
        tile.pending.clear();
        tile.has_pending = false;
        m_changed.push_back(*it);
        it = m_pending.erase(it);
    }
}

void RoadMeshes::start(const world::Terrain& terrain, const DVec3& camera) {
    if (m_marked.empty()) return;
    Slot* free = nullptr;
    for (Slot& slot : m_slots) {
        if (slot.job == nullptr) free = &slot;
    }
    if (free == nullptr) return;
    // The nearest marked tiles that can be made now: those with no ground are let go (their
    // ground arriving marks them again; what they drew goes), those not wanted wait.
    std::vector<std::pair<double, world::CellCoord>> near;
    for (auto it = m_marked.begin(); it != m_marked.end();) {
        const world::CellCoord c = *it;
        Tile& tile = m_tiles.at(c);
        if (terrain.find(c) == nullptr) {
            if (!tile.drawn.empty() || tile.has_pending) m_changed.push_back(c);
            drop(tile);
            m_pending.erase(c);
            tile.marked = 0;
            it = m_marked.erase(it);
            continue;
        }
        ++it;
        if (wanted && !wanted(c)) continue;
        const double dx = (c.x + 0.5) * world::k_cell_size - camera.x, dz = (c.z + 0.5) * world::k_cell_size - camera.z;
        near.emplace_back(dx * dx + dz * dz, c);
    }
    if (near.empty()) return;
    const usize most = std::min<usize>({near.size(), starts_per_frame, k_batch});
    std::partial_sort(near.begin(), near.begin() + static_cast<std::ptrdiff_t>(most), near.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
    auto job = std::make_shared<Job>();
    const auto began = std::chrono::steady_clock::now();
    for (usize k = 0; k < most; ++k) {
        if (k > 0 && std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - began).count() >
                         start_ms_per_frame) {
            break;
        }
        const world::CellCoord c = near[k].second;
        Tile& tile = m_tiles.at(c);
        Job::Item item;
        item.cell = c;
        item.mark = tile.marked;
        for (const Run& run : tile.runs) {
            // Runs of one road go into one mesh.
            const auto at = std::find(item.roads.begin(), item.roads.end(), run.road);
            const usize slot = static_cast<usize>(at - item.roads.begin());
            if (at == item.roads.end()) {
                item.roads.push_back(run.road);
                item.strips.emplace_back();
                item.tiling.push_back(m_roads[run.road].tiling);
            }
            for (RoadStrip& one : strips_of(terrain, c, run)) item.strips[slot].push_back(std::move(one));
        }
        tile.started = tile.marked;
        tile.marked = 0;
        m_marked.erase(c);
        job->items.push_back(std::move(item));
    }
    free->job = job;
    m_jobs.submit(free->done, [job] {
        for (Job::Item& item : job->items) {
            item.prepared.resize(item.roads.size());
            item.triangles.assign(item.roads.size(), 0);
            std::vector<u8> locked;
            for (usize k = 0; k < item.roads.size(); ++k) {
                const geometry::TriangleMesh mesh = road_mesh(item.strips[k], item.tiling[k], k_skirt, &locked);
                if (mesh.indices.empty()) continue;
                item.triangles[k] = static_cast<u32>(mesh.indices.size() / 3);
                geometry::ClusterMesh clusters = geometry::build_clusters(mesh, locked, geometry::Growing{false, {}});
                clusters.grow = road_words(item.strips[k], clusters.vertices);
                item.prepared[k] = render::Renderer::prepare_mesh(std::move(clusters));
            }
            item.strips.clear();
        }
    });
}

void RoadMeshes::update(const world::Terrain& terrain, const world::GroundRecipe& recipe,
                        const world::TerrainChanges& changed, const DVec3& camera) {
    // (Cheap each frame: the steps compared with the roads held, no allocation.)
    usize k = 0;
    bool same = true;
    for (const world::RecipeStep& s : recipe.steps) {
        if (!is_road(s)) continue;
        if (k >= m_roads.size()) {
            same = false;
            break;
        }
        const Road& r = m_roads[k++];
        if (r.points != s.path || r.tiling != s.road_tiling || r.soft != s.road_soft_edge || !(r.look == look_of(s))) {
            same = false;
            break;
        }
    }
    if (!same || k != m_roads.size()) follow(recipe);
    if (!m_tiles.empty()) {
        if (changed.all) {
            for (const auto& [c, tile] : m_tiles) mark(c);
        } else {
            // A tile's rows read the ground within its box (up to half the road's width past
            // the tile): a change marks the tiles whose box reaches the changed tile.
            for (const world::CellCoord c : changed.tiles) {
                const double x0 = c.x * world::k_cell_size, z0 = c.z * world::k_cell_size;
                const double x1 = x0 + world::k_cell_size, z1 = z0 + world::k_cell_size;
                for (i32 dz = -1; dz <= 1; ++dz) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        const world::CellCoord n{c.x + dx, c.z + dz};
                        const auto t = m_tiles.find(n);
                        if (t == m_tiles.end()) continue;
                        const Tile& tile = t->second;
                        // (A ground sample of slack: a row's points read the squares round them; and
                        // the row before and after the tile's own, about a metre on, is read for
                        // their raise.)
                        const double slack = terrain.spacing() + 2.0;
                        if (tile.x0 - slack <= x1 && tile.x1 + slack >= x0 && tile.z0 - slack <= z1 && tile.z1 + slack >= z0) {
                            mark(n);
                        }
                    }
                }
            }
        }
    }
    take_made();
    swap_ready();
    start(terrain, camera);
}

bool RoadMeshes::busy() const {
    for (const Slot& slot : m_slots) {
        if (slot.job != nullptr) return true;
    }
    return false;
}

void RoadMeshes::finish(const world::Terrain& terrain, const world::GroundRecipe& recipe) {
    update(terrain, recipe, {});
    for (;;) {
        for (Slot& slot : m_slots) m_jobs.wait(slot.done);
        take_made();
        swap_ready();
        for (usize k = 0; k < k_jobs; ++k) start(terrain, {});
        if (busy()) continue;
        // Done when nothing more can start (tiles not wanted wait; uploads still loading are
        // the renderer's, over frames).
        return;
    }
}

void RoadMeshes::pieces(world::CellCoord cell, std::vector<Piece>& out) const {
    const auto t = m_tiles.find(cell);
    if (t == m_tiles.end()) return;
    for (const Drawn& d : t->second.drawn) {
        if (m_renderer != nullptr && d.mesh == render::k_no_mesh) continue;
        out.push_back({d.mesh, &d.look});
    }
}

bool RoadMeshes::covers(double x, double z) const {
    if (m_tiles.empty()) return false;
    // (A piece belongs to the tile its middle is over: one beside this tile may reach over its edge.)
    const world::CellCoord here = world::cell_of({x, 0.0, z});
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            const auto t = m_tiles.find(world::CellCoord{here.x + dx, here.z + dz});
            if (t == m_tiles.end()) continue;
            const Tile& tile = t->second;
            if (x < tile.x0 || x > tile.x1 || z < tile.z0 || z > tile.z1) continue;
            for (const Run& run : tile.runs) {
                if (run.road >= m_roads.size()) continue;
                const std::vector<world::RecipePathSample>& line = m_roads[run.road].spline;
                for (usize i = run.first; i <= run.last && i + 1 < line.size(); ++i) {
                    const world::RecipePathSample& a = line[i];
                    const world::RecipePathSample& b = line[i + 1];
                    const double ux = b.x - a.x, uz = b.z - a.z;
                    const double length2 = ux * ux + uz * uz;
                    const double k = length2 > 0.0 ? std::clamp(((x - a.x) * ux + (z - a.z) * uz) / length2, 0.0, 1.0) : 0.0;
                    const double half = 0.5 * (double{a.width} + (double{b.width} - double{a.width}) * k);
                    const double ox = a.x + ux * k - x, oz = a.z + uz * k - z;
                    if (ox * ox + oz * oz <= half * half) return true;
                }
            }
        }
    }
    return false;
}

std::vector<world::CellCoord> RoadMeshes::take_changed() {
    std::vector<world::CellCoord> out = std::move(m_changed);
    m_changed.clear();
    return out;
}

RoadMeshStats RoadMeshes::stats() const {
    RoadMeshStats s;
    s.built = m_built;
    for (const auto& [c, tile] : m_tiles) {
        ++s.tiles;
        if (tile.marked != 0 || tile.started != 0 || tile.has_pending) ++s.waiting;
        for (const Drawn& d : tile.drawn) {
            ++s.meshes;
            s.triangles += d.triangles;
        }
    }
    return s;
}

} // namespace giant::editor
