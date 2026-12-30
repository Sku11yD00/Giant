#include "unreal_popup.h"

#include "../unreal_import.h"
#include "look.h"

#include "giant/core/text.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <string_view>

namespace giant::editor {
namespace {

constexpr const char* k_title = "Import from Unreal project";

std::string small(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return out;
}

// Whether a folder above this one is ticked (it comes with it).
bool above_picked(const std::set<std::string>& picked, const std::string& path) {
    for (usize at = path.find('/', 1); at != std::string::npos && at + 1 < path.size(); at = path.find('/', at + 1)) {
        if (picked.contains(path.substr(0, at + 1))) return true;
    }
    return false;
}

} // namespace

bool UnrealPopup::run(const char* command, ai::Json args) {
    const ai::CommandResult r = m_commands.execute(command, args);
    m_error = r.ok ? std::string() : r.error;
    return r.ok;
}

void UnrealPopup::pick(const std::string& project) {
    std::snprintf(m_project.data(), m_project.size(), "%s", project.c_str());
    m_picked.clear();
    m_error.clear();
    m_state.unreal->look_at(project);
}

void UnrealPopup::draw() {
    if (m_state.unreal == nullptr) return;
    if (m_open) {
        m_open = false;
        m_error.clear();
        m_state.unreal->look_for_projects();
        if (const auto known = m_state.unreal->content()) m_state.unreal->look_at(known->project); // (assets added since)
        ImGui::OpenPopup(k_title);
    }
    const float em = ImGui::GetFontSize();
    const ImVec2 screen = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 34.0f, screen.x * 0.95f), 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetWorkCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(k_title, nullptr, ImGuiWindowFlags_NoResize)) return;
    if (m_state.unreal->running()) {
        draw_progress();
    } else {
        draw_result();
        draw_project();
    }
    if (!m_error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_PlotLinesHovered));
        ImGui::TextWrapped("%s", m_error.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();
    if (m_state.unreal->running()) {
        ImGui::BeginDisabled(m_state.unreal->stopping());
        if (ImGui::Button("Stop")) run("stop_unreal_import", ai::Json::object());
        ImGui::EndDisabled();
        item_help("Stops Unreal too. What was written so far stays, without its materials.");
    } else {
        const std::shared_ptr<const UnrealContent> content = m_state.unreal->content();
        ImGui::BeginDisabled(m_picked.empty() || content == nullptr);
        if (ImGui::Button("Import")) {
            ai::Json paths = ai::Json::array();
            for (const std::string& p : m_picked) {
                if (!above_picked(m_picked, p)) paths.push_back(p);
            }
            run("import_unreal", {{"project", content->project}, {"paths", std::move(paths)}});
        }
        ImGui::EndDisabled();
        item_help("Runs the project's own Unreal without a window. The project is only read; the files go into assets/unreal.");
    }
    ImGui::SameLine();
    if (ImGui::Button("Close") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !m_escape_taken)) ImGui::CloseCurrentPopup();
    if (m_state.unreal->running()) item_help("The import goes on; the Assets panel shows the files when it is done.");
    // (Escape ends typing or closes the list of projects first: by the time it reads as pressed that is done.)
    m_escape_taken = ImGui::IsAnyItemActive() || m_list_open;
    ImGui::EndPopup();
}

void UnrealPopup::draw_project() {
    const std::vector<std::string> recent = m_state.unreal->projects().value_or(std::vector<std::string>{});
    m_list_open = false;
    // The project opened last in Unreal is most likely the one meant: it is picked once, so the folders show without
    // a click. (Once: a box emptied by hand stays empty.)
    if (!m_first_picked && !recent.empty() && m_project[0] == '\0') {
        m_first_picked = true;
        pick(recent.front());
    }
    ImGui::TextUnformatted("Project");
    const float arrow = recent.empty() ? 0.0f : ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - arrow);
    ImGui::InputTextWithHint("##project", "D:/UnrealProjects/MyGame/MyGame.uproject", m_project.data(), m_project.size());
    if (ImGui::IsItemDeactivatedAfterEdit() && m_project[0] != '\0') {
        // (As Explorer's "Copy as path" gives it: in quotes, with backslashes.)
        std::string path(m_project.data());
        std::erase(path, '"');
        std::replace(path.begin(), path.end(), '\\', '/');
        pick(path);
    }
    item_help("The project's .uproject file. The arrow lists the ones opened lately in Unreal.");
    if (!recent.empty()) {
        ImGui::SameLine();
        if (ImGui::BeginCombo("##recent", "", ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft)) {
            m_list_open = true;
            for (const std::string& p : recent) {
                if (ImGui::Selectable(p.c_str(), p == m_project.data())) pick(p);
            }
            ImGui::EndCombo();
        }
        item_help("Projects opened lately in Unreal");
    }
    const std::shared_ptr<const UnrealContent> content = m_state.unreal->content();
    if (content == nullptr) {
        hint("%s", m_project[0] == '\0' ? "Pick a project to see its folders." : "Looking through its folders...");
        return;
    }
    if (!content->error.empty()) ImGui::TextWrapped("%s", content->error.c_str());
    if (!content->folders.empty()) {
        draw_folders(content);
    } else if (content->error.empty()) {
        hint("No assets in its Content folder.");
    }
}

void UnrealPopup::draw_folders(const std::shared_ptr<const UnrealContent>& shown) {
    const UnrealContent& content = *shown;
    ImGui::TextUnformatted("Folders to bring");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##filter", "Find a folder", m_filter.data(), m_filter.size());
    if (m_rows_of != shown || m_rows_filter != m_filter.data()) {
        m_rows_of = shown;
        m_rows_filter = m_filter.data();
        m_rows.clear();
        const std::string wanted = small(m_rows_filter);
        for (usize i = 0; i < content.folders.size(); ++i) {
            if (wanted.empty() || small(content.folders[i].path).find(wanted) != std::string::npos) m_rows.push_back(i);
        }
    }
    const float em = ImGui::GetFontSize();
    if (ImGui::BeginChild("##folders", ImVec2(0.0f, std::min(em * 18.0f, ImGui::GetMainViewport()->WorkSize.y * 0.45f)), ImGuiChildFlags_Borders)) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(m_rows.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const UnrealFolder& f = content.folders[m_rows[static_cast<usize>(row)]];
                ImGui::PushID(f.path.c_str());
                const bool with_above = above_picked(m_picked, f.path);
                bool on = with_above || m_picked.contains(f.path);
                // By its name under the folder above it; the whole path when only some are listed.
                const bool whole = f.depth == 0;
                std::string name = whole ? std::string("Everything in the project") : f.path.substr(6, f.path.size() - 7);
                const float indent = m_rows_filter.empty() ? static_cast<float>(f.depth) * em * 1.2f : 0.0f;
                if (m_rows_filter.empty() && !whole) name = name.substr(name.rfind('/') + 1); // (npos + 1 is 0)
                if (indent > 0.0f) ImGui::Indent(indent);
                ImGui::BeginDisabled(with_above);
                if (ImGui::Checkbox(name.c_str(), &on)) {
                    if (on) {
                        m_picked.insert(f.path);
                    } else {
                        m_picked.erase(f.path);
                    }
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                hint("%u", f.assets);
                item_help("Assets of every kind in it and in the folders under it. Meshes that do not move, materials and textures are brought.");
                if (indent > 0.0f) ImGui::Unindent(indent);
                ImGui::PopID();
            }
        }
        if (m_rows.empty()) hint("No folder has that in its name.");
    }
    ImGui::EndChild();
    if (content.cut_short) hint("(A very large project: only the first folders are listed.)");
}

void UnrealPopup::draw_progress() {
    if (m_state.unreal->stopping()) {
        ImGui::TextUnformatted("Stopping Unreal...");
        return;
    }
    const int seconds = static_cast<int>(m_state.unreal->seconds());
    const u32 files = m_state.unreal->files_written();
    ImGui::Text("Bringing the assets over: %d:%02d, %u file%s so far", seconds / 60, seconds % 60, files, files == 1 ? "" : "s");
    ImGui::TextWrapped("%s", files == 0 ? "Unreal is starting. The first time it opens a project this can take several minutes. "
                                          "You can close this and go on working."
                                        : "You can close this and go on working.");
}

void UnrealPopup::draw_result() {
    const std::shared_ptr<const UnrealReport> r = m_state.unreal_report;
    if (r == nullptr) return;
    if (!r->error.empty()) {
        ImGui::TextWrapped("The last import failed: %s", r->error.c_str());
    } else if (r->stopped) {
        ImGui::TextWrapped("The last import was stopped.");
    } else if (r->files.empty() && r->textures == 0) {
        ImGui::TextWrapped("Nothing came: those folders hold no static meshes, materials or textures (the kinds that are brought).");
    } else {
        ImGui::TextWrapped("Done: %zu to place and %u texture%s, in %s.", r->files.size(), r->textures, r->textures == 1 ? "" : "s", r->folder.c_str());
    }
    if (!r->problems.empty()) {
        ImGui::TextWrapped("%zu thing%s could not be brought (the Log panel lists them): %s", r->problems.size(), r->problems.size() == 1 ? "" : "s",
                           r->problems.front().c_str());
    }
    ImGui::Separator();
}

} // namespace giant::editor
