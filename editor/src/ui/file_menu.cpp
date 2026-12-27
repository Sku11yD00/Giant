#include "file_menu.h"

#include "../editor_commands.h"
#include "../asset_index.h"
#include "look.h"

#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/platform/window.h"

#include <imgui.h>

#include <algorithm>
#include <utility>

namespace giant::editor {

namespace {
constexpr const char* k_question = "Changes not saved";
} // namespace

std::vector<std::string> worlds_of(const AssetIndex& index) {
    std::vector<std::string> out;
    for (const AssetEntry& e : index.entries) {
        if (e.type < index.types.size() && index.types[e.type].name == "world") out.push_back(e.path);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool FileMenu::run(const char* command, const ai::Json& args) {
    const ai::CommandResult result = m_commands.execute(command, args, {0, true});
    if (!result.ok) log_warning("editor", std::string(command) + ": " + result.error);
    return result.ok;
}

void FileMenu::choose(For what) {
    std::vector<platform::FileKind> kinds;
    if (what == For::world) {
        kinds = {{"A world (its world.json)", "json"}};
    } else {
        // (Every ending an asset can have, so none is offered that nothing reads.)
        std::string endings;
        if (m_state.assets != nullptr) {
            for (const AssetType& t : m_state.assets->index().types) {
                for (const std::string& e : t.extensions) {
                    if (!endings.empty()) endings += ';';
                    endings += e.starts_with('.') ? e.substr(1) : e;
                }
            }
        }
        if (!endings.empty()) kinds.push_back({"Models, pictures, sounds and data", endings});
        kinds.push_back({"Every file", "*"});
    }
    platform::choose_file(m_state.window, std::move(kinds), [chosen = m_chosen, what](std::optional<std::filesystem::path> file) {
        if (!file) return;
        const std::lock_guard lock(chosen->mutex);
        chosen->files.emplace_back(what, std::move(*file));
    });
}

void FileMenu::open(const std::string& folder) {
    m_world = folder;
    m_then = Then::open;
    if (m_work.unsaved()) {
        m_failed = false;
        m_ask_now = true;
        return;
    }
    go_on();
}

void FileMenu::fresh() {
    m_then = Then::fresh;
    // (A scene that is no world comes back with Undo; what a world had not saved could no longer be saved.)
    if (m_work.in_world() && m_work.unsaved()) {
        m_failed = false;
        m_ask_now = true;
        return;
    }
    go_on();
}

bool FileMenu::ask_to_close() {
    if (!m_work.unsaved()) return false;
    m_then = Then::close;
    m_failed = false;
    m_ask_now = true; // (again while it is up: the same question)
    return true;
}

void FileMenu::saved_as(bool saved) {
    m_saving_as = false;
    if (saved) {
        go_on();
    } else {
        m_then = Then::nothing;
    }
}

void FileMenu::go_on() {
    const Then then = std::exchange(m_then, Then::nothing);
    if (then == Then::close) run("quit_editor");
    if (then == Then::fresh) run("new_scene");
    // (What was not saved is saved by now, or its loss was agreed to.)
    if (then == Then::open) run("open_world", {{"folder", m_world}, {"discard_unsaved", true}});
}

void FileMenu::draw_entries() {
    if (ImGui::MenuItem("New scene")) fresh();
    item_help("An empty scene. Undo brings this one back.");
    const bool worlds = ImGui::BeginMenu("Open world");
    if (worlds) {
        if (!m_worlds_open) {
            m_worlds = m_state.assets != nullptr ? worlds_of(m_state.assets->index()) : std::vector<std::string>();
        }
        if (m_worlds.empty()) ImGui::TextDisabled("No worlds in the working folder yet");
        std::string chosen;
        // (Many worlds: a list that scrolls, so that "Another folder..." stays in reach.)
        const float line = ImGui::GetTextLineHeightWithSpacing();
        const bool scrolls = m_worlds.size() > 16;
        if (!scrolls || ImGui::BeginChild("##worlds", ImVec2(ImGui::GetFontSize() * 20.0f, line * 16.0f))) {
            for (const std::string& w : m_worlds) {
                if (scrolls ? ImGui::Selectable(w.c_str()) : ImGui::MenuItem(w.c_str())) chosen = w;
            }
        }
        if (scrolls) ImGui::EndChild();
        ImGui::Separator();
        if (ImGui::MenuItem("Another folder...")) choose(For::world);
        item_help("Pick the world.json in the world's folder.");
        ImGui::EndMenu();
        if (!chosen.empty()) {
            open(chosen);
            ImGui::CloseCurrentPopup();
        }
    } else {
        item_help("Opens a saved world. Its places load as you come near them.");
    }
    m_worlds_open = worlds;
    const bool world = m_work.in_world();
    if (ImGui::MenuItem("Save", "Ctrl+S")) {
        if (world) {
            (void)m_work.save();
        } else {
            m_work.save_as();
        }
    }
    item_help("Keeps the world. A scene that is no world yet asks for a folder to become one in.");
    if (ImGui::MenuItem("Save as...", nullptr, false, !world)) m_work.save_as();
    item_help(world ? "This world has its folder already. For a second one, copy that folder in Explorer." : "Makes the scene a world, in a folder you name.");
    ImGui::Separator();
    if (ImGui::MenuItem("Import files...")) choose(For::import);
    item_help("Copies a model, picture or sound into the folder the Assets panel shows. Dropping files on the window does the same.");
    for (const Entry& e : m_entries) {
        if (!e.inside) {
            if (ImGui::MenuItem(e.title.c_str())) e.chosen();
            item_help(e.about);
        } else if (ImGui::BeginMenu(e.title.c_str())) {
            e.inside();
            ImGui::EndMenu();
        } else {
            item_help(e.about);
        }
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Quit") && !ask_to_close()) run("quit_editor");
    item_help("Closes the editor. It asks first when something is not saved.");
}

void FileMenu::draw() {
    std::vector<std::pair<For, std::filesystem::path>> files;
    {
        const std::lock_guard lock(m_chosen->mutex);
        files.swap(m_chosen->files);
    }
    for (const auto& [what, file] : files) {
        if (what == For::import) {
            run("import_assets", {{"files", ai::Json::array({path_to_utf8(file)})}});
        } else {
            open(path_to_utf8(file.parent_path()));
        }
    }
    if (m_ask_now) {
        m_ask_now = false;
        ImGui::OpenPopup(k_question);
    }
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(view->WorkPos.x + view->WorkSize.x * 0.5f, view->WorkPos.y + view->WorkSize.y * 0.4f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(k_question, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        // (Closed by something else: nothing waits any more, or a save much later would close the editor.)
        if (!m_saving_as) m_then = Then::nothing;
        return;
    }
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
    const bool leaving = m_then == Then::close, fresh = m_then == Then::fresh;
    if (fresh) {
        ImGui::TextWrapped("There are changes that are not saved. Save them before starting a new scene?");
    } else if (leaving) {
        ImGui::TextWrapped("There are changes that are not saved. Save them before closing the editor?");
    } else {
        ImGui::TextWrapped("There are changes that are not saved. Save them before opening %s?", m_world.c_str());
    }
    if (m_failed) ImGui::TextWrapped("Saving did not work: the Log panel says why. Nothing is lost yet.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    const bool world = m_work.in_world();
    if (ImGui::Button(!world ? "Save as a world..." : leaving ? "Save and close" : fresh ? "Save, then new scene" : "Save and open")) {
        if (!world) {
            m_saving_as = true;
            m_work.save_as(); // (saved_as goes on after it)
            ImGui::CloseCurrentPopup();
        } else if (m_work.save()) {
            go_on();
            ImGui::CloseCurrentPopup();
        } else {
            m_failed = true;
        }
    }
    item_help(!world ? "Asks for a folder to keep it in, then goes on." : leaving ? "Keeps the changes, then closes." : fresh ? "Keeps the changes, then starts an empty scene." : "Keeps the changes, then opens the other world.");
    ImGui::SameLine();
    if (ImGui::Button(leaving ? "Close without saving" : fresh ? "New scene without saving" : "Open without saving")) {
        go_on();
        ImGui::CloseCurrentPopup();
    }
    item_help(fresh ? "Undo still brings the world back, until another is saved or opened." : "The changes since the last save are lost.");
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        m_then = Then::nothing;
        ImGui::CloseCurrentPopup();
    }
    item_help("Goes on with this one.");
    ImGui::EndPopup();
}

} // namespace giant::editor
