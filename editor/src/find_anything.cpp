#include "find_anything.h"

#include "asset_index.h"
#include "editor_commands.h"
#include "viewport_pick.h"

#include "giant/core/log.h"
#include "giant/core/text.h"

#include <algorithm>
#include <chrono>

namespace giant::editor {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool word_start(std::string_view text, usize i) {
    if (i == 0) return true;
    const char before = text[i - 1];
    const char c = text[i];
    if (before == '/' || before == '_' || before == '-' || before == ' ' || before == '.' || before == '#') return true;
    return before >= 'a' && before <= 'z' && c >= 'A' && c <= 'Z'; // camelCase
}

// One word of the query (lower case) in `text`: none, or its score.
std::optional<i32> word_score(std::string_view text, std::string_view word, usize name_at) {
    // The word whole, in one piece: best at the start of the name, then at a word's start (the best place it
    // is found: "log" in "catalog/log.txt" is the name's).
    std::optional<i32> whole;
    for (usize at = 0; at + word.size() <= text.size(); ++at) {
        usize k = 0;
        while (k < word.size() && lower(text[at + k]) == word[k]) ++k;
        if (k < word.size()) continue;
        i32 s = 100 + static_cast<i32>(word.size()) * 10;
        if (at == name_at) s += 60;
        else if (word_start(text, at)) s += 30;
        if (at >= name_at) s += 20;
        whole = std::max(whole.value_or(s), s);
    }
    if (whole) return whole;
    // Its letters in order, anywhere.
    i32 s = 0;
    usize at = 0;
    bool run = false;
    for (const char w : word) {
        while (at < text.size() && lower(text[at]) != w) {
            ++at;
            run = false;
        }
        if (at == text.size()) return std::nullopt;
        s += 1;
        if (run) s += 5;
        if (word_start(text, at)) s += 8;
        if (at >= name_at) s += 2;
        run = true;
        ++at;
    }
    return s;
}

std::string_view entity_text(const world::Entity& e) { return e.name; }

ai::Json fill_in(const ai::Json& args, const ai::Json& ahead, const ai::Json& id) {
    if (args.is_string()) {
        const std::string& s = args.get_ref<const std::string&>();
        if (s == "{ahead}") return ahead;
        if (s == "{id}") return id;
        return args;
    }
    if (!args.is_structured()) return args;
    ai::Json out = args;
    if (out.is_object()) {
        for (auto& [key, value] : out.items()) value = fill_in(value, ahead, id);
    } else {
        for (ai::Json& value : out) value = fill_in(value, ahead, id);
    }
    return out;
}

bool needs_arguments(const ai::CommandDesc& c) {
    const auto it = c.input_schema.find("required");
    return it != c.input_schema.end() && it->is_array() && !it->empty();
}

std::string first_sentence(const std::string& text) {
    const usize end = text.find(". ");
    std::string s = text.substr(0, std::min(end == std::string::npos ? text.size() : end + 1, usize{140}));
    return s;
}

} // namespace

FuzzyQuery make_fuzzy_query(std::string_view query) {
    FuzzyQuery q;
    std::string word;
    for (usize at = 0; at <= query.size(); ++at) {
        const char c = at < query.size() ? query[at] : ' ';
        if (c != ' ') {
            word.push_back(lower(c));
        } else if (!word.empty()) {
            q.words.push_back(std::move(word));
            word.clear();
        }
    }
    return q;
}

std::optional<i32> fuzzy_score(std::string_view text, const FuzzyQuery& query) {
    if (query.words.empty()) return std::nullopt;
    // Cheap first: each word's letters in order somewhere (a whole match has them too); most names fail here.
    for (const std::string& word : query.words) {
        usize at = 0;
        for (const char w : word) {
            while (at < text.size() && lower(text[at]) != w) ++at;
            if (at == text.size()) return std::nullopt;
            ++at;
        }
    }
    const usize slash = text.find_last_of('/');
    const usize name_at = slash == std::string_view::npos ? 0 : slash + 1;
    i32 total = 0;
    for (const std::string& word : query.words) {
        const std::optional<i32> s = word_score(text, word, name_at);
        if (!s) return std::nullopt;
        total += *s;
    }
    // Shorter names first among equals.
    return total - static_cast<i32>(std::min<usize>(text.size() - name_at, 60));
}

std::optional<i32> fuzzy_score(std::string_view text, std::string_view query) {
    return fuzzy_score(text, make_fuzzy_query(query));
}

bool add_find_source(std::vector<FindSource>& sources, FindSource source) {
    if (source.kind.empty() || !source.version || !source.count || !source.text || !source.hit) return false;
    for (const FindSource& s : sources) {
        if (s.kind == source.kind) return false;
    }
    sources.push_back(std::move(source));
    return true;
}

void add_default_find_sources(std::vector<FindSource>& sources, ai::CommandRegistry& registry, EditorState& state) {
    // Things in the scene: picked and framed.
    (void)add_find_source(sources, {"Thing", 30,
                                    [&state] { return (state.scene.identity() * 0x9E3779B97F4A7C15ull) ^ state.scene.list_edits(); },
                                    [&state] { return state.scene.entities().size(); },
                                    [&state](usize i) { return entity_text(state.scene.entities()[i]); },
                                    [&state](usize i) {
                                        const world::Entity& e = state.scene.entities()[i];
                                        FindHit h;
                                        h.label = e.name;
                                        h.detail = "in the scene (#" + std::to_string(e.id) + ")";
                                        h.steps = {{"select_entity", {{"id", e.id}}}, {"focus_entity", {{"id", e.id}}}};
                                        return h;
                                    }});
    // Assets: shown and picked in the Assets panel, in their folder, with no filter hiding them.
    (void)add_find_source(sources, {"Asset", 0,
                                    [&state] { return state.assets != nullptr ? state.assets->version() : 0; },
                                    [&state] { return state.assets != nullptr ? state.assets->index().entries.size() : 0; },
                                    [&state](usize i) { return std::string_view(state.assets->index().entries[i].path); },
                                    [&state](usize i) {
                                        const AssetIndex& index = state.assets->index();
                                        const AssetEntry& e = index.entries[i];
                                        FindHit h;
                                        h.label = std::string(e.name());
                                        h.detail = e.path + "  (" + index.types[e.type].label + ")";
                                        h.steps = {{"show_assets",
                                                    {{"folder", index.folders[e.folder].path},
                                                     {"search", ""},
                                                     {"type", ""},
                                                     {"favorites", false},
                                                     {"tag", ""},
                                                     {"select", e.path}}}};
                                        return h;
                                    }});
    // Panels: opened, in front.
    (void)add_find_source(sources, {"Panel", 60, [&state] { return static_cast<u64>(state.layout.panels().size()); },
                                    [&state] { return state.layout.panels().size(); },
                                    [&state](usize i) { return std::string_view(state.layout.panels()[i].name); },
                                    [&state](usize i) {
                                        const PanelSpec& p = state.layout.panels()[i];
                                        return FindHit{"", p.name, p.about, {{"show_panel", {{"name", p.name}}}}, 0};
                                    }});
    (void)add_find_source(sources, {"Layout", 40, [&state] { return static_cast<u64>(state.layout.presets().size()); },
                                    [&state] { return state.layout.presets().size(); },
                                    [&state](usize i) { return std::string_view(state.layout.presets()[i].name); },
                                    [&state](usize i) {
                                        const LayoutPreset& p = state.layout.presets()[i];
                                        return FindHit{"", p.name + " layout", p.about, {{"set_editor_layout", {{"preset", p.name}}}}, 0};
                                    }});
    // What the Add menu places: ahead of the camera, then picked.
    (void)add_find_source(sources, {"Add", 50, [&state] { return static_cast<u64>(state.layout.placeables().size()); },
                                    [&state] { return state.layout.placeables().size(); },
                                    [&state](usize i) { return std::string_view(state.layout.placeables()[i].name); },
                                    [&state](usize i) {
                                        const Placeable& p = state.layout.placeables()[i];
                                        ai::Json args = p.args;
                                        args["position"] = "{ahead}";
                                        return FindHit{"", "Add " + p.name, p.group,
                                                       {{p.command.empty() ? std::string("create_entity") : p.command, args}, {"select_entity", {{"id", "{id}"}}}}, 0};
                                    }});
    // Zones, sounds, places and the like (placed_things.h): those there, picked and looked at.
    const auto placed_at = [&state](usize i) -> std::pair<const PlacedKind*, usize> {
        for (const PlacedKind& k : state.placed.kinds()) {
            const usize n = k.listed ? k.count() : 0;
            if (i < n) return {&k, i};
            i -= n;
        }
        return {nullptr, 0};
    };
    (void)add_find_source(sources, {"Placed", 28, [&state, &registry] { return (state.scene.identity() * 0x9E3779B97F4A7C15ull) ^ registry.changes(); },
                                    [&state] { return state.placed.total(); },
                                    [placed_at](usize i) {
                                        const auto [k, at] = placed_at(i);
                                        return k != nullptr ? k->row(at).name : std::string_view();
                                    },
                                    [placed_at](usize i) {
                                        const auto [k, at] = placed_at(i);
                                        if (k == nullptr) return FindHit{};
                                        const PlacedRow row = k->row(at);
                                        const ai::Json which{{"kind", k->kind}, {"name", row.name}};
                                        FindHit h{"", std::string(row.name), k->title + " in the scene", {{"select_placed", which}}, 0};
                                        if (row.at) h.steps.push_back({"focus_placed", which});
                                        return h;
                                    }});
    // New ones, on the ground ahead of the camera, then picked (a kind that starts a tool of its own is in + Add only).
    using New = std::pair<const PlacedKind*, const PlacedKind::Ready*>;
    const auto new_at = [&state](usize i) -> New {
        for (const PlacedKind& k : state.placed.kinds()) {
            if (!k.listed || !k.fresh || k.start) continue;
            if (i == 0) return {&k, nullptr};
            if (--i < k.ready.size()) return {&k, &k.ready[i]};
            i -= k.ready.size();
        }
        return {nullptr, nullptr};
    };
    const auto new_count = [&state] {
        usize n = 0;
        for (const PlacedKind& k : state.placed.kinds()) n += k.listed && k.fresh && !k.start ? 1 + k.ready.size() : 0;
        return n;
    };
    (void)add_find_source(sources, {"Add thing", 49, [new_count] { return static_cast<u64>(new_count()); }, new_count,
                                    [new_at](usize i) {
                                        const auto [k, ready] = new_at(i);
                                        return k == nullptr ? std::string_view() : std::string_view(ready != nullptr ? ready->title : k->title);
                                    },
                                    [&state, new_at](usize i) {
                                        const auto [k, ready] = new_at(i);
                                        if (k == nullptr) return FindHit{};
                                        DVec3 at = ahead_of_camera(state.camera, 6.0);
                                        if (const auto ground = state.scene.terrain.height_at(at.x, at.z); ground && std::abs(*ground - at.y) < 30.0) at.y = *ground;
                                        const std::optional<PlacedCommand> make = PlacedThings::make_new(*k, at, ready);
                                        const std::string no = k->refuses ? k->refuses() : std::string();
                                        FindHit h{"", "Add " + (ready != nullptr ? ready->title : k->title), no.empty() ? k->group : no, {}, 0};
                                        if (make && no.empty()) {
                                            h.steps = {{make->command, make->args}, {"select_placed", {{"kind", k->kind}, {"name", make->args.value(k->name_field, std::string())}}}};
                                        }
                                        return h;
                                    }});
    // What the toolbar's Test menu tries.
    (void)add_find_source(sources, {"Test", 58, [&state] { return static_cast<u64>(state.tests.actions().size()); },
                                    [&state] { return state.tests.actions().size(); },
                                    [&state](usize i) { return std::string_view(state.tests.actions()[i].name); },
                                    [&state](usize i) {
                                        const TestAction& a = state.tests.actions()[i];
                                        const std::string why = TestActions::refusal(a, state);
                                        FindHit h{"", a.name, why.empty() ? a.about : why, {}, 0};
                                        if (why.empty()) h.steps = {{a.command, TestActions::args_for(a, state)}};
                                        return h;
                                    }});
    // Commands: run when they need nothing; else their form in the Commands panel.
    (void)add_find_source(sources, {"Command", 20, [&registry] { return static_cast<u64>(registry.commands().size()); },
                                    [&registry] { return registry.commands().size(); },
                                    [&registry](usize i) { return std::string_view(registry.commands()[i].name); },
                                    [&registry](usize i) {
                                        const ai::CommandDesc& c = registry.commands()[i];
                                        FindHit h;
                                        h.label = c.name;
                                        h.detail = first_sentence(c.description);
                                        if (needs_arguments(c)) {
                                            h.detail = "(opens its form) " + h.detail;
                                            h.steps = {{"show_command", {{"name", c.name}}}};
                                        } else {
                                            h.steps = {{c.name, ai::Json::object()}};
                                        }
                                        return h;
                                    }});
}

ai::Json fill_ahead(const ai::Json& args, const EditorState& state) {
    const DVec3 at = ahead_of_camera(state.camera, 5.0);
    return fill_in(args, ai::Json{at.x, at.y, at.z}, ai::Json("{id}"));
}

bool run_find_hit(const FindHit& hit, ai::CommandRegistry& registry, EditorState& state, std::string* why) {
    ai::Json id;
    if (hit.steps.empty()) { // (it cannot be done now: its line says why)
        if (why != nullptr) *why = hit.detail;
        return false;
    }
    for (const FindStep& step : hit.steps) {
        const DVec3 at = place_ahead(state.camera, step.command);
        const ai::CommandResult r = registry.execute(step.command, fill_in(step.args, ai::Json{at.x, at.y, at.z}, id), {});
        if (!r.ok) {
            if (why != nullptr) *why = step.command + ": " + r.error;
            return false;
        }
        id = r.value.is_object() && r.value.contains("id") ? r.value["id"] : ai::Json();
        // A command run for what it says: said in the log.
        if (hit.kind == "Command") {
            std::string said = r.value.dump();
            if (said.size() > 600) said = said.substr(0, 600) + "...";
            log_info("editor", step.command + ": " + said);
        }
    }
    return true;
}

void FindAnything::search(std::string query) {
    m_query = std::move(query);
    m_found.clear();
    m_hits.clear();
    m_versions.clear();
    m_cursors.clear();
    m_order.clear();
    m_source_queries.clear();
    m_started = false;
    m_dirty = false;
    // Only spaces: nothing to find.
    m_done = m_query.find_first_not_of(' ') == std::string::npos;
}

bool FindAnything::out_of_date(const std::vector<FindSource>& sources) const {
    if (!m_started) return false;
    if (m_versions.size() != sources.size()) return true;
    for (usize s = 0; s < sources.size(); ++s) {
        if (sources[s].version() != m_versions[s]) return true;
    }
    return false;
}

void FindAnything::keep(i32 score, u32 source, usize item) {
    if (m_found.size() == k_max_hits && score <= m_found.back().score) return;
    const auto at = std::upper_bound(m_found.begin(), m_found.end(), score, [](i32 s, const Found& f) { return s > f.score; });
    m_found.insert(at, {score, source, item});
    if (m_found.size() > k_max_hits) m_found.pop_back();
    m_dirty = true;
}

void FindAnything::begin(const std::vector<FindSource>& sources) {
    m_started = true;
    m_found.clear();
    m_dirty = true;
    m_versions.clear();
    m_cursors.assign(sources.size(), 0);
    m_order.clear();
    m_source_queries.clear();
    std::vector<usize> counts;
    for (u32 s = 0; s < sources.size(); ++s) {
        m_versions.push_back(sources[s].version());
        counts.push_back(sources[s].count());
        m_order.push_back(s);
        // A word naming a source's kind, or the first word of it ("add cube", "panel log"), is that source's: its items need not match it,
        // and they come first.
        std::string rest;
        bool named = false;
        usize at = 0;
        while (at < m_query.size()) {
            const usize end = std::min(m_query.find(' ', at), m_query.size());
            const std::string word = m_query.substr(at, end - at);
            if (!word.empty() && ascii_lower(word) == ascii_lower(sources[s].kind.substr(0, sources[s].kind.find(' ')))) {
                named = true;
            } else if (!word.empty()) {
                rest += (rest.empty() ? "" : " ") + word;
            }
            at = end + 1;
        }
        {
            std::string text = named ? rest : m_query;
            FuzzyQuery words = make_fuzzy_query(text);
            m_source_queries.push_back({std::move(text), std::move(words), named});
        }
    }
    // The short lists first (panels, layouts, commands before 200,000 files): their hits show at once.
    std::stable_sort(m_order.begin(), m_order.end(), [&counts](u32 a, u32 b) { return counts[a] < counts[b]; });
}

bool FindAnything::step(const std::vector<FindSource>& sources, double seconds) {
    if (m_query.find_first_not_of(' ') == std::string::npos) return true;
    if (!m_started || m_versions.size() != sources.size()) {
        begin(sources);
        m_done = false;
    } else {
        // A source whose items changed is searched again alone (its kept hits' indices mean others now).
        for (u32 s = 0; s < sources.size(); ++s) {
            const u64 v = sources[s].version();
            if (v == m_versions[s]) continue;
            m_versions[s] = v;
            m_cursors[s] = 0;
            std::erase_if(m_found, [s](const Found& f) { return f.source == s; });
            m_dirty = true;
            m_done = false;
        }
    }
    if (!m_done) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        usize looked = 0;
        bool out_of_time = false;
        m_done = true;
        for (const u32 s : m_order) {
            const FindSource& src = sources[s];
            const usize count = src.count();
            usize& item = m_cursors[s];
            const SourceQuery& q = m_source_queries[s];
            while (!out_of_time && item < count) {
                if (q.text.empty()) {
                    keep(src.weight + 200, s, item); // only its kind named: all of them
                } else if (const std::optional<i32> score = fuzzy_score(src.text(item), q.words)) {
                    keep(*score + src.weight + (q.named ? 200 : 0), s, item);
                }
                ++item;
                // (the clock read every 256 items: it costs more than a match)
                if ((++looked & 255u) == 0 && std::chrono::steady_clock::now() >= until) out_of_time = true;
            }
            if (item < count) m_done = false;
        }
    }
    // The hits made again only when the best ones changed (each may build a command's arguments).
    if (m_dirty) {
        m_dirty = false;
        m_hits.clear();
        for (const Found& f : m_found) {
            if (f.item >= sources[f.source].count()) continue; // (a list that shrank without saying: never read past it)
            FindHit h = sources[f.source].hit(f.item);
            h.kind = sources[f.source].kind;
            h.score = f.score;
            m_hits.push_back(std::move(h));
        }
    }
    return m_done;
}

} // namespace giant::editor
