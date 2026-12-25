// The scene's land as the renderer asks for its heights (render::GroundHeights): its light and its haze
// under the ground.
#pragma once

#include "giant/render/renderer.h"
#include "giant/world/terrain.h"

namespace giant::editor {

class SceneGround final : public render::GroundHeights {
public:
    // The terrain asked from now on (it must stay; none before the first call: no land).
    void follow(const world::Terrain& terrain) { m_terrain = &terrain; }

    At height(double x, double z, double& height) const override;
    u64 version() const override;

private:
    const world::Terrain* m_terrain = nullptr;
};

} // namespace giant::editor
