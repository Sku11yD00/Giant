// Where an entity is drawn when something other than the scene poses it:
// one order for the renderer (scene_render.cpp's drawn_at) and for what a
// cutscene's camera looks at (cutscene_state.h), so the camera faces the
// entity where it is drawn. Grown first (GrowthState: one of the others
// with its size on top), then where the cutscene playing moves it, then the
// physics' pose, its ragdoll's, its walker's, its swing's.
#pragma once

#include "giant/world/scene.h"

#include <unordered_map>

namespace giant::editor {

struct DrawnPoseMaps {
    using Map = std::unordered_map<world::EntityId, world::Transform>;
    const Map* grown = nullptr;
    const Map* cutscene = nullptr;
    const Map* physics = nullptr;
    const Map* ragdolls = nullptr;
    const Map* walkers = nullptr;
    const Map* swings = nullptr;
};

// The first of `maps` (in their order) that poses `id`; null: none does (drawn where the scene has it).
inline const world::Transform* drawn_pose(const DrawnPoseMaps& maps, world::EntityId id) {
    for (const DrawnPoseMaps::Map* m : {maps.grown, maps.cutscene, maps.physics, maps.ragdolls, maps.walkers, maps.swings}) {
        if (m == nullptr || m->empty()) continue;
        if (const auto p = m->find(id); p != m->end()) return &p->second;
    }
    return nullptr;
}

} // namespace giant::editor
