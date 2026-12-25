#include "details_cards.h"

#include <algorithm>
#include <array>

namespace giant::editor {

namespace {

// (The Details panel's own cards, ui/panels.cpp draw_properties: a new one there is named here too.)
constexpr std::array<const char*, 7> k_built_in = {"Transform", "Shape", "Look", "Light", "Physics", "Effect", "Hair"};

} // namespace

std::span<const char* const> DetailsCards::built_in_titles() { return k_built_in; }

bool DetailsCards::add(DetailsCardSpec card) {
    if (card.title.empty() || !card.draw || find(card.title) != nullptr) return false;
    if (std::any_of(k_built_in.begin(), k_built_in.end(), [&](const char* t) { return card.title == t; })) return false;
    if (card.icon == nullptr) card.icon = "";
    // (Kept sorted: after the last of an equal or lower order, so equal orders stay in the order added.)
    const auto at = std::upper_bound(m_cards.begin(), m_cards.end(), card.order,
                                     [](i32 order, const DetailsCardSpec& c) { return order < c.order; });
    m_cards.insert(at, std::move(card));
    return true;
}

bool DetailsCards::remove(std::string_view title) {
    const auto it = std::find_if(m_cards.begin(), m_cards.end(), [&](const DetailsCardSpec& c) { return c.title == title; });
    if (it == m_cards.end()) return false;
    m_cards.erase(it);
    return true;
}

const DetailsCardSpec* DetailsCards::find(std::string_view title) const {
    for (const DetailsCardSpec& c : m_cards) {
        if (c.title == title) return &c;
    }
    return nullptr;
}

ai::Json DetailsCards::to_json(const world::Entity* entity) const {
    ai::Json built_in = ai::Json::array();
    for (const char* t : k_built_in) built_in.push_back(t);
    ai::Json added = ai::Json::array();
    for (const DetailsCardSpec& c : m_cards) {
        if (entity != nullptr && c.shows && !c.shows(*entity)) continue;
        added.push_back({{"title", c.title}, {"about", c.about}, {"settings", c.settings}, {"order", c.order}});
    }
    return {{"built_in", std::move(built_in)}, {"cards", std::move(added)}};
}

} // namespace giant::editor
