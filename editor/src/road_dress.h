// Ready-made roadsides: the kits a road is dressed with (a power pole, a street lamp, a speed
// sign, a bend's chevron, a guard rail, a marker post, a trail's waymark) and, for each kind of
// roadside, the prop rules that stand them (world/road_prop_rules.h). dress_road puts them on a
// path step; the path pen does so for each road it lays. What it leaves is ordinary: kits of the
// scene and rules of the step, each to be changed or replaced like any other (a scene's own kit
// of the same name is used as it is).
#pragma once

#include "giant/world/road_prop_rules.h"
#include "giant/world/scene.h"

#include <optional>
#include <string_view>
#include <vector>

namespace giant::editor {

enum class Roadside : u8 { none, country, town, highway, trail };
const char* to_string(Roadside style);
std::optional<Roadside> roadside_from_string(std::string_view name);

// The rules of a roadside; `speed` (km/h; 0: the style's own) says which bends are guarded.
std::vector<world::RoadPropRule> roadside_rules(Roadside style, float speed = 0.0f);
// The ready-made kit of that name (none: not one of them). Its +x is the way the traffic beside
// it runs, its -z toward the road.
std::optional<world::Kit> roadside_kit(std::string_view name);

} // namespace giant::editor
