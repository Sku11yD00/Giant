#include "setting_filter.h"

#include <cctype>

namespace giant::editor {

namespace {

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

bool contains(std::string_view text, std::string_view word) {
    if (word.size() > text.size()) return false;
    for (std::size_t i = 0; i + word.size() <= text.size(); ++i) {
        std::size_t j = 0;
        while (j < word.size() && lower(text[i + j]) == lower(word[j])) ++j;
        if (j == word.size()) return true;
    }
    return false;
}

template <typename List>
bool matches(std::string_view filter, std::string_view title, const List& settings) {
    std::size_t at = 0;
    while (at < filter.size()) {
        while (at < filter.size() && filter[at] == ' ') ++at;
        std::size_t end = at;
        while (end < filter.size() && filter[end] != ' ') ++end;
        const std::string_view word = filter.substr(at, end - at);
        at = end;
        if (word.empty()) continue;
        bool found = contains(title, word);
        for (const auto& s : settings) {
            if (found) break;
            found = contains(s, word);
        }
        if (!found) return false;
    }
    return true;
}

} // namespace

bool setting_matches(std::string_view filter, std::string_view title, std::initializer_list<std::string_view> settings) {
    return matches(filter, title, settings);
}

bool setting_matches(std::string_view filter, std::string_view title, std::span<const std::string> settings) {
    return matches(filter, title, settings);
}

} // namespace giant::editor
