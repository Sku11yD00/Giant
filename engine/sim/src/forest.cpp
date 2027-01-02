#include "giant/sim/forest.h"

#include <algorithm>
#include <utility>
#include <iterator>
#include <cmath>
#include <limits>
#include <tuple>
#include <unordered_map>

namespace giant::sim {

namespace {

constexpr float k_pi = 3.14159265358979f;
// A log's spin dies away in a second or two on level ground (a capsule has no rolling friction:
// it rolled for half a minute, drawn anew, its shadow too, every frame); down a slope it still rolls.
constexpr float k_log_spin_damping = 0.6f;
// Of a falling tree's spin about its own length, what a step takes off (above a slow turn, left be).
constexpr float k_trunk_spin_drag = 0.5f;
constexpr float k_trunk_spin_left = 0.2f; // radians a second
// Shown as lying still: for k_shown_still fixed steps no end of it got k_unseen metres from where it was. In a heap some
// tremble by less for a long while, and what is shown moving has its shadows drawn anew each frame.
constexpr double k_unseen = 0.005;
constexpr u64 k_shown_still = 30;
constexpr float k_lying = 0.7f;           // (its way up, along its trunk, under this: none is left it)
constexpr float k_log_roll_drag = 1.0f;  // m/s a second: what bark on the ground takes off a rolling log (it stops on slopes under about 9 degrees)
// And what the branches of a lying tree, pressed into the ground, take off its slow rocking: m/s a second at its
// tip, where its weight gives one propped at an end about 15 as it goes down. So it comes to rest a little out of
// balance, where a smooth pole rocks and creeps on for half a minute.
constexpr float k_rock_drag = 3.5f;
constexpr float k_rocking = 2.0f; // m/s at its tip: faster, it is falling or struck, and left alone
constexpr float k_gravity = 9.81f;
constexpr float k_break_swing = 0.5f;   // radians a second: a broken trunk's two parts, each its way
constexpr u64 k_dust_wait = 180;       // fixed steps (3 s) between two puffs of one falling tree
constexpr float k_tip_bounce = 0.12f;  // of its speed: a tree tipped over with no body springs back as it lands
constexpr u64 k_most_turns = 8;         // fixed steps made up for at once, letting struck trees fall
constexpr float k_down = 0.35f;        // of upright: a falling trunk past this is all but down
constexpr float k_told_landing = 0.35f; // of a flat landing: heard (a tree tipped off its foot, landing)

// The trunk's axis: the foot's up.
Vec3 axis_of(const world::Transform& at) {
    const Vec3 up = normalize_or_zero(rotate(at.rotation, Vec3{0.0f, 1.0f, 0.0f}));
    return up == Vec3{} ? Vec3{0.0f, 1.0f, 0.0f} : up;
}

// The trunk along its axis: from `from` to `from + length` metres above
// the foot. Its foot end starts half a radius up (out of the ground on a
// slope, so a falling trunk does not start buried), past what is buried.
struct Span {
    float from = 0.0f;
    float length = 0.0f;
};
Span span_of(const TreeSpot& s) {
    Span out;
    out.from = std::max(0.0f, s.buried) + 0.5f * s.trunk_radius;
    out.length = std::max(s.height - out.from, 2.0f * s.trunk_radius + 0.01f);
    return out;
}

// How fast a felled tree starts tipping (radians a second): a harder blow
// throws it over faster.
// A taller one tips slower, by the root of its height as it falls: at a small tree's rate the middle of one of
// 28 m would leave at 20 m/s, and the tree come down that many metres from its stump.
float tip_rate(float taken, float strength, float height) {
    constexpr float full = 12.0f; // metres: up to here at the whole rate
    return std::clamp(0.4f * taken / std::max(strength, 1.0f), 0.4f, 1.5f) * std::sqrt(full / std::max(height, full));
}

// A tree's own way of breaking, 0.7 to 1.5, by where it stands (so the same on every machine).
float own_way(const TreeSpot& s, u64 salt) {
    u64 h = static_cast<u64>(std::llround(s.at.position.x * 100.0)) * 0x9E3779B97F4A7C15ull ^
            static_cast<u64>(std::llround(s.at.position.z * 100.0)) * 0xC2B2AE3D27D4EB4Full ^ salt;
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 32;
    return 0.7f + 0.8f * static_cast<float>(h & 0xffffu) / 65535.0f;
}

// How fast its top comes down, tipping about its foot.
float landing_speed(const TreeSpot& s) { return std::sqrt(3.0f * k_gravity * std::max(s.height, 0.0f)); }

bool finite(const DVec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

bool before(world::CellCoord a, world::CellCoord b) { return std::tie(a.x, a.z) < std::tie(b.x, b.z); }

void tell_landed(BreakEvents& breaks, const TreeSpot& spot, const DVec3& point, float impulse) {
    BreakEvent e;
    e.kind = BreakKind::landed;
    e.surface = world::Surface::wood;
    e.at = point;
    e.spread = std::clamp(0.1f * spot.height, 0.3f, 4.0f);
    e.size = 0.15f * spot.height;
    e.impulse = impulse;
    breaks.add(e);
}

} // namespace

Forest::Forest(PhysicsWorld& physics, const ForestSettings& settings) : m_physics(physics), m_settings(settings) {
    m_physics.after_fixed_step = [this] {
        ++m_fixed_steps;
        for (auto& [body, f] : m_falling) feel(body, f);
        hold_rolls();
        for (Tip& t : m_tips) advance(t);
    };
}

Forest::~Forest() {
    m_physics.after_fixed_step = nullptr;
    clear();
}

double Forest::distance(world::CellCoord cell, const DVec3& camera) const {
    const double x = (cell.x + 0.5) * world::k_cell_size - camera.x;
    const double z = (cell.z + 0.5) * world::k_cell_size - camera.z;
    return std::sqrt(x * x + z * z);
}

bool Forest::wants(world::CellCoord cell, const DVec3& camera) const {
    return distance(cell, camera) <= m_settings.radius + world::k_cell_size;
}

u64 Forest::serial(world::CellCoord cell) const {
    const auto it = m_cells.find(cell);
    return it == m_cells.end() ? 0 : it->second.serial;
}

u32 Forest::fallen_in(world::CellCoord cell) const {
    const auto it = m_cells.find(cell);
    return it == m_cells.end() ? 0 : it->second.fallen + it->second.due;
}

std::vector<world::CellCoord> Forest::cells() const {
    std::vector<world::CellCoord> out;
    out.reserve(m_cells.size());
    for (const auto& [coord, cell] : m_cells) out.push_back(coord);
    std::sort(out.begin(), out.end(), before);
    return out;
}

bool Forest::waiting() const {
    if (!m_doomed.empty()) return true; // bodies of trees gone still in the world
    if (m_trunks >= m_settings.max_trunks) return false; // as many as may stand
    for (const auto& [coord, cell] : m_cells) {
        if (cell.next < cell.trees.size() && wants(coord, m_camera)) return true;
    }
    return false;
}

void Forest::redraw(world::CellCoord cell) {
    if (m_redraw_set.insert(cell).second) m_redraw.push_back(cell);
}

BodyDesc Forest::trunk(const TreeSpot& s, Motion motion, float cut, float top) const {
    Span sp = span_of(s);
    if (cut > sp.from || top > 0.0f) { // chopped or broken: the trunk above the cut (up to the break)
        sp.from = std::max(sp.from, cut);
        sp.length = std::max((top > 0.0f ? top : s.height) - sp.from, 2.0f * s.trunk_radius + 0.01f);
    }
    const float r = s.trunk_radius;
    BodyDesc d;
    d.parts.push_back({CapsuleShape{0.5f * sp.length - r, r}, Vec3{0.0f, sp.from + 0.5f * sp.length, 0.0f}, Quat{}});
    d.motion = motion;
    d.position = s.at.position;
    d.rotation = s.at.rotation;
    const float volume = k_pi * r * r * (sp.length - 2.0f * r) + (4.0f / 3.0f) * k_pi * r * r * r;
    d.mass = std::max(1.0f, m_settings.density * volume);
    d.friction = 0.9f;
    d.restitution = 0.05f;
    // The crown: about the trunk's length a tree is far harder to spin than its trunk alone, a
    // thin capsule that a glancing touch set turning three times a second (the owner's machine,
    // 2026-12-22: 20 radians a second seen in a felled wood, with the drag of settle() on).
    // As a disc of the trunk's mass, an eighth of the tree's height in radius.
    const float crown = 0.125f * std::max(s.height, 8.0f * r);
    d.extra_inertia = Vec3{0.0f, 0.5f * d.mass * crown * crown, 0.0f};
    return d;
}

void Forest::drop_bodies(world::CellCoord coord, Cell& cell) {
    std::vector<BodyId> moving; // removed now: a falling body left behind would keep moving undrawn
    for (Tree& t : cell.trees) {
        if (t.body == k_no_body) continue;
        m_by_body.erase(t.body);
        if (m_falling.erase(t.body) > 0) {
            moving.push_back(t.body);
        } else {
            m_doomed.push_back(t.body);
        }
        t.body = k_no_body;
    }
    m_physics.remove_many(moving);
    m_trunks -= cell.trunks;
    cell.trunks = 0;
    cell.next = 0;
    if (cell.fallen > 0) {
        m_fallen_count -= cell.fallen;
        cell.fallen = 0;
        for (Tree& t : cell.trees) {
            if (t.laid) --m_laid;
            if (t.kept) --m_kept;
            t.fallen = false;
            t.laid = false;
            t.tipping = false;
            t.kept = false;
            t.broken = 0.0f;
        }
        m_fallen.erase(coord);
        redraw(coord);
    }
}

void Forest::drop_trunks(Cell& cell) {
    for (Tree& t : cell.trees) {
        if (t.fallen || t.body == k_no_body) continue;
        m_doomed.push_back(t.body);
        m_by_body.erase(t.body);
        t.body = k_no_body;
    }
    m_trunks -= cell.trunks;
    cell.trunks = 0;
    cell.next = 0;
}

void Forest::set_cell(world::CellCoord coord, u64 serial, std::vector<TreeSpot> trees,
                      std::vector<world::KeptTree> records) {
    // Fallen trees whose spot the new placement keeps (the same point,
    // standing where it stood: the ground under it dented, a cell placed
    // again for other trees) stay fallen, where they lie.
    struct Kept {
        u32 point = 0;
        BodyId body = k_no_body;
        bool laid = false;
        world::Transform at;
        bool record = false; // as the scene's kept damage says
        float broken = 0.0f; // Tree::broken
        world::Transform butt{}; // a record's lower trunk, where it lies
        u32 old = ~0u;       // its index among the old cell's trees
        double sunk = 0.0;   // with no body: how far the ground under it moved
    };
    std::vector<Kept> kept;
    // The new spots by where they stand (to the centimetre): point
    // numbers move when a dent adds or takes another layer's points.
    const auto key = [](double x, double z) {
        return (static_cast<u64>(std::llround(x * 100.0)) * 0x9E3779B97F4A7C15ull) ^ static_cast<u64>(std::llround(z * 100.0));
    };
    std::unordered_multimap<u64, usize> by_place;
    const auto index = [&] {
        if (!by_place.empty() || trees.empty()) return;
        by_place.reserve(trees.size());
        for (usize k = 0; k < trees.size(); ++k) by_place.emplace(key(trees[k].at.position.x, trees[k].at.position.z), k);
    };
    // The spot standing at (x, z), as big (null: none).
    const auto spot_at = [&](double x, double z, float height, float trunk_radius,
                             const Vec3* scale) -> const TreeSpot* {
        const auto [from, to] = by_place.equal_range(key(x, z));
        for (auto m = from; m != to; ++m) {
            const TreeSpot& n = trees[m->second];
            if (std::fabs(n.at.position.x - x) <= 0.01 && std::fabs(n.at.position.z - z) <= 0.01 &&
                (scale == nullptr || n.at.scale == *scale) && n.height == height && n.trunk_radius == trunk_radius) {
                return &n;
            }
        }
        return nullptr;
    };
    // Notches and stumps of trees the new placement keeps where they stood.
    struct OldChop {
        Chop chop;
        TreeSpot spot;
    };
    std::vector<OldChop> old_chops;
    std::vector<Log> old_logs;                 // theirs: kept with a chop kept
    std::vector<std::pair<u32, u32>> chop_now; // a kept chop's tree index: old, new
    // Trees struck and still to fall (the stomp that struck them dents the ground: this very call).
    std::vector<std::pair<Topple, TreeSpot>> old_due;
    std::vector<std::pair<Tip, TreeSpot>> old_tips; // and those tipping over
    if (const auto it = m_cells.find(coord); it != m_cells.end()) {
        Cell& old = it->second;
        for (const Topple& t : take_due(coord, old)) old_due.push_back({t, old.trees[t.index].spot});
        std::erase_if(m_tips, [&](const Tip& t) {
            if (!(t.cell == coord)) return false;
            if (old.trees[t.index].tipping) old_tips.push_back({t, old.trees[t.index].spot});
            return true;
        });
        for (const Chop& c : old.chops) old_chops.push_back({c, old.trees[c.index].spot});
        old_logs = std::move(old.logs);
        old.logs.clear();
        const auto lying = m_fallen.find(coord);
        if (old.fallen > 0 && lying != m_fallen.end()) {
            index();
            for (Tree& t : old.trees) {
                // (Kept ones lie by their records alone: one taken away stands.)
                if (!t.fallen || t.kept) continue;
                const auto at = std::lower_bound(lying->second.trees.begin(), lying->second.trees.end(), t.spot.point,
                                                 [](const FallenTree& a, u32 p) { return a.point < p; });
                if (at == lying->second.trees.end() || at->point != t.spot.point) continue;
                // The same tree: where it stood, as big (another model: stands up anew).
                const TreeSpot* same = spot_at(t.spot.at.position.x, t.spot.at.position.z, t.spot.height,
                                               t.spot.trunk_radius, &t.spot.at.scale);
                if (same == nullptr) continue;
                world::Transform lies = at->at;
                // With no body (laid, or refused one), it moves with the ground under its foot.
                const double sunk = same->at.position.y - t.spot.at.position.y;
                if (t.body == k_no_body) lies.position.y += sunk;
                kept.push_back({same->point, t.body, t.laid, lies, false, t.broken, {}, static_cast<u32>(&t - old.trees.data()), sunk});
                // Out of the old cell, so dropping it leaves this one be.
                if (t.body != k_no_body) m_by_body.erase(t.body);
                t.body = k_no_body;
            }
        }
        drop_bodies(coord, old); // (the kept ones' bodies are not the old cell's now: left as they are)
    }
    // The scene's kept damage: the trees it names lie as it says, with no
    // body (one fallen there now gives its place: the record is what stays).
    if (!records.empty()) {
        index();
        for (const world::KeptTree& r : records) {
            const TreeSpot* same = spot_at(r.x, r.z, r.height, r.trunk_radius, nullptr);
            if (same == nullptr) continue;
            world::Transform lies;
            lies.position = r.position;
            lies.rotation = r.rotation;
            lies.scale = r.scale;
            world::Transform butt = lies;
            butt.position = r.butt_position;
            butt.rotation = r.butt_rotation;
            const auto carried = std::find_if(kept.begin(), kept.end(), [&](const Kept& k) { return k.point == same->point; });
            if (carried != kept.end()) {
                if (carried->record) continue; // two records on one spot: the first
                if (carried->body != k_no_body) {
                    m_falling.erase(carried->body);
                    m_doomed.push_back(carried->body);
                }
                *carried = {same->point, k_no_body, true, lies, true, r.broken, butt};
            } else {
                kept.push_back({same->point, k_no_body, true, lies, true, r.broken, butt});
            }
        }
    }
    Cell& cell = m_cells[coord];
    cell = Cell{};
    cell.serial = serial;
    cell.records = std::move(records);
    cell.trees.reserve(trees.size());
    for (TreeSpot& s : trees) {
        Tree& t = cell.trees.emplace_back();
        t.spot = s;
        cell.reach = std::max(cell.reach, s.height + s.trunk_radius);
    }
    if (!old_due.empty()) {
        index();
        for (auto& [t, spot] : old_due) {
            const TreeSpot* same = spot_at(spot.at.position.x, spot.at.position.z, spot.height, spot.trunk_radius, &spot.at.scale);
            if (same == nullptr) continue;
            t.index = static_cast<u32>(same - trees.data());
            hold(t, 0);
        }
    }
    if (!old_chops.empty()) {
        index();
        for (const OldChop& o : old_chops) {
            const TreeSpot* same = spot_at(o.spot.at.position.x, o.spot.at.position.z, o.spot.height, o.spot.trunk_radius,
                                           &o.spot.at.scale);
            Chop c = o.chop;
            if (same == nullptr) {
                drop_stump(c);
                continue;
            }
            chop_now.push_back({c.index, static_cast<u32>(same - trees.data())});
            c.index = chop_now.back().second;
            // The ground under it moved (a crater, a raised road): its stump goes there with it,
            // its body made again by a sync.
            if (same->at.position != o.spot.at.position || same->at.rotation != o.spot.at.rotation) {
                drop_stump(c);
                c.stump_refused = false;
            }
            cell.chops.push_back(c);
        }
        // (A felled one stays so only while its top lies fallen below: checked once that is known.)
    }
    // Kept damage of trees chopped down: their stumps (and their tops, cut into logs, not drawn).
    std::unordered_map<u32, usize> chop_known; // (a wood snapped whole is thousands: not looked for one by one)
    for (usize k = 0; k < cell.chops.size(); ++k) chop_known.emplace(cell.chops[k].index, k);
    for (const world::KeptTree& r : cell.records) {
        if (!(r.cut > 0.0f)) continue;
        index();
        const TreeSpot* same = spot_at(r.x, r.z, r.height, r.trunk_radius, nullptr);
        if (same == nullptr) continue;
        const u32 i = static_cast<u32>(same - trees.data());
        const auto [known, fresh] = chop_known.try_emplace(i, cell.chops.size());
        if (fresh) cell.chops.emplace_back();
        Chop& c = cell.chops[known->second];
        if (!fresh && c.felled) continue;
        // (One only notched since: the record says it is down.)
        c.index = i;
        c.taken = chop_health(*same);
        c.cut = r.cut;
        c.felled = true;
        c.logged = r.logged;
        c.snapped = r.snapped;
        c.felled_at = m_steps;
    }
    std::sort(cell.chops.begin(), cell.chops.end(), [](const Chop& x, const Chop& y) { return x.index < y.index; });
    std::unordered_map<u32, std::pair<u32, double>> broken_now; // a kept broken tree's index: old, new (and Kept::sunk)
    const auto finish_chops = [&] {
        std::erase_if(cell.chops, [&](Chop& c) {
            const bool gone = c.felled && !cell.trees[c.index].fallen;
            if (gone) drop_stump(c);
            return gone;
        });
        show_chops(coord, cell);
        // Logs stay with a tree kept chopped down; the rest go.
        std::vector<BodyId> now;
        for (Log& l : old_logs) {
            if (l.butt) { // (stays with its tree, whatever felled that)
                if (const auto to = broken_now.find(l.tree); to != broken_now.end()) {
                    l.tree = to->second.first;
                    if (l.body == k_no_body) l.at.position.y += to->second.second;
                    cell.logs.push_back(l);
                    continue;
                }
            }
            const auto moved = std::find_if(chop_now.begin(), chop_now.end(), [&](const auto& m) { return m.first == l.tree; });
            const auto chop = moved == chop_now.end()
                                  ? cell.chops.end()
                                  : std::find_if(cell.chops.begin(), cell.chops.end(),
                                                 [&](const Chop& c) { return c.index == moved->second && c.logged; });
            if (chop != cell.chops.end() && !l.butt) {
                l.tree = moved->second;
                cell.logs.push_back(l);
                continue;
            }
            if (l.body == k_no_body) continue;
            m_by_log.erase(l.body);
            const std::optional<BodyState> st = m_physics.state(l.body);
            (st && st->active ? now : m_doomed).push_back(l.body);
        }
        old_logs.clear();
        m_physics.remove_many(now);
        std::sort(cell.logs.begin(), cell.logs.end(),
                  [](const Log& x, const Log& y) { return std::tie(x.tree, x.index) < std::tie(y.tree, y.index); });
        show_logs(coord, cell);
    };
    for (auto& [t, spot] : old_tips) { // (their trees are among the kept)
        index();
        const TreeSpot* same = spot_at(spot.at.position.x, spot.at.position.z, spot.height, spot.trunk_radius, &spot.at.scale);
        if (same == nullptr) continue;
        t.index = static_cast<u32>(same - trees.data());
        cell.trees[t.index].tipping = true;
        m_tips.push_back(t);
    }
    if (kept.empty()) {
        finish_chops();
        return;
    }
    std::sort(kept.begin(), kept.end(), [](const Kept& x, const Kept& y) { return x.point < y.point; });
    FallenCell& f = m_fallen[coord];
    f.serial = serial;
    f.trees.clear();
    usize k = 0;
    for (const Kept& kp : kept) {
        while (k < cell.trees.size() && cell.trees[k].spot.point < kp.point) ++k;
        if (k == cell.trees.size() || cell.trees[k].spot.point != kp.point || cell.trees[k].fallen) {
            if (kp.body != k_no_body) { // (two kept on one spot: the second goes)
                m_falling.erase(kp.body);
                m_doomed.push_back(kp.body);
            }
            continue;
        }
        Tree& t = cell.trees[k];
        not_due(cell, t); // (a record's: down now)
        t.fallen = true;
        t.laid = kp.laid;
        t.kept = kp.record;
        if (t.kept) {
            t.tipping = false; // (down now)
            // (A notch it had is gone with it, unless it is down at one.)
            std::erase_if(cell.chops, [&](const Chop& c) { return c.index == k && !c.felled; });
        }
        if (kp.record) ++m_kept;
        t.body = kp.body;
        if (kp.body != k_no_body) m_by_body[kp.body] = {coord, static_cast<u32>(k)};
        ++cell.fallen;
        ++m_fallen_count;
        if (kp.laid) ++m_laid;
        float cut = 0.0f;
        bool logged = false, snapped = false;
        // (In order by now, both.)
        const auto c = std::lower_bound(cell.chops.begin(), cell.chops.end(), k, [](const Chop& a, usize i) { return a.index < i; });
        if (c != cell.chops.end() && c->index == k && c->felled) {
            cut = c->cut;
            logged = c->logged;
            snapped = c->snapped;
        }
        FallenTree& entry = f.trees.emplace_back(FallenTree{kp.point, kp.at, cut, logged, snapped});
        if (kp.broken > 0.0f && !logged) {
            t.broken = kp.broken;
            entry.broken = kp.broken;
            if (kp.record) {
                Log& l = cell.logs.emplace_back();
                l.tree = static_cast<u32>(k);
                l.butt = true;
                l.at = kp.butt;
            } else {
                broken_now[kp.old] = {static_cast<u32>(k), kp.sunk};
            }
        }
    }
    finish_chops();
    redraw(coord);
}

void Forest::remove_cell(world::CellCoord coord) {
    const auto it = m_cells.find(coord);
    if (it == m_cells.end()) return;
    take_due(coord, it->second);
    std::erase_if(m_tips, [&](const Tip& t) { return t.cell == coord; });
    drop_bodies(coord, it->second);
    for (Chop& c : it->second.chops) drop_stump(c);
    std::vector<BodyId> now;
    drop_logs(it->second, k_all_trees, now);
    m_physics.remove_many(now);
    m_cells.erase(it);
    m_chopped.erase(coord);
}

void Forest::sync(const DVec3& camera) { sync(camera, m_settings.trunks_per_sync); }

void Forest::flush(const DVec3& camera) { sync(camera, std::numeric_limits<u32>::max()); }

void Forest::sync(const DVec3& camera, u32 budget) {
    m_camera = camera;
    // Bodies no tree has now go first (within the budget).
    if (!m_doomed.empty()) {
        const usize n = std::min<usize>(m_doomed.size(), budget);
        m_physics.remove_many(std::span<const BodyId>(m_doomed.data() + m_doomed.size() - n, n));
        m_doomed.resize(m_doomed.size() - n);
        budget -= static_cast<u32>(n);
    }
    std::vector<std::pair<double, world::CellCoord>> near;
    std::vector<std::pair<double, world::CellCoord>> holding; // cells with trunks, by distance
    std::vector<world::CellCoord> forget;
    const double reach = m_settings.radius + world::k_cell_size;
    for (auto& [coord, cell] : m_cells) {
        const double d = distance(coord, camera);
        if (d > reach + world::k_cell_size) {
            // Far: its standing trunks go (fallen ones stay where they lie).
            drop_trunks(cell);
            if (cell.trunks == 0 && cell.fallen == 0 && cell.due == 0 && cell.chops.empty()) forget.push_back(coord);
            continue;
        }
        if (cell.trunks > 0) holding.push_back({d, coord});
        if (d <= reach && cell.next < cell.trees.size()) near.push_back({d, coord});
        if (d <= reach) {
            // Stumps of trees chopped down far off, or kept with the scene: their bodies now.
            for (Chop& c : cell.chops) {
                if (budget == 0) break;
                if (!c.felled || c.stump != k_no_body || c.stump_refused) continue;
                make_stump(cell, c);
                --budget;
            }
        }
    }
    for (const world::CellCoord c : forget) {
        take_due(c, m_cells.at(c));
        m_cells.erase(c);
    }
    const auto by_distance = [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : before(a.second, b.second);
    };
    std::sort(near.begin(), near.end(), by_distance);
    std::sort(holding.begin(), holding.end(), by_distance);
    std::vector<BodyDesc> descs;
    std::vector<u32> which;
    for (const auto& [d, coord] : near) {
        if (budget == 0) break;
        // Full: the farthest cell's trunks make room, if it is farther.
        while (m_trunks >= m_settings.max_trunks && !holding.empty() && holding.back().first > d) {
            drop_trunks(m_cells.at(holding.back().second));
            holding.pop_back();
        }
        Cell& cell = m_cells.at(coord);
        descs.clear();
        which.clear();
        while (cell.next < cell.trees.size() && budget > 0 && m_trunks + descs.size() < m_settings.max_trunks) {
            const u32 i = static_cast<u32>(cell.next++);
            const Tree& t = cell.trees[i];
            if (t.fallen || t.body != k_no_body) continue;
            descs.push_back(trunk(t.spot, Motion::fixed));
            which.push_back(i);
            --budget;
        }
        const std::vector<BodyId> ids = m_physics.add_many(descs);
        for (usize k = 0; k < ids.size(); ++k) {
            if (ids[k] == k_no_body) {
                ++m_refused;
                continue;
            }
            cell.trees[which[k]].body = ids[k];
            m_by_body[ids[k]] = {coord, which[k]};
            ++cell.trunks;
            ++m_trunks;
        }
        if (m_trunks >= m_settings.max_trunks && (holding.empty() || holding.back().first <= d)) break;
    }
}

Vec3 Forest::across_of(const world::Transform& at, const Vec3& away) {
    const Vec3 axis = axis_of(at);
    Vec3 across = normalize_or_zero(away - axis * dot(away, axis));
    if (across == Vec3{}) {
        across = normalize_or_zero(cross(axis, Vec3{0.0f, 0.0f, 1.0f}));
        if (across == Vec3{}) across = Vec3{1.0f, 0.0f, 0.0f};
    }
    return across;
}

void Forest::hold(const Topple& t, usize starting) {
    Cell& cell = m_cells.at(t.cell);
    Tree& tree = cell.trees[t.index];
    if (tree.fallen || !(t.taken > tree.due)) return; // (waiting already, struck as hard)
    if (!(tree.due > 0.0f)) {
        if (m_fallen_count - m_kept + starting + m_waiting >= m_settings.max_fallen) {
            ++m_shrugged; // (its turn would never come)
            return;
        }
        ++cell.due;
        ++m_waiting;
    }
    tree.due = t.taken;
    // (Struck harder while it waits: the weaker entry is passed over when its turn comes.)
    m_due.push_back(t);
}

void Forest::not_due(Cell& cell, Tree& tree) {
    if (tree.due > 0.0f) {
        --cell.due;
        --m_waiting;
    }
    tree.due = 0.0f;
}

std::vector<Forest::Topple> Forest::take_due(world::CellCoord coord, Cell& cell) {
    std::vector<Topple> out;
    if (m_due.empty()) return out;
    // (Also with none waiting: stale entries of the cell may not outlive its trees.)
    usize at = 0, sorted = m_due_sorted;
    std::erase_if(m_due, [&](const Topple& t) {
        const bool in_order = at++ < m_due_sorted;
        if (!(t.cell == coord)) return false;
        if (in_order) --sorted;
        Tree& tree = cell.trees[t.index];
        if (!tree.fallen && t.taken == tree.due) {
            out.push_back(t);
            tree.due = 0.0f;
        }
        return true;
    });
    m_waiting -= std::exchange(cell.due, 0u);
    m_due_sorted = sorted;
    return out;
}

void Forest::next_due(std::vector<Topple>& topples, std::vector<Topple>& tips) {
    // As many turns as fixed steps ran (none between two: a wood goes down as fast at any frame rate).
    const usize turns = static_cast<usize>(std::min<u64>(m_fixed_steps - m_due_step, k_most_turns));
    m_due_step = m_fixed_steps;
    if (m_due.empty() || turns == 0) return;
    if (m_due_sorted < m_due.size()) { // the hardest last: taken off the end
        const auto weaker = [](const Topple& a, const Topple& b) {
            return std::tie(a.taken, b.cell.x, b.cell.z, b.index) < std::tie(b.taken, a.cell.x, a.cell.z, a.index);
        };
        const auto added = m_due.begin() + static_cast<std::ptrdiff_t>(m_due_sorted);
        std::sort(added, m_due.end(), weaker);
        std::inplace_merge(m_due.begin(), added, m_due.end(), weaker);
        m_due_sorted = m_due.size();
    }
    const usize had = topples.size();
    for (; !m_due.empty(); m_due.pop_back()) {
        Topple t = m_due.back();
        Cell& cell = m_cells.at(t.cell);
        Tree& tree = cell.trees[t.index];
        if (tree.fallen || t.taken != tree.due) continue;
        // As a body while there is room for one; past that, or with no trunk body to start from, tipped over.
        const bool body = tree.body != k_no_body && m_falling.size() + topples.size() < m_settings.max_falling;
        if (body ? topples.size() - had >= turns * m_settings.topples_per_step : tips.size() >= turns * m_settings.tips_per_step) break;
        t.snap = snaps(cell, t.index, t.taken);
        t.cut = t.snap ? tree.spot.chop_at : 0.0f;
        (body ? topples : tips).push_back(t);
        not_due(cell, tree);
    }
    m_due_sorted = m_due.size();
}

world::Transform Forest::tipped(const world::Transform& foot, const Vec3& turn, float angle) {
    world::Transform at = foot;
    at.rotation = normalize(quat_from_axis_angle(turn, angle) * foot.rotation);
    return at;
}

void Forest::advance(Tip& t) {
    // A rod about its foot: 3/2 g sin(angle) / height.
    constexpr float k_step = static_cast<float>(PhysicsWorld::k_step_seconds);
    t.was = t.angle;
    if (t.landed && t.rate == 0.0f) return;
    t.rate += 1.5f * k_gravity * std::sin(t.angle) / t.height * k_step;
    t.angle += t.rate * k_step;
    if (t.angle < t.end) return;
    t.angle = t.end;
    t.rate = t.landed ? 0.0f : -k_tip_bounce * t.rate; // springs back a little, once
    t.landed = true;
}

void Forest::show_tips() {
    if (m_tips.empty()) return;
    std::vector<Break> landing_hard;
    const float between = m_settings.smooth ? static_cast<float>(m_physics.step_fraction()) : 1.0f;
    std::erase_if(m_tips, [&](Tip& t) {
        const auto found = m_cells.find(t.cell);
        if (found == m_cells.end() || t.index >= found->second.trees.size()) return true;
        Tree& tree = found->second.trees[t.index];
        FallenTree* const entry = tree.tipping ? lying(t.cell, tree) : nullptr;
        if (entry == nullptr) { // (stood up again, or gone)
            tree.tipping = false;
            return true;
        }
        const bool still = t.landed && t.rate == 0.0f && t.was == t.angle;
        entry->at = tipped(tree.spot.at, t.turn, still ? t.end : t.was + (t.angle - t.was) * between);
        entry->moving = !still;
        redraw(t.cell);
        if (t.landed && !t.told) {
            t.told = true;
            const TreeSpot& s = tree.spot;
            const Vec3 along = axis_of(entry->at);
            const Vec3 mid = along * (0.5f * s.height);
            if (m_breaks != nullptr) tell_landed(*m_breaks, s, s.at.position + DVec3{mid.x, mid.y, mid.z}, landing(s));
            if (m_dust != nullptr) {
                const float r = std::clamp(0.25f * s.height, 2.0f, 8.0f);
                m_dust->emit(s.at.position + DVec3{mid.x, mid.y + 0.3 * r, mid.z}, r, 0.5f / r, k_dust_earth, DustSource::tree, 0.3f * r);
            }
        }
        if (!still) return false;
        tree.tipping = false;
        if (const float stands = withstands(tree.spot); landing(tree.spot) >= stands) {
            landing_hard.push_back({t.cell, t.index, landing(tree.spot) / stands});
        }
        return true;
    });
    if (!landing_hard.empty()) break_up(landing_hard);
}

void Forest::torn_up(const TreeSpot& spot) {
    // At its foot.
    const float r = std::clamp(0.2f * spot.height, 1.5f, 6.0f);
    m_dust->emit(spot.at.position + DVec3{0.0, 0.5 * r, 0.0}, r, 0.6f / r, k_dust_earth, DustSource::ground, 0.5f * r);
}

usize Forest::topple(std::vector<Topple>& topples, usize most, bool rest_later) {
    // A tree struck twice: by the hardest blow. Then the hardest blows first.
    std::sort(topples.begin(), topples.end(), [](const Topple& a, const Topple& b) {
        return std::tie(a.cell.x, a.cell.z, a.index, b.taken) < std::tie(b.cell.x, b.cell.z, b.index, a.taken);
    });
    topples.erase(std::unique(topples.begin(), topples.end(),
                              [](const Topple& a, const Topple& b) { return a.cell == b.cell && a.index == b.index; }),
                  topples.end());
    std::stable_sort(topples.begin(), topples.end(), [](const Topple& a, const Topple& b) { return a.taken > b.taken; });
    std::vector<BodyDesc> descs;
    std::vector<const Topple*> felled;
    std::vector<BodyId> gone;
    for (const Topple& t : topples) {
        Cell& cell = m_cells.at(t.cell);
        Tree& tree = cell.trees[t.index];
        if (tree.fallen || tree.body == k_no_body) continue;
        const bool full = m_fallen_count - m_kept + descs.size() >= m_settings.max_fallen;
        if (full || descs.size() >= most || m_falling.size() + descs.size() >= m_settings.max_falling) {
            if (rest_later && !full) {
                hold(t, descs.size());
            } else {
                ++m_shrugged;
            }
            continue;
        }
        not_due(cell, tree);
        const Vec3 axis = axis_of(tree.spot.at);
        const Vec3 across = across_of(tree.spot.at, t.away);
        const float rate = tip_rate(t.taken, tree.spot.strength, tree.spot.height);
        const Span sp = span_of(tree.spot);
        BodyDesc d = trunk(tree.spot, Motion::dynamic, t.cut);
        // Turning about its foot (chopped: about the cut): the axis tips
        // toward `across`, its middle moving that way.
        d.angular_velocity = cross(axis, across) * rate;
        d.linear_velocity = t.cut > sp.from ? across * (rate * 0.5f * std::max(tree.spot.height - t.cut, 0.0f))
                                            : across * (rate * (sp.from + 0.5f * sp.length));
        descs.push_back(d);
        felled.push_back(&t);
        gone.push_back(tree.body);
        m_by_body.erase(tree.body);
        tree.body = k_no_body;
    }
    // The standing trunks go first: a body made inside a fixed one is thrown out of it.
    m_physics.remove_many(gone);
    const std::vector<BodyId> ids = m_physics.add_many(descs);
    std::vector<Topple> snapped;
    for (usize k = 0; k < felled.size(); ++k) {
        const Topple& t = *felled[k];
        if (t.snap) snapped.push_back(t);
        Cell& cell = m_cells.at(t.cell);
        Tree& tree = cell.trees[t.index];
        tree.fallen = true;
        tree.body = ids[k];
        --cell.trunks;
        --m_trunks;
        ++cell.fallen;
        ++m_fallen_count;
        if (ids[k] == k_no_body) {
            ++m_refused; // gone, drawn where it stood
        } else {
            m_by_body[ids[k]] = {t.cell, t.index};
            m_falling[ids[k]] = {};
        }
        if (!(t.cut > 0.0f)) forget_notch(t.cell, cell, t.index);
        FallenCell& f = m_fallen[t.cell];
        f.serial = cell.serial;
        const FallenTree entry{tree.spot.point, tree.spot.at, t.cut, false, t.snap};
        if (t.snap || !(t.cut > 0.0f)) tell_felled(tree.spot, t.cut, t.snap);
        const auto at = std::lower_bound(f.trees.begin(), f.trees.end(), entry.point,
                                         [](const FallenTree& a, u32 p) { return a.point < p; });
        f.trees.insert(at, entry);
        redraw(t.cell);
        if (m_dust != nullptr) {
            if (t.cut > 0.0f) continue; // (chopped: no earth torn up; dust where it lands)
            torn_up(tree.spot);
        }
    }
    if (!snapped.empty()) leave_stumps(snapped, true);
    return felled.size();
}

Forest::Lie Forest::lies(const TreeSpot& spot, const Vec3& away) const {
    const world::Transform& foot = spot.at;
    const Vec3 axis = axis_of(foot);
    const Vec3 across = across_of(foot, away);
    const float h = std::max(spot.height, 0.1f);
    // Tipped about its foot until its top is on what is under it there
    // (past standing trunks: they would be struck too), lying no
    // flatter than a little past level and no steeper than half up.
    float tip = 0.5f * k_pi;
    const Vec3 over = across * (0.95f * h) + Vec3{0.0f, h, 0.0f};
    const DVec3 from = foot.position + DVec3{over.x, over.y, over.z};
    // Fixed bodies only (what falls would leave it in the air), past standing trunks.
    PhysicsWorld::RayFilter filter;
    filter.fixed_only = true;
    filter.accept = [this](BodyId body, u64) { return !m_by_body.contains(body); };
    if (const std::optional<RayHit> hit = m_physics.raycast(from, {0.0f, -1.0f, 0.0f}, 2.0 * h + 50.0, filter)) {
        const DVec3 d = hit->point - foot.position;
        const Vec3 v = Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)} +
                       Vec3{0.0f, spot.trunk_radius, 0.0f};
        const float a = dot(v, axis);
        const float c = dot(v, across);
        if (std::isfinite(a) && std::isfinite(c) && (a != 0.0f || c != 0.0f)) {
            tip = std::clamp(std::atan2(c, a), 0.25f * k_pi, 0.6f * k_pi);
        }
    }
    Vec3 turn = normalize_or_zero(cross(axis, across));
    if (turn == Vec3{}) turn = Vec3{0.0f, 0.0f, 1.0f};
    return {turn, tip};
}

usize Forest::lay(std::vector<Topple>& lays, usize most, bool rest_later, bool tip) {
    std::sort(lays.begin(), lays.end(), [](const Topple& a, const Topple& b) {
        return a.taken != b.taken ? a.taken > b.taken : std::tie(a.cell.x, a.cell.z, a.index) < std::tie(b.cell.x, b.cell.z, b.index);
    });
    usize laid = 0;
    std::vector<BodyId> gone; // tipped: their standing trunks
    std::vector<Topple> snapped;
    std::vector<Break> landing_hard;
    for (const Topple& t : lays) {
        Cell& cell = m_cells.at(t.cell);
        Tree& tree = cell.trees[t.index];
        if (tree.fallen || (!tip && tree.body != k_no_body)) continue;
        const bool full = m_fallen_count - m_kept >= m_settings.max_fallen;
        if (full || laid >= most) {
            if (rest_later && !full) {
                hold(t, 0);
            } else {
                ++m_shrugged;
            }
            continue;
        }
        not_due(cell, tree);
        const world::Transform& foot = tree.spot.at;
        const float h = std::max(tree.spot.height, 0.1f);
        const Lie lie = lies(tree.spot, t.away);
        const world::Transform lying = tip ? foot : tipped(foot, lie.turn, lie.angle);
        if (tree.body != k_no_body) {
            gone.push_back(tree.body); // (still known: the next ones' rays pass it)
            tree.body = k_no_body;
            --cell.trunks;
            --m_trunks;
        }
        if (tip) {
            tree.tipping = true;
            Tip& down = m_tips.emplace_back();
            down.cell = t.cell;
            down.index = t.index;
            down.turn = lie.turn;
            down.end = lie.angle;
            down.height = h;
            down.rate = tip_rate(t.taken, tree.spot.strength, tree.spot.height);
        }
        tree.fallen = true;
        tree.laid = true;
        ++cell.fallen;
        ++m_fallen_count;
        ++m_laid;
        ++laid;
        if (!(t.cut > 0.0f)) forget_notch(t.cell, cell, t.index);
        FallenCell& f = m_fallen[t.cell];
        f.serial = cell.serial;
        const FallenTree entry{tree.spot.point, lying, t.cut, false, t.snap, tip};
        if (t.snap) snapped.push_back(t);
        // (It lands as one near does: some break. Tipped: once it is down.)
        if (const float stands = withstands(tree.spot); !tip && landing(tree.spot) >= stands) {
            landing_hard.push_back({t.cell, t.index, landing(tree.spot) / stands});
        }
        if (t.snap || !(t.cut > 0.0f)) tell_felled(tree.spot, t.cut, t.snap);
        const auto at = std::lower_bound(f.trees.begin(), f.trees.end(), entry.point,
                                         [](const FallenTree& x, u32 p) { return x.point < p; });
        f.trees.insert(at, entry);
        redraw(t.cell);
        if (m_dust != nullptr && tip) {
            if (!(t.cut > 0.0f)) torn_up(tree.spot);
        } else if (m_dust != nullptr) {
            // Where it came down: along its middle.
            const Vec3 mid = rotate(lying.rotation, Vec3{0.0f, 0.5f * h, 0.0f});
            const float r = std::clamp(0.3f * h, 2.0f, 10.0f);
            m_dust->emit(foot.position + DVec3{mid.x, mid.y + 0.3 * r, mid.z}, r, 0.5f / r, k_dust_earth, DustSource::tree,
                         0.3f * r); // (from the trunk's middle where it lies)
        }
    }
    for (const BodyId body : gone) m_by_body.erase(body);
    m_physics.remove_many(gone);
    if (!snapped.empty()) leave_stumps(snapped, false); // (their bodies: by the next syncs)
    if (!landing_hard.empty()) break_up(landing_hard);
    return laid;
}

bool Forest::snaps(const Cell& cell, u32 index, float taken) const {
    const TreeSpot& s = cell.trees[index].spot;
    const Span sp = span_of(s);
    if (!(s.snap > 0.0f) || !(s.chop_at > sp.from) || !(s.chop_at < s.height - 2.0f * s.trunk_radius)) return false;
    // An axe's notch in it: it goes there, under any blow that fells it (but one that never snaps).
    const auto notch = std::lower_bound(cell.chops.begin(), cell.chops.end(), index, [](const Chop& c, u32 i) { return c.index < i; });
    if (notch != cell.chops.end() && notch->index == index) return true;
    return taken >= s.strength * std::max(s.snap * own_way(s, 0), 1.0f);
}

void Forest::tell_felled(const TreeSpot& spot, float cut, bool snapped) {
    if (m_breaks == nullptr) return;
    const float r = std::max(spot.trunk_radius, 0.01f);
    const Vec3 axis = axis_of(spot.at);
    const Vec3 up = axis * (snapped ? cut : r);
    BreakEvent e;
    e.kind = snapped ? BreakKind::torn : BreakKind::gave;
    e.surface = world::Surface::wood;
    e.at = spot.at.position + DVec3{up.x, up.y, up.z};
    e.out = axis;
    e.spread = r;
    e.area = k_pi * r * r;
    e.size = 2.0f * r;
    m_breaks->add(e);
}

void Forest::leave_stumps(std::vector<Topple>& snapped, bool near) {
    // A cell at a time: a wood stamped flat is thousands of them, each cell's list put in order
    // and shown once, their bodies made together.
    std::sort(snapped.begin(), snapped.end(), [](const Topple& a, const Topple& b) {
        return std::tie(a.cell.x, a.cell.z, a.index) < std::tie(b.cell.x, b.cell.z, b.index);
    });
    std::vector<BodyDesc> descs;
    for (usize from = 0; from < snapped.size();) {
        const world::CellCoord coord = snapped[from].cell;
        Cell& cell = m_cells.at(coord);
        const usize had = cell.chops.size();
        usize to = from;
        for (; to < snapped.size() && snapped[to].cell == coord; ++to) {
            const u32 index = snapped[to].index;
            const auto end = cell.chops.begin() + static_cast<std::ptrdiff_t>(had);
            auto chop = std::lower_bound(cell.chops.begin(), end, index, [](const Chop& c, u32 i) { return c.index < i; });
            if (chop == end || chop->index != index) {
                cell.chops.emplace_back().index = index;
                chop = std::prev(cell.chops.end());
            }
            chop->cut = snapped[to].cut;
            chop->taken = chop_health(cell.trees[index].spot);
            chop->felled = true;
            chop->snapped = true;
            chop->felled_at = m_steps;
        }
        std::sort(cell.chops.begin(), cell.chops.end(), [](const Chop& a, const Chop& b) { return a.index < b.index; });
        if (near) {
            for (usize k = from; k < to; ++k) descs.push_back(stump_body(cell.trees[snapped[k].index].spot, snapped[k].cut));
        }
        show_chops(coord, cell);
        redraw(coord);
        from = to;
    }
    if (descs.empty()) return;
    const std::vector<BodyId> ids = m_physics.add_many(descs);
    for (usize k = 0; k < ids.size(); ++k) {
        Cell& cell = m_cells.at(snapped[k].cell);
        Chop& chop = *std::lower_bound(cell.chops.begin(), cell.chops.end(), snapped[k].index,
                                       [](const Chop& c, u32 i) { return c.index < i; });
        chop.stump = ids[k];
        if (ids[k] == k_no_body) {
            chop.stump_refused = true;
            ++m_refused;
        } else {
            ++m_stumps;
        }
    }
}

Forest::Log* Forest::log_of(BodyId body, const LogAt& at) {
    const auto cell = m_cells.find(at.cell);
    if (cell == m_cells.end()) return nullptr;
    std::vector<Log>& logs = cell->second.logs;
    if (at.index < logs.size() && logs[at.index].body == body) return &logs[at.index];
    for (Log& l : logs) { // (moved in the list since: found the long way)
        if (l.body == body) return &l;
    }
    return nullptr;
}

void Forest::hold_rolls() {
    // (Every fixed step, not every frame: a log lay still on a slope at 144 frames a second and rolled off it at 20.)
    // (What floats is held by nothing: the current swings it round.)
    m_wet.clear();
    if (!m_falling.empty()) {
        for (const InWater& w : m_physics.in_water()) m_wet.push_back(w.body);
        std::sort(m_wet.begin(), m_wet.end());
    }
    constexpr float step = static_cast<float>(PhysicsWorld::k_step_seconds);
    // A trunk is a thin capsule: about its own length it weighs next to nothing, and a glancing touch of its stump or a
    // neighbour set it spinning like a top (the owner, 2026-12-21). A tree's crown does not let it: wide, heavy and
    // dragging through the air. So that spin is taken off; tipping and tumbling are left alone. Lying, its branches
    // hold it whole: smooth trunks rolled on for minutes at a few centimetres a second, and kept their heap awake.
    // And they grip the ground as it rocks slowly over a bump (k_rock_drag).
    for (const auto& [body, f] : m_falling) {
        const std::optional<BodyState> s = m_physics.state(body);
        if (!s || !s->active) continue;
        const Vec3 along = rotate(s->rotation, Vec3{0.0f, 1.0f, 0.0f});
        const bool lying = std::abs(along.y) < k_lying;
        const float spin = dot(s->angular_velocity, along);
        Vec3 turning = s->angular_velocity;
        if (std::abs(spin) > (lying ? 0.0f : k_trunk_spin_left)) turning = turning - along * (spin * k_trunk_spin_drag);
        if (lying) {
            const auto owner = m_by_body.find(body);
            const float turn = length(turning);
            if (owner != m_by_body.end() && turn > 0.0f && !std::binary_search(m_wet.begin(), m_wet.end(), body)) {
                const float height = std::max(m_cells.at(owner->second.cell).trees[owner->second.index].spot.height, 1.0f);
                if (turn * height < k_rocking) turning = turning * (std::max(0.0f, turn - k_rock_drag * step / height) / turn);
            }
        }
        if (!(turning == s->angular_velocity)) m_physics.set_velocity(body, s->linear_velocity, turning);
    }
    // A log's bark: what rolls is slowed evenly, to a stop.
    for (const auto& [body, at] : m_by_log) {
        const std::optional<BodyState> s = m_physics.state(body);
        if (!s || !s->active) continue;
        const Vec3 along = rotate(s->rotation, Vec3{0.0f, 1.0f, 0.0f});
        const float spin = dot(s->angular_velocity, along);
        const Log* const log = std::abs(spin) > 0.0f ? log_of(body, at) : nullptr;
        if (log == nullptr) continue;
        const float radius = std::max(m_cells.at(at.cell).trees[log->tree].spot.trunk_radius, 0.01f);
        const float less = std::min(std::abs(spin), k_log_roll_drag * step / radius);
        m_physics.set_velocity(body, s->linear_velocity, s->angular_velocity - along * std::copysign(less, spin));
    }
}

bool Forest::shown_anew(Shown& shown, const world::Transform& drawn, const world::Transform& now, float height, float round_by, bool& moving) const {
    // (Both ends near: its foot, and as far up.)
    const auto near = [&](const DVec3& position, const Quat& rotation) {
        const DVec3 off = now.position - position;
        const Vec3 up = (rotate(now.rotation, Vec3{0.0f, 1.0f, 0.0f}) - rotate(rotation, Vec3{0.0f, 1.0f, 0.0f})) * height;
        // (And about its own length: how far its branches swing, or a log's bark goes round.)
        const Vec3 round = (rotate(now.rotation, Vec3{1.0f, 0.0f, 0.0f}) - rotate(rotation, Vec3{1.0f, 0.0f, 0.0f})) * round_by;
        return std::sqrt(dot(off, off)) + static_cast<double>(length(up) + length(round)) < k_unseen;
    };
    if (!moving && near(drawn.position, drawn.rotation)) return false;
    if (!moving || !near(shown.position, shown.rotation)) {
        shown = {now.position, now.rotation, m_fixed_steps};
        moving = true;
        return true;
    }
    if (m_fixed_steps - shown.since >= k_shown_still) moving = false;
    return true;
}

void Forest::settle() {
    // Falling trees come to rest: asleep, they cost the steps nothing (and
    // wake, falling again, when what they rest on goes).
    std::vector<BodyId> still;
    std::vector<Break> breaks;
    m_spin = 0.0f;
    for (auto& [body, f] : m_falling) {
        const std::optional<BodyState> s = m_physics.state(body);
        if (!s || !s->active) {
            still.push_back(body);
            continue;
        }
        const Vec3 along = rotate(s->rotation, Vec3{0.0f, 1.0f, 0.0f});
        const float spin = dot(s->angular_velocity, along);
        if (std::isfinite(spin)) m_spin = std::max(m_spin, std::abs(spin));
        // (Woken since the last fixed step, or none ran: what it took meanwhile.)
        feel(body, f);
        if (!(f.blow > 0.0f)) continue;
        const float blow = std::exchange(f.blow, 0.0f);
        const auto owner = m_by_body.find(body);
        if (owner == m_by_body.end()) continue;
        const Cell& cell = m_cells.at(owner->second.cell);
        const Tree& t = cell.trees[owner->second.index];
        if (blow >= k_told_landing * landing(t.spot) && m_breaks != nullptr && !std::binary_search(m_told.begin(), m_told.end(), body)) {
            const Vec3 end = along * (f.by_top ? t.spot.height : cut_of(cell, owner->second.index));
            tell_landed(*m_breaks, t.spot, s->position + DVec3{end.x, end.y, end.z}, blow);
        }
        // Dust where its crown came down (or its foot), as much as it came down hard, and one puff at a time: a
        // crown hung up in a standing tree knocks at it for minutes, and its puffs piled up into a solid ball.
        // (No earth from a crown caught high in another, its trunk still steep.)
        if (m_dust != nullptr && blow >= k_told_landing * landing(t.spot) && (!f.by_top || along.y < 0.5f) &&
            (f.dusted == 0 || m_fixed_steps - f.dusted >= k_dust_wait)) {
            f.dusted = std::max<u64>(m_fixed_steps, 1);
            const float r = std::clamp(0.25f * t.spot.height, 2.0f, 8.0f);
            const Vec3 at = along * (f.by_top ? 0.7f * t.spot.height : cut_of(cell, owner->second.index));
            m_dust->emit(s->position + DVec3{at.x, at.y + 0.3 * r, at.z}, r, 0.5f * std::min(1.0f, blow / landing(t.spot)) / r,
                         k_dust_earth, DustSource::tree, 0.3f * r);
        }
        const float stands = withstands(t.spot);
        if (blow >= stands) breaks.push_back({owner->second.cell, owner->second.index, blow / stands});
    }
    m_spin_peak = std::max(m_spin_peak, m_spin);
    for (const BodyId body : still) m_falling.erase(body);
    if (!breaks.empty()) break_up(breaks);
}

void Forest::feel(BodyId body, Falling& f) const {
    // How hard it was struck, whatever by (the ground as it lands, a rock, a foot, a kick): how much
    // its ends' speed changed in one fixed step, as a blow on its end. (Not from the contacts: a tree
    // tipped off its foot touches the ground all the way down, and no new touch tells of its crown
    // landing. And every fixed step, not every frame: the same tree broke at 60 frames a second
    // and not at 20, when a landing and what it bounced off were one change.)
    const auto owner = m_by_body.find(body);
    if (owner == m_by_body.end()) return;
    const Cell& cell = m_cells.at(owner->second.cell);
    const Tree& t = cell.trees[owner->second.index];
    if (t.broken > 0.0f) return;
    const std::optional<BodyState> s = m_physics.state(body);
    if (!s) return;
    const Vec3 along = rotate(s->rotation, Vec3{0.0f, 1.0f, 0.0f});
    const float cut = std::max(cut_of(cell, owner->second.index), span_of(t.spot).from);
    const Vec3 reach = along * (0.5f * (t.spot.height - cut)); // from its middle to its top
    const Vec3 foot = s->linear_velocity - cross(s->angular_velocity, reach);
    const Vec3 top = s->linear_velocity + cross(s->angular_velocity, reach);
    const float by_foot = length(foot - f.foot), by_top = length(top - f.top);
    const bool seen = std::exchange(f.seen, true);
    f.foot = foot;
    f.top = top;
    if (!seen) return;
    const float blow = landing(t.spot) * std::max(by_foot, by_top) / std::max(landing_speed(t.spot), 0.01f);
    if (!(blow > f.blow) || !std::isfinite(blow)) return;
    f.blow = blow;
    f.by_top = by_top >= by_foot;
}

float Forest::landing(const TreeSpot& s) const {
    // A pole tipping about its foot, where three tenths of its mass count at its top (a quarter, and what the
    // blow that felled it adds: so a third of them, not half, break landing flat).
    const float mass = m_settings.density * k_pi * s.trunk_radius * s.trunk_radius * s.height;
    return 0.3f * mass * landing_speed(s);
}

float Forest::withstands(const TreeSpot& s) const {
    if (!(s.breaks > 0.0f) || s.break_at == 0.0f) return std::numeric_limits<float>::infinity();
    return std::max(s.breaks * own_way(s, 0xB5297A4D3F84D5B5ull) * landing(s), 1e-3f);
}

float Forest::cut_of(const Cell& cell, u32 index) {
    const auto c = std::lower_bound(cell.chops.begin(), cell.chops.end(), index, [](const Chop& a, u32 i) { return a.index < i; });
    return c != cell.chops.end() && c->index == index && c->felled ? c->cut : 0.0f;
}

FallenTree* Forest::lying(world::CellCoord coord, const Tree& tree) {
    const auto f = m_fallen.find(coord);
    if (f == m_fallen.end()) return nullptr;
    const auto at = std::lower_bound(f->second.trees.begin(), f->second.trees.end(), tree.spot.point,
                                     [](const FallenTree& a, u32 p) { return a.point < p; });
    return at == f->second.trees.end() || at->point != tree.spot.point ? nullptr : &*at;
}

usize Forest::break_up(std::vector<Break>& breaks) {
    std::sort(breaks.begin(), breaks.end(), [](const Break& a, const Break& b) {
        return a.over != b.over ? a.over > b.over : std::tie(a.cell.x, a.cell.z, a.index) < std::tie(b.cell.x, b.cell.z, b.index);
    });
    std::vector<BodyDesc> descs; // two each: the lower trunk, the crown
    std::vector<BodyId> gone;
    std::vector<std::pair<const Break*, usize>> made; // and where its Log is in the cell's
    std::vector<world::CellCoord> touched;
    usize broke = 0, bodiless = 0;
    for (const Break& b : breaks) {
        Cell& cell = m_cells.at(b.cell);
        Tree& tree = cell.trees[b.index];
        const TreeSpot& s = tree.spot;
        FallenTree* const entry = lying(b.cell, tree);
        if (!tree.fallen || tree.kept || tree.broken > 0.0f || entry == nullptr || entry->logged) continue;
        const bool near = tree.body != k_no_body;
        const float at = s.break_at < 0.0f ? (break_height ? break_height(b.cell, s.point).value_or(0.0f) : 0.0f) : s.break_at;
        const float low = std::max(entry->cut, span_of(s).from);
        // (Each part longer than it is thick.)
        if (!(at >= low + 3.0f * s.trunk_radius) || !(at <= s.height - 3.0f * s.trunk_radius)) continue;
        if (near ? gone.size() >= m_settings.breaks_per_step : bodiless >= m_settings.lays_per_impact) {
            ++m_unbroken;
            continue;
        }
        bodiless += near ? 0u : 1u;
        world::Transform lies = entry->at;
        std::optional<BodyState> was = near ? m_physics.state(tree.body) : std::nullopt;
        if (was) {
            lies.position = was->position;
            lies.rotation = was->rotation;
        }
        const Vec3 along = rotate(lies.rotation, Vec3{0.0f, 1.0f, 0.0f});
        const Vec3 up{0.0f, 1.0f, 0.0f};
        const Vec3 to_break = along * at;
        const DVec3 broke_at = lies.position + DVec3{to_break.x, to_break.y, to_break.z};
        const float way = own_way(s, 0x68E31DA4C2B9A1F7ull) - 1.1f; // -0.4 to 0.4
        const float side = way < 0.0f ? -1.0f : 1.0f;
        Log& butt = cell.logs.emplace_back();
        butt.tree = b.index;
        butt.butt = true;
        butt.at = lies;
        if (near) {
            BodyDesc parts[2] = {trunk(s, Motion::dynamic, entry->cut, at), trunk(s, Motion::dynamic, at)};
            parts[0].extra_inertia = {}; // (no crown on it)
            parts[0].angular_damping = k_log_spin_damping;
            const float middle = 0.5f * (low + s.height);
            const float middles[2] = {0.5f * (low + at), 0.5f * (at + s.height)};
            for (u32 k = 0; k < 2; ++k) {
                parts[k].position = lies.position;
                parts[k].rotation = lies.rotation;
                if (was) {
                    // As it moved, each about its own middle, and swinging apart a little at the break.
                    parts[k].linear_velocity = was->linear_velocity + cross(was->angular_velocity, along * (middles[k] - middle));
                    parts[k].angular_velocity = was->angular_velocity;
                }
                parts[k].angular_velocity = parts[k].angular_velocity + up * (k == 0 ? -k_break_swing * side : k_break_swing * side);
                descs.push_back(parts[k]);
            }
            made.push_back({&b, cell.logs.size() - 1});
            gone.push_back(tree.body);
            m_by_body.erase(tree.body);
            m_falling.erase(tree.body);
            tree.body = k_no_body;
            entry->at = lies;
        } else {
            // Nothing moves it: its crown lies turned a little about the break.
            const Quat turn = quat_from_axis_angle(up, 0.6f * way + 0.05f * side);
            const Vec3 back = rotate(turn, to_break * -1.0f);
            entry->at.rotation = normalize(turn * lies.rotation);
            entry->at.position = broke_at + DVec3{back.x, back.y, back.z};
        }
        tree.broken = at;
        entry->broken = at;
        ++broke;
        if (std::find(touched.begin(), touched.end(), b.cell) == touched.end()) touched.push_back(b.cell);
        if (m_breaks != nullptr) {
            const float r = std::max(s.trunk_radius, 0.01f);
            BreakEvent e;
            e.kind = BreakKind::torn;
            e.surface = world::Surface::wood;
            e.at = broke_at;
            e.out = up;
            e.spread = r;
            e.area = k_pi * r * r;
            e.size = 2.0f * r;
            m_breaks->add(e);
        }
    }
    if (!descs.empty()) {
        // The whole trunks first: a body made inside another is thrown out of it.
        m_physics.remove_many(gone);
        const std::vector<BodyId> ids = m_physics.add_many(descs);
        for (usize k = 0; k < made.size(); ++k) {
            const Break& b = *made[k].first;
            Cell& cell = m_cells.at(b.cell);
            Tree& tree = cell.trees[b.index];
            Log& butt = cell.logs[made[k].second];
            butt.body = ids[2 * k];
            tree.body = ids[2 * k + 1];
            // (Shown as moving until a step leaves them still: after_step looks at m_shown_moving.)
            for (const BodyId id : {butt.body, tree.body}) {
                if (id == k_no_body) {
                    ++m_refused; // it stays, drawn where it broke
                } else {
                    m_shown_moving.insert(std::upper_bound(m_shown_moving.begin(), m_shown_moving.end(), id), id);
                }
            }
            butt.moving = butt.body != k_no_body;
            if (butt.moving) m_by_log[butt.body] = {b.cell, 0}; // (its place: show_logs, below)
            if (FallenTree* const entry = lying(b.cell, tree)) entry->moving = tree.body != k_no_body;
            if (tree.body != k_no_body) {
                m_by_body[tree.body] = {b.cell, b.index};
                m_falling[tree.body] = {};
            }
        }
    }
    for (const world::CellCoord c : touched) {
        Cell& cell = m_cells.at(c);
        std::sort(cell.logs.begin(), cell.logs.end(), [](const Log& x, const Log& y) { return std::tie(x.tree, x.index) < std::tie(y.tree, y.index); });
        show_logs(c, cell);
        redraw(c);
    }
    return broke;
}

usize Forest::after_step() {
    ++m_steps;
    std::vector<Topple> topples;
    const auto struck = [&](BodyId body, float impulse, const Vec3& away) {
        const auto owner = m_by_body.find(body);
        if (owner == m_by_body.end()) return;
        const Tree& t = m_cells.at(owner->second.cell).trees[owner->second.index];
        if (t.fallen || !(impulse >= t.spot.strength)) return;
        const bool snap = snaps(m_cells.at(owner->second.cell), owner->second.index, impulse);
        topples.push_back({owner->second.cell, owner->second.index, away, impulse, snap ? t.spot.chop_at : 0.0f, snap});
    };
    // A falling tree striking hard is heard where it strikes.
    const auto landed = [&](BodyId body, float impulse, const DVec3& point) {
        if (m_breaks == nullptr || !m_falling.contains(body)) return;
        const auto owner = m_by_body.find(body);
        if (owner == m_by_body.end()) return;
        const Tree& t = m_cells.at(owner->second.cell).trees[owner->second.index];
        // (Against its own fall too: a big one's every scrape is more than a small one's landing.)
        if (!(impulse >= 0.1f * std::max(t.spot.strength, landing(t.spot)))) return;
        tell_landed(*m_breaks, t.spot, point, impulse);
        m_told.push_back(body);
    };
    m_told.clear();
    for (const ContactHit& h : m_physics.hits()) {
        struck(h.b, h.impulse, h.normal);         // pushed along the normal (a to b)
        struck(h.a, h.impulse, h.normal * -1.0f); // and a the other way
        landed(h.a, h.impulse, h.point);
        landed(h.b, h.impulse, h.point);
    }
    std::sort(m_told.begin(), m_told.end());
    std::vector<Topple> tips;
    const usize struck_now = topples.size();
    next_due(topples, tips);
    usize felled = topples.empty() ? 0 : topple(topples, std::max<usize>(topples.size() - struck_now, m_settings.topples_per_step), true);
    felled += tips.empty() ? 0 : lay(tips, tips.size(), true, true);
    show_tips();
    // Where the moving ones are now (resting ones woken too: falling again), as drawn this
    // frame: those the last step moved and those still on their way between two steps.
    std::vector<world::CellCoord> logs_moved;
    const std::vector<BodyId>& stepped = m_physics.moved();
    m_blend_scratch.clear();
    std::set_union(m_blending.begin(), m_blending.end(), stepped.begin(), stepped.end(),
                   std::back_inserter(m_blend_scratch));
    m_blending.clear();
    m_now_moving.clear();
    for (const BodyId body : m_blend_scratch) {
        if (const auto log = m_by_log.find(body); log != m_by_log.end()) {
            // A log: drawn between steps like the fallen trees.
            DVec3 position;
            Quat rotation;
            if (m_settings.smooth) {
                const std::optional<DrawnPose> d = m_physics.drawn(body);
                if (!d) continue;
                position = d->position;
                rotation = d->rotation;
                if (!d->still) m_blending.push_back(body);
            } else {
                const std::optional<BodyState> s = m_physics.state(body);
                if (!s) continue;
                position = s->position;
                rotation = s->rotation;
            }
            if (Log* const found = log_of(body, log->second)) {
                Log& l = *found;
                // (Woken where it lies and not moved: not shown as moving for that.)
                const bool same = l.at.position == position && l.at.rotation == rotation;
                if (l.moving || !same) m_now_moving.push_back(body);
                if (same && !l.moving) continue;
                bool moving = l.moving;
                const world::Transform now{position, rotation, l.at.scale};
                const TreeSpot& of = m_cells.at(log->second.cell).trees[l.tree].spot;
                if (!shown_anew(l.shown, l.at, now, of.height, of.trunk_radius, moving) || (same && moving)) continue;
                l.moving = moving;
                l.at.position = position;
                l.at.rotation = rotation;
                if (std::find(logs_moved.begin(), logs_moved.end(), log->second.cell) == logs_moved.end()) logs_moved.push_back(log->second.cell);
            }
            continue;
        }
        const auto owner = m_by_body.find(body);
        if (owner == m_by_body.end()) continue;
        const Tree& t = m_cells.at(owner->second.cell).trees[owner->second.index];
        if (!t.fallen) continue;
        if (std::binary_search(stepped.begin(), stepped.end(), body)) {
            // (Woken where it lay: it was still.)
            if (const auto [woken, fresh] = m_falling.try_emplace(body); fresh) woken->second.seen = true;
        }
        DVec3 position;
        Quat rotation;
        if (m_settings.smooth) {
            const std::optional<DrawnPose> d = m_physics.drawn(body);
            if (!d) continue;
            position = d->position;
            rotation = d->rotation;
            if (!d->still) m_blending.push_back(body);
        } else {
            const std::optional<BodyState> s = m_physics.state(body);
            if (!s) continue;
            position = s->position;
            rotation = s->rotation;
        }
        FallenCell& fc = m_fallen[owner->second.cell];
        const auto at = std::lower_bound(fc.trees.begin(), fc.trees.end(), t.spot.point,
                                         [](const FallenTree& a, u32 p) { return a.point < p; });
        if (at == fc.trees.end() || at->point != t.spot.point) continue;
        const world::Transform now{position, rotation, t.spot.at.scale};
        // (Asleep since the last step, no longer among the falling, it still blends to where it lies: a hair off
        // where it is shown, or none, and shown there.)
        const auto falling = m_falling.find(body);
        Shown asleep;
        bool moving = at->moving;
        m_now_moving.push_back(body); // (until it sleeps)
        if (now == at->at && !moving) continue;
        if (!shown_anew(falling != m_falling.end() ? falling->second.shown : asleep, at->at, now, t.spot.height, 0.125f * t.spot.height, moving)) continue;
        // (Fallen asleep further off than that: put where it lies, not shown moving again for it.)
        if (moving && !at->moving) {
            const std::optional<BodyState> state = m_physics.state(body);
            moving = state && state->active;
        }
        if (now == at->at && moving == at->moving) continue;
        at->moving = moving;
        at->at = now;
        redraw(owner->second.cell);
    }
    // Those that moved the last time and not this: at rest, drawn as such once (m_blend_scratch
    // is in order, so both lists are).
    // (One awake still, only not moved this time, as on a frame between two steps, stays
    // shown as moving: at rest is asleep, or gone.)
    const usize seen = m_now_moving.size();
    for (const BodyId body : m_shown_moving) {
        if (std::binary_search(m_now_moving.begin(), m_now_moving.begin() + static_cast<std::ptrdiff_t>(seen), body)) continue;
        if (const std::optional<BodyState> s = m_physics.state(body); s && s->active) {
            m_now_moving.push_back(body);
            continue;
        }
        if (const auto log = m_by_log.find(body); log != m_by_log.end()) {
            if (Log* const l = log_of(body, log->second); l != nullptr && l->moving) {
                l->moving = false;
                if (std::find(logs_moved.begin(), logs_moved.end(), log->second.cell) == logs_moved.end()) logs_moved.push_back(log->second.cell);
            }
            continue;
        }
        const auto owner = m_by_body.find(body);
        if (owner == m_by_body.end()) continue; // (gone since)
        const auto lying = m_fallen.find(owner->second.cell);
        if (lying == m_fallen.end()) continue;
        const u32 point = m_cells.at(owner->second.cell).trees[owner->second.index].spot.point;
        const auto at = std::lower_bound(lying->second.trees.begin(), lying->second.trees.end(), point,
                                         [](const FallenTree& a, u32 p) { return a.point < p; });
        if (at == lying->second.trees.end() || at->point != point || !at->moving) continue;
        at->moving = false;
        redraw(owner->second.cell);
    }
    std::inplace_merge(m_now_moving.begin(), m_now_moving.begin() + static_cast<std::ptrdiff_t>(seen), m_now_moving.end());
    m_shown_moving.swap(m_now_moving);
    for (const world::CellCoord c : logs_moved) {
        show_logs(c, m_cells.at(c));
        redraw(c);
    }
    settle();
    if ((m_steps & 63u) == 0) regrow();
    return felled;
}

usize Forest::impact(const DVec3& point, float radius, float impulse) {
    if (!std::isfinite(radius) || radius <= 0.0f || !std::isfinite(impulse) || impulse <= 0.0f || !finite(point)) {
        return 0;
    }
    std::vector<Topple> topples;
    std::vector<Topple> lays;
    std::vector<Topple> tips; // near, their trunks not made yet: seen going down
    std::vector<Break> breaks;
    for (auto& [coord, cell] : m_cells) {
        // The cell's square on the ground, widened by its tallest tree.
        const double x0 = coord.x * world::k_cell_size, z0 = coord.z * world::k_cell_size;
        const double dx = std::max({x0 - point.x, 0.0, point.x - (x0 + world::k_cell_size)});
        const double dz = std::max({z0 - point.z, 0.0, point.z - (z0 + world::k_cell_size)});
        if (std::sqrt(dx * dx + dz * dz) > static_cast<double>(radius) + cell.reach) continue;
        for (u32 i = 0; i < cell.trees.size(); ++i) {
            const Tree& t = cell.trees[i];
            // Down: where it lies, if its trunk could still break.
            const FallenTree* down = nullptr;
            if (t.fallen) {
                if (t.kept || t.tipping || t.broken > 0.0f || !std::isfinite(withstands(t.spot))) continue;
                down = lying(coord, t);
                if (down == nullptr || down->logged) continue;
            }
            const world::Transform& as = down != nullptr ? down->at : t.spot.at;
            // The nearest point of its trunk (foot to top) to the blow.
            const DVec3 rel_d = point - as.position;
            const Vec3 rel{static_cast<float>(rel_d.x), static_cast<float>(rel_d.y), static_cast<float>(rel_d.z)};
            const Vec3 axis = axis_of(as);
            const float along = std::clamp(dot(rel, axis), down != nullptr ? down->cut : 0.0f, t.spot.height);
            const Vec3 to_trunk = axis * along - rel; // from the blow to the trunk
            const float gap = std::max(0.0f, length(to_trunk) - t.spot.trunk_radius);
            if (gap > radius) continue;
            const float taken = impulse * (1.0f - gap / radius);
            if (down != nullptr) {
                if (const float stands = withstands(t.spot); taken >= stands) breaks.push_back({coord, i, taken / stands});
                continue;
            }
            if (taken < t.spot.strength) continue;
            const bool snap = snaps(cell, i, taken);
            (t.body != k_no_body ? topples : wants(coord, m_camera) ? tips : lays).push_back({coord, i, to_trunk, taken, snap ? t.spot.chop_at : 0.0f, snap});
        }
    }
    usize felled = topples.empty() ? 0 : topple(topples, m_settings.topples_per_step, true);
    felled += lays.empty() ? 0 : lay(lays, m_settings.lays_per_impact, true, false);
    felled += tips.empty() ? 0 : lay(tips, m_settings.lays_per_impact, true, true);
    if (!breaks.empty()) break_up(breaks);
    return felled;
}

bool Forest::strike(BodyId trunk, const DVec3& point, const Vec3& way, float impulse) {
    const std::optional<TreeRef> ref = tree_of(trunk);
    if (!ref || ref->fallen || !std::isfinite(impulse) || !finite(point) || !(length(way) > 0.0f)) return false;
    const auto cell = m_cells.find(ref->cell);
    if (cell == m_cells.end()) return false;
    for (u32 i = 0; i < cell->second.trees.size(); ++i) {
        const Tree& t = cell->second.trees[i];
        if (t.body != trunk) continue;
        if (impulse < t.spot.strength) return false;
        std::vector<Topple> one{{ref->cell, i, way, impulse}};
        return topple(one, 1, false) != 0;
    }
    return false;
}

void Forest::reset() {
    m_due.clear();
    m_due_sorted = 0;
    m_waiting = 0;
    m_tips.clear();
    std::vector<BodyId> moving;
    for (auto& [coord, cell] : m_cells) {
        if (!cell.chops.empty() || !cell.logs.empty()) { // notches heal and stumps grow back with the trees (kept ones stay)
            drop_logs(cell, k_all_trees, moving, true);
            std::erase_if(cell.chops, [&](Chop& c) {
                if (cell.trees[c.index].kept) return false;
                drop_stump(c);
                return true;
            });
            show_chops(coord, cell);
            show_logs(coord, cell);
            redraw(coord);
        }
        if (std::exchange(cell.due, 0u) > 0) {
            for (Tree& t : cell.trees) t.due = 0.0f;
        }
        if (cell.fallen == 0) continue;
        u32 left = 0; // kept damage: stays down
        for (Tree& t : cell.trees) {
            if (!t.fallen) continue;
            if (t.kept) {
                ++left;
                continue;
            }
            if (t.body != k_no_body) {
                m_by_body.erase(t.body);
                // Moving ones go now (a trunk made where one moves would
                // throw it); resting ones sleep, and go within the budget.
                const std::optional<BodyState> st = m_physics.state(t.body);
                (m_falling.contains(t.body) || (st && st->active) ? moving : m_doomed).push_back(t.body);
                t.body = k_no_body;
            }
            if (t.laid) --m_laid;
            t.fallen = false;
            t.laid = false;
            t.tipping = false;
            t.broken = 0.0f;
        }
        m_fallen_count -= cell.fallen - left;
        cell.fallen = left;
        cell.next = 0; // trunks made again where they stood
        if (const auto f = m_fallen.find(coord); f != m_fallen.end()) {
            redraw(coord);
            if (left == 0) {
                m_fallen.erase(f);
            } else {
                std::erase_if(f->second.trees, [&](const FallenTree& ft) {
                    const auto t = std::lower_bound(cell.trees.begin(), cell.trees.end(), ft.point,
                                                    [](const Tree& x, u32 p) { return x.spot.point < p; });
                    return t == cell.trees.end() || t->spot.point != ft.point || !t->kept;
                });
            }
        }
    }
    m_falling.clear();
    m_spin = 0.0f;
    m_spin_peak = 0.0f;
    m_blending.clear();
    m_shown_moving.clear();
    std::sort(moving.begin(), moving.end());
    m_physics.remove_many(moving);
}

usize Forest::forget() {
    const usize bodies = m_by_body.size() + m_doomed.size() + m_stumps + m_by_log.size();
    for (const auto& [coord, f] : m_fallen) redraw(coord);
    for (const auto& [coord, c] : m_chopped) redraw(coord);
    m_fallen.clear();
    m_chopped.clear();
    m_cells.clear();
    m_by_body.clear();
    m_falling.clear();
    m_blending.clear();
    m_shown_moving.clear();
    m_doomed.clear();
    m_due.clear();
    m_due_sorted = 0;
    m_waiting = 0;
    m_tips.clear();
    m_by_log.clear();
    m_stumps = 0;
    m_trunks = 0;
    m_fallen_count = 0;
    m_laid = 0;
    m_kept = 0;
    return bodies;
}

void Forest::clear() {
    std::vector<BodyId> gone = m_doomed;
    gone.reserve(m_by_body.size() + m_doomed.size());
    for (const auto& [body, owner] : m_by_body) gone.push_back(body);
    for (const auto& [coord, cell] : m_cells) {
        for (const Chop& c : cell.chops) {
            if (c.stump != k_no_body) gone.push_back(c.stump);
        }
    }
    for (const auto& [body, at] : m_by_log) gone.push_back(body);
    std::sort(gone.begin(), gone.end()); // the same order every run
    m_physics.remove_many(gone, false);
    forget();
}

std::vector<world::CellCoord> Forest::take_redraw() {
    std::vector<world::CellCoord> out;
    out.swap(m_redraw);
    m_redraw_set.clear();
    std::sort(out.begin(), out.end(), before);
    return out;
}

std::optional<Forest::TreeRef> Forest::tree_of(BodyId body) const {
    const auto owner = m_by_body.find(body);
    if (owner == m_by_body.end()) {
        // The lower trunk of a broken one is the tree's still; a log is no tree's.
        const auto log = m_by_log.find(body);
        const auto cell = log == m_by_log.end() ? m_cells.end() : m_cells.find(log->second.cell);
        if (cell == m_cells.end() || log->second.index >= cell->second.logs.size()) return std::nullopt;
        const Log& l = cell->second.logs[log->second.index];
        if (l.body != body || !l.butt) return std::nullopt;
        return TreeRef{log->second.cell, cell->second.trees[l.tree].spot.point, true};
    }
    const Tree& t = m_cells.at(owner->second.cell).trees[owner->second.index];
    return TreeRef{owner->second.cell, t.spot.point, t.fallen};
}

BodyId Forest::body_of(world::CellCoord coord, u32 point) const {
    const auto it = m_cells.find(coord);
    if (it == m_cells.end()) return k_no_body;
    const std::vector<Tree>& trees = it->second.trees;
    const auto t = std::lower_bound(trees.begin(), trees.end(), point,
                                    [](const Tree& a, u32 p) { return a.spot.point < p; });
    return t == trees.end() || t->spot.point != point ? k_no_body : t->body;
}

const std::vector<world::KeptTree>* Forest::records(world::CellCoord cell) const {
    const auto it = m_cells.find(cell);
    return it == m_cells.end() ? nullptr : &it->second.records;
}

std::vector<std::pair<world::CellCoord, std::vector<world::KeptTree>>> Forest::damage() const {
    std::vector<std::pair<world::CellCoord, std::vector<world::KeptTree>>> out;
    const auto keep = [](std::vector<world::KeptTree>& trees, const TreeSpot& spot, const world::Transform& at) -> world::KeptTree& {
        world::KeptTree& k = trees.emplace_back();
        k.x = spot.at.position.x;
        k.z = spot.at.position.z;
        k.height = spot.height;
        k.trunk_radius = spot.trunk_radius;
        k.position = at.position;
        k.rotation = at.rotation;
        k.scale = at.scale;
        return k;
    };
    std::unordered_map<world::CellCoord, std::vector<const Topple*>, world::CellCoordHash> due;
    for (const Topple& t : m_due) due[t.cell].push_back(&t);
    std::unordered_map<world::CellCoord, std::unordered_map<u32, const Tip*>, world::CellCoordHash> tips;
    for (const Tip& t : m_tips) tips[t.cell].emplace(t.index, &t);
    for (const auto& [coord, cell] : m_cells) {
        std::vector<world::KeptTree> trees;
        // Struck and about to fall: down, as it will lie.
        if (const auto d = due.find(coord); d != due.end()) {
            for (const Topple* t : d->second) {
                const Tree& tree = cell.trees[t->index];
                if (tree.fallen || t->taken != tree.due) continue;
                const Lie lie = lies(tree.spot, t->away);
                world::KeptTree& k = keep(trees, tree.spot, tipped(tree.spot.at, lie.turn, lie.angle));
                k.snapped = snaps(cell, t->index, t->taken);
                k.cut = k.snapped ? tree.spot.chop_at : 0.0f;
            }
        }
        std::unordered_map<u32, const Log*> butts;
        for (const Log& l : cell.logs) {
            if (l.butt) butts.emplace(l.tree, &l);
        }
        if (const auto f = m_fallen.find(coord); f != m_fallen.end()) {
            for (const FallenTree& ft : f->second.trees) {
                const auto t = std::lower_bound(cell.trees.begin(), cell.trees.end(), ft.point,
                                                [](const Tree& x, u32 p) { return x.spot.point < p; });
                if (t == cell.trees.end() || t->spot.point != ft.point) continue;
                // Still on its way down (it would hang in the air, kept with no body): as it will lie.
                world::Transform down = ft.at;
                const Vec3 up = axis_of(ft.at);
                if (t->tipping) {
                    const auto in = tips.find(coord);
                    const auto tip = in == tips.end() ? decltype(in->second.end()){} : in->second.find(static_cast<u32>(t - cell.trees.begin()));
                    if (in != tips.end() && tip != in->second.end()) down = tipped(t->spot.at, tip->second->turn, tip->second->end);
                } else if (!(ft.broken > 0.0f) && !ft.logged && up.y > k_down && m_falling.contains(t->body)) {
                    const Lie lie = lies(t->spot, up);
                    down = tipped(t->spot.at, lie.turn, lie.angle);
                }
                world::KeptTree& k = keep(trees, t->spot, down);
                k.cut = ft.cut;
                k.logged = ft.logged;
                k.snapped = ft.snapped;
                if (const auto b = butts.find(static_cast<u32>(t - cell.trees.begin())); b != butts.end() && ft.broken > 0.0f) {
                    k.broken = ft.broken;
                    k.butt_position = b->second->at.position;
                    k.butt_rotation = b->second->at.rotation;
                }
            }
        }
        // Records that found no tree now (a placement cut short by its
        // budget, say): kept as they are, for when it comes back.
        for (const world::KeptTree& r : cell.records) {
            const bool matched = std::any_of(trees.begin(), trees.end(), [&](const world::KeptTree& k) {
                return std::fabs(k.x - r.x) <= 0.01 && std::fabs(k.z - r.z) <= 0.01 && k.height == r.height &&
                       k.trunk_radius == r.trunk_radius;
            });
            if (!matched) trees.push_back(r);
        }
        out.push_back({coord, std::move(trees)});
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return before(a.first, b.first); });
    return out;
}

float Forest::chop_health(const TreeSpot& spot) const {
    const float r = std::max(spot.trunk_radius, 0.0f) / 0.25f;
    return std::max(m_settings.chop_health * r * r, 1.0f);
}

u8 Forest::stage_of(const Chop& chop, const TreeSpot& spot) const {
    const u32 stages = std::clamp<u32>(m_settings.chop_stages, 1u, 255u);
    if (chop.felled) return static_cast<u8>(stages);
    const float part = std::clamp(chop.taken / chop_health(spot), 0.0f, 1.0f);
    // (The first blow always shows; the last stage is the tree through.)
    return static_cast<u8>(std::clamp<u32>(static_cast<u32>(part * static_cast<float>(stages)) + 1u, 1u, stages));
}

void Forest::forget_notch(world::CellCoord coord, Cell& cell, u32 index) {
    const usize gone = std::erase_if(cell.chops, [&](Chop& c) {
        if (c.index != index) return false;
        drop_stump(c);
        return true;
    });
    if (gone > 0) show_chops(coord, cell);
}

BodyDesc Forest::stump_body(const TreeSpot& spot, float cut) const {
    const Span sp = span_of(spot);
    const float r = spot.trunk_radius;
    const float length = std::max(cut - sp.from, 2.0f * r + 0.01f);
    BodyDesc d;
    d.parts.push_back({CapsuleShape{0.5f * length - r, r}, Vec3{0.0f, cut - 0.5f * length, 0.0f}, Quat{}});
    d.motion = Motion::fixed;
    d.position = spot.at.position;
    d.rotation = spot.at.rotation;
    d.friction = 0.9f;
    d.restitution = 0.05f;
    return d;
}

bool Forest::make_stump(const Cell& cell, Chop& chop) {
    const std::vector<BodyDesc> one{stump_body(cell.trees[chop.index].spot, chop.cut)};
    chop.stump = m_physics.add_many(one)[0];
    if (chop.stump == k_no_body) {
        chop.stump_refused = true; // (not tried again every sync)
        ++m_refused;
        return false;
    }
    ++m_stumps;
    return true;
}

void Forest::drop_stump(Chop& chop) {
    if (chop.stump == k_no_body) return;
    m_doomed.push_back(chop.stump);
    chop.stump = k_no_body;
    --m_stumps;
}

void Forest::drop_logs(Cell& cell, u32 tree, std::vector<BodyId>& now, bool keep) {
    std::erase_if(cell.logs, [&](const Log& l) {
        if (tree != k_all_trees && l.tree != tree) return false;
        if (keep && l.butt && cell.trees[l.tree].kept) return false;
        if (l.body != k_no_body) {
            m_by_log.erase(l.body);
            const std::optional<BodyState> st = m_physics.state(l.body);
            (st && st->active ? now : m_doomed).push_back(l.body);
        }
        return true;
    });
}

void Forest::show_logs(world::CellCoord coord, const Cell& cell) {
    const auto f = m_fallen.find(coord);
    if (cell.logs.empty()) {
        if (f != m_fallen.end()) f->second.logs.clear();
        return;
    }
    FallenCell& fc = f != m_fallen.end() ? f->second : m_fallen[coord];
    fc.serial = cell.serial;
    fc.logs.clear();
    fc.logs.reserve(cell.logs.size());
    for (u32 k = 0; k < cell.logs.size(); ++k) {
        const Log& l = cell.logs[k];
        FallenLog& shown = fc.logs.emplace_back(FallenLog{cell.trees[l.tree].spot.point, l.index, l.at, l.moving});
        if (l.butt) {
            shown.butt = true;
            // (As its tree was felled: its chop is told so only once it is down.)
            if (const FallenTree* const tree = lying(coord, cell.trees[l.tree])) {
                shown.cut = tree->cut;
                shown.snapped = tree->snapped;
            }
        }
        if (l.body == k_no_body) continue;
        if (const auto at = m_by_log.find(l.body); at != m_by_log.end()) at->second = {coord, k};
    }
}

void Forest::make_logs(world::CellCoord coord, Cell& cell, Chop& chop) {
    Tree& tree = cell.trees[chop.index];
    const TreeSpot& s = tree.spot;
    const auto f = m_fallen.find(coord);
    if (f == m_fallen.end()) return;
    const auto entry = std::lower_bound(f->second.trees.begin(), f->second.trees.end(), s.point,
                                        [](const FallenTree& a, u32 p) { return a.point < p; });
    if (entry == f->second.trees.end() || entry->point != s.point) return;
    // Where the top lies now (its body's pose, if it has one).
    world::Transform lies = entry->at;
    if (tree.body != k_no_body) {
        if (const std::optional<BodyState> st = m_physics.state(tree.body)) {
            lies.position = st->position;
            lies.rotation = st->rotation;
        }
    }
    // Broken: its lower trunk lies elsewhere, and is cut up as well.
    const auto lower = tree.broken > 0.0f ? std::find_if(cell.logs.begin(), cell.logs.end(),
                                                         [&](const Log& l) { return l.butt && l.tree == chop.index; })
                                          : cell.logs.end();
    const BodyId butt = lower != cell.logs.end() ? lower->body : k_no_body;
    world::Transform butt_lies = lower != cell.logs.end() ? lower->at : lies;
    if (butt != k_no_body) {
        if (const std::optional<BodyState> st = m_physics.state(butt)) {
            butt_lies.position = st->position;
            butt_lies.rotation = st->rotation;
        }
    }
    // From the cut up while the trunk (thinning to nothing at the top) is thick enough.
    const float length = s.log_length;
    std::vector<BodyDesc> descs;
    std::vector<Log> logs;
    float next = chop.cut;
    for (u32 k = 0; k < std::min<u32>(m_settings.chop_logs, 255u); ++k) {
        if (next < tree.broken && next + length > tree.broken) next = tree.broken; // (none across the break)
        const float from = next;
        next += length;
        const world::Transform& part = from < tree.broken ? butt_lies : lies;
        const float mid = from + 0.5f * length;
        const float r = s.trunk_radius * (1.0f - mid / std::max(s.height, 0.01f));
        // (No thicker than half its length: a capsule that long.)
        if (!(from + length <= s.height) || !(r >= m_settings.chop_log_min_radius) || !(length > 0.01f)) break;
        if (!(r < 0.5f * length)) continue;
        const Vec3 up = rotate(part.rotation, Vec3{0.0f, mid, 0.0f});
        Log& l = logs.emplace_back();
        l.tree = chop.index;
        l.index = static_cast<u8>(k);
        l.at.position = part.position + DVec3{up.x, up.y, up.z};
        l.at.rotation = part.rotation;
        l.at.scale = {r, length, r};
        BodyDesc d;
        const float half = std::max(0.5f * length - r, 0.005f);
        d.parts.push_back({CapsuleShape{half, r}, Vec3{}, Quat{}});
        d.motion = Motion::dynamic;
        d.position = l.at.position;
        d.rotation = l.at.rotation;
        d.mass = std::max(1.0f, m_settings.density * k_pi * r * r * length);
        d.friction = 0.9f;
        d.restitution = 0.05f;
        d.angular_damping = k_log_spin_damping;
        descs.push_back(d);
    }
    if (logs.empty()) return;
    if (lower != cell.logs.end()) {
        m_by_log.erase(butt);
        cell.logs.erase(lower);
    }
    tree.broken = 0.0f;
    entry->broken = 0.0f;
    if (tree.body != k_no_body || butt != k_no_body) {
        // The top's body gives way to its logs' (first: one made inside another is thrown out).
        std::vector<BodyId> whole;
        for (const BodyId b : {tree.body, butt}) {
            if (b != k_no_body) whole.push_back(b);
        }
        m_by_body.erase(tree.body);
        m_falling.erase(tree.body);
        tree.body = k_no_body;
        m_physics.remove_many(whole);
        const std::vector<BodyId> ids = m_physics.add_many(descs);
        for (usize k = 0; k < logs.size(); ++k) {
            logs[k].body = ids[k];
            if (ids[k] == k_no_body) {
                ++m_refused;
            } else {
                m_by_log[ids[k]] = {coord, 0}; // (its place: show_logs, below)
            }
        }
    }
    entry->at = lies;
    entry->moving = false; // (its body is gone: nothing would say so later)
    entry->logged = true;
    chop.logged = true;
    cell.logs.insert(std::upper_bound(cell.logs.begin(), cell.logs.end(), chop.index,
                                      [](u32 i, const Log& l) { return i < l.tree; }),
                     logs.begin(), logs.end());
    show_logs(coord, cell);
    redraw(coord);
}

void Forest::stand(world::CellCoord coord, Cell& cell, u32 index, std::vector<BodyId>& now) {
    Tree& t = cell.trees[index];
    if (t.kept) return;
    if (t.fallen) {
        if (t.body != k_no_body) {
            m_by_body.erase(t.body);
            const std::optional<BodyState> st = m_physics.state(t.body);
            (m_falling.erase(t.body) > 0 || (st && st->active) ? now : m_doomed).push_back(t.body);
            t.body = k_no_body;
        }
        if (t.laid) --m_laid;
        t.fallen = false;
        t.laid = false;
        t.tipping = false;
        t.broken = 0.0f;
        --cell.fallen;
        --m_fallen_count;
        cell.next = 0; // its trunk made again where it stood
    }
    drop_logs(cell, index, now);
    std::erase_if(cell.chops, [&](Chop& c) {
        if (c.index != index) return false;
        drop_stump(c);
        return true;
    });
    if (const auto f = m_fallen.find(coord); f != m_fallen.end()) {
        std::erase_if(f->second.trees, [&](const FallenTree& ft) { return ft.point == t.spot.point; });
        show_logs(coord, cell);
        if (f->second.trees.empty() && f->second.logs.empty()) m_fallen.erase(f);
    }
    show_chops(coord, cell);
    redraw(coord);
}

void Forest::regrow() {
    if (!(m_settings.chop_regrow > 0.0f) || m_chopped.empty()) return;
    const u64 after = static_cast<u64>(static_cast<double>(m_settings.chop_regrow) / static_cast<double>(PhysicsWorld::k_step_seconds));
    std::vector<std::pair<world::CellCoord, u32>> due;
    for (const auto& [coord, shown] : m_chopped) {
        const Cell& cell = m_cells.at(coord);
        for (const Chop& c : cell.chops) {
            if (c.felled && !c.snapped && !cell.trees[c.index].kept && m_steps - c.felled_at >= after) due.push_back({coord, c.index});
        }
    }
    if (due.empty()) return;
    std::sort(due.begin(), due.end(), [](const auto& a, const auto& b) {
        return std::tie(a.first.x, a.first.z, a.second) < std::tie(b.first.x, b.first.z, b.second);
    });
    std::vector<BodyId> now;
    for (const auto& [coord, index] : due) {
        stand(coord, m_cells.at(coord), index, now);
        ++m_regrown;
    }
    std::sort(now.begin(), now.end());
    m_physics.remove_many(now);
}

void Forest::show_chops(world::CellCoord coord, const Cell& cell) {
    if (cell.chops.empty()) {
        m_chopped.erase(coord);
        return;
    }
    ChoppedCell& out = m_chopped[coord];
    out.serial = cell.serial;
    out.trees.clear();
    for (const Chop& c : cell.chops) {
        const TreeSpot& spot = cell.trees[c.index].spot;
        out.trees.push_back({spot.point, c.cut, c.yaw, stage_of(c, spot), c.felled});
    }
}

Forest::ChopResult Forest::chop(world::CellCoord coord, u32 point, const DVec3& at, const Vec3& from, float damage) {
    ChopResult result;
    const auto found = m_cells.find(coord);
    if (found == m_cells.end() || !finite(at) || !std::isfinite(damage) || !(damage > 0.0f) ||
        !std::isfinite(from.x) || !std::isfinite(from.y) || !std::isfinite(from.z)) {
        return result;
    }
    Cell& cell = found->second;
    const auto it = std::lower_bound(cell.trees.begin(), cell.trees.end(), point,
                                     [](const Tree& t, u32 p) { return t.spot.point < p; });
    if (it == cell.trees.end() || it->spot.point != point) return result;
    Tree& tree = *it;
    const u32 index = static_cast<u32>(it - cell.trees.begin());
    const bool whole = tree.spot.chop_at < 0.0f; // what draws it cannot show a cut
    if (tree.fallen) {
        // Chopped down: blows on its top where it lies go toward cutting it into logs.
        const auto lying = std::lower_bound(cell.chops.begin(), cell.chops.end(), index,
                                            [](const Chop& c, u32 i) { return c.index < i; });
        if (lying == cell.chops.end() || lying->index != index || !lying->felled || lying->logged || tree.kept || tree.tipping ||
            !(tree.spot.log_length > 0.0f)) {
            return result;
        }
        lying->log_taken += damage;
        result.hit = true;
        result.felled = true;
        result.stage = stage_of(*lying, tree.spot);
        if (lying->log_taken >= m_settings.chop_log_health) {
            make_logs(coord, cell, *lying);
            result.logged = lying->logged;
            if (!lying->logged) result.hit = false; // (too thin or short for one log: it stays as it lies)
        }
        return result;
    }
    if (!(tree.spot.trunk_radius >= m_settings.chop_min_radius)) return result;
    const Vec3 axis = axis_of(tree.spot.at);
    const DVec3 rel_d = at - tree.spot.at.position;
    const float along = dot(Vec3{static_cast<float>(rel_d.x), static_cast<float>(rel_d.y), static_cast<float>(rel_d.z)}, axis);
    const float low = std::max(m_settings.chop_low, 0.0f), high = std::max(m_settings.chop_high, low);
    // (A blow a little under or over the zone still lands in it; one up in the crown misses.)
    if (!(along >= -0.5f) || !(along <= high + 1.0f) || !(along <= tree.spot.height)) return result;
    auto chop = std::lower_bound(cell.chops.begin(), cell.chops.end(), index,
                                 [](const Chop& c, u32 i) { return c.index < i; });
    if (chop == cell.chops.end() || chop->index != index) {
        Chop fresh;
        fresh.index = index;
        fresh.cut = std::isfinite(tree.spot.chop_at) && tree.spot.chop_at > 0.0f
                        ? std::min(tree.spot.chop_at, tree.spot.height)
                        : std::clamp(along, low, std::min(high, std::max(tree.spot.height - 2.0f * tree.spot.trunk_radius, low)));
        // The notch opens toward where the blow came from, in the tree's own frame.
        const Vec3 open = across_of(tree.spot.at, from * -1.0f);
        const Vec3 own = rotate(conjugate(tree.spot.at.rotation), open);
        fresh.yaw = std::atan2(own.x, own.z);
        chop = cell.chops.insert(chop, fresh);
    }
    const float health = chop_health(tree.spot);
    chop->taken = std::min(chop->taken + damage, health);
    result.hit = true;
    result.health = health - chop->taken;
    if (chop->taken >= health) {
        // Through: it falls toward its notch.
        const Vec3 open = rotate(tree.spot.at.rotation, Vec3{std::sin(chop->yaw), 0.0f, std::cos(chop->yaw)});
        std::vector<Topple> one{{coord, index, open, tree.spot.strength, chop->cut}};
        const bool near = tree.body != k_no_body;
        if (whole) {
            // Not cut: it falls as any felled tree does, its notch gone with it (topple, lay).
            one[0].cut = 0.0f;
            result.stage = stage_of(*chop, tree.spot);
            result.felled = (near ? topple(one, 1, false) : lay(one, 1, false, false)) > 0;
            if (!result.felled) show_chops(coord, cell);
            redraw(coord);
            return result;
        }
        const usize fell = near ? topple(one, 1, false) : lay(one, 1, false, false);
        // (topple and lay touch no chop of a tree cut: the iterator holds.)
        chop->felled = fell > 0;
        chop->felled_at = m_steps;
        // What is left standing: a fixed body from the foot to the cut (far off: made by a
        // sync once the camera is near).
        if (chop->felled && near && chop->stump == k_no_body) make_stump(cell, *chop);
        result.felled = chop->felled;
    }
    result.stage = stage_of(*chop, tree.spot);
    show_chops(coord, cell);
    redraw(coord);
    return result;
}

ForestStats Forest::stats() const {
    ForestStats s;
    s.cells = static_cast<u32>(m_cells.size());
    for (const auto& [coord, cell] : m_cells) {
        s.trees += cell.trees.size();
        s.chopped += static_cast<u32>(cell.chops.size());
        for (const Chop& c : cell.chops) s.snapped += c.snapped ? 1 : 0;
        if (wants(coord, m_camera)) {
            for (usize i = cell.next; i < cell.trees.size(); ++i) {
                if (!cell.trees[i].fallen && cell.trees[i].body == k_no_body) ++s.waiting;
            }
        }
    }
    for (const auto& [coord, cell] : m_cells) {
        for (const Log& l : cell.logs) ++(l.butt ? s.broken : s.logs);
    }
    s.queued = m_waiting;
    s.tipping = static_cast<u32>(m_tips.size());
    s.unbroken = m_unbroken;
    s.regrown = m_regrown;
    s.trunks = m_trunks;
    s.falling = static_cast<u32>(m_falling.size());
    s.fallen = m_fallen_count;
    s.refused = m_refused;
    s.shrugged = m_shrugged;
    s.spin = m_spin;
    s.spin_peak = m_spin_peak;
    s.laid = m_laid;
    s.kept = m_kept;
    return s;
}

} // namespace giant::sim
