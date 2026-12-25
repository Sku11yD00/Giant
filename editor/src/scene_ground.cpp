#include "scene_ground.h"

#include <optional>

namespace giant::editor {

render::GroundHeights::At SceneGround::height(double x, double z, double& height) const {
    if (m_terrain == nullptr || m_terrain->empty()) return At::none;
    const std::optional<double> h = m_terrain->height_at(x, z);
    if (h) {
        height = *h;
        return At::land;
    }
    return m_terrain->find(m_terrain->tile_of(x, z)) != nullptr ? At::hole : At::none;
}

u64 SceneGround::version() const {
    // (Edits count up from 0 for each terrain: another scene's could match, its identity cannot.)
    return m_terrain != nullptr ? m_terrain->identity() * 0x9E3779B97F4A7C15ull + m_terrain->edits() : 0;
}

} // namespace giant::editor
