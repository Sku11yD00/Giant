#include "particle_world.h"

#include <cmath>

namespace giant::editor {

PhysicsParticleWorld::PhysicsParticleWorld(const sim::PhysicsWorld& world) : m_world(world) {
    m_filter.accept = [this](sim::BodyId id, u64) { return !m_world.is_character_body(id); };
}

bool PhysicsParticleWorld::cast(const DVec3& from, const DVec3& to, render::ParticleHit& hit) const {
    const DVec3 d = to - from;
    const double reach = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (!(reach > 1e-6) || !std::isfinite(reach)) return false;
    const Vec3 way{static_cast<float>(d.x / reach), static_cast<float>(d.y / reach), static_cast<float>(d.z / reach)};
    const std::optional<sim::RayHit> h = m_world.raycast(from, way, reach, m_filter);
    if (!h) return false;
    hit.fraction = h->distance / reach;
    hit.point = h->point;
    hit.normal = h->normal;
    return true;
}

} // namespace giant::editor
