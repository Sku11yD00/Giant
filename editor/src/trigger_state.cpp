#include "trigger_state.h"

#include "key_binds.h"

#include "giant/core/log.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

constexpr double k_pi = 3.14159265358979323846;

i64 column_of(double v) {
    const double c = std::floor(v / TriggerState::k_column);
    return static_cast<i64>(std::clamp(c, -2.0e9, 2.0e9));
}

u64 column_key(i64 cx, i64 cz) {
    // (Biased so the keys of one x sort by z: a zone's row of columns is one run.)
    return (static_cast<u64>(static_cast<u32>(cx + 2147483648LL)) << 32) | static_cast<u64>(static_cast<u32>(cz + 2147483648LL));
}

bool finite(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

// A zone's shape with its turn worked out once (world::trigger_contains, without the sine and cosine per point).
struct Shape {
    const world::TriggerZone& z;
    double c = 1.0;
    double s = 0.0;
    double hx = 0.0;
    double hy = 0.0;
    double hz = 0.0;
    double r2 = 0.0;
    explicit Shape(const world::TriggerZone& zone) : z(zone) {
        if (z.shape == world::TriggerShape::sphere) {
            const double r = 0.5 * static_cast<double>(z.size.x);
            r2 = r * r;
            hx = hz = r;
        } else {
            const double a = static_cast<double>(z.yaw_degrees) * k_pi / 180.0;
            c = std::cos(a);
            s = std::sin(a);
            hx = 0.5 * static_cast<double>(z.size.x);
            hy = 0.5 * static_cast<double>(z.size.y);
            hz = 0.5 * static_cast<double>(z.size.z);
        }
    }
    bool contains(const DVec3& p) const {
        const DVec3 d = p - z.position;
        if (z.shape == world::TriggerShape::sphere) return d.x * d.x + d.y * d.y + d.z * d.z <= r2;
        const double x = c * d.x - s * d.z;
        const double zz = s * d.x + c * d.z;
        return std::abs(x) <= hx && std::abs(d.y) <= hy && std::abs(zz) <= hz;
    }
    // How far it reaches from its middle, across x and z.
    std::pair<double, double> reach() const {
        if (z.shape == world::TriggerShape::sphere) return {hx, hz};
        const double ac = std::abs(c);
        const double as = std::abs(s);
        return {ac * hx + as * hz, as * hx + ac * hz};
    }
};

const world::Transform* posed_or_placed(const world::Scene& scene, const DrawnPoseMaps& drawn, world::EntityId id) {
    if (const world::Transform* t = drawn_pose(drawn, id)) return t;
    if (const world::Entity* e = scene.find(id)) return &e->transform;
    return nullptr;
}

} // namespace

bool trigger_may_run(std::string_view command) { return key_may_run(command) && command != "load_game"; }

std::string trigger_action_refusal(const world::TriggerAction& action, const ai::Json& args) {
    if (!trigger_may_run(action.command)) {
        return action.command + " is not for a trigger (it runs what a game does as it is played, as a key but load_game: "
                                "grow, speak, show_toast, play_cutscene, enable_trigger, ...)";
    }
    if (!args.is_object()) return "its args are not an object";
    for (const char* no : {"wait", "force", "resolve"}) {
        if (args.contains(no)) return std::string("`") + no + "` is not for a trigger";
    }
    return {};
}

std::string trigger_action_refusal(const world::TriggerAction& action) {
    return trigger_action_refusal(action, ai::Json::parse(action.args, nullptr, false));
}

ai::Json trigger_args_with_other(ai::Json args, u64 other) {
    if (!args.is_object()) return args;
    for (auto& [key, value] : args.items()) {
        if (value.is_string() && value.get_ref<const std::string&>() == "$other") value = other;
    }
    return args;
}

bool TriggerState::enabled(const world::TriggerZone& zone) const {
    if (const auto z = m_zones.find(zone.name); z != m_zones.end() && z->second.enabled) return *z->second.enabled;
    return zone.enabled;
}

const TriggerState::Zone* TriggerState::zone(const std::string& name) const {
    const auto z = m_zones.find(name);
    return z == m_zones.end() ? nullptr : &z->second;
}

void TriggerState::follow(const world::Scene& scene) {
    // (Another scene: what the last one's zones held is gone. The first look of a play only takes the scene on,
    // keeping what enable_trigger said before it.)
    if (m_scene != 0 && scene.identity() != m_scene) stop();
    m_scene = scene.identity();
}

bool TriggerState::set_enabled(const world::Scene& scene, const std::string& name, bool on) {
    const auto it = std::find_if(scene.triggers.begin(), scene.triggers.end(),
                                 [&](const world::TriggerZone& z) { return z.name == name; });
    if (it == scene.triggers.end()) return false;
    follow(scene);
    Zone& z = m_zones[name];
    z.enabled = on;
    if (!on) {
        z.on = false; // (what it had waiting does not run, though it is turned on again before its turn)
        std::erase_if(m_waiting, [&](const Waiting& w) { return w.zone == name; });
    }
    return true;
}

std::vector<TriggerState::Kept> TriggerState::kept() const {
    std::vector<Kept> out;
    for (const auto& [name, zone] : m_zones) {
        // (Commands of its enter still wait: as not fired, so that a load runs them.)
        const bool unfinished = std::any_of(m_waiting.begin(), m_waiting.end(), [&](const Waiting& w) { return w.enter && w.zone == name; });
        const double quiet_for = unfinished ? 0.0 : std::max(0.0, zone.quiet_until - m_seconds);
        const bool fired = zone.fired_once && !unfinished;
        const bool occupied = !unfinished && (zone.group_fired || std::any_of(zone.inside.begin(), zone.inside.end(), [](const auto& in) { return in.second; }));
        if (!fired && zone.enters == 0 && zone.exits == 0 && !zone.enabled && quiet_for <= 0.0) continue;
        out.push_back({name, fired, zone.enabled, zone.enters, zone.exits, quiet_for, occupied});
    }
    std::sort(out.begin(), out.end(), [](const Kept& a, const Kept& b) { return a.name < b.name; });
    return out;
}

void TriggerState::restore(const Kept& kept) {
    Zone& zone = m_zones[kept.name];
    zone.fired_once = kept.fired_once;
    zone.enabled = kept.enabled;
    if (kept.enabled && !*kept.enabled) zone.on = false;
    zone.enters = kept.enters;
    zone.exits = kept.exits;
    zone.quiet_until = m_seconds + (std::isfinite(kept.quiet_for) ? std::max(0.0, kept.quiet_for) : 0.0);
    zone.held = kept.occupied;
}

void TriggerState::stop() {
    m_zones.clear();
    m_waiting.clear();
    m_seconds = 0.0;
    m_cursor = 0;
    m_scene = 0;
}

void TriggerState::gather(const world::Scene& scene, const TriggerWatch& watch, bool bodies, bool people) {
    m_bodies.clear();
    m_people.clear();
    const auto put = [](std::vector<Point>& out, u64 id, const DVec3& at) {
        if (!finite(at)) return;
        out.push_back({column_key(column_of(at.x), column_of(at.z)), id, at});
    };
    if (bodies && watch.bodies != nullptr) {
        m_bodies.reserve(watch.bodies->size());
        for (const auto& [id, t] : *watch.bodies) {
            // (Where it is drawn: grown, or moved by a cutscene, over the physics' own.)
            const world::Transform* drawn = drawn_pose(watch.drawn, id);
            put(m_bodies, id, drawn != nullptr ? drawn->position : t.position);
        }
        std::sort(m_bodies.begin(), m_bodies.end(), [](const Point& a, const Point& b) { return a.key < b.key; });
    }
    if (people) {
        const std::vector<world::Entity>& all = scene.entities();
        for (usize i = scene.authored(); i < all.size(); ++i) {
            const world::Entity& e = all[i];
            const world::Transform* t = drawn_pose(watch.drawn, e.id);
            put(m_people, e.id, t != nullptr ? t->position : e.transform.position);
        }
        std::sort(m_people.begin(), m_people.end(), [](const Point& a, const Point& b) { return a.key < b.key; });
    }
}

usize TriggerState::find_inside(const world::Scene& scene, const world::TriggerZone& z, const TriggerWatch& watch,
                                std::vector<u64>& out) const {
    out.clear();
    const Shape shape(z);
    usize looks = 0;
    switch (z.who) {
    case world::TriggerWho::player:
        if (watch.player && shape.contains(*watch.player)) out.push_back(k_player);
        return 1;
    case world::TriggerWho::entities:
        for (const u64 id : z.entities) {
            if (const world::Transform* t = posed_or_placed(scene, watch.drawn, id); t != nullptr && shape.contains(t->position)) {
                out.push_back(id);
            }
        }
        looks = z.entities.size();
        break;
    case world::TriggerWho::bodies:
    case world::TriggerWho::people: {
        const std::vector<Point>& points = z.who == world::TriggerWho::bodies ? m_bodies : m_people;
        if (points.empty()) return 1;
        const auto [rx, rz] = shape.reach();
        const i64 x0 = column_of(z.position.x - rx);
        const i64 x1 = column_of(z.position.x + rx);
        const i64 z0 = column_of(z.position.z - rz);
        const i64 z1 = column_of(z.position.z + rz);
        const auto by_key = [](const Point& p, u64 key) { return p.key < key; };
        if (static_cast<u64>(x1 - x0 + 1) > points.size()) {
            // (A zone wider than the points are many: each looked at once.)
            for (const Point& p : points) {
                if (shape.contains(p.at)) out.push_back(p.id);
            }
            looks = points.size();
        } else {
            looks = static_cast<usize>(x1 - x0 + 1); // (a search a row)
            for (i64 x = x0; x <= x1; ++x) {
                auto p = std::lower_bound(points.begin(), points.end(), column_key(x, z0), by_key);
                const u64 last = column_key(x, z1);
                for (; p != points.end() && p->key <= last; ++p, ++looks) {
                    if (shape.contains(p->at)) out.push_back(p->id);
                }
            }
        }
        break;
    }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return looks;
}

void TriggerState::run(const Waiting& w, ai::CommandRegistry& commands) {
    Ran ran{w.zone, w.action.command, w.enter, false, {}};
    const ai::Json args = ai::Json::parse(w.action.args, nullptr, false);
    if (std::string why = trigger_action_refusal(w.action, args); !why.empty()) {
        ran.error = std::move(why);
    } else {
        ai::ExecuteOptions options;
        options.record_history = false;
        const ai::CommandResult result = commands.execute(w.action.command, trigger_args_with_other(args, w.other == k_player ? 0 : w.other), options);
        ran.ok = result.ok;
        ran.error = result.error;
    }
    // (Said once a play for each zone, not each time its command cannot do its thing.)
    if (!ran.ok) {
        if (const auto z = m_zones.find(ran.zone); z != m_zones.end() && !z->second.warned) {
            z->second.warned = true;
            log_warning("editor", "trigger " + ran.zone + " (" + ran.command + "): " + ran.error);
        }
    }
    m_last = std::move(ran);
    ++m_runs;
}

usize TriggerState::update(const world::Scene& scene, const TriggerWatch& watch, ai::CommandRegistry& commands, double seconds,
                           const std::function<bool()>& may_run) {
    follow(scene);
    m_seconds += std::max(0.0, seconds);
    bool bodies = false;
    bool people = false;
    for (auto& [name, zone] : m_zones) zone.seen = false;
    for (const world::TriggerZone& z : scene.triggers) {
        Zone& zone = m_zones[z.name];
        zone.seen = true;
        zone.on = enabled(z);
        if (zone.each != z.each || zone.who != z.who) {
            // (Changed how it counts or what it watches: what it held is of the old way, forgotten.)
            zone.each = z.each;
            zone.who = z.who;
            zone.inside.clear();
            zone.group_fired = false;
        }
        if (!zone.on) {
            // (Forgotten: those inside when it is turned on again go in then.)
            zone.inside.clear();
            zone.group_fired = false;
            continue;
        }
        bodies = bodies || z.who == world::TriggerWho::bodies;
        people = people || z.who == world::TriggerWho::people;
    }
    // (Zones taken away or renamed: theirs forgotten.)
    std::erase_if(m_zones, [](const auto& z) { return !z.second.seen; });
    gather(scene, watch, bodies, people);

    usize queued = 0; // (this zone's, this frame)
    const auto queue = [this, &queued](const std::string& name, Zone& zone, const std::vector<world::TriggerAction>& actions,
                                       u64 other, bool enter) {
        for (usize i = 0; i < actions.size(); ++i) {
            if (m_waiting.size() >= k_most_waiting || queued >= k_most_queued_a_zone) {
                m_dropped += actions.size() - i;
                zone.dropped += actions.size() - i;
                return;
            }
            m_waiting.push_back({name, actions[i], other, enter});
            ++queued;
        }
    };
    const usize count = scene.triggers.size();
    if (m_cursor >= count) m_cursor = 0;
    usize looks = 0;
    m_looked = 0;
    for (usize n = 0; n < count && looks < k_looks_a_frame; ++n) {
        const usize at = (m_cursor + n) % count;
        const world::TriggerZone& z = scene.triggers[at];
        ++m_looked;
        Zone& zone = m_zones[z.name];
        if (!zone.on) continue;
        looks += find_inside(scene, z, watch, m_found);
        queued = 0;
        const bool was_empty = zone.inside.empty();
        const auto may_enter = [&] { return !(z.once && zone.fired_once) && m_seconds >= zone.quiet_until; };
        const auto entered = [&](u64 other) {
            zone.fired_once = true;
            zone.quiet_until = m_seconds + static_cast<double>(z.cooldown);
            ++zone.enters;
            if (told) told("zone.entered", z.name);
            queue(z.name, zone, z.on_enter, other, true);
        };
        // Merged with what was inside: those gone came out, those new went in.
        m_next.clear();
        usize a = 0;
        usize b = 0;
        while (a < zone.inside.size() || b < m_found.size()) {
            if (b == m_found.size() || (a < zone.inside.size() && zone.inside[a].first < m_found[b])) {
                if (z.each && zone.inside[a].second) { // (an exit answers an enter that fired)
                    ++zone.exits;
                    if (told) told("zone.left", z.name);
                    queue(z.name, zone, z.on_exit, zone.inside[a].first, false);
                }
                ++a;
            } else if (a == zone.inside.size() || m_found[b] < zone.inside[a].first) {
                // (Restored occupied: inside already when the game was saved, its enter fired then.)
                const bool fire = !zone.held && z.each && may_enter();
                if (fire) entered(m_found[b]);
                m_next.emplace_back(m_found[b], fire || (zone.held && z.each));
                ++b;
            } else {
                m_next.push_back(zone.inside[a]);
                ++a;
                ++b;
            }
        }
        if (!z.each) {
            // As a group: in as the first goes in, out as the last comes out.
            if (was_empty && !m_next.empty() && zone.held) {
                zone.group_fired = true;
            } else if (was_empty && !m_next.empty() && may_enter()) {
                zone.group_fired = true;
                entered(m_next.front().first);
            } else if (!was_empty && m_next.empty() && zone.group_fired) {
                zone.group_fired = false;
                ++zone.exits;
                if (told) told("zone.left", z.name);
                queue(z.name, zone, z.on_exit, zone.inside.front().first, false);
            }
        }
        zone.inside.swap(m_next);
        zone.held = false;
    }
    m_cursor = count == 0 ? 0 : (m_cursor + m_looked) % count;

    usize ran = 0;
    while (!m_waiting.empty() && ran < k_most_runs_a_frame && (!may_run || may_run())) {
        const Waiting w = std::move(m_waiting.front());
        m_waiting.pop_front();
        // (Its zone turned off or taken away since: what it had waiting does not run.)
        if (const auto z = m_zones.find(w.zone); z == m_zones.end() || !z->second.on) continue;
        run(w, commands);
        ++ran;
    }
    return ran;
}

} // namespace giant::editor
