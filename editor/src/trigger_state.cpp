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

// How far the zone reaches from its middle, across x and z.
std::pair<double, double> reach(const world::TriggerZone& z) {
    if (z.shape == world::TriggerShape::sphere) {
        const double r = 0.5 * static_cast<double>(z.size.x);
        return {r, r};
    }
    const double a = static_cast<double>(z.yaw_degrees) * k_pi / 180.0;
    const double c = std::abs(std::cos(a));
    const double s = std::abs(std::sin(a));
    const double hx = 0.5 * static_cast<double>(z.size.x);
    const double hz = 0.5 * static_cast<double>(z.size.z);
    return {c * hx + s * hz, s * hx + c * hz};
}

const world::Transform* posed_or_placed(const world::Scene& scene, const DrawnPoseMaps& drawn, world::EntityId id) {
    if (const world::Transform* t = drawn_pose(drawn, id)) return t;
    if (const world::Entity* e = scene.find(id)) return &e->transform;
    return nullptr;
}

} // namespace

std::string trigger_action_refusal(const world::TriggerAction& action) {
    if (!key_may_run(action.command)) {
        return action.command + " is not for a trigger (it runs what a game does as it is played, as a key: grow, speak, "
                                "show_toast, play_cutscene, enable_trigger, ...)";
    }
    const ai::Json args = ai::Json::parse(action.args, nullptr, false);
    if (!args.is_object()) return "its args are not an object";
    for (const char* no : {"wait", "force", "resolve"}) {
        if (args.contains(no)) return std::string("`") + no + "` is not for a trigger";
    }
    return {};
}

bool TriggerState::enabled(const world::TriggerZone& zone) const {
    if (const auto z = m_zones.find(zone.name); z != m_zones.end() && z->second.enabled) return *z->second.enabled;
    return zone.enabled;
}

const TriggerState::Zone* TriggerState::zone(const std::string& name) const {
    const auto z = m_zones.find(name);
    return z == m_zones.end() ? nullptr : &z->second;
}

bool TriggerState::set_enabled(const world::Scene& scene, const std::string& name, bool on) {
    const auto it = std::find_if(scene.triggers.begin(), scene.triggers.end(),
                                 [&](const world::TriggerZone& z) { return z.name == name; });
    if (it == scene.triggers.end()) return false;
    m_zones[name].enabled = on;
    return true;
}

void TriggerState::stop() {
    m_zones.clear();
    m_waiting.clear();
    m_seconds = 0.0;
    m_scene = 0;
}

void TriggerState::gather(const world::Scene& scene, const TriggerWatch& watch, bool bodies, bool people) {
    m_bodies.clear();
    m_people.clear();
    const auto put = [](std::vector<Point>& out, u64 id, const DVec3& at) {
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

void TriggerState::find_inside(const world::Scene& scene, const world::TriggerZone& z, const TriggerWatch& watch,
                               std::vector<u64>& out) const {
    out.clear();
    switch (z.who) {
    case world::TriggerWho::player:
        if (watch.player && world::trigger_contains(z, *watch.player)) out.push_back(k_player);
        return;
    case world::TriggerWho::entities:
        for (const u64 id : z.entities) {
            if (const world::Transform* t = posed_or_placed(scene, watch.drawn, id); t != nullptr && world::trigger_contains(z, t->position)) {
                out.push_back(id);
            }
        }
        break;
    case world::TriggerWho::bodies:
    case world::TriggerWho::people: {
        const std::vector<Point>& points = z.who == world::TriggerWho::bodies ? m_bodies : m_people;
        if (points.empty()) return;
        const auto [rx, rz] = reach(z);
        const i64 x0 = column_of(z.position.x - rx);
        const i64 x1 = column_of(z.position.x + rx);
        const i64 z0 = column_of(z.position.z - rz);
        const i64 z1 = column_of(z.position.z + rz);
        const auto by_key = [](const Point& p, u64 key) { return p.key < key; };
        if (static_cast<u64>(x1 - x0 + 1) > points.size()) {
            // (A zone wider than the points are many: each looked at once.)
            for (const Point& p : points) {
                if (world::trigger_contains(z, p.at)) out.push_back(p.id);
            }
        } else {
            for (i64 x = x0; x <= x1; ++x) {
                auto p = std::lower_bound(points.begin(), points.end(), column_key(x, z0), by_key);
                const u64 last = column_key(x, z1);
                for (; p != points.end() && p->key <= last; ++p) {
                    if (world::trigger_contains(z, p->at)) out.push_back(p->id);
                }
            }
        }
        break;
    }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

void TriggerState::run(const Waiting& w, ai::CommandRegistry& commands) {
    Ran ran{w.zone, w.action.command, w.enter, false, {}};
    if (std::string why = trigger_action_refusal(w.action); !why.empty()) {
        ran.error = std::move(why);
    } else {
        ai::ExecuteOptions options;
        options.record_history = false;
        const ai::CommandResult result = commands.execute(w.action.command, ai::Json::parse(w.action.args, nullptr, false), options);
        ran.ok = result.ok;
        ran.error = result.error;
    }
    // (Said once, not each time a zone's command cannot do its thing.)
    if (!ran.ok && !(m_last && !m_last->ok && m_last->zone == ran.zone && m_last->command == ran.command && m_last->error == ran.error)) {
        log_warning("editor", "trigger " + ran.zone + " (" + ran.command + "): " + ran.error);
    }
    m_last = std::move(ran);
    ++m_runs;
}

usize TriggerState::update(const world::Scene& scene, const TriggerWatch& watch, ai::CommandRegistry& commands, double seconds,
                           const std::function<bool()>& may_run) {
    if (scene.identity() != m_scene) {
        stop(); // (another scene: what the last one's zones held is gone)
        m_scene = scene.identity();
    }
    m_seconds += std::max(0.0, seconds);
    bool bodies = false;
    bool people = false;
    for (const world::TriggerZone& z : scene.triggers) {
        if (!enabled(z)) continue;
        bodies = bodies || z.who == world::TriggerWho::bodies;
        people = people || z.who == world::TriggerWho::people;
    }
    gather(scene, watch, bodies, people);
    for (auto& [name, zone] : m_zones) zone.seen = false;
    const auto queue = [this](const std::string& zone, const std::vector<world::TriggerAction>& actions, bool enter) {
        for (const world::TriggerAction& a : actions) {
            if (m_waiting.size() >= k_most_waiting) {
                ++m_dropped;
                continue;
            }
            m_waiting.push_back({zone, a, enter});
        }
    };
    for (const world::TriggerZone& z : scene.triggers) {
        Zone& zone = m_zones[z.name];
        zone.seen = true;
        if (!enabled(z)) {
            zone.inside.clear(); // (forgotten: those inside when it is turned on again go in then)
            continue;
        }
        find_inside(scene, z, watch, m_found);
        // Merged with what was inside: those gone came out, those new went in.
        m_next.clear();
        usize a = 0;
        usize b = 0;
        while (a < zone.inside.size() || b < m_found.size()) {
            if (b == m_found.size() || (a < zone.inside.size() && zone.inside[a].first < m_found[b])) {
                if (zone.inside[a].second) { // (an exit answers an enter that fired)
                    ++zone.exits;
                    queue(z.name, z.on_exit, false);
                }
                ++a;
            } else if (a == zone.inside.size() || m_found[b] < zone.inside[a].first) {
                bool fire = !(z.once && zone.fired_once) && m_seconds >= zone.quiet_until;
                if (fire) {
                    zone.fired_once = true;
                    zone.quiet_until = m_seconds + static_cast<double>(z.cooldown);
                    ++zone.enters;
                    queue(z.name, z.on_enter, true);
                }
                m_next.emplace_back(m_found[b], fire);
                ++b;
            } else {
                m_next.push_back(zone.inside[a]);
                ++a;
                ++b;
            }
        }
        zone.inside.swap(m_next);
    }
    // (Zones taken away or renamed: theirs forgotten.)
    std::erase_if(m_zones, [](const auto& z) { return !z.second.seen; });
    usize ran = 0;
    while (!m_waiting.empty() && ran < k_most_runs_a_frame && (!may_run || may_run())) {
        const Waiting w = std::move(m_waiting.front());
        m_waiting.pop_front();
        run(w, commands);
        ++ran;
    }
    return ran;
}

} // namespace giant::editor
