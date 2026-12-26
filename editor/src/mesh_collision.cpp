#include "mesh_collision.h"

#include "giant/geometry/breakable.h"
#include "giant/geometry/fracture.h"
#include "giant/render/renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace giant::editor {

namespace {

using geometry::ClusterMesh;
using Parts = std::vector<std::shared_ptr<const ClusterMesh>>;

// The clusters of the level of detail no coarser than `error`, as the renderer picks them for a view.
template <typename Fn>
void each_cluster(const ClusterMesh& mesh, float error, Fn&& fn) {
    for (const geometry::Cluster& c : mesh.clusters) {
        if (c.group >= mesh.groups.size() || !(mesh.groups[c.group].simplified.error > error)) continue;
        if (c.refined >= 0 && mesh.groups[static_cast<usize>(c.refined)].simplified.error > error) continue;
        fn(c);
    }
}

u64 triangles_at(const Parts& parts, float error) {
    u64 n = 0;
    for (const auto& p : parts) each_cluster(*p, error, [&](const geometry::Cluster& c) { n += c.triangle_count; });
    return n;
}

float radius_of(const Parts& parts) {
    float r = 0.0f;
    for (const auto& p : parts) r = std::max(r, length(p->bounds.center) + p->bounds.radius);
    return r;
}

// The least error at which there are at most `most` triangles, up to `coarsest`.
float error_for(const Parts& parts, u64 most, float coarsest) {
    if (triangles_at(parts, 0.0f) <= most) return 0.0f;
    float error = 0.0f;
    for (float e = coarsest / 256.0f; e <= coarsest * 1.001f; e *= 2.0f) {
        error = e;
        if (triangles_at(parts, e) <= most) break;
    }
    return error;
}

bool bounds_of(const std::vector<Vec3>& points, Vec3& lo, Vec3& hi) {
    if (points.empty()) return false;
    lo = hi = points.front();
    for (const Vec3& p : points) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    return true;
}

} // namespace

bool soft_part(std::string_view name, const world::Material* look, bool cut_out) {
    if (look != nullptr && (look->hair_cards || look->canopy > 0.0f || look->translucency > 0.0f)) return true;
    // Leaves modelled one by one are not cut out; the rest is told from a lawn's ground or a hedge's trunk by
    // being so, or drawn from both sides (as a fence or a grating is, which stops one).
    const bool thin = cut_out || (look != nullptr && (look->alpha_cutoff > 0.0f || look->two_sided));
    static constexpr std::string_view k_always[] = {"leaf", "leaves", "foliage", "needles", "frond", "fronds", "petal", "petals"};
    static constexpr std::string_view k_thin[] = {"needle", "grass", "grasses", "flower", "flowers", "ivy", "fern", "ferns", "bush", "bushes",
                                                  "shrub", "shrubs", "twig", "twigs", "hedge", "plant", "plants", "weed", "weeds", "hair",
                                                  "lash", "lashes", "eyelash", "eyelashes", "eyebrow", "fur", "vine", "vines", "moss"};
    // Word by word ("OakLeaves02", "MI_Fern_a"): a chair has no hair.
    std::string word;
    const auto soft = [&] {
        const auto among = [&](const auto& words) { return std::find(std::begin(words), std::end(words), word) != std::end(words); };
        const bool is = among(k_always) || (thin && among(k_thin));
        word.clear();
        return is;
    };
    bool lower = false; // the letter before
    for (const char c : name) {
        const bool up = c >= 'A' && c <= 'Z', low = c >= 'a' && c <= 'z';
        if ((!up && !low) || (up && lower)) {
            if (soft()) return true;
        }
        if (up || low) word += up ? static_cast<char>(c - 'A' + 'a') : c;
        lower = low;
    }
    return soft();
}

void collision_triangles(const ClusterMesh& mesh, float error, sim::TriangleShape& out) {
    std::vector<u32> kept(mesh.vertices.size(), ~0u);
    each_cluster(mesh, error, [&](const geometry::Cluster& c) {
        for (u32 k = 0; k < c.triangle_count * 3; ++k) {
            const u32 v = mesh.indices[c.first_index + k];
            if (kept[v] == ~0u) {
                kept[v] = static_cast<u32>(out.points.size());
                out.points.push_back(mesh.vertices[v].position);
            }
            out.corners.push_back(kept[v]);
        }
    });
}

SolidParts solid_parts(const std::string& path, const MeshLibrary::Mesh& m, const render::Renderer& renderer) {
    SolidParts now;
    now.skinned = m.skinned != nullptr;
    const auto add = [&](render::MeshId id, bool soft, bool both) {
        std::shared_ptr<const ClusterMesh> data = renderer.shared_mesh(id);
        if (data == nullptr) return;
        if (!soft) {
            now.solid.push_back(data);
            now.both_sides = now.both_sides || both;
        }
        now.all_both_sides = now.all_both_sides || both;
        now.all.push_back(std::move(data));
    };
    // (An assembly's own name for what it is: "trees/oak.assembly|leaves"; a tree made from rules: ".../leaves".)
    const usize bar = path.find_last_of("|/");
    const std::string_view last = bar == std::string::npos ? std::string_view{} : std::string_view(path).substr(bar + 1);
    const bool leaves = last == "leaves" || (path.find('|') != std::string::npos && soft_part(last, nullptr, true));
    if (m.parts.empty()) {
        const world::Material* look = m.material ? &*m.material : m.whole_material ? &*m.whole_material : nullptr;
        add(m.id, leaves || soft_part(look != nullptr ? last : std::string_view{}, look, false), look != nullptr && look->two_sided);
    } else {
        for (const MeshLibrary::Part& p : m.parts) {
            const world::Material* look = p.material ? &*p.material : nullptr;
            // (A clear shell that is not drawn, a cornea's, stops nothing either.)
            add(p.id, leaves || p.hidden || soft_part(p.name, look, p.cut_out), look != nullptr && look->two_sided);
        }
    }
    return now;
}

void MeshSolids::Solid::triangles(const Vec3& from, const Vec3& to, float error, std::vector<Vec3>& out) const {
    for (const auto& p : parts) {
        each_cluster(*p, error, [&](const geometry::Cluster& c) {
            const Vec3 m = c.bounds.center;
            const float r = c.bounds.radius;
            if (m.x + r < from.x || m.x - r > to.x || m.y + r < from.y || m.y - r > to.y || m.z + r < from.z || m.z - r > to.z) return;
            for (u32 k = 0; k < c.triangle_count * 3; ++k) out.push_back(p->vertices[p->indices[c.first_index + k]].position);
        });
    }
}

MeshSolids::Found MeshSolids::find(const std::string& mesh, world::Collision collision) {
    Entry& e = m_entries[mesh];
    if (e.seen != m_library.version()) {
        e.seen = m_library.version();
        const MeshLibrary::Mesh* m = m_library.find_normalized(mesh);
        e.there = m != nullptr;
        SolidParts now = m != nullptr ? solid_parts(mesh, *m, m_renderer) : SolidParts{};
        // (As it was: the same solid, so nothing built of it is built again.)
        if (!(now == e.parts)) {
            const auto make = [](const Parts& parts, bool both) -> std::shared_ptr<const Solid> {
                if (parts.empty()) return nullptr;
                auto out = std::make_shared<Solid>();
                out->parts = parts;
                out->sheet = both;
                bool first = true;
                for (const auto& p : parts) {
                    for (const geometry::Cluster& c : p->clusters) {
                        const Vec3 r{c.bounds.radius, c.bounds.radius, c.bounds.radius}, l = c.bounds.center - r, h = c.bounds.center + r;
                        out->lo = first ? l : Vec3{std::min(out->lo.x, l.x), std::min(out->lo.y, l.y), std::min(out->lo.z, l.z)};
                        out->hi = first ? h : Vec3{std::max(out->hi.x, h.x), std::max(out->hi.y, h.y), std::max(out->hi.z, h.z)};
                        first = false;
                    }
                }
                if (first) return nullptr;
                return out;
            };
            const bool same = now.solid == now.all && now.both_sides == now.all_both_sides;
            e.solid = make(now.solid, now.both_sides);
            e.all = same ? e.solid : make(now.all, now.all_both_sides);
            e.parts = std::move(now);
            e.boxed = false;
        }
    }
    const bool own = collision != world::Collision::automatic;
    if (!e.there || (e.parts.skinned && !own)) return {};
    Found out;
    out.known = true;
    out.solid = own && (collision == world::Collision::exact || e.solid == nullptr) ? e.all : e.solid;
    if (out.solid == nullptr) return out;
    out.lo = out.solid->lo;
    out.hi = out.solid->hi;
    if (collision != world::Collision::box && collision != world::Collision::hull) return out;
    if (!e.boxed) {
        e.boxed = true;
        e.lo = out.lo;
        e.hi = out.hi;
        // (From its level of about as many triangles as its hulls are made from.)
        sim::TriangleShape t;
        const float error = error_for(out.solid->parts, MeshCollision::k_hull_triangles, 0.05f * radius_of(out.solid->parts));
        for (const auto& p : out.solid->parts) collision_triangles(*p, error, t);
        bounds_of(t.points, e.lo, e.hi);
    }
    out.lo = e.lo;
    out.hi = e.hi;
    return out;
}

void MeshSolids::tidy() {
    std::erase_if(m_entries, [](const auto& e) {
        const Entry& of = e.second;
        const long own = of.solid == of.all ? 2 : 1; // (an entry's own hold on it)
        return (of.solid == nullptr || of.solid.use_count() <= own) && (of.all == nullptr || of.all.use_count() <= own);
    });
}

MeshCollision::MeshCollision(const MeshLibrary& library, const render::Renderer& renderer, const sim::PhysicsWorld& physics)
    : m_library(library), m_renderer(renderer), m_physics(physics), m_seen(library.version()) {}

MeshCollision::~MeshCollision() {
    for (const auto& [mesh, made] : m_making) made->unwanted.store(true, std::memory_order_relaxed);
    m_jobs.wait(m_jobs_done);
}

bool MeshCollision::look(const std::string& mesh, Entry& e) const {
    const MeshLibrary::Mesh* m = m_library.find_normalized(mesh);
    Entry now;
    if (m != nullptr) {
        now.there = true;
        now.parts = solid_parts(mesh, *m, m_renderer);
        now.reach = radius_of(now.parts.all);
    }
    now.coming = false;
    if (m == nullptr) {
        for (const auto& [path, how] : m_library.loading()) now.coming = now.coming || (path == mesh && !how.done);
    }
    if (now.there == e.there && now.coming == e.coming && now.parts == e.parts) {
        return false;
    }
    for (const std::shared_ptr<Made>& made : e.made) {
        if (made != nullptr) made->unwanted.store(true, std::memory_order_relaxed);
    }
    e = std::move(now);
    return true;
}

void MeshCollision::make(Made& made, const sim::PhysicsWorld& physics) {
    const float radius = radius_of(made.of);
    sim::BodyDesc d;
    if (made.way == exact || made.way == exact_all) {
        // (Too much for one shape, never met yet: tried coarser.)
        for (float most = k_most_off; most < 0.2f && !made.shape.valid(); most *= 8.0f) {
            if (made.unwanted.load(std::memory_order_relaxed)) return;
            sim::TriangleShape t;
            const float error = error_for(made.of, k_exact_triangles, most * radius);
            for (const auto& p : made.of) collision_triangles(*p, error, t);
            made.triangles = static_cast<u32>(t.corners.size() / 3);
            if (made.triangles == 0) return;
            if (made.both_sides) t.both_sides = true;
            d.parts.clear();
            d.parts.push_back({std::move(t), {}, {}, {}});
            made.shape = physics.prepare(d);
        }
        return;
    }
    d.motion = sim::Motion::dynamic;
    sim::TriangleShape t;
    const float error = error_for(made.of, k_hull_triangles, 0.05f * radius);
    for (const auto& p : made.of) collision_triangles(*p, error, t);
    if (t.corners.empty()) return;
    if (made.way == box) {
        Vec3 lo, hi;
        if (!bounds_of(t.points, lo, hi)) return;
        d.parts.push_back({sim::BoxShape{(hi - lo) * 0.5f}, (lo + hi) * 0.5f, {}, {}});
    } else {
        std::vector<std::vector<Vec3>> hulls;
        if (made.way == Way::hulls) {
            geometry::TriangleMesh mesh;
            mesh.vertices.resize(t.points.size());
            for (usize k = 0; k < t.points.size(); ++k) mesh.vertices[k].position = t.points[k];
            mesh.indices = std::move(t.corners);
            hulls = geometry::convex_parts(mesh, k_hulls);
        }
        std::erase_if(hulls, [](const std::vector<Vec3>& h) { return h.size() < 4; });
        if (hulls.empty()) hulls.push_back(geometry::hull_points(t.points));
        for (std::vector<Vec3>& h : hulls) d.parts.push_back({sim::ConvexShape{std::move(h), -1.0f}, {}, {}, {}});
    }
    made.shape = physics.prepare(d);
}

sim::MeshShapes::Found MeshCollision::find(const std::string& mesh, world::Collision collision, bool moves) {
    const auto [it, first] = m_entries.try_emplace(mesh);
    Entry& e = it->second;
    if (first) {
        look(mesh, e);
        count(e);
    }
    if (e.coming) return {Found::Is::waiting, {}, 50.0f}; // (how large it is, nobody knows yet)
    const bool own = collision != world::Collision::automatic;
    if (!e.there || (e.parts.skinned && !own)) return {};
    const Way way = collision == world::Collision::box      ? box
                    : collision == world::Collision::hull   ? hull
                    : collision == world::Collision::hulls || moves ? hulls
                    : own                                   ? exact_all
                                                            : exact;
    if (!own && e.parts.solid.empty()) return {}; // (nothing of it stops anyone)
    std::shared_ptr<Made>& made = e.made[way];
    if (made == nullptr) {
        made = std::make_shared<Made>();
        made->way = way;
        // (A file with nothing but leaves, asked for all the same: its leaves.)
        made->of = own && (way == exact_all || e.parts.solid.empty()) ? e.parts.all : e.parts.solid;
        made->both_sides = made->of == e.parts.all ? e.parts.all_both_sides : e.parts.both_sides;
        if (made->of.empty()) {
            made->done.store(true, std::memory_order_release);
        } else {
            m_making.push_back({mesh, made});
            m_jobs.submit(m_jobs_done, [made, &physics = m_physics] {
                if (!made->unwanted.load(std::memory_order_relaxed)) {
                    const auto start = std::chrono::steady_clock::now();
                    make(*made, physics);
                    made->seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
                }
                made->of.clear();
                made->done.store(true, std::memory_order_release);
            });
        }
    }
    if (!made->done.load(std::memory_order_acquire)) return {Found::Is::waiting, {}, e.reach};
    if (!made->shape.valid()) return {};
    return {Found::Is::ready, made->shape, 0.0f};
}

void MeshCollision::take_changed(std::vector<std::string>& out, bool wait) {
    if (wait) m_jobs.wait(m_jobs_done);
    if (m_seen != m_library.version() || m_coming != 0 || m_missing != 0) {
        const bool all = m_seen != m_library.version();
        // (One nobody was reading may be read by now: only that is looked for, among the few being read.)
        const bool reading = !all && m_missing != 0 && !m_library.loading().empty();
        m_seen = m_library.version();
        if (all || reading || m_coming != 0) {
            m_coming = m_missing = 0;
            for (auto& [mesh, e] : m_entries) {
                if ((all || e.coming || (reading && !e.there)) && look(mesh, e)) out.push_back(mesh);
                count(e);
            }
        }
    }
    std::erase_if(m_making, [&](const auto& m) {
        if (!m.second->done.load(std::memory_order_acquire)) return false;
        m_seconds += m.second->seconds;
        m_longest = std::max(m_longest, m.second->seconds);
        if (!m.second->unwanted.load(std::memory_order_relaxed)) out.push_back(m.first);
        return true;
    });
}

MeshCollision::Stats MeshCollision::stats() const {
    Stats s;
    s.meshes = static_cast<u32>(m_entries.size());
    s.waiting = static_cast<u32>(m_making.size());
    s.seconds = m_seconds;
    s.longest = m_longest;
    for (const auto& [mesh, e] : m_entries) {
        for (const std::shared_ptr<Made>& made : e.made) {
            if (made == nullptr || !made->done.load(std::memory_order_acquire)) continue;
            if (made->shape.valid()) {
                ++s.shapes;
                s.triangles += made->triangles;
            } else {
                ++s.failed;
            }
        }
    }
    return s;
}

} // namespace giant::editor
