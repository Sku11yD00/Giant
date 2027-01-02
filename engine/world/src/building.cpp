#include "giant/world/building.h"

#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

bool is_building_roof(const std::string& roof) {
    return roof == "auto" || roof == "none" || roof == "flat" || roof == "gable" || roof == "hip";
}

std::string building_problem(const Building& b) {
    if (b.id == 0 || b.id > k_max_building_id) return "id must be a whole number from 1 up";
    if (b.name.empty()) return "name must not be empty";
    if (b.look.set.empty()) return "set must name a building set";
    if (!is_building_roof(b.look.roof)) return "roof must be auto, none, flat, gable or hip";
    if (b.points.size() < 3 || b.points.size() > k_max_building_points) {
        return "points must be 3 to " + std::to_string(k_max_building_points) + " corners";
    }
    for (const BuildingPoint& p : b.points) {
        if (!(std::abs(p.x) <= 1e6) || !(std::abs(p.z) <= 1e6)) return "points must be within 1,000 km of its place";
    }
    for (const double v : {b.position.x, b.position.y, b.position.z}) {
        if (!(std::abs(v) <= 1e8)) return "position must be within 100,000 km";
    }
    if (!(std::abs(b.yaw) <= 360.0f)) return "yaw must be -360 to 360";
    std::vector<u32> sides;
    for (const BuildingPoint& p : b.points) sides.push_back(p.side);
    std::sort(sides.begin(), sides.end());
    if (sides.front() == 0 || sides.back() > k_max_building_side || std::adjacent_find(sides.begin(), sides.end()) != sides.end()) {
        return "each side must have a number of its own, from 1 up";
    }
    if (b.storeys < 1 || b.storeys > k_max_building_storeys) return "storeys must be 1 to " + std::to_string(k_max_building_storeys);
    if (!(b.look.sag >= 0.0f && b.look.sag <= k_max_roof_sag)) return "sag must be 0 to 3 metres";
    if (!b.roof_shape.empty() && b.roof_shape.size() != k_roof_shape_points) return "roof_shape must be " + std::to_string(k_roof_shape_points) + " heights";
    for (const i16 h : b.roof_shape) {
        if (h < -k_most_roof_shape || h > k_most_roof_shape) return "roof_shape must be -10000 to 10000 millimetres each";
    }
    if (b.gone.size() > k_max_building_gone) return "too many places left empty";
    if (!std::is_sorted(b.gone.begin(), b.gone.end())) return "gone must be in order";
    return {};
}

} // namespace giant::world
