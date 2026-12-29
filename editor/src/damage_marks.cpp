#include "damage_marks.h"
#include "mesh_library.h"

#include "giant/sim/scene_physics.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace giant::editor {

namespace {

Vec3 narrow(const DVec3& v) { return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)}; }
bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Where an entity's or a kit piece's own frame is now. None: gone, hidden, or split.
using Frame = DamageMarks::Frame;
std::optional<Frame> frame_of(const world::Scene& scene, const sim::ScenePhysics& bodies, const world::Entity& e, u32 piece) {
    world::Transform at = e.transform;
    if (const auto moved = bodies.poses().find(e.id); moved != bodies.poses().end()) at = moved->second;
    if (const std::optional<world::Transform> driven = bodies.driven_at(e.id)) at = *driven; // (a cutscene's)
    if (piece == DamageMarks::k_no_piece) return Frame{at.position, normalize(at.rotation)};
    if (e.shape != world::Shape::kit) return std::nullopt;
    const world::Kit* kit = scene.kit_of(e);
    if (kit == nullptr || piece >= kit->pieces.size()) return std::nullopt;
    if (const auto loose = bodies.piece_poses().find(e.id); loose != bodies.piece_poses().end()) {
        // (In piece order.)
        const auto& list = loose->second;
        const auto p = std::lower_bound(list.begin(), list.end(), piece, [](const sim::PiecePose& a, u32 v) { return a.piece < v; });
        if (p != list.end() && p->piece == piece) {
            if (p->split) return std::nullopt;
            return Frame{p->at.position, normalize(p->at.rotation)};
        }
    }
    const world::Transform& own = kit->pieces[piece].transform;
    const Quat turn = normalize(at.rotation);
    const Vec3 offset = rotate(turn, Vec3{static_cast<float>(own.position.x) * at.scale.x, static_cast<float>(own.position.y) * at.scale.y,
                                          static_cast<float>(own.position.z) * at.scale.z});
    return Frame{at.position + DVec3{static_cast<double>(offset.x), static_cast<double>(offset.y), static_cast<double>(offset.z)},
                 normalize(turn * own.rotation)};
}

Vec3 times(const Vec3& a, const Vec3& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }

// A piece's box in its own frame, in metres (its placement `scale` times its own).
struct Box {
    Vec3 lo{-0.5f, -0.5f, -0.5f};
    Vec3 hi{0.5f, 0.5f, 0.5f};
};
Box box_of(const world::KitPiece& p, const Vec3& scale) {
    Box b;
    if (!p.hull.empty()) {
        b.lo = b.hi = p.hull.front();
        for (const Vec3& q : p.hull) {
            b.lo = {std::min(b.lo.x, q.x), std::min(b.lo.y, q.y), std::min(b.lo.z, q.z)};
            b.hi = {std::max(b.hi.x, q.x), std::max(b.hi.y, q.y), std::max(b.hi.z, q.z)};
        }
    }
    const Vec3 s = times(p.transform.scale, scale);
    const Vec3 u = times(b.lo, s), v = times(b.hi, s); // (a mirrored one: the ends change over)
    return {{std::min(u.x, v.x), std::min(u.y, v.y), std::min(u.z, v.z)}, {std::max(u.x, v.x), std::max(u.y, v.y), std::max(u.z, v.z)}};
}

// Whether a piece came loose as the pieces cut from it.
bool is_split(const sim::ScenePhysics& bodies, world::EntityId entity, u32 piece) {
    const auto loose = bodies.piece_poses().find(entity);
    if (loose == bodies.piece_poses().end()) return false;
    const auto& list = loose->second;
    const auto p = std::lower_bound(list.begin(), list.end(), piece, [](const sim::PiecePose& a, u32 v) { return a.piece < v; });
    return p != list.end() && p->piece == piece && p->split;
}

// Whether a piece has come loose.
bool is_loose(const sim::ScenePhysics& bodies, world::EntityId entity, u32 piece) {
    const auto loose = bodies.piece_poses().find(entity);
    if (loose == bodies.piece_poses().end()) return false;
    const auto& list = loose->second;
    const auto p = std::lower_bound(list.begin(), list.end(), piece, [](const sim::PiecePose& a, u32 v) { return a.piece < v; });
    return p != list.end() && p->piece == piece;
}

// The pieces cut from each piece that split, with their boxes: looked up once for all its marks.
using Families = std::unordered_map<u32, std::vector<std::pair<u32, Box>>>;

// A mark on a piece that split, put on the piece cut from it that has the place (and so on down).
// False: there is none.
bool hand_down(const world::Kit& kit, const sim::ScenePhysics& bodies, const world::Entity& e, DamageMarks::Mark& m, Families& families) {
    const Vec3 scale = e.transform.scale;
    for (u32 deep = 0; deep <= world::k_max_piece_level && is_split(bodies, e.id, m.piece); ++deep) {
        const auto [family, made] = families.try_emplace(m.piece);
        if (made) {
            for (u32 i = m.piece + 1; i < kit.pieces.size(); ++i) {
                if (kit.pieces[i].parent == m.piece) family->second.push_back({i, box_of(kit.pieces[i], scale)});
            }
        }
        const world::Transform& from = kit.pieces[m.piece].transform;
        const Vec3 at = times(narrow(from.position), scale) + rotate(from.rotation, m.at); // in the kit's
        float nearest = std::numeric_limits<float>::max();
        u32 child = DamageMarks::k_no_piece;
        Vec3 there{};
        for (const auto& [i, b] : family->second) {
            const world::KitPiece& p = kit.pieces[i];
            const Vec3 q = rotate(conjugate(p.transform.rotation), at - times(narrow(p.transform.position), scale));
            const Vec3 off{std::max({b.lo.x - q.x, 0.0f, q.x - b.hi.x}), std::max({b.lo.y - q.y, 0.0f, q.y - b.hi.y}),
                           std::max({b.lo.z - q.z, 0.0f, q.z - b.hi.z})};
            const float d = dot(off, off);
            if (d < nearest) {
                nearest = d;
                child = i;
                there = q;
            }
        }
        if (child == DamageMarks::k_no_piece) return false;
        m.turn = normalize(conjugate(kit.pieces[child].transform.rotation) * from.rotation * m.turn);
        m.at = there;
        m.piece = child;
    }
    return !is_split(bodies, e.id, m.piece);
}

// A turn whose y is `up`, its x along `along` as nearly as may be.
Quat facing(const Vec3& up, const Vec3& along) {
    // The least turn from +y to `up`, then round it.
    const Vec3 y{0.0f, 1.0f, 0.0f};
    Quat q;
    if (up.y < -0.99999f) {
        q = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 3.14159265f);
    } else {
        const Vec3 c = cross(y, up);
        q = normalize(Quat{c.x, c.y, c.z, 1.0f + up.y});
    }
    const Vec3 flat = along - up * dot(along, up);
    if (length(flat) < 1e-4f) return q;
    const Vec3 way = rotate(conjugate(q), normalize_or_zero(flat)); // in the mark's own plane (y = 0)
    return normalize(q * quat_from_axis_angle(y, std::atan2(-way.z, way.x)));
}

// The colour of what is under the surface, where a blow chips it.
Vec3 under(const world::Material& m, DamageMarks::Kind kind) {
    // (A crack in glass one sees through catches the light; in a pane painted solid it shows dark.)
    if (kind == DamageMarks::Kind::web) return m.glass ? Vec3{0.90f, 0.94f, 0.95f} : Vec3{0.05f, 0.07f, 0.07f};
    switch (m.surface) {
    case world::Surface::concrete: return {0.40f, 0.39f, 0.37f};
    case world::Surface::brick: return {0.36f, 0.14f, 0.09f};
    case world::Surface::stone: return {0.38f, 0.36f, 0.33f};
    case world::Surface::plaster: return {0.66f, 0.64f, 0.60f};
    case world::Surface::drywall: return {0.70f, 0.69f, 0.66f};
    case world::Surface::wood: return {0.50f, 0.34f, 0.19f};
    default: return m.base_color * 0.6f + Vec3{0.12f, 0.12f, 0.12f};
    }
}

} // namespace

const char* to_string(DamageMarks::Kind kind) {
    switch (kind) {
    case DamageMarks::Kind::cracks: return "cracks";
    case DamageMarks::Kind::dent: return "dent";
    case DamageMarks::Kind::web: return "web";
    case DamageMarks::Kind::gouge: return "gouge";
    }
    return "cracks";
}

std::optional<DamageMarks::Kind> DamageMarks::kind_of(const world::Material& material) {
    if (material.glass || material.surface == world::Surface::glass) return Kind::web;
    switch (material.surface) {
    case world::Surface::flesh:
    case world::Surface::dirt:
    case world::Surface::foliage: return std::nullopt;
    case world::Surface::metal: return Kind::dent;
    case world::Surface::wood: return Kind::gouge;
    default: return Kind::cracks;
    }
}

float DamageMarks::size_of(Kind kind, float blow, bool bullet) {
    if (!std::isfinite(blow) || blow <= 0.0f) return 0.0f;
    // What a blow crushes goes by its energy, a volume: as wide as its cube root (1,500 N s, a
    // 100 kg rock at 15 m/s: cracks 1.2 m across; a giant's foot of 1,000,000: 11 m).
    const float across = 1.2f * std::cbrt(blow / 1500.0f);
    const float share = kind == Kind::cracks ? 1.0f : kind == Kind::web ? 1.3f : kind == Kind::dent ? 0.6f : 0.4f;
    // (Round a bullet's hole in glass the cracks run a hand or two out, whatever it weighed.)
    if (bullet) return kind == Kind::web ? std::clamp(across * share, 0.35f, 0.7f) : std::clamp(across * share * 0.5f, 0.05f, 0.35f);
    return std::clamp(across * share, 0.08f, k_max_size);
}

std::optional<DamageMarks::Frame> DamageMarks::frame(const world::Scene& scene, const sim::ScenePhysics& bodies, world::EntityId entity,
                                                     std::optional<u32> piece) {
    const world::Entity* e = scene.find_here(entity);
    return e != nullptr ? frame_of(scene, bodies, *e, e->shape == world::Shape::kit && piece ? *piece : k_no_piece) : std::nullopt;
}

std::optional<u32> DamageMarks::nearest_piece(const world::Scene& scene, const sim::ScenePhysics& bodies, world::EntityId entity,
                                              const DVec3& point, float* far_off) {
    const world::Entity* e = scene.find_here(entity);
    const world::Kit* kit = e != nullptr && e->shape == world::Shape::kit ? scene.kit_of(*e) : nullptr;
    if (kit == nullptr) return std::nullopt;
    std::optional<u32> best;
    float nearest = 0.0f;
    for (u32 i = 0; i < kit->pieces.size(); ++i) {
        const world::KitPiece& piece = kit->pieces[i];
        // (Cut from another still whole: that one stands for it.)
        if (piece.whole || (piece.parent != world::k_no_parent && !is_split(bodies, entity, piece.parent))) continue;
        const std::optional<Frame> at = frame_of(scene, bodies, *e, i);
        if (!at) continue;
        const Vec3 p = rotate(conjugate(at->rotation), narrow(point - at->position));
        const Box b = box_of(kit->pieces[i], e->transform.scale);
        const float off = length(p - Vec3{std::clamp(p.x, b.lo.x, b.hi.x), std::clamp(p.y, b.lo.y, b.hi.y), std::clamp(p.z, b.lo.z, b.hi.z)});
        if (!best || off < nearest) {
            best = i;
            nearest = off;
        }
    }
    if (far_off != nullptr) *far_off = nearest;
    return best;
}

bool DamageMarks::add(const world::Scene& scene, const sim::ScenePhysics& bodies, const Blow& blow) {
    if (!settings.on || settings.most == 0 || m_left == 0 || blow.entity == 0) return false;
    if (!std::isfinite(blow.blow) || !(blow.blow > 0.0f) || !finite(blow.normal) || !std::isfinite(blow.point.x) ||
        !std::isfinite(blow.point.y) || !std::isfinite(blow.point.z)) {
        return false;
    }
    const world::Entity* e = scene.find_here(blow.entity);
    if (e == nullptr || e->shape == world::Shape::cloth || e->shape == world::Shape::rope || e->shape == world::Shape::decal) return false;
    const world::Material* material = &e->material;
    float strength = 0.0f; // what it takes to break it (0: it does not)
    Vec3 grain{0.0f, 1.0f, 0.0f}; // the way its longest side lies, in its own frame
    const auto lies = [&](const Vec3& size) {
        const Vec3 s{std::fabs(size.x), std::fabs(size.y), std::fabs(size.z)};
        grain = s.y >= s.x && s.y >= s.z ? Vec3{0.0f, 1.0f, 0.0f} : s.x >= s.z ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
    };
    std::optional<Box> bounds; // how far it reaches in its own frame, where that is known
    const u32 piece = e->shape == world::Shape::kit && blow.piece ? *blow.piece : k_no_piece;
    if (e->shape == world::Shape::kit) {
        const world::Kit* kit = scene.kit_of(*e);
        if (kit == nullptr || piece >= kit->pieces.size()) return false;
        const world::KitPiece& p = kit->pieces[piece];
        material = &p.material;
        if (kit->breakable) strength = world::piece_strength(*kit, piece);
        const Box b = box_of(p, e->transform.scale);
        lies(b.hi - b.lo);
        if (!p.hull.empty() || p.shape == world::Shape::cube) bounds = b;
        // (Rubble does not crack again as it tumbles: a star of cracks on every slab of a heap.)
        const Vec3 s = b.hi - b.lo;
        if (!blow.bullet && kind_of(*material) == Kind::cracks && std::max({s.x, s.y, s.z}) < k_least_cracked && is_loose(bodies, e->id, piece)) return false;
    } else {
        lies(e->transform.scale);
        if (e->shape == world::Shape::cube) {
            const Vec3 half = Vec3{std::fabs(e->transform.scale.x), std::fabs(e->transform.scale.y), std::fabs(e->transform.scale.z)} * 0.5f;
            bounds = Box{half * -1.0f, half};
        }
    }
    const std::optional<Kind> kind = kind_of(*material);
    if (!kind) return false;
    if (!blow.bullet && blow.blow < (strength > 0.0f ? k_least_share * strength : k_least_blow)) return false;
    const Vec3 up = normalize_or_zero(blow.normal);
    if (length(up) < 0.5f) return false;
    const std::optional<Frame> frame = frame_of(scene, bodies, *e, piece);
    if (!frame) return false;
    // (A blow harder than what breaks it leaves no wider a mark than that one.)
    const float felt = strength > 0.0f ? std::min(blow.blow, strength) : blow.blow;
    const float size = size_of(*kind, felt, blow.bullet);
    const Quat back = conjugate(frame->rotation);
    Vec3 at = rotate(back, narrow(blow.point - frame->position));
    const Vec3 up_here = rotate(back, up);
    if (!finite(at)) return false;
    // (A hard landing's contact lies between the two, sunk into each other: a little off this one.)
    if (bounds) {
        at = {std::clamp(at.x, bounds->lo.x, bounds->hi.x), std::clamp(at.y, bounds->lo.y, bounds->hi.y),
              std::clamp(at.z, bounds->lo.z, bounds->hi.z)};
    }
    std::vector<Mark>& list = m_marks[e->id];
    const float deep = *kind == Kind::web ? 0.0f : *kind == Kind::dent ? 0.12f : *kind == Kind::gouge ? 0.10f : 0.05f;
    for (Mark& m : list) {
        if (m.piece != piece || m.kind != *kind || length(m.at - at) > 0.35f * std::max(m.size, size)) continue;
        if (dot(rotate(m.turn, Vec3{0.0f, 1.0f, 0.0f}), up_here) < 0.7f) continue; // (another side of it)
        // Hit again there: wider and deeper, to half as wide again as this blow's own.
        const float grown = std::cbrt(m.size * m.size * m.size + 0.5f * size * size * size);
        m.size = std::max(m.size, std::min(grown, 1.5f * size));
        m.depth = std::max(m.depth, std::min(m.depth + 0.25f * deep * size, 1.5f * deep * m.size));
        m.hits = std::min(m.hits + 1, 1000000u);
        --m_left;
        return true;
    }
    if (list.size() >= k_most_on_one) { // (its oldest: they lie in the order made)
        list.erase(list.begin());
        --m_count;
    }
    if (m_count >= most()) {
        make_room(std::max<usize>(most() / 16, 1));
        return add(scene, bodies, blow); // (what it was on may have lost its last one)
    }
    Mark m;
    m.kind = *kind;
    m.piece = piece;
    m.at = at;
    m.made = ++m_made;
    u64 h = m.made * 0x9E3779B97F4A7C15ull;
    h ^= h >> 31;
    m.seed = static_cast<u32>(h);
    // Turned any way about the surface's own; a gouge along the grain.
    const float turn = static_cast<float>(h % 6283u) * 0.001f;
    m.turn = *kind == Kind::gouge ? facing(up_here, grain)
                                  : normalize(facing(up_here, {}) * quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turn));
    m.stretch = *kind == Kind::gouge ? 3.0f : 1.0f;
    m.size = size;
    m.depth = (blow.bullet ? 0.25f : deep) * size;
    m.color = under(*material, *kind);
    list.push_back(m);
    --m_left;
    ++m_count;
    return true;
}

void DamageMarks::make_room(usize room) {
    // The oldest go.
    std::vector<u64> made;
    made.reserve(m_count);
    for (const auto& [id, list] : m_marks)
        for (const Mark& m : list) made.push_back(m.made);
    room = std::min(room, made.size());
    if (room == 0) return;
    std::nth_element(made.begin(), made.begin() + static_cast<std::ptrdiff_t>(room - 1), made.end());
    const u64 last = made[room - 1];
    for (auto it = m_marks.begin(); it != m_marks.end();) {
        m_count -= std::erase_if(it->second, [last](const Mark& m) { return m.made <= last; });
        it = it->second.empty() ? m_marks.erase(it) : std::next(it);
    }
}

usize DamageMarks::most() const {
    if (settings.most == 0) return 0;
    return static_cast<usize>(std::clamp(static_cast<float>(settings.most) * m_share, 1.0f, static_cast<float>(k_most_marks)));
}

void DamageMarks::set_share(float share) {
    m_share = std::clamp(share, 0.0f, 8.0f);
    if (m_count > most()) make_room(m_count - most());
}

DamageMarks::Placed DamageMarks::in_kit(const world::Kit& kit, u32 piece, const Vec3& scale) {
    const world::KitPiece& p = kit.pieces[piece];
    const Box b = box_of(p, scale);
    const Vec3 at = times(narrow(p.transform.position), scale);
    return {{{static_cast<double>(at.x), static_cast<double>(at.y), static_cast<double>(at.z)}, normalize(p.transform.rotation)}, b.lo, b.hi};
}

std::optional<DamageMarks::Placed> DamageMarks::placed(const world::Scene& scene, const sim::ScenePhysics& bodies, world::EntityId entity,
                                                       std::optional<u32> piece, const MeshLibrary* meshes) {
    const world::Entity* e = scene.find_here(entity);
    if (e == nullptr || !e->visible) return std::nullopt;
    Box b;
    if (e->shape == world::Shape::kit) {
        const world::Kit* kit = scene.kit_of(*e);
        if (kit == nullptr || !piece || *piece >= kit->pieces.size()) return std::nullopt;
        const world::KitPiece& p = kit->pieces[*piece];
        if (p.whole || (p.parent != world::k_no_parent && !is_split(bodies, entity, p.parent))) return std::nullopt;
        b = box_of(p, e->transform.scale);
    } else {
        const Vec3 half = e->transform.scale * 0.5f;
        const MeshLibrary::Mesh* mesh = meshes != nullptr && e->shape == world::Shape::mesh ? meshes->find_normalized(e->mesh) : nullptr;
        if (mesh != nullptr && mesh->box_min.x <= mesh->box_max.x) {
            const Vec3 u = times(mesh->box_min, e->transform.scale), v = times(mesh->box_max, e->transform.scale);
            b = {{std::min(u.x, v.x), std::min(u.y, v.y), std::min(u.z, v.z)}, {std::max(u.x, v.x), std::max(u.y, v.y), std::max(u.z, v.z)}};
        } else b = {{-std::fabs(half.x), -std::fabs(half.y), -std::fabs(half.z)}, {std::fabs(half.x), std::fabs(half.y), std::fabs(half.z)}};
    }
    const std::optional<Frame> at = frame_of(scene, bodies, *e, e->shape == world::Shape::kit ? *piece : k_no_piece);
    if (!at) return std::nullopt;
    return Placed{*at, b.lo, b.hi};
}

void DamageMarks::set_settings(const Settings& s) {
    settings = s;
    settings.most = std::min(settings.most, k_most_marks);
    if (!settings.on) clear();
    if (m_count > most()) make_room(m_count - most());
}

void DamageMarks::clear() {
    m_marks.clear();
    m_count = 0;
}

std::array<u32, DamageMarks::k_kinds> DamageMarks::count() const {
    std::array<u32, k_kinds> out{};
    for (const auto& [id, list] : m_marks)
        for (const Mark& m : list) ++out[static_cast<usize>(m.kind)];
    return out;
}

void DamageMarks::decals(const world::Scene& scene, const sim::ScenePhysics& bodies, const DVec3& camera, float pixel,
                         std::vector<render::Decal>& out) {
    for (auto it = m_marks.begin(); it != m_marks.end();) {
        const world::Entity* e = scene.find_here(it->first);
        if (e == nullptr) {
            m_count -= it->second.size();
            it = m_marks.erase(it);
            continue;
        }
        std::vector<Mark>& list = it->second;
        // (A piece's marks lie one after another as often as not: its frame looked up once a run.)
        u32 of = k_no_piece - 1;
        std::optional<Frame> frame;
        float room = 0.0f; // how wide a mark that piece carries may be (0: any)
        // The bodies that carry several of its loose pieces still joined (sorted; made when first asked).
        std::vector<sim::BodyId> shared;
        bool shared_made = false;
        const auto in_chunk = [&](u32 piece) {
            const sim::BodyId body = bodies.body_of_piece(e->id, piece);
            if (body == sim::k_no_body) return false;
            if (!shared_made) {
                shared_made = true;
                std::vector<sim::BodyId> all;
                for (const sim::PiecePose& pose : bodies.piece_poses().at(e->id)) {
                    if (const sim::BodyId b = pose.split ? sim::k_no_body : bodies.body_of_piece(e->id, pose.piece); b != sim::k_no_body) all.push_back(b);
                }
                std::sort(all.begin(), all.end());
                for (usize k = 1; k < all.size(); ++k) {
                    if (all[k] == all[k - 1] && (shared.empty() || shared.back() != all[k])) shared.push_back(all[k]);
                }
            }
            return std::binary_search(shared.begin(), shared.end(), body);
        };
        const world::Kit* kit = e->shape == world::Shape::kit ? scene.kit_of(*e) : nullptr;
        const bool broken = kit != nullptr && bodies.piece_poses().contains(e->id);
        Families families;
        const auto gone = [&](Mark& m) {
            if (m.piece != k_no_piece && (kit == nullptr || m.piece >= kit->pieces.size())) return true;
            if (broken && !hand_down(*kit, bodies, *e, m, families)) return true;
            if (m.piece != of) {
                of = m.piece;
                frame = frame_of(scene, bodies, *e, m.piece);
                // A piece loose by itself carries the marks that fit on it. A web wider than the shard it is on
                // would be laid on the floor round it, a star larger than the glass: it went as the pane did.
                // (A slab come down in one, its pieces still joined, keeps its cracks: they lie across them.
                // A piece of no known size, a mesh with no hull, keeps its own too.)
                room = 0.0f;
                if (frame && kit != nullptr && m.piece != k_no_piece && is_loose(bodies, e->id, m.piece)) {
                    const world::KitPiece& on = kit->pieces[m.piece];
                    if ((!on.hull.empty() || on.shape == world::Shape::cube) && !in_chunk(m.piece)) {
                        const Placed box = in_kit(*kit, m.piece, e->transform.scale);
                        const Vec3 s = box.hi - box.lo;
                        room = k_most_of_loose * std::max({s.x, s.y, s.z});
                    }
                }
            }
            if (!frame) return true;
            if (room > 0.0f && m.size * m.stretch > room) return true;
            if (!e->visible) return false;
            const Vec3 offset = rotate(frame->rotation, m.at);
            render::Decal d;
            d.position = frame->position + DVec3{static_cast<double>(offset.x), static_cast<double>(offset.y), static_cast<double>(offset.z)};
            // (Under about two pixels across it is not seen.)
            const DVec3 to = d.position - camera;
            const double apart = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
            if (static_cast<double>(m.size * m.stretch) < 2.0 * static_cast<double>(pixel) * apart) return false;
            d.rotation = normalize(frame->rotation * m.turn);
            d.seed = m.seed;
            // Thin: what is behind the wall, or in front of it, is not marked too.
            const float thick = std::clamp(0.3f * m.size, 0.06f, 2.0f);
            d.metallic = 0.0f;
            switch (m.kind) {
            case Kind::cracks: {
                d.shape = render::DecalShape::fracture;
                d.softness = 0.08f;
                d.size = {m.size, thick, m.size};
                d.base_color = m.color * 0.12f;
                d.opacity = 0.9f;
                d.roughness = 0.95f;
                out.push_back(d);
                // The hollow the blow chipped, in the middle of them.
                d.shape = render::DecalShape::splat;
                d.size = {0.28f * m.size, thick, 0.28f * m.size};
                d.base_color = m.color;
                d.opacity = 1.0f;
                d.softness = 0.25f;
                d.depth = std::max(m.depth, 0.01f);
                break;
            }
            case Kind::dent:
                d.shape = render::DecalShape::dent;
                d.size = {m.size, thick, m.size};
                d.softness = 0.8f;
                d.depth = std::max(m.depth, 0.01f);
                break;
            case Kind::web:
                d.shape = render::DecalShape::web;
                d.softness = 0.05f;
                d.size = {m.size, thick, m.size};
                d.base_color = m.color;
                d.opacity = 0.95f;
                d.roughness = 0.35f;
                break;
            case Kind::gouge:
                d.shape = render::DecalShape::splat;
                d.size = {m.size * m.stretch, thick, m.size};
                d.base_color = m.color;
                d.roughness = 0.85f;
                d.softness = 0.3f;
                d.depth = std::max(m.depth, 0.01f);
                break;
            }
            out.push_back(d);
            return false;
        };
        m_count -= std::erase_if(list, gone);
        it = list.empty() ? m_marks.erase(it) : std::next(it);
    }
}

} // namespace giant::editor
