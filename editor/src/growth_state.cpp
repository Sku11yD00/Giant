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

float GrowthState::size_at(float from, float to, double elapsed, double seconds, bool linear) {
    from = in_range(from);
    to = in_range(to);
    if (!(seconds > 0.0) || !(elapsed < seconds)) return to;
    double t = std::clamp(elapsed / seconds, 0.0, 1.0);
    if (!linear) t = t * t * (3.0 - 2.0 * t);
    // By the same share each moment: evenly in the size's logarithm.
    const double size = static_cast<double>(from) * std::pow(static_cast<double>(to) / static_cast<double>(from), t);
    return in_range(static_cast<float>(size));
}

std::string GrowthState::grow(const world::Scene& scene, world::EntityId id, float to, double seconds, bool linear) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no such entity";
    if (e->shape == world::Shape::cloth) return "a cloth has no size to grow (its mesh is its own)";
    if (!std::isfinite(to) || to < k_least_size || to > k_most_size) return "size out of range";
    if (!std::isfinite(seconds) || seconds < 0.0 || seconds > k_most_seconds) return "seconds out of range";
    if (scene.identity() != m_scene) {
        clear();
        m_scene = scene.identity();
    }
    auto it = m_growing.find(id);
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

void GrowthState::restore(const world::Scene& scene, world::EntityId id, const Growth& saved) {
    if (scene.identity() != m_scene) {
        clear();
        m_scene = scene.identity();
    }
    if (m_growing.size() >= k_max_growing && !m_growing.contains(id)) return;
    Growth g;
    g.size = in_range(saved.size);
    g.from = in_range(saved.from);
    g.to = in_range(saved.to);
    g.seconds = std::isfinite(saved.seconds) ? std::clamp(saved.seconds, 0.0, k_most_seconds) : 0.0;
    g.elapsed = std::isfinite(saved.elapsed) ? std::clamp(saved.elapsed, 0.0, g.seconds) : g.seconds;
    g.linear = saved.linear;
    m_growing[id] = g;
    ++m_serial;
}

void GrowthState::clear() {
    if (m_growing.empty()) return;
    m_growing.clear();
    ++m_serial; // (place() lets their poses go)
}

void GrowthState::update(const world::Scene& scene, bool simulating, double seconds) {
    if (!simulating || scene.identity() != m_scene) {
        clear();
        m_scene = scene.identity();
        return;
    }
    if (!(seconds > 0.0) || !std::isfinite(seconds)) return;
    for (auto it = m_growing.begin(); it != m_growing.end();) {
        Growth& g = it->second;
        if (g.growing()) {
            g.elapsed = std::min(g.elapsed + seconds, g.seconds);
            const float size = size_at(g.from, g.to, g.elapsed, g.seconds, g.linear);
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
        const bool held = m_growing.contains(id) && scene.find(id) != nullptr && (fallen == nullptr || !fallen->contains(id));
        if (!held) {
            m_moved.push_back(id);
            it = m_poses.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [id, g] : m_growing) {
        const world::Entity* e = scene.find(id);
        if (e == nullptr || (fallen != nullptr && fallen->contains(id))) continue; // (not in yet, or a ragdoll's)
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
        if (added || !same(it->second, t)) {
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
                const float grown = *metres * g.size;
                m_seen[id] = {world::cell_of(e->transform.position), std::isfinite(grown) ? std::min(grown, most) : 0.0f};
            }
        }
        const auto seen = m_seen.find(id);
        if (seen == m_seen.end() || !(seen->second.metres > least)) continue;
        float& metres = m_seen_more[seen->second.cell];
        metres = std::max(metres, seen->second.metres);
    }
    return m_seen_more;
}

std::vector<world::EntityId> GrowthState::take_moved() {
    std::vector<world::EntityId> out;
    out.swap(m_moved);
    return out;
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
