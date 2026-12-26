// The Details cards of a picked trail or road (a path step of the ground
// recipe): Road, Look, Wear and weather, Roadside and Bake, and the card of one
// prop standing beside it. Every control is a command on that road (set_path,
// dress_road, bake_path, change_road_prop). A setting left at its automatic
// value is plain; one changed has the reset dot, which puts it back.
//
// What only changes a road's look follows the mouse. What moves the ground
// (its width, its grade) is taken when the control is let go: the ground under a
// long road is too much work for every frame of a drag.
#pragma once

#include "../details_cards.h"

#include "giant/world/ground_recipe.h"
#include "giant/world/road_props.h"
#include "giant/world/scene.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class RoadCards {
public:
    // The road a card draws: its step and the name commands call it by. `edit.set` gives set_path one field of it.
    struct Item {
        const world::RecipeStep& step;
        const std::string& name;
        std::optional<usize> point; // the picked one of its points
    };
    void road(const Item& item, DetailsEdit& edit);
    void look(const Item& item, DetailsEdit& edit);
    void wear(const Item& item, DetailsEdit& edit);
    void roadside(const Item& item, const world::Scene& scene, DetailsEdit& edit);
    void bake(const Item& item, DetailsEdit& edit);
    // One prop by the road: `place` as it stands, `change` what was changed by hand (none: its rule's).
    void prop(const Item& item, const world::RoadPropPlace& place, const world::RoadPropChange* change, const world::Scene& scene,
              DetailsEdit& edit);

private:
    // A number taken when let go of. The value let go, once.
    std::optional<float> held(const char* label, float value, float speed, float min, float max, const char* format, const char* about);
    // A picture file's name, typed or dropped from the Assets panel. The new one, once ("" to clear it).
    std::optional<std::string> file(const char* label, const std::string& now, const char* about);

    u32 m_held = 0; // the number being dragged (its ImGui id; 0: none)
    float m_value = 0.0f;
    u32 m_typing = 0; // the file box being typed in
    std::array<char, 1024> m_text{};
    // The line measured last (a road's length is not worked out again each frame).
    std::vector<world::RecipePathPoint> m_measured;
    double m_length = 0.0;
};

} // namespace giant::editor
