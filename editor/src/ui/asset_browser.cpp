#include "asset_browser.h"

#include "../asset_thumbnails.h"
#include "../viewport_pick.h"

#include "giant/core/log.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace giant::editor {

namespace {

constexpr double k_look_again_seconds = 30.0; // while the panel is open: files added in Explorer show up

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

void AssetBrowser::show(const ai::Json& args) { run("show_assets", args); }

void AssetBrowser::use(const AssetEntry& entry, const AssetType& type) {
    const std::optional<AssetUse> u = asset_use(type, entry.path, ahead_of_camera(m_state.camera, 5.0));
    if (!u) return;
    const ai::CommandResult result = m_commands.execute(u->command, u->args, {});
    if (!result.ok) {
        log_warning("editor", u->command + ": " + result.error);
    } else if (result.value.is_object() && result.value.contains("id")) {
        run("select_entity", {{"id", result.value["id"]}});
    }
}

void AssetBrowser::draw() {
    AssetScanner* scanner = m_state.assets;
    if (scanner == nullptr) {
        ImGui::TextDisabled("No asset browser in this run.");
        return;
    }
    const double now = ImGui::GetTime();
    if (!m_scanned || now >= m_next_look) {
        m_scanned = true;
        m_next_look = now + k_look_again_seconds;
        if (!scanner->scanning()) run("rescan_assets");
    }
    const AssetIndex& index = scanner->index();
    // A folder gone since: back to the top.
    if (scanner->version() > 0 && !index.find_folder(m_state.asset_view.query.folder)) show({{"folder", ""}});
    // show_assets' words in the box.
    if (m_state.asset_view.query.search != m_search.data()) {
        const std::string& s = m_state.asset_view.query.search;
        const usize n = std::min(s.size(), m_search.size() - 1);
        std::memcpy(m_search.data(), s.data(), n);
        m_search[n] = '\0';
    }
    // A new search when the view or the list changed (on the worker; the last answer shows meanwhile).
    if (m_asked_version != scanner->version() || !(m_asked == m_state.asset_view.query)) {
        m_asked = m_state.asset_view.query;
        m_asked_version = scanner->version();
        scanner->ask(m_asked);
    }
    draw_bar(index);

    if (ImGui::BeginTable("##assets_split", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("folders", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 12.0f);
        ImGui::TableSetupColumn("assets", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        if (ImGui::BeginChild("##asset_folders", ImVec2(0.0f, 0.0f))) {
            if (!index.folders.empty()) draw_folders(index);
        }
        ImGui::EndChild();
        ImGui::TableSetColumnIndex(1);
        if (ImGui::BeginChild("##asset_tiles", ImVec2(0.0f, 0.0f))) {
            const AssetAnswer* answer = scanner->answer();
            if (index.entries.empty()) {
                ImGui::TextDisabled(scanner->scanning() || !scanner->asked() ? "Looking at the files..."
                                                                             : "No assets under the working folder yet.");
            } else if (answer == nullptr) {
                ImGui::TextDisabled("Searching...");
            } else if (answer->found.empty()) {
                ImGui::TextDisabled(scanner->searching() ? "Searching..." : "Nothing here matches.");
            } else if (m_tiles) {
                draw_tiles(*answer);
            } else {
                draw_list(*answer);
            }
        }
        ImGui::EndChild();
        ImGui::EndTable();
    }
}

void AssetBrowser::draw_bar(const AssetIndex& index) {
    const AssetQuery& view = m_state.asset_view.query;
    // Where: each folder up the path is a button back to it.
    if (ImGui::SmallButton("All")) show({{"folder", ""}});
    const std::string folder = view.folder;
    usize at = 0;
    while (at < folder.size()) {
        const usize end = std::min(folder.find('/', at), folder.size());
        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 0.5f);
        ImGui::TextDisabled(">");
        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 0.5f);
        ImGui::PushID(static_cast<int>(at));
        const bool clicked = ImGui::SmallButton(folder.substr(at, end - at).c_str());
        ImGui::PopID();
        if (clicked) {
            show({{"folder", folder.substr(0, end)}});
            break;
        }
        at = end + 1;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
    if (ImGui::InputTextWithHint("##asset_search", "Search assets", m_search.data(), m_search.size())) {
        show({{"search", std::string(m_search.data())}});
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    const AssetType* chosen = view.type.empty() ? nullptr : m_state.assets->types().find(view.type);
    if (ImGui::BeginCombo("##asset_type", chosen != nullptr ? chosen->label.c_str() : "All kinds")) {
        if (ImGui::Selectable("All kinds", view.type.empty())) show({{"type", ""}});
        for (const AssetType& t : m_state.assets->types().all()) {
            if (ImGui::Selectable(t.label.c_str(), view.type == t.name)) show({{"type", t.name}});
            ImGui::SetItemTooltip("%s", t.about.c_str());
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    bool below = view.below;
    if (ImGui::Checkbox("Sub-folders", &below)) show({{"below", below}});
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
    ImGui::SetItemTooltip("Look at the files again (it also does by itself every half minute)");
    ImGui::SameLine();
    const AssetAnswer* answer = m_state.assets->answer();
    if (m_state.assets->scanning()) {
        ImGui::TextDisabled("Looking...");
    } else {
        ImGui::TextDisabled("%zu of %zu%s", answer != nullptr ? answer->found.size() : usize{0}, index.entries.size(),
                            index.truncated ? " (too many: the first only)" : "");
    }
}

void AssetBrowser::draw_folders(const AssetIndex& index) {
    // The rows in sight: each open folder's sub-folders that hold assets, depth first.
    if (m_rows_stale || m_rows_version != m_state.assets->version()) {
        m_rows_stale = false;
        m_rows_version = m_state.assets->version();
        m_folder_rows.clear();
        std::vector<u32> stack{0};
        while (!stack.empty()) {
            const u32 f = stack.back();
            stack.pop_back();
            m_folder_rows.push_back(f);
            const AssetFolder& folder = index.folders[f];
            if (!m_open_folders.contains(folder.path)) continue;
            for (auto it = folder.folders.rbegin(); it != folder.folders.rend(); ++it) {
                if (index.folders[*it].assets > 0) stack.push_back(*it);
            }
        }
    }
    const std::string& current = m_state.asset_view.query.folder;
    const float indent = ImGui::GetFontSize();
    ImGuiListClipper clipper; // thousands of folders cost what a screenful does
    clipper.Begin(static_cast<int>(m_folder_rows.size()));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const u32 id = m_folder_rows[static_cast<usize>(row)];
            const AssetFolder& f = index.folders[id];
            ImGui::PushID(static_cast<int>(id));
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent * static_cast<float>(f.depth));
            const bool has_children =
                std::any_of(f.folders.begin(), f.folders.end(), [&index](u32 c) { return index.folders[c].assets > 0; });
            const bool open = m_open_folders.contains(f.path);
            if (has_children) {
                if (ImGui::ArrowButton("##open", open ? ImGuiDir_Down : ImGuiDir_Right)) {
                    if (open) {
                        m_open_folders.erase(f.path);
                    } else {
                        m_open_folders.insert(f.path);
                    }
                    m_rows_stale = true;
                }
            } else {
                ImGui::Dummy(ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
            }
            ImGui::SameLine();
            char label[512];
            std::snprintf(label, sizeof label, "%s (%u)", id == 0 ? "All" : f.name.c_str(), f.assets);
            if (ImGui::Selectable(label, f.path == current)) show({{"folder", f.path}});
            ImGui::PopID();
        }
    }
    clipper.End();
}

void AssetBrowser::context_menu(const AssetEntry& entry, const AssetType& type) {
    if (ImGui::BeginPopupContextItem("##asset_menu")) {
        if (!type.verb.empty() && ImGui::MenuItem(type.verb.c_str())) use(entry, type);
        if (ImGui::MenuItem("Copy its path")) ImGui::SetClipboardText(entry.path.c_str());
        ImGui::EndPopup();
    }
}

void AssetBrowser::drag_source(const AssetIndex& index, const AssetEntry& entry, const AssetType& type) {
    AssetPayload payload{};
    if (entry.path.size() >= sizeof payload.path || type.name.size() >= sizeof payload.type) return;
    if (!ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) return;
    std::memcpy(payload.path, entry.path.data(), entry.path.size());
    std::memcpy(payload.type, type.name.data(), type.name.size());
    ImGui::SetDragDropPayload(k_asset_payload, &payload, sizeof payload, ImGuiCond_Once);
    const ThumbnailRef picture = m_state.thumbnails != nullptr ? m_state.thumbnails->get(index.root, entry, type.name) : ThumbnailRef{};
    const float side = ImGui::GetFontSize() * 3.0f;
    if (picture.texture != 0) {
        ImGui::Image(ImTextureRef(static_cast<ImTextureID>(picture.texture)), ImVec2(side, side), ImVec2(0.0f, picture.v0),
                     ImVec2(1.0f, picture.v1));
        ImGui::SameLine();
    }
    ImGui::BeginGroup();
    const std::string name(entry.name());
    ImGui::TextUnformatted(name.c_str());
    if (type.drop) {
        ImGui::TextDisabled("Drop it in the viewport");
    } else {
        ImGui::TextDisabled("%s: not put in the world", type.label.c_str());
    }
    ImGui::EndGroup();
    ImGui::EndDragDropSource();
}

void AssetBrowser::draw_tiles(const AssetAnswer& answer) {
    const AssetIndex& index = *answer.index;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float side = ImGui::GetFontSize() * m_tile_size;
    const float label = ImGui::GetTextLineHeightWithSpacing();
    const float cell_w = side + style.ItemSpacing.x;
    const float width = ImGui::GetContentRegionAvail().x;
    const usize columns = static_cast<usize>(std::max(1, static_cast<int>((width + style.ItemSpacing.x) / cell_w)));
    const usize rows = (answer.found.size() + columns - 1) / columns;
    const std::string& selected = m_state.asset_view.selected;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImGuiListClipper clipper; // only the rows in sight are drawn: 200,000 assets cost what 30 do
    clipper.Begin(static_cast<int>(rows), side + label + style.ItemSpacing.y);
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            for (usize col = 0; col < columns; ++col) {
                const usize i = static_cast<usize>(row) * columns + col;
                if (i >= answer.found.size()) break;
                const AssetEntry& e = index.entries[answer.found[i]];
                const AssetType& type = index.types[e.type];
                if (col > 0) ImGui::SameLine();
                ImGui::PushID(static_cast<int>(answer.found[i]));
                const ImVec2 at = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##tile", ImVec2(side, side + label));
                const bool hovered = ImGui::IsItemHovered();
                if (ImGui::IsItemClicked() && selected != e.path) show({{"select", e.path}});
                if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) use(e, type);
                drag_source(index, e, type);
                context_menu(e, type);
                if (hovered && !(ImGui::GetDragDropPayload() != nullptr)) {
                    ImGui::SetTooltip("%s\n%s%s\n%s", e.path.c_str(), type.label.c_str(),
                                      e.bytes > 0 ? (", " + size_text(e.bytes)).c_str() : "", type.about.c_str());
                }
                const float round = style.FrameRounding + 2.0f;
                draw->AddRectFilled(at, ImVec2(at.x + side, at.y + side), dimmed(type.color, hovered ? 0.8f : 0.55f), round);
                if (selected == e.path) {
                    draw->AddRect(at, ImVec2(at.x + side, at.y + side), ImGui::GetColorU32(ImGuiCol_NavCursor), round, 0, 2.0f);
                }
                // Its picture (made on a worker, the first time it is in sight), else the kind's badge, big, in the middle.
                const ThumbnailRef picture =
                    m_state.thumbnails != nullptr ? m_state.thumbnails->get(index.root, e, type.name) : ThumbnailRef{};
                if (picture.texture != 0) {
                    const float pad = side * 0.04f;
                    draw->AddImage(ImTextureRef(static_cast<ImTextureID>(picture.texture)), ImVec2(at.x + pad, at.y + pad),
                                   ImVec2(at.x + side - pad, at.y + side - pad), ImVec2(0.0f, picture.v0), ImVec2(1.0f, picture.v1));
                } else {
                    const float big = ImGui::GetFontSize() * std::clamp(m_tile_size * 0.35f, 1.2f, 3.0f);
                    const ImVec2 badge = ImGui::GetFont()->CalcTextSizeA(big, FLT_MAX, 0.0f, type.badge.c_str());
                    draw->AddText(ImGui::GetFont(), big, ImVec2(at.x + (side - badge.x) * 0.5f, at.y + (side - badge.y) * 0.5f),
                                  0xe0ffffffu, type.badge.c_str());
                }
                // The name under it, cut to the tile.
                const std::string_view name = e.name();
                const ImVec4 clip(at.x, at.y + side, at.x + side, at.y + side + label);
                draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(at.x + 2.0f, at.y + side + style.ItemSpacing.y * 0.5f),
                              ImGui::GetColorU32(ImGuiCol_Text), name.data(), name.data() + name.size(), 0.0f, &clip);
                ImGui::PopID();
            }
        }
    }
    clipper.End();
}

void AssetBrowser::draw_list(const AssetAnswer& answer) {
    const AssetIndex& index = *answer.index;
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV;
    if (!ImGui::BeginTable("##asset_list", 3, flags)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 6.0f);
    ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 6.0f);
    ImGui::TableHeadersRow();
    const std::string& selected = m_state.asset_view.selected;
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(answer.found.size()));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const u32 at = answer.found[static_cast<usize>(row)];
            const AssetEntry& e = index.entries[at];
            const AssetType& type = index.types[e.type];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(static_cast<int>(at));
            const std::string name(e.name());
            if (ImGui::Selectable(name.c_str(), selected == e.path, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                if (selected != e.path) show({{"select", e.path}});
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) use(e, type);
            }
            drag_source(index, e, type);
            if (!(ImGui::GetDragDropPayload() != nullptr)) ImGui::SetItemTooltip("%s", e.path.c_str());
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
