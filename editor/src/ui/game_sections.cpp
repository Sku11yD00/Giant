#include "game_sections.h"

#include "../game_menus.h"
#include "../key_binds.h"
#include "../panel_sections.h"
#include "../play_state.h"
#include "icons.h"
#include "imgui_layer.h"
#include "look.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>

namespace giant::editor {

using ai::Json;
using platform::Key;

namespace {

std::string titled(std::string_view name) {
    std::string s(name);
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

void warn(const std::string& text) {
    if (text.empty()) return;
    ImGui::PushStyleColor(ImGuiCol_Text, to_imvec(k_warn));
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

void wrapped_hint(const char* text) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", text);
    ImGui::PopTextWrapPos();
}

std::string_view shown(Key key) { return key == Key::unknown ? std::string_view("none") : key_name(key); }

void player_start(EditorState& state, DetailsEdit& edit) {
    const std::optional<world::PlayerStart>& start = state.scene.player_start;
    const bool playing = state.play != nullptr && state.play->playing();
    if (start) {
        ImGui::Text("At %.1f, %.1f, %.1f, facing %.0f degrees", start->position.x, start->position.y, start->position.z,
                    static_cast<double>(start->yaw_degrees));
    } else {
        wrapped_hint("None: a new game begins under the view the program opened with.");
    }
    if (ImGui::SmallButton(start ? "Move it here" : "Start here")) edit.run("set_player_start", Json::object());
    item_help("Start here", "A new game begins where the view is now, looking the way it looks. While playing: where the player stands.");
    if (!start) return;
    ImGui::SameLine();
    if (ImGui::SmallButton(playing ? "Begin again" : "Play from it")) edit.run("new_game", Json::object());
    item_help("Play from it", "A new game, as the player gets it: from the start, with nothing of a game played before.");
    ImGui::SameLine();
    ImGui::BeginDisabled(playing);
    if (ImGui::SmallButton("Look from it")) {
        edit.run("set_camera", {{"position", {start->position.x, start->position.y, start->position.z}}, {"yaw", start->yaw_degrees}, {"pitch", 0.0}});
    }
    ImGui::EndDisabled();
    item_help("Look from it", "Puts the view where a new game begins. Not while playing: the view is the player's eyes.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Take it away")) edit.run("set_player_start", {{"clear", true}});
    item_help("Take it away", "The world names no start: a new game begins under the view the program opened with.");
}

template <usize N>
void put(char (&buffer)[N], std::string_view text) {
    const usize n = std::min(text.size(), N - 1);
    if (n > 0) std::memcpy(buffer, text.data(), n); // (an empty view may have no data at all)
    buffer[n] = '\0';
}

// The languages, the picked one's name and strings. What is typed is kept here until it is set.
struct LanguageTable {
    std::string picked;                 // a language's code ("": the first)
    std::string named;                  // whose name `name` holds
    char name[world::k_max_language_name + 1]{};
    char code[17]{}, new_name[world::k_max_language_name + 1]{};
    char new_key[world::k_max_string_key + 1]{}, new_text[world::k_max_string_text + 1]{};
    char filter[world::k_max_string_key + 1]{};
    std::string editing;                // the key whose text is being typed
    char text[world::k_max_string_text + 1]{};
    std::string problem;
    // The rows, made again when the languages, the picked one or the filter change.
    LanguageRows rows;
    u64 seen_revision = ~u64{0}, seen_generation = ~u64{0};
    usize seen_count = ~usize{0};
    std::string seen_picked, seen_filter;
    std::vector<std::pair<const char*, Json>> todo; // this frame's changes

    void draw(EditorState& state, DetailsEdit& edit) {
        const std::vector<world::Language>& languages = state.scene.languages;
        usize at = 0;
        for (usize i = 0; i < languages.size(); ++i) {
            if (languages[i].code == picked) at = i;
        }
        if (languages.empty()) {
            wrapped_hint("None yet: the game's text is the engine's English. Add the game's own language first.");
        }
        for (usize i = 0; i < languages.size(); ++i) {
            const world::Language& l = languages[i];
            char label[160];
            std::snprintf(label, sizeof label, "%s (%s), %zu strings%s###%s", l.name.empty() ? l.code.c_str() : l.name.c_str(), l.code.c_str(),
                          l.strings.size(), i == 0 ? ", the game's own" : "", l.code.c_str());
            if (ImGui::RadioButton(label, i == at)) picked = l.code;
        }
        if (!languages.empty()) one(state, languages[at], at == 0, edit);
        ImGui::Separator();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
        ImGui::InputTextWithHint("##code", "code", code, sizeof code);
        item_help("Code", "A short code for the language: en, fr, pt_br (lower-case letters, digits and _).");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
        ImGui::InputTextWithHint("##new name", "name, as the player picks it", new_name, sizeof new_name);
        ImGui::SameLine();
        if (ImGui::SmallButton("Add language")) {
            problem = world::language_code_problem(code);
            if (problem.empty() && std::any_of(languages.begin(), languages.end(), [this](const world::Language& l) { return l.code == code; })) {
                problem = std::string("there is a language '") + code + "' already";
            }
            if (problem.empty() && languages.size() >= world::k_max_languages) problem = "no more languages fit";
            if (problem.empty()) {
                edit.run("set_language", {{"code", code}, {"name", new_name}});
                picked = code;
                code[0] = new_name[0] = '\0';
            }
        }
        warn(problem);
    }

    void one(EditorState& state, const world::Language& l, bool first, DetailsEdit& edit) {
        ImGui::PushID(l.code.c_str());
        if (named != l.code) editing.clear(); // (what was being typed was another language's)
        if (named != l.code || (!ImGui::IsAnyItemActive() && l.name != name)) {
            named = l.code;
            put(name, l.name);
        }
        ImGui::InputText("Name", name, sizeof name);
        if (ImGui::IsItemDeactivatedAfterEdit() && l.name != name) edit.run("set_language", {{"code", l.code}, {"name", name}});
        item_help("Name", "The language as the player picks it in the game's settings.");
        if (!first) {
            if (ImGui::SmallButton("Make it the game's own")) edit.run("set_language", {{"code", l.code}, {"first", true}});
            item_help("Make it the game's own", "What any other language leaves out is shown in this one.");
            ImGui::SameLine();
        }
        if (ImGui::SmallButton("Remove language")) {
            edit.run("remove_language", {{"code", l.code}});
            ImGui::PopID();
            return; // (`l` is gone)
        }
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##filter", "Find a key or a text", filter, sizeof filter);
        const usize index = static_cast<usize>(&l - state.scene.languages.data());
        if (seen_revision != state.scene.languages_revision || seen_generation != state.scene_generation || seen_count != state.scene.languages.size() || seen_picked != l.code || seen_filter != filter) {
            seen_revision = state.scene.languages_revision;
            seen_generation = state.scene_generation;
            seen_count = state.scene.languages.size();
            seen_picked = l.code;
            seen_filter = filter;
            rows = language_rows(state.scene, index, filter);
        }
        if (rows.keys.size() > rows.missing) ImGui::TextDisabled("%zu of the game's own are not in it yet (greyed: type one to add it)", rows.keys.size() - rows.missing);
        const float line = ImGui::GetFrameHeightWithSpacing();
        const float height = line * static_cast<float>(std::clamp<usize>(rows.keys.size(), 1, 10)) + 4.0f;
        todo.clear(); // (run after the table: each replaces the language, and `l` with it)
        if (!rows.keys.empty() && ImGui::BeginTable("strings", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp, ImVec2(0.0f, height))) {
            ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthStretch, 2.0f);
            ImGui::TableSetupColumn("text", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn("##x", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 1.5f);
            const world::Language& own = state.scene.languages.front();
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(rows.keys.size()));
            while (clipper.Step()) {
                for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; ++r) {
                    const std::string& key = rows.keys[static_cast<usize>(r)];
                    const bool lacks = static_cast<usize>(r) >= rows.missing;
                    const auto has = l.strings.find(key);
                    ImGui::PushID(key.c_str());
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (lacks) ImGui::TextDisabled("%s", key.c_str());
                    else ImGui::TextUnformatted(key.c_str());
                    ImGui::TableNextColumn();
                    char typed[world::k_max_string_text + 1];
                    put(typed, editing == key ? std::string_view(text) : has != l.strings.end() ? std::string_view(has->second) : std::string_view());
                    const auto theirs = own.strings.find(key);
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::InputTextWithHint("##text", lacks && theirs != own.strings.end() ? theirs->second.c_str() : "", typed, sizeof typed)) {
                        editing = key;
                        put(text, typed);
                    }
                    if (ImGui::IsItemDeactivated() && editing == key) {
                        const bool same = has != l.strings.end() ? has->second == text : text[0] == '\0';
                        if (!same) {
                            problem = world::string_text_problem(text);
                            if (problem.empty()) {
                                todo.emplace_back("set_language", Json{{"code", l.code}, {"strings", {{key, text}}}});
                            }
                        }
                        editing.clear();
                    }
                    ImGui::TableNextColumn();
                    if (!lacks && ImGui::SmallButton("x")) {
                        todo.emplace_back("set_language", Json{{"code", l.code}, {"remove", Json::array({key})}});
                    }
                    if (!lacks) item_help("Take this string out of the language.");
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
        ImGui::InputTextWithHint("##new key", "key: menu.start", new_key, sizeof new_key);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
        ImGui::InputTextWithHint("##new text", "its text", new_text, sizeof new_text);
        ImGui::SameLine();
        if (ImGui::SmallButton("Add string")) {
            problem = world::string_key_problem(new_key);
            if (problem.empty()) problem = world::string_text_problem(new_text);
            if (problem.empty() && !l.strings.contains(new_key) && l.strings.size() >= world::k_max_language_strings) problem = "no more strings fit";
            if (problem.empty()) {
                todo.emplace_back("set_language", Json{{"code", l.code}, {"strings", {{new_key, new_text}}}});
                new_key[0] = new_text[0] = '\0';
            }
        }
        item_help("Add string", "The game UI shows it where a text holds {#key}.");
        ImGui::PopID();
        for (auto& [command, args] : todo) edit.run(command, std::move(args)); // (`l` may be gone after the first)
    }
};

} // namespace

LanguageRows language_rows(const world::Scene& scene, usize language, std::string_view filter) {
    LanguageRows rows;
    if (language >= scene.languages.size()) return rows;
    const world::Language& l = scene.languages[language];
    const auto holds = [filter](const std::string& key, const std::string& text) {
        return filter.empty() || key.find(filter) != std::string::npos || text.find(filter) != std::string::npos;
    };
    for (const auto& [key, text] : l.strings) {
        if (holds(key, text)) rows.keys.push_back(key);
    }
    rows.missing = rows.keys.size();
    if (language == 0) return rows;
    for (const auto& [key, text] : scene.languages.front().strings) {
        if (!l.strings.contains(key) && holds(key, text)) rows.keys.push_back(key);
    }
    return rows;
}

bool KeyList::cell(const char* id, Key now, bool mine) {
    char label[64];
    const std::string_view name = shown(now);
    if (mine) std::snprintf(label, sizeof label, "press a key###%s", id);
    else std::snprintf(label, sizeof label, "%.*s###%s", static_cast<int>(name.size()), name.data(), id);
    ImGui::BeginDisabled(mine); // (Space or Enter pressed for it must not click it again)
    const bool clicked = ImGui::SmallButton(label);
    ImGui::EndDisabled();
    return clicked;
}

std::optional<Json> KeyList::change(const PlayerKeys& keys, std::span<const world::KeyBind> binds, Key key) {
    PlayerKeys tried = keys;
    const std::string name(key == Key::unknown ? std::string_view() : key_name(key));
    Json args;
    if (m_bind) {
        m_refused = tried.set_bind(m_what, key, binds);
        args = {{"bind", m_what}, {"key", name}};
    } else {
        const std::optional<PlayerAction> action = player_action_from_name(m_what);
        if (!action) return std::nullopt;
        m_refused = tried.set_action(*action, m_slot, key, binds);
        args = {{"move", m_what}, {"slot", m_slot}, {"key", name}};
    }
    if (!m_refused.empty() || tried == keys) return std::nullopt;
    return args;
}

std::optional<Json> KeyList::draw(const PlayerKeys& keys, std::span<const world::KeyBind> binds) {
    std::optional<Json> out;
    // (Not left listening behind the user's back: the list was not drawn for a while, its section folded or
    // its panel hidden, and the next key pressed would be for something else.)
    const int frame = ImGui::GetFrameCount();
    if (m_listening && frame > m_frame + 1) m_listening = false;
    m_frame = frame;
    bool over_none = false;
    if (m_listening && !m_fresh) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            m_listening = false;
        } else {
            for (u16 k = 1; k < static_cast<u16>(Key::count); ++k) {
                const Key key = static_cast<Key>(k);
                const ImGuiKey known = imgui_key_of(key);
                if (known == ImGuiKey_None || !ImGui::IsKeyPressed(known, false)) continue;
                out = change(keys, binds, key);
                m_listening = false;
                break;
            }
        }
    }
    m_fresh = false;
    if (m_listening) ImGui::SetNextFrameWantCaptureKeyboard(true);
    const auto listen = [this](bool bind, std::string_view what, usize slot) {
        m_listening = m_fresh = true;
        m_bind = bind;
        m_what = what;
        m_slot = slot;
        m_refused.clear();
    };
    const auto none = [&](bool mine) { // beside the cell that listens: no key at all
        if (!mine) return;
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("none")) {
            out = change(keys, binds, Key::unknown);
            m_listening = false;
        }
        over_none = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    };
    if (ImGui::BeginTable("moves", 4, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Move");
        ImGui::TableSetupColumn("Key");
        ImGui::TableSetupColumn("Second key");
        ImGui::TableSetupColumn("Gamepad");
        ImGui::TableHeadersRow();
        for (usize a = 0; a < k_player_actions; ++a) {
            const std::string_view name = player_action_name(static_cast<PlayerAction>(a));
            ImGui::PushID(static_cast<int>(a));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(titled(name).c_str());
            for (usize slot = 0; slot < 2; ++slot) {
                ImGui::TableNextColumn();
                const bool mine = m_listening && !m_bind && m_what == name && m_slot == slot;
                if (cell(slot == 0 ? "first" : "second", keys.actions[a][slot], mine)) listen(false, name, slot);
                none(mine);
            }
            // (A gamepad's buttons are not keys the editor's own windows are told of: picked from a list.)
            ImGui::TableNextColumn();
            const Key pad = keys.actions[a][2];
            ImGui::SetNextItemWidth(-1.0f);
            char preview[32];
            std::snprintf(preview, sizeof preview, "%.*s", static_cast<int>(shown(pad).size()), shown(pad).data());
            if (ImGui::BeginCombo("##pad", preview)) {
                for (u16 k = static_cast<u16>(Key::pad_a) - 1; k <= static_cast<u16>(Key::pad_right); ++k) {
                    const Key key = k < static_cast<u16>(Key::pad_a) ? Key::unknown : static_cast<Key>(k);
                    const std::string item(shown(key));
                    if (ImGui::Selectable(item.c_str(), key == pad) && key != pad) {
                        m_listening = false;
                        m_bind = false;
                        m_what = name;
                        m_slot = 2;
                        out = change(keys, binds, key);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!binds.empty() && ImGui::BeginTable("binds", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("The world's keys");
        ImGui::TableSetupColumn("Key");
        ImGui::TableHeadersRow();
        for (usize b = 0; b < binds.size(); ++b) {
            const world::KeyBind& bind = binds[b];
            ImGui::PushID(static_cast<int>(b));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(bind.label.empty() ? bind.command.c_str() : bind.label.c_str());
            ImGui::TableNextColumn();
            const bool mine = m_listening && m_bind && m_what == bind.key;
            if (cell("bind", keys.bind_key(bind.key), mine)) listen(true, bind.key, 0);
            none(mine);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    // (A click anywhere else, a text box of another section: the keys typed there are not for it.)
    if (m_listening && !m_fresh && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !over_none) m_listening = false;
    if (m_listening) wrapped_hint("Press the key for it. Esc or a click elsewhere leaves it as it was.");
    warn(m_refused);
    if (!(keys == PlayerKeys::defaults())) {
        if (ImGui::SmallButton("Every key as the game made it")) {
            m_listening = false;
            m_refused.clear();
            out = Json{{"reset", true}};
        }
    }
    return out;
}

bool add_game_sections(EditorState& state) {
    bool all = true;
    all = state.sections.add("Game", {.title = "Player start", .icon = icons::play, .about = "Where a new game played in this world begins, and which way the player looks.",
                                      .settings = {"Start here", "Look from it", "Take it away"}, .order = 90,
                                      .draw = [&state](DetailsEdit& edit) { player_start(state, edit); }}) && all;
    const auto keys = std::make_shared<KeyList>();
    all = state.sections.add("Game", {.title = "Controls", .icon = icons::keyboard, .about = "What the player's moves and the world's own keys are pressed with. Click a key, then press the new one.",
                                      .settings = {"Keys", "Gamepad", "Forward", "Back", "Left", "Right", "Run", "Jump", "Down", "Use"}, .order = 100,
                                      .draw = [&state, keys](DetailsEdit& edit) {
                                          if (state.menus == nullptr) {
                                              wrapped_hint("Not now: the game's menus are not there.");
                                              return;
                                          }
                                          if (std::optional<Json> to = keys->draw(state.menus->settings().keys, state.scene.key_binds)) edit.run("set_player_keys", std::move(*to));
                                          wrapped_hint("For this session: not kept with the world. In the game itself each player's own choice is kept.");
                                      }}) && all;
    const auto table = std::make_shared<LanguageTable>();
    all = state.sections.add("Game", {.title = "Languages", .icon = icons::globe, .about = "The languages the game's text is in, and each one's strings. The game UI shows a string where a text holds {#key}.",
                                      .settings = {"Name", "Add language", "Add string", "Make it the game's own", "Remove language"}, .order = 110,
                                      .draw = [&state, table](DetailsEdit& edit) { table->draw(state, edit); }}) && all;
    return all;
}

} // namespace giant::editor
