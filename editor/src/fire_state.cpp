#include "fire_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

#include "damage_marks.h"
#include "destruction_quality.h"
#include "editor_commands.h"
#include "effects_state.h"
#include "physics_state.h"
#include "smoke_state.h"

namespace giant::editor {

namespace {

constexpr u32 k_turns = 15;             // each burning thing is looked at every so many ticks
constexpr double k_tick = 1.0 / 60.0;
constexpr float k_warms = 0.14f;        // heat a second a burning piece gives one beside it
constexpr float k_warms_near = 0.5f;    // and one its heat reaches across a gap, each time it is met
constexpr float k_cools = 0.02f;        // a second
constexpr float k_rain_cools = 0.12f;
constexpr float k_goes_out = 0.25f;     // cooled to this it is out
constexpr float k_beside = 0.35f;       // metres between two that touch, about
constexpr float k_across = 2.5f;        // metres heat jumps
constexpr float k_gives = 0.6f;         // of its time burnt, it gives way
constexpr float k_smokes = 0.6f;        // cubic metres a second a square metre alight
constexpr double k_smoke_seconds = 0.5; // between feeding the smoke
constexpr double k_light_place = 4.0;   // metres: what burns nearer gives one light
constexpr double k_smoke_place = 8.0;   // and one column of smoke
constexpr float k_flame_life = 0.75f;   // seconds, about ("fire")

bool good(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
Vec3 narrow(const DVec3& v) { return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)}; }
DVec3 wide(const Vec3& v) { return {static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)}; }

u32 mix(u32 v) {
    v = (v ^ (v >> 16)) * 0x45d9f3bu;
    v = (v ^ (v >> 16)) * 0x45d9f3bu;
    return v ^ (v >> 16);
}
float unit(u32 v) { return static_cast<float>(v >> 8) / static_cast<float>(1u << 24); }

// A smooth noise (0 to 1) of places `size` metres apart.
float swell(const DVec3& at, double size, u32 seed) {
    const double p[3] = {at.x / size, at.y / size, at.z / size};
    u32 cell[3];
    float s[3];
    for (usize a = 0; a < 3; ++a) {
        const double low = std::floor(p[a]);
        cell[a] = static_cast<u32>(static_cast<i64>(low));
        const float t = static_cast<float>(p[a] - low);
        s[a] = t * t * (3.0f - 2.0f * t);
    }
    float sum = 0.0f;
    for (u32 c = 0; c < 8; ++c) {
        float share = 1.0f;
        u32 h = seed;
        for (u32 a = 0; a < 3; ++a) {
            const u32 high = (c >> a) & 1u;
            share *= high != 0 ? s[a] : 1.0f - s[a];
            h = mix(h + cell[a] + high) * 0x9E3779B9u;
        }
        sum += share * unit(mix(h));
    }
    return sum;
}

// How fiercely what burns at `at` flames now (0: only smoulders; 1: at its most): a fire is not one even sheet
// but tongues a metre or two across that wander up over what burns, dark between them.
// (Farther off in bigger tongues, by doubling: a size that followed the camera would shuffle them as it moved.)
float fierce(const DVec3& at, double clock, double far_off) {
    const double size = std::exp2(std::clamp(std::ceil(std::log2(std::max(far_off, 1.0) / 60.0)), 0.0, 6.0));
    const DVec3 up{at.x, 0.7 * at.y - 0.5 * clock, at.z};
    const float n = 0.65f * swell(up, size, 5u) + 0.35f * swell(up, 0.4 * size, 9u);
    return std::clamp((n - 0.36f) / 0.3f, 0.0f, 1.0f);
}

// How far a turned box reaches each way of the axes.
Vec3 reach_of(const Quat& turn, const Vec3& half) {
    const Vec3 x = rotate(turn, {half.x, 0, 0}), y = rotate(turn, {0, half.y, 0}), z = rotate(turn, {0, 0, half.z});
    return {std::fabs(x.x) + std::fabs(y.x) + std::fabs(z.x), std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y),
            std::fabs(x.z) + std::fabs(y.z) + std::fabs(z.z)};
}

// Its biggest side, square metres.
float side_of(const Vec3& half) { return 4.0f * std::max({half.x * half.y, half.y * half.z, half.x * half.z}); }

const world::Material* material_of(const world::Scene& scene, const world::Entity& e, u32 piece) {
    if (e.shape != world::Shape::kit) return piece == FireState::k_no_piece ? &e.material : nullptr;
    const world::Kit* kit = scene.find_kit(e.kit);
    return kit != nullptr && piece < kit->pieces.size() ? &kit->pieces[piece].material : nullptr;
}

} // namespace

float FireState::takes_light(world::Surface surface) {
    switch (surface) {
    case world::Surface::foliage: return 1.6f;
    case world::Surface::wood: return 1.0f;
    case world::Surface::drywall: return 0.15f; // (its paper)
    default: return 0.0f;
    }
}

float FireState::burns_for(world::Surface surface, float thick) {
    const float t = std::isfinite(thick) ? std::max(thick, 0.0f) : 0.0f;
    if (surface == world::Surface::foliage) return std::clamp(6.0f + 20.0f * t, 6.0f, 30.0f);
    if (surface == world::Surface::drywall) return std::clamp(8.0f + 60.0f * t, 8.0f, 20.0f);
    return std::clamp(20.0f + 250.0f * t, 20.0f, 240.0f);
}

void FireState::clear() {
    m_spots.clear();
    m_index.clear();
    m_houses.clear();
    m_left.clear();
    m_may.clear();
    m_may_until = -1.0;
    m_through.clear();
    m_smoking.clear();
    m_heard = {};
    m_burning = 0;
    m_burnt = 0;
    m_owed = 0.0;
    m_smoke_owed = 0.0;
    // (The same fire each run.)
    m_clock = 0.0;
    m_tick = 0;
    m_frame = 0;
}

void FireState::notice(const EditorState& state) {
    const u64 run = state.physics != nullptr && state.physics->simulating() ? state.physics->runs() : 0;
    if (run == m_run && state.scene.identity() == m_scene && run != 0) return;
    m_run = run;
    m_scene = state.scene.identity();
    clear();
}

usize FireState::most(const EditorState& state) const {
    return static_cast<usize>(static_cast<float>(k_most_burning) * std::clamp(state.physics->destruction().amounts().effects, 0.25f, 2.0f));
}

void FireState::light(Spot& s) {
    s.heat = 1.0f;
    s.lit = true;
    ++m_burning;
}

void FireState::gone(Spot& s) {
    if (s.lit) --m_burning;
    s.lit = false;
    m_index.erase(key(s.entity, s.piece));
    s.entity = 0;
}

void FireState::look_for(const EditorState& state) {
    const u64 kits = state.physics->bodies().kits_version();
    if (m_clock < m_may_until && m_may_of == state.scene.entities().size() && m_may_kits == kits) return;
    m_may_until = m_clock + 0.5;
    m_may_of = state.scene.entities().size();
    m_may_kits = kits;
    m_may.clear();
    std::unordered_map<std::string_view, double> reaches; // kits', at their own size (0: nothing of it burns)
    for (const world::Kit& kit : state.scene.kits) {
        double reach = 0.0;
        bool burns = false;
        for (u32 i = 0; kit.burns > 0.0f && i < kit.pieces.size(); ++i) {
            const DamageMarks::Placed b = DamageMarks::in_kit(kit, i, {1.0f, 1.0f, 1.0f});
            reach = std::max(reach, std::sqrt(dot(b.frame.position, b.frame.position)) + static_cast<double>(length(b.lo) + length(b.hi)));
            burns = burns || takes_light(kit.pieces[i].material.surface) > 0.0f;
        }
        reaches.emplace(kit.name, burns ? reach : 0.0);
    }
    for (const world::Entity& e : state.scene.entities()) {
        if (!e.visible) continue;
        const Vec3& sc = e.transform.scale;
        const double size = static_cast<double>(std::max({std::fabs(sc.x), std::fabs(sc.y), std::fabs(sc.z)}));
        if (e.shape == world::Shape::kit) {
            const auto reach = reaches.find(e.kit);
            if (reach != reaches.end() && reach->second > 0.0) m_may.push_back({e.id, reach->second * size, true});
        } else if (takes_light(e.material.surface) > 0.0f) {
            const auto p = DamageMarks::placed(state.scene, state.physics->bodies(), e.id, std::nullopt, state.meshes);
            if (p) m_may.push_back({e.id, static_cast<double>(length(p->lo) + length(p->hi)), false});
        }
    }
}

bool FireState::place(const EditorState& state, Spot& s) const {
    const std::optional<DamageMarks::Placed> p =
        DamageMarks::placed(state.scene, state.physics->bodies(), s.entity, s.piece == k_no_piece ? std::nullopt : std::optional<u32>(s.piece), state.meshes);
    if (!p) return false;
    const Vec3 middle = rotate(p->frame.rotation, (p->lo + p->hi) * 0.5f);
    s.at = p->frame.position + wide(middle);
    s.turn = p->frame.rotation;
    s.half = (p->hi - p->lo) * 0.5f;
    return true;
}

FireState::Spot* FireState::spot(const EditorState& state, world::EntityId entity, u32 piece) {
    const u64 k = key(entity, piece);
    if (const auto it = m_index.find(k); it != m_index.end()) return &m_spots[it->second];
    if (m_spots.size() >= k_most_known) return nullptr;
    float left = 1.0f;
    if (const auto known = m_left.find(entity); known != m_left.end()) {
        const usize at = piece == k_no_piece ? 0 : piece;
        if (at < known->second.size()) left = known->second[at];
        if (!(left > 0.0f)) return nullptr;
    }
    const world::Entity* e = state.scene.find(entity);
    if (e == nullptr || !e->visible) return nullptr;
    const world::Material* m = material_of(state.scene, *e, piece);
    if (m == nullptr || m->glass || !(takes_light(m->surface) > 0.0f)) return nullptr;
    const world::Kit* kit = e->shape == world::Shape::kit ? state.scene.find_kit(e->kit) : nullptr;
    if (kit != nullptr && !(kit->burns > 0.0f)) return nullptr;
    Spot s;
    s.entity = entity;
    s.piece = piece;
    if (!place(state, s)) return nullptr;
    // (No two alike: a wall does not go all at once.)
    s.whole = s.fuel = burns_for(m->surface, 2.0f * std::min({s.half.x, s.half.y, s.half.z})) * (0.8f + 0.4f * unit(mix(static_cast<u32>(k ^ (k >> 32)))));
    s.fuel *= left;
    m_index.emplace(k, static_cast<u32>(m_spots.size()));
    m_spots.push_back(s);
    return &m_spots.back();
}

bool FireState::warm(const EditorState& state, world::EntityId entity, u32 piece, float heat) {
    const world::Entity* e = state.scene.find(entity);
    // (Physics may still go by the kit as it was: a piece there no longer is.)
    const world::Material* m = e != nullptr ? material_of(state.scene, *e, piece) : nullptr;
    if (m == nullptr || !(heat > 0.0f)) return false;
    Spot* s = spot(state, entity, piece);
    if (s == nullptr || s->lit || !(s->fuel > 0.0f)) return false;
    const world::Kit* kit = e->shape == world::Shape::kit ? state.scene.find_kit(e->kit) : nullptr;
    s->heat += heat * takes_light(m->surface) * (kit != nullptr ? kit->burns : 1.0f);
    if (s->heat < 1.0f) return false;
    s->heat = 1.0f;
    if (m_burning >= most(state)) return false; // (it waits its turn: burn)
    light(*s);
    return true;
}

const FireState::House* FireState::house(const world::Entity& e, const world::Kit& kit) {
    for (const std::unique_ptr<House>& h : m_houses) {
        if (h->kit == e.kit && h->pieces == kit.pieces.size() && h->scale == e.transform.scale) return h.get();
    }
    if (m_tables_left == 0) return nullptr; // (its turn comes)
    --m_tables_left;
    if (m_houses.size() >= 256) m_houses.erase(m_houses.begin());
    m_houses.push_back(std::make_unique<House>(House{e.kit, kit.pieces.size(), e.transform.scale, std::vector<std::vector<u32>>(kit.pieces.size())}));
    House& h = *m_houses.back();
    // (In the kit's own frame, along x: each against those that begin before it ends.)
    struct Reach {
        Vec3 lo, hi;
        u32 piece;
    };
    std::vector<Reach> all;
    all.reserve(kit.pieces.size());
    for (u32 i = 0; i < kit.pieces.size(); ++i) {
        const world::KitPiece& p = kit.pieces[i];
        if (p.whole) continue;
        const DamageMarks::Placed b = DamageMarks::in_kit(kit, i, e.transform.scale);
        const Vec3 middle = narrow(b.frame.position) + rotate(b.frame.rotation, (b.lo + b.hi) * 0.5f);
        const Vec3 half = reach_of(b.frame.rotation, (b.hi - b.lo) * 0.5f);
        all.push_back({middle - half, middle + half, i});
    }
    std::sort(all.begin(), all.end(), [](const Reach& a, const Reach& b) { return a.lo.x != b.lo.x ? a.lo.x < b.lo.x : a.piece < b.piece; });
    for (usize a = 0; a < all.size(); ++a) {
        for (usize b = a + 1; b < all.size() && all[b].lo.x <= all[a].hi.x + k_beside; ++b) {
            if (all[b].lo.y > all[a].hi.y + k_beside || all[a].lo.y > all[b].hi.y + k_beside || all[b].lo.z > all[a].hi.z + k_beside ||
                all[a].lo.z > all[b].hi.z + k_beside) {
                continue;
            }
            h.beside[all[a].piece].push_back(all[b].piece);
            h.beside[all[b].piece].push_back(all[a].piece);
        }
    }
    return &h;
}

usize FireState::heat(EditorState& state, const DVec3& at, float radius, float heat) {
    notice(state);
    if (m_run == 0 || !good(at) || !(radius > 0.0f) || !std::isfinite(radius) || !(heat > 0.0f) || !std::isfinite(heat)) return 0;
    look_for(state);
    usize lit = 0;
    const sim::ScenePhysics& bodies = state.physics->bodies();
    const auto share = [&](const DamageMarks::Placed& p) { // of the heat, by how far its box is
        const Vec3 local = rotate(conjugate(p.frame.rotation), narrow(at - p.frame.position));
        const Vec3 nearest{std::clamp(local.x, p.lo.x, p.hi.x), std::clamp(local.y, p.lo.y, p.hi.y), std::clamp(local.z, p.lo.z, p.hi.z)};
        return 1.0f - length(nearest - local) / radius;
    };
    for (const May& may : m_may) {
        const world::Entity* e = state.scene.find(may.entity);
        if (e == nullptr) continue;
        if (!may.kit) {
            // (Where it is now: it may have been carried off.)
            const auto p = DamageMarks::placed(state.scene, bodies, may.entity, std::nullopt, state.meshes);
            if (!p) continue;
            const DVec3 off = p->frame.position - at;
            if (dot(off, off) > (static_cast<double>(radius) + may.reach) * (static_cast<double>(radius) + may.reach)) continue;
            if (const float s = share(*p); s > 0.0f) lit += warm(state, may.entity, k_no_piece, heat * s) ? 1u : 0u;
            continue;
        }
        const DVec3 off = e->transform.position - at;
        const double apart = std::sqrt(dot(off, off));
        const auto loose = bodies.piece_poses().find(may.entity);
        // (Loose pieces of it may lie farther off than it reaches.)
        if (apart > static_cast<double>(radius) + may.reach + (loose != bodies.piece_poses().end() ? 200.0 : 0.0)) continue;
        const world::Kit* kit = state.scene.find_kit(e->kit);
        if (kit == nullptr) continue;
        for (u32 i = 0; i < kit->pieces.size(); ++i) {
            if (!(takes_light(kit->pieces[i].material.surface) > 0.0f)) continue;
            const auto p = DamageMarks::placed(state.scene, bodies, may.entity, i);
            if (const float s = p ? share(*p) : 0.0f; s > 0.0f) lit += warm(state, may.entity, i, heat * s) ? 1u : 0u;
        }
    }
    return lit;
}

bool FireState::ignite(EditorState& state, world::EntityId entity, std::optional<u32> piece) {
    notice(state);
    if (m_run == 0) return false;
    Spot* s = spot(state, entity, piece.value_or(k_no_piece));
    if (s == nullptr || s->lit || !(s->fuel > 0.0f) || m_burning >= most(state)) return false;
    light(*s);
    return true;
}

usize FireState::extinguish(const EditorState& state, const DVec3& at, double radius) {
    notice(state);
    if (!good(at) || !(radius >= 0.0)) return 0;
    usize out = 0;
    for (Spot& s : m_spots) {
        const DVec3 off = s.at - at;
        if (!(s.heat > 0.0f) || dot(off, off) > radius * radius) continue;
        out += s.lit ? 1u : 0u;
        s.lit = false;
        s.heat = -0.5f; // (wet)
    }
    m_burning -= out;
    return out;
}

void FireState::hand_down(const EditorState& state, const world::Kit& kit, const Spot& was) {
    const float left = std::clamp(was.fuel / was.whole, 0.0f, 1.0f);
    for (u32 i = was.piece + 1; i < kit.pieces.size(); ++i) {
        // (However many times it came apart since: all there now of what was cut from it.)
        u32 of = kit.pieces[i].parent;
        for (u32 deep = 0; deep <= world::k_max_piece_level && of != world::k_no_parent && of > was.piece; ++deep) of = kit.pieces[of].parent;
        if (of != was.piece) continue;
        Spot* child = spot(state, was.entity, i); // (null: not there, or not to burn)
        if (child == nullptr || child->lit) continue;
        child->fuel = std::min(child->fuel, child->whole * left);
        child->through = was.through;
        child->heat = std::max(child->heat, was.heat);
        if (was.lit && child->fuel > 0.0f && m_burning < most(state)) light(*child);
    }
}

void FireState::crumble(const EditorState& state, Spot& s, const world::Kit& kit, bool looks) {
    // (Again each second while it could not: being made anew, or no room for what it was joined to.)
    if (!kit.breakable || !(s.whole - s.fuel >= k_gives * s.whole) || (s.through && (!looks || state.physics->bodies().crumbled(s.entity, s.piece)))) return;
    s.through = true;
    m_through.push_back({s.entity, s.piece});
}

void FireState::burn(EditorState& state, usize index, float seconds, const Vec3& wind, float rain) {
    // (Spots are added as it goes: never a reference held over that.)
    {
        Spot& s = m_spots[index];
        const world::Entity* e = state.scene.find(s.entity);
        if (e == nullptr) {
            gone(s);
            return;
        }
        if (!e->visible) { // (it goes on once it is there again)
            if (s.lit) {
                --m_burning;
                s.lit = false;
                s.heat = 1.0f;
            }
            return;
        }
        const world::Kit* of = e->shape == world::Shape::kit ? state.scene.find_kit(e->kit) : nullptr;
        // (Another thing than it was lit as, or a kit with fewer pieces.)
        if (s.piece == k_no_piece ? e->shape == world::Shape::kit : (of == nullptr || s.piece >= of->pieces.size())) {
            gone(s);
            return;
        }
        if (!s.lit) {
            // (What waits for room to burn stays as hot.)
            if (s.fuel > 0.0f && s.heat >= 1.0f && m_burning < most(state)) {
                light(s);
            } else {
                if (!(s.heat >= 1.0f) && s.fuel > 0.0f && s.heat != 0.0f) {
                    const float step = k_cools * seconds;
                    s.heat = s.heat > 0.0f ? std::max(s.heat - step, 0.0f) : std::min(s.heat + step, 0.0f);
                }
                if (of == nullptr || !(s.fuel < s.whole)) return;
                if (place(state, s)) {
                    crumble(state, s, *of, (m_tick / k_turns + index) % 4 == 0);
                    return;
                }
                // (Charred, and come apart since: below.)
            }
        }
    }
    const Spot was = m_spots[index];
    const world::Entity& e = *state.scene.find(was.entity);
    const world::Kit* kit = e.shape == world::Shape::kit ? state.scene.find_kit(e.kit) : nullptr;
    if (!place(state, m_spots[index])) {
        // Come apart: what was cut from it is as it was; else it is gone.
        gone(m_spots[index]);
        if (kit != nullptr) hand_down(state, *kit, was);
        return;
    }
    const bool looks = (m_tick / k_turns + index) % 4 == 0; // (once a second)
    const sim::PhysicsWorld& world = state.physics->world();
    const Vec3 reach = reach_of(m_spots[index].turn, m_spots[index].half);
    {
        Spot& s = m_spots[index];
        if (looks) {
            sim::PhysicsWorld::RayFilter fixed;
            fixed.fixed_only = true;
            s.sky = !world.raycast(s.at + DVec3{0.0, static_cast<double>(reach.y) + 0.05, 0.0}, {0.0f, 1.0f, 0.0f}, 25.0, fixed);
        }
        s.heat = std::min(s.heat + (s.sky ? -k_rain_cools * rain : 0.05f) * seconds, 1.0f);
        s.fuel -= seconds;
        if (s.heat < k_goes_out || !(s.fuel > 0.0f)) {
            if (!(s.fuel > 0.0f)) ++m_burnt;
            s.fuel = std::max(s.fuel, 0.0f);
            s.heat = s.fuel > 0.0f ? -0.5f : 0.0f;
            s.lit = false;
            --m_burning;
            return;
        }
    }
    const Spot s = m_spots[index];
    const float blows = std::sqrt(wind.x * wind.x + wind.z * wind.z);
    // The way to something it heats: up soonest, down least; outside, down the wind.
    const auto by_way = [&](const Vec3& to) {
        const float far_off = std::max(length(to), 1.0e-3f);
        const float up = to.y / far_off;
        float share = up > 0.0f ? 1.0f + 1.5f * up : 1.0f + 0.65f * up;
        if (s.sky && blows > 0.1f) share *= std::clamp(1.0f + 0.15f * (to.x * wind.x + to.z * wind.z) / far_off, 0.3f, 4.0f);
        return share;
    };
    const float gives = settings.spread * std::min(s.heat, 1.0f);
    if (kit != nullptr && s.piece < kit->pieces.size()) {
        const sim::ScenePhysics& bodies = state.physics->bodies();
        // Burnt through, it holds nothing up any more.
        crumble(state, m_spots[index], *kit, looks);
        if (gives > 0.0f) {
            const House* h = house(e, *kit);
            if (h == nullptr) return;
            const DVec3 home = DamageMarks::in_kit(*kit, s.piece, e.transform.scale).frame.position;
            const DVec3 here = DamageMarks::frame(state.scene, bodies, s.entity, s.piece).value_or(DamageMarks::Frame{s.at, s.turn}).position;
            const bool broken = bodies.piece_poses().contains(s.entity);
            for (const u32 i : h->beside[s.piece]) {
                if (!(takes_light(kit->pieces[i].material.surface) > 0.0f)) continue;
                if (const auto known = m_index.find(key(s.entity, i)); known != m_index.end() && (m_spots[known->second].lit || !(m_spots[known->second].fuel > 0.0f))) continue;
                const auto p = DamageMarks::placed(state.scene, bodies, s.entity, i);
                if (!p) continue;
                if (broken) {
                    // (Fallen apart: only what is still as near as it was built.)
                    const DVec3 built = DamageMarks::in_kit(*kit, i, e.transform.scale).frame.position - home;
                    const DVec3 now = p->frame.position - here;
                    if (std::fabs(std::sqrt(dot(built, built)) - std::sqrt(dot(now, now))) > 0.5) continue;
                }
                const Vec3 to = narrow(p->frame.position + wide(rotate(p->frame.rotation, (p->lo + p->hi) * 0.5f)) - s.at);
                (void)warm(state, s.entity, i, k_warms * seconds * gives * by_way(to));
            }
        }
    }
    // Across a gap, to what is not of it: a look some way each second.
    if (looks && gives > 0.0f) {
        const u32 seed = mix(static_cast<u32>(key(s.entity, s.piece)) ^ mix(m_tick));
        const float round = 6.2831853f * unit(seed), rise = 1.4f * unit(mix(seed + 1u)) - 0.4f;
        const float flat = std::sqrt(std::max(1.0f - rise * rise, 0.0f));
        const Vec3 way{flat * std::cos(round), rise, flat * std::sin(round)};
        const Vec3 q{2.0f * unit(mix(seed + 2u)) - 1.0f, 2.0f * unit(mix(seed + 3u)) - 1.0f, 2.0f * unit(mix(seed + 4u)) - 1.0f};
        const DVec3 from = s.at + wide(rotate(s.turn, {q.x * s.half.x, q.y * s.half.y, q.z * s.half.z}));
        const sim::ScenePhysics& bodies = state.physics->bodies();
        // (By the piece met, not the body: a house of many placements is one. Through its own pieces.)
        sim::PhysicsWorld::RayFilter surfaces;
        surfaces.surfaces_only = true;
        double gone = 0.0;
        const double far_most = static_cast<double>(length(s.half) + k_across);
        for (u32 tries = 0; tries < 4 && gone < far_most; ++tries) {
            const auto hit = world.raycast(from + wide(way) * gone, way, far_most - gone, surfaces);
            if (!hit) break;
            const sim::ScenePhysics::Owner on = bodies.owner_of(hit->body, hit->part);
            if (on.entity == s.entity) {
                gone += static_cast<double>(hit->distance) + 0.01;
                continue;
            }
            if (on.entity != 0) (void)warm(state, on.entity, on.piece.value_or(k_no_piece), k_warms_near * gives * by_way(way));
            break;
        }
    }
}

void FireState::sweep() {
    const usize before = m_spots.size();
    std::erase_if(m_spots, [](const Spot& s) { return s.entity == 0 || (!s.lit && s.heat == 0.0f && s.fuel >= s.whole); });
    // (Room for more: the first that are out go, and only how much is left of them stays known.)
    if (m_spots.size() > k_most_known * 3 / 4) {
        usize over = m_spots.size() - k_most_known * 3 / 4;
        std::erase_if(m_spots, [&](const Spot& s) {
            if (over == 0 || s.lit || (s.fuel > 0.0f && s.heat > 0.0f)) return false;
            std::vector<float>& left = m_left[s.entity];
            const usize at = s.piece == k_no_piece ? 0 : s.piece;
            if (left.size() <= at) left.resize(at + 1, 1.0f);
            left[at] = std::clamp(s.fuel / s.whole, 0.0f, 1.0f);
            --over;
            return true;
        });
    }
    if (m_spots.size() == before) return;
    m_index.clear();
    for (u32 i = 0; i < m_spots.size(); ++i) m_index.emplace(key(m_spots[i].entity, m_spots[i].piece), i);
}

void FireState::update(EditorState& state, double seconds, const Vec3& wind, float rain) {
    m_wind = std::isfinite(wind.x) && std::isfinite(wind.z) ? wind : Vec3{};
    m_rain = std::isfinite(rain) ? std::clamp(rain, 0.0f, 1.0f) : 0.0f;
    step(state, seconds);
    m_heard = {};
    if (m_run != 0 && state.physics != nullptr) show(state, seconds > 0.0 && std::isfinite(seconds) ? seconds : 0.0);
}

void FireState::step(EditorState& state, double seconds) {
    if (state.physics == nullptr) return;
    notice(state);
    if (m_run == 0 || !(seconds > 0.0) || !std::isfinite(seconds)) return;
    if (m_spots.empty()) {
        m_clock += seconds;
        return;
    }
    if (const u64 kits = state.physics->bodies().kits_version(); kits != m_kits) {
        m_kits = kits;
        m_houses.clear(); // (what was beside what may not be)
        m_may_until = -1.0;
    }
    m_clock += seconds;
    m_owed = std::min(m_owed + seconds, 0.25);
    while (m_owed + 1.0e-9 >= k_tick) {
        m_owed -= k_tick;
        ++m_tick;
        m_tables_left = k_tables_a_tick;
        const usize count = m_spots.size();
        for (usize i = m_tick % k_turns; i < count; i += k_turns) burn(state, i, static_cast<float>(k_tick * k_turns), m_wind, m_rain);
        if (m_tick % (4 * k_turns) == 0) sweep();
    }
    if (!m_through.empty()) (void)state.physics->give_way(m_through);
    m_through.clear();
    if (m_burning > 0) smoke(state, seconds);
}

namespace {

// Where it burns, by places so many metres wide.
struct Place {
    i64 x, y, z;
    float area = 0.0f;
    DVec3 at{};
    double top = -1.0e30;
};
bool before(const Place& a, const Place& b) { return a.x != b.x ? a.x < b.x : a.y != b.y ? a.y < b.y : a.z < b.z; }
Place place_of(const DVec3& at, double wide_as) {
    return {static_cast<i64>(std::floor(at.x / wide_as)), static_cast<i64>(std::floor(at.y / wide_as)), static_cast<i64>(std::floor(at.z / wide_as))};
}
std::vector<Place> places(std::span<const FireState::Spot> spots, double wide_as) {
    std::vector<Place> out;
    for (const FireState::Spot& s : spots) {
        if (!s.lit) continue;
        Place p = place_of(s.at, wide_as);
        p.area = std::clamp(side_of(s.half), 0.05f, 50.0f);
        p.at = s.at * static_cast<double>(p.area);
        p.top = s.at.y;
        out.push_back(p);
    }
    std::stable_sort(out.begin(), out.end(), before);
    usize n = 0;
    for (usize i = 0; i < out.size(); ++i) {
        if (n > 0 && !before(out[n - 1], out[i])) {
            out[n - 1].area += out[i].area;
            out[n - 1].at = out[n - 1].at + out[i].at;
            out[n - 1].top = std::max(out[n - 1].top, out[i].top);
        } else {
            out[n++] = out[i];
        }
    }
    out.resize(n);
    for (Place& p : out) p.at = p.at * (1.0 / static_cast<double>(p.area));
    return out;
}
// What burns in the place of `all` (places()' own) that `at` is in, m².
float area_at(const std::vector<Place>& all, const DVec3& at, double wide_as) {
    const Place here = place_of(at, wide_as);
    const auto found = std::lower_bound(all.begin(), all.end(), here, before);
    return found != all.end() && !before(here, *found) ? found->area : 0.0f;
}

} // namespace

void FireState::show(EditorState& state, double seconds) {
    if (m_burning == 0) return;
    const DVec3 eye = state.camera.position;
    std::vector<Place> near = places(m_spots, k_light_place);
    // Heard: all of it, from where most of it is.
    Vec3 toward{};
    float loud = 0.0f, outside = 0.0f;
    for (const Place& p : near) {
        const Vec3 way = narrow(p.at - eye);
        const float far_off = std::max(length(way), 1.0f);
        const float one = 0.35f * std::sqrt(p.area) / far_off;
        loud += one;
        if (far_off > 12.0f) outside += one;
        toward = toward + way * (one / far_off);
    }
    m_heard.gain = std::min(loud, 1.0f);
    if (loud > 0.0f) {
        m_heard.outside = outside / loud;
        const float one_way = std::min(length(toward) / loud, 1.0f);
        m_heard.spread = 1.0f - one_way;
        if (one_way > 1.0e-3f) m_heard.direction = normalize_or_zero(toward);
    }
    if (state.effects != nullptr) {
        // Its light: the brightest from here.
        const auto bright = [&eye](const Place& p) {
            const DVec3 d = p.at - eye;
            return static_cast<double>(p.area) / std::max(dot(d, d), 1.0);
        };
        std::stable_sort(near.begin(), near.end(), [&](const Place& a, const Place& b) { return bright(a) > bright(b); });
        for (usize i = 0; i < std::min(near.size(), k_most_lights); ++i) {
            const Place& p = near[i];
            const DVec3 d = p.at - eye;
            if (dot(d, d) > k_reach * k_reach) continue;
            world::EffectLight l;
            const float size = std::sqrt(p.area);
            l.intensity *= std::clamp(size, 0.5f, 8.0f);
            l.range *= std::clamp(size, 1.0f, 4.0f);
            l.source_radius = std::clamp(0.3f * size, 0.1f, 2.0f);
            l.shadows = i < 2;
            (void)state.effects->add_light(l, p.at, m_clock,
                                           static_cast<u64>(p.x) * 73856093ull ^ static_cast<u64>(p.y) * 19349663ull ^ static_cast<u64>(p.z) * 83492791ull);
        }
        if (seconds > 0.0) {
            // Flames off every part of it, fewer and bigger the farther (as SmokeState's puffs).
            ++m_frame;
            const float share = state.physics->destruction().amounts().effects;
            const float room = 0.45f * static_cast<float>(state.effects->smoke_births_per_frame) * std::min(share, 1.0f);
            const auto flames = [&](const Spot& s, float& across) {
                const DVec3 way = s.at - eye;
                const double far_off = std::sqrt(dot(way, way));
                if (far_off > k_reach) return 0.0f;
                const float area = std::clamp(side_of(s.half), 0.05f, 50.0f);
                across = std::max(std::clamp(0.6f * std::sqrt(area), 0.3f, 1.8f), 0.02f * static_cast<float>(far_off));
                return std::max(14.0f * area / (across * across), 3.0f) * std::min(s.heat, 1.0f) * static_cast<float>(std::min(seconds, 0.25)) / k_flame_life;
            };
            float all = 0.0f, across = 1.0f;
            for (const Spot& s : m_spots) all += s.lit ? flames(s, across) : 0.0f;
            const float thin = std::min(1.0f, 0.9f * room / std::max(all, 1.0f));
            const float wider = std::min(1.0f / std::sqrt(thin), 2.5f); // (fewer, larger: it is covered as well)
            const std::vector<Place> round = places(m_spots, k_light_place);
            for (u32 i = 0; i < m_spots.size(); ++i) {
                const Spot& s = m_spots[i];
                if (!s.lit) continue;
                const float want = flames(s, across) * thin;
                u32 seed = mix(i * 0x9E3779B9u ^ mix(m_frame));
                // (A small fire burns all over: a crate alight is never dark, whatever burns elsewhere.)
                const float least = std::clamp(3.0f / std::max(area_at(round, s.at, k_light_place), 0.1f), 0.05f, 0.8f);
                const double far_off = length(s.at - eye);
                const u32 count = static_cast<u32>(want) + (unit(seed) < want - std::floor(want) ? 1u : 0u);
                for (u32 k = 0; k < count; ++k) {
                    std::array<float, 3> r{};
                    for (float& v : r) v = 2.0f * unit(seed = mix(seed + 0x9E3779B9u)) - 1.0f;
                    render::ParticleBurst b;
                    // Off its faces, each by its area (inside it nothing of them would show).
                    const float faces[3] = {s.half.y * s.half.z, s.half.x * s.half.z, s.half.x * s.half.y};
                    float pick = unit(seed = mix(seed + 0x9E3779B9u)) * (faces[0] + faces[1] + faces[2]);
                    usize axis = 0;
                    while (axis < 2 && pick >= faces[axis]) pick -= faces[axis++];
                    r[axis] = r[axis] < 0.0f ? -1.0f : 1.0f;
                    Vec3 out{};
                    (axis == 0 ? out.x : axis == 1 ? out.y : out.z) = r[axis] * 0.25f * across;
                    b.position = s.at + wide(rotate(s.turn, Vec3{r[0] * s.half.x, r[1] * s.half.y, r[2] * s.half.z} + out));
                    const float strong = std::max(fierce(b.position, m_clock, far_off), least);
                    if (unit(seed = mix(seed + 0x9E3779B9u)) > strong) continue;
                    b.cone_degrees = 25.0f;
                    b.speed_min = 0.5f * std::sqrt(across);
                    b.speed_max = 1.5f * std::sqrt(across);
                    b.size_scale = 1.8f * across * wider * (0.5f + 1.1f * strong); // (the look's is half a metre)
                    b.seed = seed;
                    (void)state.effects->add_burst("fire", b, EffectsState::Share::smoke);
                    if (k == 0 && (seed & 15u) == 0) {
                        b.size_scale = 1.0f;
                        (void)state.effects->add_burst("embers", b, EffectsState::Share::smoke);
                    }
                }
            }
        }
    }
}

void FireState::smoke(EditorState& state, double seconds) {
    // Its smoke, from the biggest places.
    m_smoke_owed += seconds;
    if (state.smoke == nullptr || m_smoke_owed < k_smoke_seconds) return;
    m_smoke_owed = 0.0;
    std::vector<Place> columns = places(m_spots, k_smoke_place);
    std::stable_sort(columns.begin(), columns.end(), [](const Place& a, const Place& b) { return a.area > b.area; });
    if (columns.size() > k_most_smoking) columns.resize(k_most_smoking);
    std::vector<Smoking> now;
    for (const Place& p : columns) {
        const auto had = std::find_if(m_smoking.begin(), m_smoking.end(), [&p](const Smoking& s) { return s.x == p.x && s.y == p.y && s.z == p.z; });
        const u32 cloud = had != m_smoking.end() ? had->cloud : 0;
        now.push_back({p.x, p.y, p.z, state.smoke->feed(state, cloud, {p.at.x, p.top + 0.5, p.at.z}, k_smokes * p.area, static_cast<float>(1.5 * k_smoke_seconds))});
    }
    m_smoking = std::move(now);
}

void FireState::decals(const EditorState& state, float pixel, std::vector<render::Decal>& out) const {
    if (state.physics == nullptr || m_spots.empty()) return;
    // The biggest as seen, k_most_char of them.
    std::vector<std::pair<double, u32>> seen;
    for (u32 i = 0; i < m_spots.size(); ++i) {
        const Spot& s = m_spots[i];
        if (!(s.fuel < 0.99f * s.whole) || s.entity == 0) continue;
        const DVec3 to = s.at - state.camera.position;
        const double size = 2.0 * static_cast<double>(std::max({s.half.x, s.half.y, s.half.z})) / std::max(std::sqrt(dot(to, to)), 0.1);
        if (size >= 3.0 * static_cast<double>(pixel)) seen.push_back({-size, i});
    }
    if (seen.size() > k_most_char) {
        std::nth_element(seen.begin(), seen.begin() + k_most_char, seen.end());
        seen.resize(k_most_char);
    }
    for (const auto& [size, i] : seen) {
        Spot s = m_spots[i];
        const float burnt = 1.0f - s.fuel / s.whole;
        const world::Entity* e = state.scene.find(s.entity);
        if (e == nullptr || !e->visible || !place(state, s)) continue;
        // Through its thin way: both its big sides.
        render::Decal d;
        d.position = s.at;
        Vec3 h = s.half;
        if (h.x <= h.y && h.x <= h.z) {
            d.rotation = normalize(s.turn * quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 1.5707963f));
            h = {h.y, h.x, h.z};
        } else if (h.z < h.y) {
            d.rotation = normalize(s.turn * quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 1.5707963f));
            h = {h.x, h.z, h.y};
        } else {
            d.rotation = s.turn;
        }
        d.size = {2.04f * h.x, 2.0f * h.y + 0.04f, 2.04f * h.z};
        d.shape = render::DecalShape::rectangle;
        d.softness = 0.12f;
        d.base_color = {0.012f, 0.011f, 0.010f};
        d.roughness = 0.95f;
        d.opacity = std::min(0.95f, 2.5f * burnt);
        if (s.lit) d.emissive = Vec3{1.6f, 0.35f, 0.04f} * (s.heat * std::min(4.0f * burnt, 1.0f) * world::effect_flicker(0.5f, m_clock, key(s.entity, s.piece)));
        out.push_back(d);
    }
}

} // namespace giant::editor
