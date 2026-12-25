// Cards that other parts of the editor add to the Details panel (ui/cards.h), so a
// new system shows its settings on a picked thing without editing the panel:
//
//   state.details_cards.add({.title = "Surface detail", .icon = icons::layers,
//                            .about = "Brightness per copy, large noise, darkening near the ground.",
//                            .settings = {"Brightness spread", "Noise", "Ground darkening"},
//                            .shows = [](const world::Entity& e) { return e.mesh != nullptr; },
//                            .draw = [](const world::Entity& e, DetailsEdit& edit) { ... }});
//
// Each card is drawn after the built-in ones (Transform, Shape, Look, Light,
// Physics, Effect, Hair), in `order` then the order added, only for the things
// `shows` accepts, and found by the Find a setting box by its title and
// `settings`. Its controls change the thing through commands (rule 7):
// DetailsEdit::set runs set_entity on it (dragging a control is one undo step),
// DetailsEdit::run any other command. For a setting worked out by itself but
// changeable on one thing, use Cards::auto_float / auto_choice / auto_check
// (null in the command's field means automatic). list_details_cards lists
// them.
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
    // Any command (its own undo step, as the command makes it).
    std::function<void(std::string_view command, ai::Json args)> run;
};

struct DetailsCardSpec {
    std::string title;          // unique; the card's header
    const char* icon = "";      // ui/icons.h (Lucide); "" for none
    std::string about;          // what the card is for (list_details_cards, its header's hover tip)
    std::vector<std::string> settings; // its settings' names, for Find a setting
    i32 order = 1000;           // lower first; the built-in cards come before any
    std::function<bool(const world::Entity&)> shows; // which things carry it (none: every thing)
    std::function<void(const world::Entity&, DetailsEdit&)> draw;
};

class DetailsCards {
public:
    // False (adding nothing) for an empty or taken title, a built-in card's title, or no draw.
    bool add(DetailsCardSpec card);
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
