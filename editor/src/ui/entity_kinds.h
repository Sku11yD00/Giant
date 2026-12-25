// What the Outliner shows beside each thing: an icon and a colour for its
// kind (a light, a person, a model, a cloth...), so a long scene list reads
// at a glance (editor redesign, piece 4). Data only, no ImGui: tested.
//
// A kind is one entry: its name, icon, hue and what it fits. A feature can
// add its own at start-up (add_entity_kind), ahead of the built-in shapes.
#pragma once

#include "theme.h"

#include "giant/world/scene.h"

#include <span>
#include <string_view>

namespace giant::editor {

struct EntityKind {
    std::string_view name;                // "Light", "Person", "Model"...: the row's card
    const char* icon;                     // icons.h
    Rgb hue;                              // as drawn on a dark panel (entity_kind_colours fits it to the theme)
    bool (*fits)(const world::Entity& e); // whether an entity is of this kind
};

// The kinds, in the order they are tried: the first that fits an entity is its kind (the last, Cube, fits all).
std::span<const EntityKind> entity_kinds();
// Adds a kind, tried after people, lights, effects and prefabs and before the plain shapes. False when the
// name is taken, or it has no icon or test. Main thread, before the first frame.
bool add_entity_kind(const EntityKind& kind);
// An entity's kind and its place in entity_kinds().
usize entity_kind_index(const world::Entity& e);
const EntityKind& entity_kind(const world::Entity& e);
// Every kind's colour in `theme` with `accent` (as entity_kinds()): each hue made to stand off the theme's
// panel, fields, cards and a picked row (tinted by the accent) at 3:1 or more. Kept until the theme, the
// accent or the kinds change: cheap to ask every frame.
std::span<const Rgb> entity_kind_colours(const ThemeColors& theme, Rgb accent);
// A picked row's colour (ImGui's Header: the field tinted 18% toward the accent).
Rgb picked_row(const ThemeColors& theme, Rgb accent);

} // namespace giant::editor
