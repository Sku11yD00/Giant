// What particles meet (render::ParticleWorld): the physics world's bodies near the camera (the
// ground's tiles, the scene's entities, kits, trees standing as bodies), characters' bodies left
// out (a shot's sparks are born inside the one firing). Asked by the renderer at birth only, on
// the main thread between steps; allocates nothing a cast. Only surfaces met from outside: a ray
// starting inside a body (a spark born on the wall it struck) meets nothing there, and back faces
// are passed through.
#pragma once

#include "giant/render/renderer.h"
#include "giant/sim/physics.h"

namespace giant::editor {

class PhysicsParticleWorld final : public render::ParticleWorld {
public:
    explicit PhysicsParticleWorld(const sim::PhysicsWorld& world);
    PhysicsParticleWorld(const PhysicsParticleWorld&) = delete; // (its filter points at its world)
    PhysicsParticleWorld& operator=(const PhysicsParticleWorld&) = delete;
    bool cast(const DVec3& from, const DVec3& to, render::ParticleHit& hit) const override;

private:
    const sim::PhysicsWorld& m_world;
    sim::PhysicsWorld::RayFilter m_filter; // (made once: no characters)
};

} // namespace giant::editor
