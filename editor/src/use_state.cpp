#include "use_state.h"

#include "trigger_state.h"

#include "giant/core/log.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

bool finite(const DVec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

} // namespace

UseState::UseState() {
    // (Room made once: a frame of play allocates nothing.)
    m_candidates.reserve(world::k_max_uses);
    m_hidden_until.reserve(world::k_max_uses);
    m_shown.reserve(world::k_max_name_bytes);
    m_shown_label.reserve(world::k_max_use_label);
    m_points.reserve(64);
}

std::optional<DVec3> UseState::place(const world::Scene& scene, const DrawnPoseMaps& drawn, const world::UsePoint& point) {
    if (point.entity == 0) return point.position;
    const world::Transform* t = drawn_pose(drawn, point.entity);
    if (t == nullptr) {
        const world::Entity* e = scene.find(point.entity);
        if (e == nullptr) return std::nullopt;
        t = &e->transform;
    }
    const Vec3 local{static_cast<float>(point.position.x) * t->scale.x, static_cast<float>(point.position.y) * t->scale.y,
                     static_cast<float>(point.position.z) * t->scale.z};
    const Vec3 turned = rotate(t->rotation, local);
    const DVec3 at = t->position + DVec3{static_cast<double>(turned.x), static_cast<double>(turned.y), static_cast<double>(turned.z)};
    if (!finite(at)) return std::nullopt;
    return at;
}

void UseState::follow(const world::Scene& scene) {
    // (Another scene: what the last one's points held is gone. As a trigger zone's.)
    if (m_scene != 0 && scene.identity() != m_scene) stop();
    m_scene = scene.identity();
}

void UseState::stop() {
    m_points.clear();
    m_hidden_until.clear();
    m_shown.clear();
    m_shown_label.clear();
    m_seconds = 0.0;
    m_sight_checks = 0;
    m_scene = 0;
    m_asked = false;
    m_pressing.clear();
    m_pressing_left = 0;
}

std::vector<UseState::Kept> UseState::kept() const {
    std::vector<Kept> out;
    for (const auto& [name, point] : m_points) {
        const bool unfinished = m_pressing_left > 0 && name == m_pressing;
        const double quiet_for = unfinished ? 0.0 : std::max(0.0, point.quiet_until - m_seconds);
        const bool fired = point.fired_once && !unfinished;
        const u64 used = unfinished && point.used > 0 ? point.used - 1 : point.used;
        if (!fired && used == 0 && !point.enabled && quiet_for <= 0.0) continue;
        out.push_back({name, fired, point.enabled, used, quiet_for});
    }
    std::sort(out.begin(), out.end(), [](const Kept& a, const Kept& b) { return a.name < b.name; });
    return out;
}

void UseState::restore(const Kept& kept) {
    Point& point = m_points[kept.name];
    point.fired_once = kept.fired_once;
    point.enabled = kept.enabled;
    point.used = kept.used;
    point.quiet_until = m_seconds + (std::isfinite(kept.quiet_for) ? std::max(0.0, kept.quiet_for) : 0.0);
}

void UseState::hide(double seconds) {
    if (m_scene != 0 && std::isfinite(seconds)) m_seconds += std::max(0.0, seconds);
    if (!m_shown.empty()) {
        m_shown.clear();
        m_shown_label.clear();
    }
}

bool UseState::enabled(const world::UsePoint& point) const {
    if (const auto it = m_points.find(point.name); it != m_points.end() && it->second.enabled) return *it->second.enabled;
    return point.enabled;
}

const UseState::Point* UseState::point(const std::string& name) const {
    const auto it = m_points.find(name);
    return it == m_points.end() ? nullptr : &it->second;
}

bool UseState::set_enabled(const world::Scene& scene, const std::string& name, bool on) {
    if (std::none_of(scene.uses.begin(), scene.uses.end(), [&](const world::UsePoint& u) { return u.name == name; })) return false;
    follow(scene);
    m_points[name].enabled = on;
    if (!on && m_shown == name) {
        m_shown.clear();
        m_shown_label.clear();
    }
    return true;
}

void UseState::update(const world::Scene& scene, const UseWatch& watch, double seconds) {
    follow(scene);
    m_seconds += std::max(0.0, seconds);
    m_sight_checks = 0;
    m_candidates.clear();
    // (Points added or taken away: what was found hidden was of other points.)
    if (m_hidden_until.size() != scene.uses.size()) m_hidden_until.assign(scene.uses.size(), 0.0);
    const bool can_look = finite(watch.eyes) && std::isfinite(watch.forward.x) && std::isfinite(watch.forward.y) &&
                          std::isfinite(watch.forward.z);
    if (can_look) {
        const double tan_look = std::tan(static_cast<double>(k_look_degrees) * 3.14159265358979323846 / 180.0);
        const DVec3 fwd{static_cast<double>(watch.forward.x), static_cast<double>(watch.forward.y), static_cast<double>(watch.forward.z)};
        for (usize i = 0; i < scene.uses.size(); ++i) {
            const world::UsePoint& u = scene.uses[i];
            // (A point of the world's own, out of reach: one subtraction, no lookups.)
            if (u.entity == 0) {
                const DVec3 d = u.position - watch.eyes;
                const double reach = static_cast<double>(u.reach);
                if (std::abs(d.x) > reach || std::abs(d.y) > reach || std::abs(d.z) > reach) continue;
            }
            const std::optional<DVec3> at = place(scene, watch.drawn, u);
            if (!at) continue;
            const DVec3 d = *at - watch.eyes;
            const double far2 = d.x * d.x + d.y * d.y + d.z * d.z;
            const double reach = static_cast<double>(u.reach);
            if (!(far2 <= reach * reach)) continue;
            const double along = d.x * fwd.x + d.y * fwd.y + d.z * fwd.z;
            const double off = std::sqrt(std::max(0.0, far2 - along * along)); // metres off the line of sight
            float score;
            if (u.look) {
                // (Looked at: within the cone, or within arm's reach of the line of sight and not behind.)
                const double allowed = std::max(static_cast<double>(k_near_metres), along * tan_look);
                if (along < -static_cast<double>(k_near_metres) || off > allowed) continue;
                // (How far off the middle of the view it is, 0 dead ahead to 2 right behind: one behind
                // the eyes never goes before one in front.)
                score = static_cast<float>(1.0 - along / std::max(1e-6, std::sqrt(far2)));
            } else {
                // (Not needing a look: after every looked-at point, nearest first.)
                score = 3.0f + static_cast<float>(std::sqrt(far2));
            }
            if (!enabled(u)) continue;
            if (const auto it = m_points.find(u.name); it != m_points.end()) {
                if ((u.once && it->second.fired_once) || m_seconds < it->second.quiet_until) continue;
            }
            m_candidates.push_back({i, score, *at});
        }
    }
    std::sort(m_candidates.begin(), m_candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.score != b.score ? a.score < b.score : a.index < b.index;
    });
    const world::UsePoint* found = nullptr;
    DVec3 found_at{};
    for (const Candidate& c : m_candidates) {
        const world::UsePoint& u = scene.uses[c.index];
        if (!u.through_walls && watch.blocked) {
            if (m_seconds < m_hidden_until[c.index]) continue;     // (found hidden a moment ago)
            if (m_sight_checks >= k_most_sight_checks) continue;   // (no rays left this frame: one that needs none may still be found)
            ++m_sight_checks;
            if (watch.blocked(watch.eyes, c.at, u.entity)) {
                m_hidden_until[c.index] = m_seconds + k_hidden_for;
                continue;
            }
        }
        found = &u;
        found_at = c.at;
        break;
    }
    if (found == nullptr) {
        if (!m_shown.empty()) {
            m_shown.clear();
            m_shown_label.clear();
        }
        return;
    }
    if (m_shown != found->name) m_shown = found->name;
    if (m_shown_label != found->label) m_shown_label = found->label;
    m_shown_at = found_at;
}

bool UseState::press(const world::Scene& scene, ai::CommandRegistry& commands, const std::function<bool()>& may_run) {
    if (m_shown.empty() || m_scene == 0 || scene.identity() != m_scene) return false; // (another scene since it was found)
    const auto it = std::find_if(scene.uses.begin(), scene.uses.end(), [&](const world::UsePoint& u) { return u.name == m_shown; });
    if (it == scene.uses.end()) return false;
    // (A copy: an action may change the scene.)
    const world::UsePoint used = *it;
    Point& state = m_points[used.name];
    state.fired_once = true;
    state.quiet_until = m_seconds + static_cast<double>(used.cooldown);
    ++state.used;
    if (told) told("use.used", used.name);
    if (used.once || used.cooldown > 0.0f) {
        m_shown.clear(); // (not shown again until it may be used again)
        m_shown_label.clear();
    }
    m_pressing = used.name;
    m_pressing_left = used.actions.size();
    for (const world::TriggerAction& a : used.actions) {
        if (may_run && !may_run()) break;
        --m_pressing_left;
        Ran ran{used.name, a.command, false, {}};
        const ai::Json args = ai::Json::parse(a.args, nullptr, false);
        if (std::string why = trigger_action_refusal(a, args); !why.empty()) {
            ran.error = std::move(why);
        } else {
            ai::ExecuteOptions options;
            options.record_history = false;
            const ai::CommandResult result = commands.execute(a.command, trigger_args_with_other(args, used.entity), options);
            ran.ok = result.ok;
            ran.error = result.error;
        }
        if (!ran.ok) {
            // (Said once a play for each point. Looked up again: an action may have stopped play.)
            const auto now = m_points.find(used.name);
            if (now != m_points.end() && !now->second.warned) {
                now->second.warned = true;
                log_warning("editor", "use point " + ran.point + " (" + ran.command + "): " + ran.error);
            }
        }
        m_last = std::move(ran);
        ++m_runs;
    }
    m_pressing.clear();
    m_pressing_left = 0;
    return true;
}

} // namespace giant::editor
