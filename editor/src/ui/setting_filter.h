// "Find a setting" on a panel of cards (ui/cards.h): which cards the words
// typed find. Kept apart from ImGui so it can be tested.
#pragma once

#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace giant::editor {

// Whether a card shows under `filter`: every word of it (split on spaces, any case) is found in the card's
// title or in one of its settings' names. An empty filter finds every card.
bool setting_matches(std::string_view filter, std::string_view title, std::initializer_list<std::string_view> settings);
// The same, for a card registered at run time (DetailsCardSpec::settings).
bool setting_matches(std::string_view filter, std::string_view title, std::span<const std::string> settings);

} // namespace giant::editor
