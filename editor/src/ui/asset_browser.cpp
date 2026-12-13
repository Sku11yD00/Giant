#include "asset_browser.h"

#include "../viewport_pick.h"

#include "giant/core/log.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>

namespace giant::editor {

namespace {

constexpr double k_look_again_seconds = 15.0; // while the panel is open: files added in Explorer show up

std::string size_text(u64 bytes) {
    char out[32];
    if (bytes >= 1024ull * 1024ull) {
        std::snprintf(out, sizeof out, "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        std::snprintf(out, sizeof out, "%.0f KB", static_cast<double>(bytes) / 1024.0);
    }
    return out;
}

ImU32 dimmed(u32 abgr, float by) {
    const auto c = [&](int shift) { return static_cast<u32>(static_cast<float>((abgr >> shift) & 0xffu) * by) << shift; };
    return c(0) | c(8) | c(16) | (abgr & 0xff000000u);
}

} // namespace

void AssetBrowser::run(const char* command, const ai::Json& args) {
    const ai::CommandResult result = m_commands.execute(command, args, {});
    if (!result.ok) log_warning("editor", std::string(command) + ": " + result.error);
}

void AssetBrowser::use(const AssetEntry& entry, const AssetType& type) {
    switch (type.action) {
    case AssetAction::place: {
        const ai::CommandResult made = m_commands.execute(
            "create_entity", {{"shape", "mesh"}, {"mesh", entry.path}, {"position", [&] {
                                  const DVec3 at = ahead_of_camera(m_state.camera, 5.0);
                                  return ai::Json::array({at.x, at.y, at.z});
                              }()}},
            {});
        if (made.ok) {
            run("select_entity", {{"id", made.value["id"]}});
        } else {
            log_warning("editor", "create_entity: " + made.error);
        }
        break;
    }
    case AssetAction::open: run("open_world", {{"folder", entry.path}}); break;
    case AssetAction::none: break;
    }
}

void AssetBrowser::refresh(const AssetIndex& index) {
    const std::string search = m_search.data();
    if (m_shown_version == m_state.assets->version() && m_shown_folder == m_folder && m_shown_search == search &&
        m_shown_type == m_type && m_shown_below == m_below) {
        return;
    }
    if (!index.find_folder(m_folder)) m_folder.clear(); // gone since: back to the top
    AssetQuery q;
    q.folder = m_folder;
    q.below = m_below;
    q.search = search;
    q.type = m_type;
    m_shown = index.query(q);
    m_shown_version = m_state.assets->version();
    m_shown_folder = m_folder;
    m_shown_search = search;
    m_shown_type = m_type;
    m_shown_below = m_below;
}

void AssetBrowser::draw() {
    if (m_state.assets == nullptr) {
        ImGui::TextDisabled("No asset browser in this run.");
        return;
    }
    const double now = ImGui::GetTime();
    if (!m_scanned || now >= m_next_look) {
        m_scanned = true;
        m_next_look = now + k_look_again_seconds;
        if (!m_state.assets->scanning()) run("rescan_assets");
    }
    const AssetIndex& index = m_state.assets->index();
    refresh(index);
    draw_bar(index);

    if (ImGui::BeginTable("##assets_split", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("folders", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 12.0f);
        ImGui::TableSetupColumn("assets", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        if (ImGui::BeginChild("##asset_folders", ImVec2(0.0f, 0.0f))) {
            if (!index.folders.empty()) draw_folders(index, 0);
        }
        ImGui::EndChild();
        ImGui::TableSetColumnIndex(1);
        if (ImGui::BeginChild("##asset_tiles", ImVec2(0.0f, 0.0f))) {
            if (index.entries.empty()) {
                ImGui::TextDisabled(m_state.assets->scanning() ? "Looking at the files..." : "No assets under the working folder yet.");
            } else if (m_shown.empty()) {
                ImGui::TextDisabled("Nothing here matches.");
            } else if (m_tiles) {
                draw_tiles(index);
            } else {
                draw_list(index);
            }
        }
        ImGui::EndChild();
        ImGui::EndTable();
    }
}

void AssetBrowser::draw_bar(const AssetIndex& index) {
    // Where: each folder up the path is a button back to it.
    if (ImGui::SmallButton("All")) m_folder.clear();
    usize at = 0;
    while (at < m_folder.size()) {
        const usize end = std::min(m_folder.find('/', at), m_folder.size());
        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 0.5f);
        ImGui::TextDisabled(">");
        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 0.5f);
        const std::string part = m_folder.substr(at, end - at);
        ImGui::PushID(static_cast<int>(at));
        if (ImGui::SmallButton(part.c_str())) {
            m_folder.resize(end);
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
        at = end + 1;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
    ImGui::InputTextWithHint("##asset_search", "Search assets", m_search.data(), m_search.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    const AssetType* chosen = m_type.empty() ? nullptr : m_state.assets->types().find(m_type);
    if (ImGui::BeginCombo("##asset_type", chosen != nullptr ? chosen->label.c_str() : "All kinds")) {
        if (ImGui::Selectable("All kinds", m_type.empty())) m_type.clear();
        for (const AssetType& t : m_state.assets->types().all()) {
            if (ImGui::Selectable(t.label.c_str(), m_type == t.name)) m_type = t.name;
            ImGui::SetItemTooltip("%s", t.about.c_str());
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Sub-folders", &m_below);
    ImGui::SetItemTooltip("Show the assets in folders below this one too");
    ImGui::SameLine();
    if (ImGui::SmallButton(m_tiles ? "List" : "Tiles")) m_tiles = !m_tiles;
    if (m_tiles) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
        ImGui::SliderFloat("##tile_size", &m_tile_size, 3.5f, 12.0f, "Size");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m_state.assets->scanning());
    if (ImGui::SmallButton("Look again")) run("rescan_assets");
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Look at the files again (it also does by itself every few seconds)");
    ImGui::SameLine();
    if (m_state.assets->scanning()) {
        ImGui::TextDisabled("Looking...");
    } else {
        ImGui::TextDisabled("%zu of %zu%s", m_shown.size(), index.entries.size(), index.truncated ? " (too many: the first only)" : "");
    }
}

void AssetBrowser::draw_folders(const AssetIndex& index, u32 folder) {
    const AssetFolder& f = index.folders[folder];
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (std::none_of(f.folders.begin(), f.folders.end(), [&index](u32 c) { return index.folders[c].assets > 0; })) {
        flags |= ImGuiTreeNodeFlags_Leaf;
    }
    if (folder == 0) flags |= ImGuiTreeNodeFlags_DefaultOpen;
    if (f.path == m_folder) flags |= ImGuiTreeNodeFlags_Selected;
    ImGui::PushID(static_cast<int>(folder));
    const bool open = ImGui::TreeNodeEx("##folder", flags, "%s (%u)", folder == 0 ? "All" : f.name.c_str(), f.assets);
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) m_folder = f.path;
    if (open) {
        for (const u32 child : f.folders) {
            if (index.folders[child].assets > 0) draw_folders(index, child); // (folders of no assets: not shown)
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void AssetBrowser::context_menu(const AssetEntry& entry, const AssetType& type) {
    if (ImGui::BeginPopupContextItem("##asset_menu")) {
        m_selected = entry.path;
        if (type.action == AssetAction::place && ImGui::MenuItem("Place ahead of the camera")) use(entry, type);
        if (type.action == AssetAction::open && ImGui::MenuItem("Open this world")) use(entry, type);
        if (ImGui::MenuItem("Copy its path")) ImGui::SetClipboardText(entry.path.c_str());
        ImGui::EndPopup();
    }
}

void AssetBrowser::draw_tiles(const AssetIndex& index) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float side = ImGui::GetFontSize() * m_tile_size;
    const float label = ImGui::GetTextLineHeightWithSpacing();
    const float cell_w = side + style.ItemSpacing.x;
    const float width = ImGui::GetContentRegionAvail().x;
    const int columns = std::max(1, static_cast<int>((width + style.ItemSpacing.x) / cell_w));
    const int rows = static_cast<int>((m_shown.size() + static_cast<usize>(columns) - 1) / static_cast<usize>(columns));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImGuiListClipper clipper; // only the rows in sight are drawn: 200,000 assets cost what 30 do
    clipper.Begin(rows, side + label + style.ItemSpacing.y);
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            for (int col = 0; col < columns; ++col) {
                const usize i = static_cast<usize>(row) * static_cast<usize>(columns) + static_cast<usize>(col);
                if (i >= m_shown.size()) break;
                const AssetEntry& e = index.entries[m_shown[i]];
                const AssetType& type = index.types[e.type];
                if (col > 0) ImGui::SameLine();
                ImGui::PushID(static_cast<int>(m_shown[i]));
                const ImVec2 at = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##tile", ImVec2(side, side + label));
                const bool hovered = ImGui::IsItemHovered();
                if (ImGui::IsItemClicked()) m_selected = e.path;
                if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) use(e, type);
                context_menu(e, type);
                if (hovered) {
                    ImGui::SetTooltip("%s\n%s%s\n%s", e.path.c_str(), type.label.c_str(),
                                      e.bytes > 0 ? (", " + size_text(e.bytes)).c_str() : "", type.about.c_str());
                }
                const bool selected = m_selected == e.path;
                const float round = style.FrameRounding + 2.0f;
                draw->AddRectFilled(at, ImVec2(at.x + side, at.y + side), dimmed(type.color, hovered ? 0.8f : 0.55f), round);
                if (selected) draw->AddRect(at, ImVec2(at.x + side, at.y + side), ImGui::GetColorU32(ImGuiCol_NavCursor), round, 0, 2.0f);
                // The kind's badge, big, in the middle (thumbnails replace it: piece 4).
                const float big = ImGui::GetFontSize() * std::clamp(m_tile_size * 0.35f, 1.2f, 3.0f);
                const ImVec2 badge = ImGui::GetFont()->CalcTextSizeA(big, FLT_MAX, 0.0f, type.badge.c_str());
                draw->AddText(ImGui::GetFont(), big, ImVec2(at.x + (side - badge.x) * 0.5f, at.y + (side - badge.y) * 0.5f),
                              0xe0ffffffu, type.badge.c_str());
                // The name under it, cut to the tile.
                const ImVec4 clip(at.x, at.y + side, at.x + side, at.y + side + label);
                draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(at.x + 2.0f, at.y + side + style.ItemSpacing.y * 0.5f),
                              ImGui::GetColorU32(ImGuiCol_Text), e.name.c_str(), nullptr, 0.0f, &clip);
                ImGui::PopID();
            }
        }
    }
    clipper.End();
}

void AssetBrowser::draw_list(const AssetIndex& index) {
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV;
    if (!ImGui::BeginTable("##asset_list", 3, flags)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 6.0f);
    ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 6.0f);
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(m_shown.size()));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const AssetEntry& e = index.entries[m_shown[static_cast<usize>(row)]];
            const AssetType& type = index.types[e.type];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(static_cast<int>(m_shown[static_cast<usize>(row)]));
            if (ImGui::Selectable(e.name.c_str(), m_selected == e.path, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                m_selected = e.path;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) use(e, type);
            }
            ImGui::SetItemTooltip("%s", e.path.c_str());
            context_menu(e, type);
            ImGui::PopID();
            ImGui::TableSetColumnIndex(1);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(type.color), "%s", type.label.c_str());
            ImGui::TableSetColumnIndex(2);
            if (e.bytes > 0) ImGui::TextUnformatted(size_text(e.bytes).c_str());
        }
    }
    ImGui::EndTable();
}

} // namespace giant::editor
