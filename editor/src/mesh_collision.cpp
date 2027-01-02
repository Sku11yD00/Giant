#include "mesh_collision.h"

#include "giant/geometry/breakable.h"
#include "giant/geometry/fracture.h"
#include "giant/render/renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <tuple>
#include <unordered_set>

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

// Takes the pieces of `t` that are sheets (a table's top of one side, a cart's side) out: a hull each, at
// most `most` of them, those past it with the nearest. The rest, closed but for a gap or a missing
// underside, goes to `closed`.
std::vector<std::vector<Vec3>> take_open(const sim::TriangleShape& t, geometry::TriangleMesh& closed, usize most) {
    // Points at one place are one (a lathe's seam closes to a rounding).
    Vec3 all_lo, all_hi;
    if (!bounds_of(t.points, all_lo, all_hi)) return {};
    const float same = std::max(length(all_hi - all_lo) * 1e-5f, 1e-12f);
    std::vector<u32> one(t.points.size());
    std::unordered_map<u64, u32> grid; // the first in each cell, twice as wide as what is one
    grid.reserve(t.points.size());
    const auto cell = [&](float v, float lo) { return static_cast<i64>(std::floor((v - lo) / (2.0f * same))) + 1; };
    const auto key = [](i64 x, i64 y, i64 z) { return static_cast<u64>(x) << 42 | static_cast<u64>(y) << 21 | static_cast<u64>(z); };
    for (u32 k = 0; k < static_cast<u32>(t.points.size()); ++k) {
        const Vec3& p = t.points[k];
        const i64 x = cell(p.x, all_lo.x), y = cell(p.y, all_lo.y), z = cell(p.z, all_lo.z);
        one[k] = k;
        for (int n = 0; n < 27 && one[k] == k; ++n) {
            const auto it = grid.find(key(x + n % 3 - 1, y + n / 3 % 3 - 1, z + n / 9 - 1));
            if (it != grid.end() && length(t.points[it->second] - p) <= same) one[k] = it->second;
        }
        if (one[k] == k) grid.try_emplace(key(x, y, z), k);
    }
    std::vector<u32> piece(t.points.size());
    for (u32 k = 0; k < static_cast<u32>(piece.size()); ++k) piece[k] = k;
    const auto root = [&](u32 k) {
        while (piece[k] != k) k = piece[k] = piece[piece[k]];
        return k;
    };
    for (usize c = 0; c + 2 < t.corners.size(); c += 3) {
        for (const usize k : {c + 1, c + 2}) {
            const u32 a = root(one[t.corners[c]]), b = root(one[t.corners[k]]);
            if (a != b) piece[std::max(a, b)] = std::min(a, b);
        }
    }
    // A sheet: its faces' areas, by the way they look, leave much over (a closed one's come to nothing), or
    // it holds nothing (one of two sides, back to back).
    struct Piece {
        Vec3 left{};
        float area = 0.0f;
        double holds = 0.0;
        Vec3 from{}, lo{}, hi{};
        bool sheet = false;
        std::vector<Vec3> corners;
    };
    std::unordered_map<u32, Piece> pieces;
    for (usize c = 0; c + 2 < t.corners.size(); c += 3) {
        const Vec3 &p = t.points[t.corners[c]], &q = t.points[t.corners[c + 1]], &r = t.points[t.corners[c + 2]];
        const auto [it, first] = pieces.try_emplace(root(one[t.corners[c]]));
        Piece& of = it->second;
        if (first) of.from = of.lo = of.hi = p;
        const Vec3 twice = cross(q - p, r - p);
        of.left += twice;
        of.area += length(twice);
        of.holds += static_cast<double>(dot(p - of.from, twice)) / 6.0;
        for (const Vec3* v : {&p, &q, &r}) {
            of.lo = {std::min(of.lo.x, v->x), std::min(of.lo.y, v->y), std::min(of.lo.z, v->z)};
            of.hi = {std::max(of.hi.x, v->x), std::max(of.hi.y, v->y), std::max(of.hi.z, v->z)};
        }
    }
    for (auto& [k, of] : pieces) {
        const double across = static_cast<double>(length(of.hi - of.lo));
        of.sheet = length(of.left) > 0.3f * of.area || std::fabs(of.holds) < 1e-6 * across * across * across;
    }
    closed.vertices.resize(t.points.size());
    for (usize k = 0; k < t.points.size(); ++k) closed.vertices[k].position = t.points[k];
    for (usize c = 0; c + 2 < t.corners.size(); c += 3) {
        Piece& of = pieces.at(root(one[t.corners[c]]));
        for (usize k = 0; k < 3; ++k) {
            if (of.sheet) of.corners.push_back(t.points[t.corners[c + k]]);
            else closed.indices.push_back(t.corners[c + k]);
        }
    }
    std::vector<const Piece*> sheets;
    for (const auto& [k, of] : pieces) {
        if (of.sheet) sheets.push_back(&of);
    }
    // (The largest first; of equals by place, whatever order the map has them in.)
    std::sort(sheets.begin(), sheets.end(), [](const Piece* a, const Piece* b) {
        const float x = length(a->hi - a->lo), y = length(b->hi - b->lo);
        return x != y ? x > y : std::tie(a->lo.x, a->lo.y, a->lo.z, a->hi.x, a->hi.y, a->hi.z) < std::tie(b->lo.x, b->lo.y, b->lo.z, b->hi.x, b->hi.y, b->hi.z);
    });
    std::vector<std::vector<Vec3>> out;
    std::vector<Vec3> middles;
    for (const Piece* p : sheets) {
        const Vec3 middle = (p->lo + p->hi) * 0.5f;
        if (out.size() < most) {
            out.push_back(p->corners);
            middles.push_back(middle);
            continue;
        }
        usize best = 0;
        for (usize k = 1; k < out.size(); ++k) {
            if (length(middles[k] - middle) < length(middles[best] - middle)) best = k;
        }
        out[best].insert(out[best].end(), p->corners.begin(), p->corners.end());
    }
    for (std::vector<Vec3>& p : out) {
        const std::vector<Vec3> hull = geometry::hull_points(p);
        if (hull.size() >= 4) {
            p = hull;
            continue;
        }
        // (Flat: its box, which the body makes a thin one of.)
        Vec3 lo, hi;
        bounds_of(p, lo, hi);
        p.clear();
        for (int k = 0; k < 8; ++k) p.push_back({(k & 1) != 0 ? hi.x : lo.x, (k & 2) != 0 ? hi.y : lo.y, (k & 4) != 0 ? hi.z : lo.z});
    }
    return out;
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
        const auto put = [&](Parts& to, usize& one_sided) {
            to.insert(both ? to.end() : to.begin() + static_cast<std::ptrdiff_t>(one_sided), data);
            if (!both) ++one_sided;
        };
        if (!soft) put(now.solid, now.solid_one_sided);
        put(now.all, now.all_one_sided);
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

usize MeshSolids::Solid::triangles(const Vec3& from, const Vec3& to, float error, std::vector<Vec3>& out) const {
    const usize before = out.size();
    usize one = 0;
    for (usize i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        each_cluster(*p, error, [&](const geometry::Cluster& c) {
            const Vec3 m = c.bounds.center;
            const float r = c.bounds.radius;
            if (m.x + r < from.x || m.x - r > to.x || m.y + r < from.y || m.y - r > to.y || m.z + r < from.z || m.z - r > to.z) return;
            for (u32 k = 0; k < c.triangle_count * 3; ++k) out.push_back(p->vertices[p->indices[c.first_index + k]].position);
        });
        if (i < one_sided) one = out.size() - before;
    }
    return one;
}

void MeshSolids::look(const std::string& mesh, Entry& e) const {
    if (const u64 now_seen = m_library.version() + m_library.made_version();
        e.seen != now_seen || e.seen_kept != m_library.rests_and_wakes()) { // (all only grow)
        e.seen = now_seen;
        e.seen_kept = m_library.rests_and_wakes();
        const MeshLibrary::Mesh* found = m_library.find_normalized(mesh);
        const MeshLibrary::Mesh* m = found != nullptr && !found->resting ? found : nullptr; // (resting: as if not imported)
        if (m != nullptr && e.there && e.serial == m->serial) return;
        e.there = m != nullptr;
        e.serial = m != nullptr ? m->serial : 0;
        SolidParts now = m != nullptr ? solid_parts(mesh, *m, m_renderer) : SolidParts{};
        // (As it was: the same solid, so nothing built of it is built again.)
        if (!(now == e.parts)) {
            const auto make = [](const Parts& parts, usize one_sided) -> std::shared_ptr<const Solid> {
                if (parts.empty()) return nullptr;
                auto out = std::make_shared<Solid>();
                out->parts = parts;
                out->one_sided = one_sided;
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
            const bool same = now.solid == now.all && now.solid_one_sided == now.all_one_sided;
            e.solid = make(now.solid, now.solid_one_sided);
            e.all = same ? e.solid : make(now.all, now.all_one_sided);
            e.parts = std::move(now);
            e.boxed = false;
        }
    }
}

MeshSolids::Found MeshSolids::find(const std::string& mesh, world::Collision collision) {
    Entry& e = m_entries[mesh];
    look(mesh, e);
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
    std::erase_if(m_entries, [&](auto& e) {
        Entry& of = e.second;
        if (of.boxed) look(e.first, of);
        if (of.boxed && of.there) return false; // (who takes its box holds nothing of it, and asks again)
        const long own = of.solid == of.all ? 2 : 1; // (an entry's own hold on it)
        return (of.solid == nullptr || of.solid.use_count() <= own) && (of.all == nullptr || of.all.use_count() <= own);
    });
}

MeshCollision::MeshCollision(const MeshLibrary& library, const render::Renderer& renderer, const sim::PhysicsWorld& physics)
    : m_library(library), m_renderer(renderer), m_physics(physics), m_seen(library.version()), m_seen_made(library.made_version()), m_seen_loading(library.loading_serial()) {}

MeshCollision::~MeshCollision() {
    for (const auto& [mesh, made] : m_making) made->unwanted.store(true, std::memory_order_relaxed);
    m_jobs.wait(m_jobs_done);
    m_moving_jobs.wait(m_moving_done);
}

bool MeshCollision::look(const std::string& mesh, Entry& e, bool being_read) const {
    const MeshLibrary::Mesh* found = m_library.find_normalized(mesh);
    // (Put to rest: as if not imported, its shapes and its geometry let go; being woken, coming.)
    const MeshLibrary::Mesh* m = found != nullptr && !found->resting ? found : nullptr;
    if (m != nullptr && e.there && e.serial == m->serial) return false;
    Entry now;
    if (m != nullptr) {
        now.there = true;
        now.serial = m->serial;
        now.parts = solid_parts(mesh, *m, m_renderer);
        now.reach = radius_of(now.parts.all);
    }
    now.coming = m == nullptr && being_read;
    if (now.there == e.there && now.coming == e.coming && now.parts == e.parts) {
        e.serial = now.serial;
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
    // (Asked between its parts and before each long step: who closes the editor, or reads the file again,
    // waits for one of those, never for the whole of a town's model.)
    const auto unwanted = [&made] { return made.unwanted.load(std::memory_order_relaxed); };
    sim::BodyDesc d;
    if (made.way == exact || made.way == exact_all) {
        // (Still too many, a raw scan's noise: coarser; too much for one shape, never met yet: so too.)
        for (float most = k_most_off; most < 0.2f && !made.shape.valid(); most *= 8.0f) {
            if (unwanted()) return;
            sim::TriangleShape t;
            const float error = error_for(made.of, k_exact_triangles, most * radius);
            if (most < 0.01f && triangles_at(made.of, error) > k_exact_triangles) continue;
            for (const auto& p : made.of) {
                if (unwanted()) return;
                collision_triangles(*p, error, t);
            }
            made.triangles = static_cast<u32>(t.corners.size() / 3);
            if (made.triangles == 0) return;
            if (made.both_sides) t.both_sides = true;
            d.parts.clear();
            d.parts.push_back({std::move(t), {}, {}, {}});
            if (unwanted()) return;
            made.shape = physics.prepare(d);
        }
        return;
    }
    d.motion = sim::Motion::dynamic;
    sim::TriangleShape t;
    const float error = error_for(made.of, k_hull_triangles, 0.05f * radius);
    for (const auto& p : made.of) {
        if (unwanted()) return;
        collision_triangles(*p, error, t);
    }
    if (t.corners.empty()) return;
    if (made.way == box) {
        Vec3 lo, hi;
        if (!bounds_of(t.points, lo, hi)) return;
        d.parts.push_back({sim::BoxShape{(hi - lo) * 0.5f}, (lo + hi) * 0.5f, {}, {}});
    } else {
        std::vector<std::vector<Vec3>> hulls;
        if (made.way == Way::hulls) {
            geometry::TriangleMesh mesh;
            std::vector<std::vector<Vec3>> sheets = take_open(t, mesh, k_hulls);
            if (!mesh.indices.empty()) hulls = geometry::convex_parts(mesh, k_hulls, &made.unwanted);
            for (std::vector<Vec3>& s : sheets) hulls.push_back(std::move(s));
        }
        std::erase_if(hulls, [](const std::vector<Vec3>& h) { return h.size() < 4; });
        if (hulls.empty()) hulls.push_back(geometry::hull_points(t.points));
        for (std::vector<Vec3>& h : hulls) d.parts.push_back({sim::ConvexShape{std::move(h), -1.0f}, {}, {}, {}});
    }
    if (unwanted()) return;
    made.shape = physics.prepare(d);
}

sim::MeshShapes::Found MeshCollision::find(const std::string& mesh, world::Collision collision, bool moves) {
    const auto [it, first] = m_entries.try_emplace(mesh);
    Entry& e = it->second;
    if (first || (!e.there && !e.coming)) {
        // (Not there when last looked at: perhaps back from rest since, which moves no version.)
        if (!first) m_missing -= 1u;
        (void)look(mesh, e, m_library.is_loading(mesh));
        count(e);
    }
    if (e.coming) return {Found::Is::waiting, {}, k_guess, true};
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
        made->both_sides = made->of == e.parts.all ? e.parts.all_one_sided < e.parts.all.size() : e.parts.solid_one_sided < e.parts.solid.size();
        if (made->of.empty()) {
            made->done.store(true, std::memory_order_release);
        } else {
            m_making.push_back({mesh, made});
            const bool still = way == exact || way == exact_all;
            (still ? m_jobs : m_moving_jobs).submit(still ? m_jobs_done : m_moving_done, [made, &physics = m_physics] {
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
    if (wait) {
        m_jobs.wait(m_jobs_done);
        m_moving_jobs.wait(m_moving_done);
    }
    const bool all = m_seen != m_library.version();
    const bool made = m_seen_made != m_library.made_version(); // (only made shapes came or went)
    // (One nobody was reading may be read by now, and one being read given up.)
    const bool reading = m_seen_loading != m_library.loading_serial() && (m_coming != 0 || m_missing != 0);
    m_seen_loading = m_library.loading_serial();
    if (all || made || reading) {
        m_seen_made = m_library.made_version();
        m_seen = m_library.version();
        std::unordered_set<std::string> files;
        if (m_coming != 0 || m_missing != 0) {
            for (auto& [path, how] : m_library.loading()) files.insert(path);
        }
        m_coming = m_missing = 0;
        for (auto it = m_entries.begin(); it != m_entries.end();) {
            Entry& e = it->second;
            const bool was = e.there;
            if ((all || !e.there || (made && it->first.starts_with('@'))) && look(it->first, e, files.contains(it->first))) out.push_back(it->first);
            if (was && !e.there && !e.coming) { // (let go by the library: whoever still has it asks again, told so above)
                it = m_entries.erase(it);
                continue;
            }
            count(e);
            ++it;
        }
    }
    // Put to rest (nothing uses them): their shapes and geometry let go. (No version bump tells of it.)
    std::vector<const MeshLibrary::Mesh*> rested;
    const bool known = m_library.rested_since(m_seen_rested, rested);
    for (const MeshLibrary::Mesh* m : rested) {
        const auto it = known ? m_entries.find(m->path) : m_entries.end();
        if (it == m_entries.end()) continue;
        m_coming -= it->second.coming ? 1u : 0u;
        m_missing -= !it->second.there && !it->second.coming ? 1u : 0u;
        if (look(it->first, it->second, false)) out.push_back(it->first);
        count(it->second);
    }
    if (!known) { // (more than are remembered: all looked at)
        m_coming = m_missing = 0;
        for (auto& [mesh, e] : m_entries) {
            if (look(mesh, e, m_library.is_loading(mesh))) out.push_back(mesh);
            count(e);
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
