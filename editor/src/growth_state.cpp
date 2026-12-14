#include "growth_state.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

bool same(const world::Transform& a, const world::Transform& b) {
    return a.position == b.position && a.rotation.x == b.rotation.x && a.rotation.y == b.rotation.y &&
           a.rotation.z == b.rotation.z && a.rotation.w == b.rotation.w && a.scale.x == b.scale.x &&
           a.scale.y == b.scale.y && a.scale.z == b.scale.z;
}

float in_range(float size) {
    return std::isfinite(size) ? std::clamp(size, GrowthState::k_least_size, GrowthState::k_most_size) : 1.0f;
}

} // namespace

float GrowthState::size_at(float from, float to, double elapsed, double seconds, bool linear, bool surge) {
    from = in_range(from);
    to = in_range(to);
    if (!(seconds > 0.0) || !(elapsed < seconds)) return to;
    double t = std::clamp(elapsed / seconds, 0.0, 1.0);
    if (surge) {
        t = 1.0 - (1.0 - t) * (1.0 - t) * (1.0 - t);
    } else if (!linear) {
        t = t * t * (3.0 - 2.0 * t);
    }
    // By the same share each moment: evenly in the size's logarithm.
    const double size = static_cast<double>(from) * std::pow(static_cast<double>(to) / static_cast<double>(from), t);
    return in_range(static_cast<float>(size));
}

std::string GrowthState::grow(const world::Scene& scene, world::EntityId id, float to, double seconds, bool linear,
                              bool surge) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no such entity";
    if (e->shape == world::Shape::cloth) return "a cloth has no size to grow (its mesh is its own)";
    if (e->mirror.on) return "a mirror does not grow (turn its mirror off first)";
    if (!std::isfinite(to) || to < k_least_size || to > k_most_size) return "size out of range";
    if (!std::isfinite(seconds) || seconds < 0.0 || seconds > k_most_seconds) return "seconds out of range";
    if (scene.identity() != m_scene) {
        clear();
        m_scene = scene.identity();
    }
    auto it = m_growing.find(id);
    // (To the size it has: no spurt, whatever the seconds.)
    if (to == (it != m_growing.end() ? it->second.size : 1.0f)) seconds = 0.0;
    if (to == 1.0f && !(seconds > 0.0)) { // (the scene's size at once: no longer of ours)
        reset(id);
        return {};
    }
    if (it == m_growing.end()) {
        if (m_growing.size() >= k_max_growing) return "too many growing";
        it = m_growing.emplace(id, Growth{}).first;
    }
    Growth& g = it->second;
    g.from = g.size;
    g.to = to;
    g.seconds = seconds;
    g.elapsed = 0.0;
    g.linear = linear;
    g.surge = surge;
    if (!(seconds > 0.0) && g.size != to) {
        g.size = to;
        ++m_serial;
    }
    return {};
}

bool GrowthState::stop(world::EntityId id) {
    const auto it = m_growing.find(id);
    if (it == m_growing.end() || !it->second.growing()) return false;
    Growth& g = it->second;
    g.from = g.to = g.size;
    g.seconds = g.elapsed = 0.0;
    return true;
}

bool GrowthState::reset(world::EntityId id) {
    m_seen.erase(id);
    if (m_growing.erase(id) == 0) return false;
    ++m_serial; // (place() lets its pose go)
    return true;
}

bool GrowthState::restore(const world::Scene& scene, u64 run, world::EntityId id, const Growth& saved, const Seen* seen) {
    follow(scene, true, run);
    if (m_growing.size() >= k_max_growing && !m_growing.contains(id)) return false;
    Growth g;
    g.size = in_range(saved.size);
    g.from = in_range(saved.from);
    g.to = in_range(saved.to);
    g.seconds = std::isfinite(saved.seconds) ? std::clamp(saved.seconds, 0.0, k_most_seconds) : 0.0;
    g.elapsed = std::isfinite(saved.elapsed) ? std::clamp(saved.elapsed, 0.0, g.seconds) : g.seconds;
    g.linear = saved.linear;
    m_growing[id] = g;
    m_seen.erase(id);
    if (seen != nullptr && std::isfinite(seen->metres) && seen->metres > 0.0f) m_seen[id] = *seen;
    ++m_serial;
    return true;
}

void GrowthState::clear() {
    m_seen.clear();
    if (m_growing.empty()) return;
    m_growing.clear();
    ++m_serial; // (place() lets their poses go)
}

void GrowthState::follow(const world::Scene& scene, bool simulating, u64 run) {
    if (simulating && scene.identity() == m_scene && run == m_run) return;
    clear();
    m_scene = scene.identity();
    m_run = run;
}

void GrowthState::update(const world::Scene& scene, bool simulating, u64 run, double seconds) {
    follow(scene, simulating, run);
    const bool passes = seconds > 0.0 && std::isfinite(seconds);
    for (auto it = m_growing.begin(); it != m_growing.end();) {
        Growth& g = it->second;
        if (passes && g.growing()) {
            g.elapsed = std::min(g.elapsed + seconds, g.seconds);
            const float size = size_at(g.from, g.to, g.elapsed, g.seconds, g.linear, g.surge);
            if (size != g.size) {
                g.size = size;
                ++m_serial;
            }
        }
        // (Back at the scene's own size with nothing under way: no longer of ours.)
        if (!g.growing() && g.size == 1.0f) {
            it = m_growing.erase(it);
        } else {
            ++it;
        }
    }
}

void GrowthState::place(const world::Scene& scene, std::initializer_list<const DrawnPoses*> under, const DrawnPoses* fallen) {
    // Let go of since: drawn where the others have them again.
    for (auto it = m_poses.begin(); it != m_poses.end();) {
        const world::EntityId id = it->first;
        const world::Entity* e = m_growing.contains(id) ? scene.find(id) : nullptr;
        const bool held = e != nullptr && e->shape != world::Shape::cloth && !e->mirror.on && (fallen == nullptr || !fallen->contains(id));
        if (!held) {
            m_moved.push_back(id);
            m_changing.erase(id);
            it = m_poses.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [id, g] : m_growing) {
        const world::Entity* e = scene.find(id);
        // (Not in yet, a ragdoll's, or a cloth or a mirror now: made one since, or a save's id given to another.)
        if (e == nullptr || e->shape == world::Shape::cloth || e->mirror.on || (fallen != nullptr && fallen->contains(id))) continue;
        const world::Transform* base = &e->transform;
        for (const DrawnPoses* poses : under) {
            if (poses == nullptr) continue;
            if (const auto p = poses->find(id); p != poses->end()) {
                base = &p->second;
                break;
            }
        }
        world::Transform t = *base;
        t.scale = t.scale * g.size;
        const auto [it, added] = m_poses.try_emplace(id, t);
        // (Standing at a size again, or growing again: moved once more, into or out of the still world.)
        const bool changes = g.growing();
        const bool turned = changes ? m_changing.insert(id).second : m_changing.erase(id) != 0;
        if (added || turned || !same(it->second, t)) {
            it->second = t;
            m_moved.push_back(id);
        }
    }
}

const std::unordered_map<world::CellCoord, float, world::CellCoordHash>& GrowthState::seen_more(const world::Scene& scene,
                                                                                                const SeenFrom& seen_from,
                                                                                                float least, float most) {
    m_seen_more.clear();
    std::erase_if(m_seen, [&](const auto& s) { return !m_growing.contains(s.first); });
    if (m_growing.empty() || !seen_from) return m_seen_more;
    for (const auto& [id, g] : m_growing) {
        if (const world::Entity* e = scene.find(id); e != nullptr) {
            // (Where the scene has it: the cell it is kept in.)
            if (const std::optional<float> metres = seen_from(*e)) {
                float grown = *metres * g.size;
                grown = std::isfinite(grown) && grown > 0.0f ? std::ceil(grown / k_seen_step) * k_seen_step : 0.0f;
                m_seen[id] = {world::cell_of(e->transform.position), std::min(grown, most)};
            }
        }
        const auto seen = m_seen.find(id);
        if (seen == m_seen.end() || !(seen->second.metres > least)) continue;
        float& metres = m_seen_more[seen->second.cell];
        metres = std::max(metres, std::min(seen->second.metres, most));
    }
    return m_seen_more;
}

std::vector<world::EntityId> GrowthState::take_moved() {
    std::vector<world::EntityId> out;
    out.swap(m_moved);
    return out;
}

const GrowthState::Seen* GrowthState::seen_of(world::EntityId id) const {
    const auto it = m_seen.find(id);
    return it != m_seen.end() ? &it->second : nullptr;
}

float GrowthState::size(world::EntityId id) const {
    const auto it = m_growing.find(id);
    return it != m_growing.end() ? it->second.size : 1.0f;
}

const GrowthState::Growth* GrowthState::find(world::EntityId id) const {
    const auto it = m_growing.find(id);
    return it != m_growing.end() ? &it->second : nullptr;
}

} // namespace giant::editor
