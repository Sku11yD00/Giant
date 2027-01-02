#include "world_game.h"

#include "../audio_state.h"
#include "../panel_sections.h"
#include "../play_state.h"
#include "../world_streaming.h"
#include "cards.h"
#include "icons.h"
#include "look.h"

#include "giant/core/text.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>

namespace giant::editor {

using ai::Json;

namespace {

template <usize N>
void put(std::array<char, N>& buffer, std::string_view text) {
    const usize n = std::min(text.size(), N - 1);
    std::copy_n(text.begin(), n, buffer.begin());
    buffer[n] = '\0';
}

// A text that is set once it is done with (Enter, or a click elsewhere).
struct HeldText {
    std::array<char, 1025> text{};
    bool held = false;
    std::optional<std::string> draw(const char* label, const char* empty, const std::string& now, usize most) {
        if (!held) put(text, now);
        ImGui::InputTextWithHint(label, empty, text.data(), std::min(most + 1, text.size()));
        held = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit() && now != text.data()) return std::string(text.data());
        return std::nullopt;
    }
};

struct HeldNumber {
    std::optional<float> held;
    std::optional<float> draw(const char* label, double now, float most, const char* format) {
        float v = held.value_or(static_cast<float>(now));
        if (ImGui::SliderFloat(label, &v, 0.0f, most, format, ImGuiSliderFlags_AlwaysClamp)) held = v;
        const bool done = ImGui::IsItemDeactivatedAfterEdit();
        if (!ImGui::IsItemActive()) held.reset();
        return done ? std::optional<float>(v) : std::nullopt;
    }
};

struct Texts {
    HeldText name, version, scripts;
    std::array<char, 65> sound_name{};
    std::array<char, 1025> sound_path{}, include{};
};

void this_game(EditorState& state, Texts& held, DetailsEdit& edit) {
    const world::GameRules& now = state.scene.game_rules;
    if (const auto to = held.name.draw("Name", "My game", now.name, 64)) edit.run("set_game_rules", {{"name", *to}});
    item_help("Name", "What the game is called, and its program when it is exported: letters, digits, spaces, - and _.");
    if (const auto to = held.version.draw("Version", "1", now.version, 32)) edit.run("set_game_rules", {{"version", *to}});
    item_help("Version", "Which version of the game this is, written into its game.json.");
    if (const auto to = held.scripts.draw("Scripts", "a built .dll", now.scripts, 1024)) edit.run("set_game_rules", {{"scripts", *to}});
    item_help("Scripts", "The game's C# scripts, built: its .dll in the working folder. They load when this world is opened and go along when it is exported.");
    if (!state.scripts_loaded.empty() && !worlds_own_scripts(state)) {
        if (ImGui::SmallButton("Use those loaded now")) edit.run("set_game_rules", {{"scripts", state.scripts_loaded}});
        item_help("Use those loaded now", state.scripts_loaded);
    }
    // The list again without the row `gone` (none: past the end), and with `more`.
    const auto set_sounds = [&edit, &now](usize gone, Json more) {
        Json left = Json::array();
        for (usize i = 0; i < now.sounds.size(); ++i)
            if (i != gone) left.push_back({{"name", now.sounds[i].name}, {"path", now.sounds[i].path}});
        if (!more.is_null()) left.push_back(std::move(more));
        edit.run("set_game_rules", {{"sounds", std::move(left)}});
    };
    const auto set_files = [&edit, &now](usize gone, Json more) {
        Json left = Json::array();
        for (usize i = 0; i < now.include.size(); ++i)
            if (i != gone) left.push_back(now.include[i]);
        if (!more.is_null()) left.push_back(std::move(more));
        edit.run("set_game_rules", {{"include", std::move(left)}});
    };

    ImGui::SeparatorText("Its sounds");
    constexpr usize k_none = ~usize{0};
    usize gone = k_none;
    for (usize i = 0; i < now.sounds.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::SmallButton("x")) gone = i;
        item_help("Take away", "The world no longer loads it. One loaded now stays until the editor is closed.");
        ImGui::SameLine();
        const bool in = state.audio == nullptr || state.audio->loaded_from(now.sounds[i].name, now.sounds[i].path);
        ImGui::TextWrapped("%s: %s%s", now.sounds[i].name.c_str(), now.sounds[i].path.c_str(), in ? "" : " (could not be loaded: see the log)");
        ImGui::PopID();
    }
    if (gone != k_none) set_sounds(gone, nullptr);
    if (now.sounds.empty()) hint("None: only the engine's own (thud, tone, wind and the like).");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
    ImGui::InputTextWithHint("##sound name", "name", held.sound_name.data(), held.sound_name.size());
    item_help("The sound's name", "What play_sound, zones and use points call it.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    ImGui::InputTextWithHint("##sound path", "assets/door.wav", held.sound_path.data(), held.sound_path.size());
    item_help("The sound's file", "A WAV file in the working folder.");
    ImGui::SameLine();
    ImGui::BeginDisabled(held.sound_name[0] == '\0' || held.sound_path[0] == '\0');
    if (ImGui::SmallButton("Add sound")) {
        set_sounds(now.sounds.size(), {{"name", held.sound_name.data()}, {"path", held.sound_path.data()}});
        held.sound_name[0] = held.sound_path[0] = '\0';
    }
    ImGui::EndDisabled();
    item_help("Add sound", "Loads it now and whenever this world is opened, and takes it along when it is exported.");

    ImGui::SeparatorText("Files its scripts load");
    gone = k_none;
    for (usize i = 0; i < now.include.size(); ++i) {
        ImGui::PushID(1000 + static_cast<int>(i));
        if (ImGui::SmallButton("x")) gone = i;
        item_help("Take away", "It is no longer taken along when the game is exported. The file stays.");
        ImGui::SameLine();
        ImGui::TextWrapped("%s", now.include[i].c_str());
        ImGui::PopID();
    }
    if (gone != k_none) set_files(gone, nullptr);
    if (now.include.empty()) hint("None: what the world itself names is always taken along.");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.3f);
    ImGui::InputTextWithHint("##include", "assets/screens", held.include.data(), held.include.size());
    item_help("A file or folder", "One your scripts open by name as they run: nothing in the world says so, so it is named here.");
    ImGui::SameLine();
    ImGui::BeginDisabled(held.include[0] == '\0');
    if (ImGui::SmallButton("Add file")) {
        set_files(now.include.size(), held.include.data());
        held.include[0] = '\0';
    }
    ImGui::EndDisabled();
    item_help("Add file", "Takes it along when the game is exported.");
}

struct Moves {
    HeldNumber walk, run, jump;
};

void player_moves(EditorState& state, Moves& held, DetailsEdit& edit) {
    const world::GameRules& now = state.scene.game_rules;
    const world::GameRules usual;
    const auto number = [&edit](HeldNumber& slider, const char* label, const char* field, double value, double plain, double most, const char* format, const char* about) {
        if (Cards::reset_dot(value != plain, label)) edit.run("set_game_rules", {{field, nullptr}});
        const std::optional<float> to = slider.draw(label, value, static_cast<float>(most), format);
        item_help(label, about);
        if (to) edit.run("set_game_rules", {{field, static_cast<double>(*to)}});
    };
    number(held.walk, "Walks at", "walk_speed", now.walk_speed, usual.walk_speed, 20.0, "%.1f m/s", "How fast the player walks. People walk at about 1.4, most games at 3 to 5.");
    number(held.run, "Runs at", "run_speed", now.run_speed, usual.run_speed, 30.0, "%.1f m/s", "How fast the player runs, with run held.");
    number(held.jump, "Jumps", "jump_height", now.jump_height, usual.jump_height, 10.0, "%.2f m high", "How high a jump lifts the player's feet. 0: no jump.");
    if (Cards::reset_dot(now.climb != usual.climb, "Climbs walls")) edit.run("set_game_rules", {{"climb", nullptr}});
    bool climb = now.climb;
    if (ImGui::Checkbox("Climbs walls", &climb)) edit.run("set_game_rules", {{"climb", climb}});
    item_help("Climbs walls", "Walking into a wall climbs it. Off: walls keep the player in, as in most games.");
    hint("Saved with the world when you save it, and used by the finished game.");
}

} // namespace

std::string game_name_of(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const bool fits = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_';
        if (out.size() < 64) out += fits ? c : ' ';
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    out.erase(0, std::min(out.find_first_not_of(' '), out.size()));
    return out.empty() ? "My game" : out;
}

bool add_world_game_sections(EditorState& state) {
    bool all = state.sections.add("Game", {.title = "This game", .icon = icons::play, .about = "What the game is called, and what goes with it: its scripts, its sounds and the files they load.",
                                           .settings = {"Name", "Version", "Scripts", "Its sounds", "Files its scripts load"}, .order = 90,
                                           .draw = [&state, held = std::make_shared<Texts>()](DetailsEdit& edit) { this_game(state, *held, edit); }});
    all = state.sections.add("Game", {.title = "How the player moves", .icon = icons::play, .about = "How fast the player walks and runs, how high a jump is, and whether walls are climbed.",
                                      .settings = {"Walks at", "Runs at", "Jumps", "Climbs walls"}, .order = 95,
                                      .draw = [&state, held = std::make_shared<Moves>()](DetailsEdit& edit) { player_moves(state, *held, edit); }}) && all;
    return all;
}

bool ExportWindow::run(const char* command, const Json& args, Json* out) {
    ai::CommandResult r = m_commands.execute(command, args, {0, true});
    if (!r.ok) m_error = r.error;
    if (r.ok && out != nullptr) *out = std::move(r.value);
    return r.ok;
}

std::string ExportWindow::free_folder(const std::string& name) const {
    for (int i = 1; i < 1000; ++i) {
        const std::string folder = "exports/" + name + (i > 1 ? " " + std::to_string(i) : "");
        std::error_code ec;
        const std::filesystem::path p = path_from_utf8(folder);
        if (!std::filesystem::exists(p, ec) || (std::filesystem::is_directory(p, ec) && std::filesystem::is_empty(p, ec))) return folder;
    }
    return "exports/" + name;
}

void ExportWindow::open() {
    const world::GameRules& now = m_state.scene.game_rules;
    std::string name = now.name;
    if (name.empty() && m_state.world != nullptr && m_state.world->is_open()) name = path_to_utf8(m_state.world->folder().filename());
    name = game_name_of(name);
    put(m_name, name);
    put(m_version, now.version.empty() ? std::string_view("1") : std::string_view(now.version));
    m_own_folder = false;
    put(m_folder, free_folder(name));
    m_error.clear();
    m_made.clear();
    m_notes.clear();
    m_go = 0;
    m_ask = true;
}

bool ExportWindow::make() {
    m_error.clear();
    m_made.clear();
    m_notes.clear();
    // (A game being played ends first: it is the level that is exported.)
    if (m_state.play != nullptr && m_state.play->playing() && !run("play", {{"on", false}})) return false;
    const world::GameRules& now = m_state.scene.game_rules;
    const std::string name = m_name.data(), version = m_version.data();
    if (now.name != name || (now.version != version && !(now.version.empty() && version == "1"))) {
        if (!run("set_game_rules", {{"name", name}, {"version", version}})) return false;
    }
    if (!run("save_world", Json::object())) return false; // (whether it looks saved or not: the package is made from the files)
    Json made;
    Json args = {{"folder", m_folder.data()}, {"name", name}};
    if (!version.empty()) args["version"] = version;
    if (!run("package_game", args, &made)) return false;
    m_made = made.value("folder", std::string(m_folder.data()));
    m_made_as = m_folder.data();
    std::replace(m_made_as.begin(), m_made_as.end(), '\\', '/');
    m_made_shown = bad_asset_path(m_made_as).empty();
    char what[96];
    std::snprintf(what, sizeof what, "%u files, %.0f MB. Start it with ", made.value("files", 0u), static_cast<double>(made.value("bytes", u64{0})) / 1e6);
    m_what = what + made.value("program", std::string()) + ".";
    if (made.contains("notes"))
        for (const Json& n : made["notes"]) m_notes.push_back(n.get<std::string>());
    return true;
}

void ExportWindow::draw() {
    constexpr const char* k_title = "Export game";
    if (m_ask) {
        m_ask = false;
        ImGui::OpenPopup(k_title);
    }
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(view->WorkPos.x + view->WorkSize.x * 0.5f, view->WorkPos.y + view->WorkSize.y * 0.4f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    m_showing = ImGui::BeginPopupModal(k_title, nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    if (!m_showing) return;
    const float em = ImGui::GetFontSize();
    ImGui::PushTextWrapPos(em * 30.0f);
    ImGui::PushItemWidth(em * 20.0f);
    const bool world = m_work.in_world();
    if (!world) {
        ImGui::TextWrapped("A game is made from a saved world, and this scene is none yet. Save it as a world, then export it.");
    } else {
        if (ImGui::InputText("Name", m_name.data(), m_name.size()) && !m_own_folder) put(m_folder, free_folder(game_name_of(m_name.data())));
        item_help("Name", "What the game and its program are called: letters, digits, spaces, - and _.");
        ImGui::InputText("Version", m_version.data(), m_version.size());
        item_help("Version", "Which version of the game this is, written into its game.json.");
        if (ImGui::InputText("Folder", m_folder.data(), m_folder.size())) m_own_folder = true;
        item_help("Folder", "Where the game is written, from the working folder or in full. A new or empty one: nothing is written over.");
        const std::string& kept = m_state.scene.game_rules.scripts;
        const std::string& scripts = kept.empty() ? m_state.scripts_loaded : kept;
        hint("%s", scripts.empty() ? "No C# scripts. Name them on the Game panel, This game." : ("Scripts: " + scripts + (kept.empty() ? " (those loaded now)" : "")).c_str());
        hint("The world is saved first. The game runs on PCs without the editor or .NET.");
        if (m_state.play != nullptr && m_state.play->playing()) hint("The game being played ends first.");
    }
    if (!m_error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec(k_warn));
        ImGui::TextWrapped("Not exported: %s", m_error.c_str());
        ImGui::PopStyleColor();
    }
    if (!m_made.empty()) {
        ImGui::TextWrapped("Done: %s", m_made.c_str());
        ImGui::TextWrapped("%s", m_what.c_str());
        for (const std::string& n : m_notes) ImGui::TextWrapped("Note: %s", n.c_str());
    }
    ImGui::PopItemWidth();
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (!world) {
        if (ImGui::Button("Save as a world...")) {
            m_work.save_as();
            ImGui::CloseCurrentPopup();
        }
        item_help("Save as a world...", "Asks for the folder to keep the world in.");
    } else {
        if (m_go > 0 && --m_go == 0) (void)make();
        ImGui::BeginDisabled(m_go > 0 || m_name[0] == '\0' || m_folder[0] == '\0');
        if (ImGui::Button(m_go > 0 ? "Exporting..." : m_made.empty() ? "Export" : "Export again")) {
            // (Again: into the next free folder, unless one was typed.)
            if (!m_made.empty() && !m_own_folder) put(m_folder, free_folder(game_name_of(m_name.data())));
            m_go = 2;
        }
        ImGui::EndDisabled();
        item_help("Export", "Saves the world and writes the game into the folder. It takes some seconds.");
        if (!m_made.empty() && m_made_shown) {
            ImGui::SameLine();
            if (ImGui::Button("Show in Explorer")) (void)run("reveal_asset", {{"path", m_made_as}});
            item_help("Show in Explorer", "Opens the folder the game was written into.");
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

} // namespace giant::editor
