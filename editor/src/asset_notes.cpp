#include "asset_notes.h"

#include "giant/core/text.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <system_error>

namespace giant::editor {

const std::vector<std::string>& AssetNotes::tags_of(const std::string& path) const {
    static const std::vector<std::string> none;
    const auto it = tags.find(path);
    return it == tags.end() ? none : it->second;
}

std::vector<std::pair<std::string, usize>> AssetNotes::all_tags() const {
    std::map<std::string, usize> count;
    for (const auto& [path, list] : tags) {
        for (const std::string& t : list) ++count[t];
    }
    return {count.begin(), count.end()};
}

std::optional<std::string> renamed_path(const std::string& path, const std::string& from, const std::string& to) {
    if (from.empty()) return std::nullopt;
    if (path == from) return to;
    if (path.size() > from.size() && path.compare(0, from.size(), from) == 0 && (path[from.size()] == '/' || path[from.size()] == '#' || path[from.size()] == '|')) {
        return to + path.substr(from.size());
    }
    return std::nullopt;
}

void AssetNotes::rename(const std::string& from, const std::string& to) {
    std::set<std::string> fav;
    for (const std::string& p : favorites) fav.insert(renamed_path(p, from, to).value_or(p));
    favorites = std::move(fav);
    std::map<std::string, std::vector<std::string>> tagged;
    for (auto& [p, list] : tags) tagged[renamed_path(p, from, to).value_or(p)] = std::move(list);
    tags = std::move(tagged);
}

ai::Json AssetNotes::to_json() const {
    ai::Json tagged = ai::Json::object();
    for (const auto& [path, list] : tags) {
        if (!list.empty()) tagged[path] = list;
    }
    return {{"favorites", ai::Json(std::vector<std::string>(favorites.begin(), favorites.end()))}, {"tags", std::move(tagged)}};
}

std::string AssetNotes::read_json(const ai::Json& json) {
    if (!json.is_object()) return "not a JSON object";
    AssetNotes out;
    if (json.contains("favorites")) {
        const ai::Json& f = json["favorites"];
        if (!f.is_array()) return "favorites: not a list";
        for (const ai::Json& p : f) {
            if (!p.is_string() || p.get<std::string>().empty()) return "favorites: not a path";
            out.favorites.insert(p.get<std::string>());
        }
        if (out.favorites.size() > k_max_favorites) return "favorites: too many";
    }
    if (json.contains("tags")) {
        const ai::Json& t = json["tags"];
        if (!t.is_object()) return "tags: not an object";
        if (t.size() > k_max_tagged) return "tags: too many assets";
        for (const auto& [path, list] : t.items()) {
            if (path.empty() || !list.is_array()) return "tags: not a list of tags for " + path;
            std::vector<std::string> clean;
            for (const ai::Json& tag : list) {
                if (!tag.is_string()) return "tags: not a tag for " + path;
                const std::string c = clean_tag(tag.get<std::string>());
                if (!c.empty()) clean.push_back(c);
            }
            std::sort(clean.begin(), clean.end());
            clean.erase(std::unique(clean.begin(), clean.end()), clean.end());
            if (clean.size() > k_max_tags_each) clean.resize(k_max_tags_each);
            if (!clean.empty()) out.tags[path] = std::move(clean);
        }
    }
    *this = std::move(out);
    return {};
}

std::string clean_tag(std::string_view tag) {
    std::string out;
    for (const char raw : tag) {
        char c = raw;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c == ' ' || c == '\t') c = '-';
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) continue;
        if (c == '-' && (out.empty() || out.back() == '-')) continue;
        out.push_back(c);
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    if (out.size() > AssetNotes::k_max_tag_bytes) out.resize(AssetNotes::k_max_tag_bytes);
    return out;
}

std::filesystem::path asset_notes_file(const std::filesystem::path& root) { return root / "giant_assets.json"; }

AssetNotes load_asset_notes(const std::filesystem::path& file, std::string* error) {
    AssetNotes notes;
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return notes;
    std::ifstream in(file, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    const ai::Json json = ai::Json::parse(text.str(), nullptr, false);
    std::string bad = json.is_discarded() ? "not JSON" : notes.read_json(json);
    if (!bad.empty()) {
        // Kept aside, not written over by the next save: whoever broke it may want it back.
        in.close();
        std::filesystem::path aside = file;
        aside += ".bad";
        std::filesystem::remove(aside, ec);
        std::filesystem::rename(file, aside, ec);
        bad += ec ? " (could not set it aside: " + ec.message() + ")" : " (kept as " + path_to_utf8(aside.filename()) + "; starting afresh)";
        notes = AssetNotes{};
        if (error != nullptr) *error = path_to_utf8(file) + ": " + bad;
    }
    return notes;
}

bool save_asset_notes(const AssetNotes& notes, const std::filesystem::path& file, std::string* error) {
    std::filesystem::path part = file;
    part += ".part";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << notes.to_json().dump(2) << '\n';
        if (!out) {
            if (error != nullptr) *error = "could not write " + path_to_utf8(part);
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(part, file, ec);
    if (ec) {
        if (error != nullptr) *error = "could not replace " + path_to_utf8(file) + ": " + ec.message();
        std::filesystem::remove(part, ec);
        return false;
    }
    return true;
}

} // namespace giant::editor
