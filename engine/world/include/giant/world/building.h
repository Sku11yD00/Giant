// Living buildings: a building that keeps the simple shape and the look it was made from, so it can be reshaped and
// restyled at any time, its pieces following (the editor's add_building, set_building). Its pieces are ordinary kit
// entities made from a building set (building_set.h), each with a BuildingLink saying which place of which building it
// fills; what was changed on one by hand (swapped, moved, deleted) stays so when the building is made again.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <string>
#include <vector>

namespace giant::world {

inline constexpr usize k_max_buildings = 4096;
inline constexpr usize k_max_building_points = 1024;
inline constexpr usize k_max_building_gone = 20000;
inline constexpr u64 k_max_building_id = u64{1} << 40;
inline constexpr u64 k_max_building_key = (u64{1} << 52) - 1;
inline constexpr u32 k_max_building_storeys = 50;
inline constexpr u32 k_max_building_side = 1000000000;

// How a building looks, apart from its shape: what copy_building_look hands on.
struct BuildingLook {
    std::string set;           // the building set its pieces are from
    std::string roof = "auto"; // auto, none, flat, gable or hip
    float pitch = 35.0f;       // degrees, a gable or hip roof's
    float overhang = 0.4f;     // metres the roof reaches past the walls
    bool roof_edges = true;
    bool floors = true;
    u32 windows = 2; // every so many walls a window (0: none)
    bool door = true;
    bool stairs = true;
    bool operator==(const BuildingLook&) const = default;
};

// A corner of its outline, metres from the building's own place, and the number of the side from it to the next: a side
// keeps its number while others are added and moved, so its walls keep theirs.
struct BuildingPoint {
    double x = 0.0, z = 0.0;
    u32 side = 0; // 1 up, each once a building
    bool operator==(const BuildingPoint&) const = default;
};

struct Building {
    u64 id = 0;       // what its pieces name it by (1 up; never another's while it is there)
    std::string name; // unique in the scene
    DVec3 position{}; // its place: the outline's points and every piece's place are relative to it
    float yaw = 0.0f; // degrees about up
    std::vector<BuildingPoint> points; // its outline, closed, at the walls' middle
    u32 storeys = 1;
    BuildingLook look;
    u32 seed = 0;     // which of its variants stand where
    u32 pieces = 0;   // how many entities it has now
    std::vector<u64> gone; // places left empty by hand (a piece deleted), sorted
    bool operator==(const Building&) const = default;
};

// What is wrong with one (empty: nothing).
std::string building_problem(const Building& building);
bool is_building_roof(const std::string& roof);

} // namespace giant::world
