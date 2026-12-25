#include "live_cells.h"

#include "giant/core/math.h"

#include <cmath>

namespace giant::editor {

namespace {

bool in_world(const DVec3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::fabs(p.x) <= k_world_reach &&
           std::fabs(p.z) <= k_world_reach;
}

bool moved_off(const world::Transform& pose, const world::Transform& kept) {
    const DVec3 d = pose.position - kept.position;
    if (d.x * d.x + d.y * d.y + d.z * d.z > k_live_moved * k_live_moved) return true;
    const Quat& a = pose.rotation;
    const Quat& b = kept.rotation;
    return std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w) < k_live_turned_dot;
}

} // namespace

void live_cells(const world::Scene& scene, std::span<const LiveSource> sources, const LivePieces* pieces,
                std::unordered_set<world::CellCoord, world::CellCoordHash>& out) {
    out.clear();
    for (const LiveSource& source : sources) {
        if (source.poses == nullptr) continue;
        for (const auto& [id, pose] : *source.poses) {
            const world::Entity* e = scene.find(id);
            if (e == nullptr || e->person != 0 || !moved_off(pose, e->transform)) continue;
            out.insert(world::cell_of(e->transform.position));
            // (One flung out of the world holds nothing where it went.)
            if (!in_world(pose.position)) continue;
            const world::CellCoord at = world::cell_of(pose.position);
            const i32 around = source.travels ? 1 : 0;
            for (i32 dz = -around; dz <= around; ++dz) {
                for (i32 dx = -around; dx <= around; ++dx) {
                    const i64 x = i64{at.x} + dx;
                    const i64 z = i64{at.z} + dz;
                    if (x < INT32_MIN || x > INT32_MAX || z < INT32_MIN || z > INT32_MAX) continue;
                    out.insert({static_cast<i32>(x), static_cast<i32>(z)});
                }
            }
        }
    }
    if (pieces == nullptr) return;
    for (const auto& [id, list] : *pieces) {
        const world::Entity* e = scene.find(id);
        if (e == nullptr || list.empty()) continue;
        out.insert(world::cell_of(e->transform.position));
        for (const sim::PiecePose& piece : list) {
            if (in_world(piece.at.position)) out.insert(world::cell_of(piece.at.position));
        }
    }
}

} // namespace giant::editor
