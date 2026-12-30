// Cards that other parts of the editor add to the Details panel (ui/cards.h), so a
// new system shows its settings on a picked thing without editing the panel.
// Add it once where the system registers its commands, capturing EditorState&
// to reach what the card shows (a kit's pieces, a material, the road it lies
// on):
//
//   state.details_cards.add({.title = "Surface detail", .icon = icons::layers,
//                            .about = "Brightness per copy, large noise, darkening near the ground.",
//                            .settings = {"Brightness spread", "Noise", "Ground darkening"},
//                            .shows = [](const world::Entity& e) { return e.shape == world::Shape::mesh; },
//                            .draw = [&state](const world::Entity& e, DetailsEdit& edit) { ... }});
//
// Each card is drawn after the built-in ones (Transform, Shape, Look, Light,
// Physics, Effect, Hair), in `order` then the order added; one whose order is
// under k_first_details_order says what the thing is (a piece of a building
// set) and comes right under Transform instead, where it is seen without
// scrolling. Only for the things
// `shows` accepts, and found by the Find a setting box by its title and
// `settings` (keep them the controls' labels). Its controls change things
// only through commands (rule 7): DetailsEdit::set runs set_entity on the
// picked thing, DetailsEdit::run any other command (set_road, set_material,
// set_kit_breakable...); either way a control dragged over many frames is
// one undo step. A card's draw should not add or remove things (the panel
// stops drawing cards for this frame if the picked one goes). For settings
// worked out by themselves but changeable on one thing, use
// Cards::auto_float / auto_choice / auto_check (null in the command's field
// means automatic). Settings of the whole world (weather, a quality level)
// belong on a panel of their own (EditorLayout::add_panel), which may use
// Cards too. list_details_cards lists the cards.
#pragma once

#include "giant/ai/json.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// What a registered card's controls may do to the picked thing.
struct DetailsEdit {
    // set_entity on the picked thing: {field: value}, joined into one undo step while a control is dragged.
    std::function<void(std::string_view field, ai::Json value)> set;
    // Any command; a control dragged over many frames is one undo step (the commands that join steps).
    std::function<void(std::string_view command, ai::Json args)> run;
};

// Cards of a lower order come right under Transform, before Shape and Look.
inline constexpr i32 k_first_details_order = 100;

struct DetailsCardSpec {
    std::string title;          // unique; the card's header
    const char* icon = "";      // ui/icons.h (Lucide); "" for none
    std::string about;          // what the card is for (list_details_cards, its header's hover tip)
    std::vector<std::string> settings; // its settings' names, for Find a setting
    i32 order = 1000;           // lower first; under k_first_details_order: right under Transform, else after the built-in cards
    std::function<bool(const world::Entity&)> shows; // which things carry it (none: every thing)
    std::function<void(const world::Entity&, DetailsEdit&)> draw;
};

class DetailsCards {
public:
    // False (adding nothing) for an empty or taken title, a built-in card's title, or no draw.
    bool add(DetailsCardSpec card);
    // False when there is none by that title (a mod unloaded, a system shut down).
    bool remove(std::string_view title);
    // By order, then the order added.
    std::span<const DetailsCardSpec> cards() const { return m_cards; }
    const DetailsCardSpec* find(std::string_view title) const;
    // What list_details_cards says (for `entity`, only the cards it shows; none: all).
    ai::Json to_json(const world::Entity* entity = nullptr) const;

    static std::span<const char* const> built_in_titles();

private:
    std::vector<DetailsCardSpec> m_cards;
};

} // namespace giant::editor
