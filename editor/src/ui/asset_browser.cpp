#include "asset_browser.h"

#include "../asset_files.h"
#include "../asset_thumbnails.h"
#include "../building_commands.h"
#include "../mesh_library.h"
#include "../unreal_import.h"
#include "../viewport_pick.h"

#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/platform/window.h"

#include "icons.h"
#include "look.h"
#include "setting_tips.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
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

// A kind's icon on its tile until its picture comes (a kind a plugin adds: its badge's letters).
const char* kind_icon(const AssetType& type) {
    static constexpr std::pair<std::string_view, const char*> k_icons[] = {
        {"model", icons::box},       {"texture", icons::image}, {"hdr", icons::sun},     {"sound", icons::audio_waveform},
        {"script", icons::file_code}, {"world", icons::globe},  {"data", icons::file_json}};
    for (const auto& [name, icon] : k_icons) {
        if (type.name == name) return icon;
    }
    return type.badge.c_str();
}

ImU32 dimmed(u32 abgr, float by) {
    const auto c = [&](int shift) { return static_cast<u32>(static_cast<float>((abgr >> shift) & 0xffu) * by) << shift; };
    return c(0) | c(8) | c(16) | (abgr & 0xff000000u);
}

} // namespace

ai::CommandResult AssetBrowser::try_run(const char* command, const ai::Json& args) {
    ai::CommandResult result = m_commands.execute(command, args, {});
    if (!result.ok) log_warning("editor", std::string(command) + ": " + result.error);
    return result;
}

void AssetBrowser::run(const char* command, const ai::Json& args) { (void)try_run(command, args); }

void AssetBrowser::show(const ai::Json& args) {
    if (!m_in_drawer) {
        run("show_assets", args);
        return;
    }
    ai::Json quiet = args;
    quiet["open_panel"] = false;
    run("show_assets", quiet);
}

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

void AssetBrowser::choose_picture(const std::string& asset) {
    platform::choose_file(m_state.window, {{"Pictures", "png;jpg;jpeg;tga;bmp;dds;hdr;exr"}},
                          [chosen = m_chosen, asset](std::optional<std::filesystem::path> file) {
                              if (!file) return;
                              const std::lock_guard lock(chosen->mutex);
                              chosen->picked = std::pair{asset, std::move(*file)};
                          });
}

void AssetBrowser::take_chosen_picture() {
    std::optional<std::pair<std::string, std::filesystem::path>> picked;
    {
        const std::lock_guard lock(m_chosen->mutex);
        picked.swap(m_chosen->picked);
    }
    if (picked) run("set_asset_picture", {{"path", picked->first}, {"from", path_to_utf8(picked->second)}});
}

void AssetBrowser::draw() {
    take_chosen_picture();
    AssetScanner* scanner = m_state.assets;
    if (scanner == nullptr) {
        ImGui::TextDisabled("No asset browser in this run.");
        return;
    }
    const double now = ImGui::GetTime();
    // (the drawer leaves looking again to the panel's timer, unless it is the only one open)
    if (!m_scanned || (now >= m_next_look && (!m_in_drawer || !m_state.layout.find("Assets") || !m_state.layout.find("Assets")->open))) {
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
    if (m_asked_version != scanner->version() || !(m_asked == m_state.asset_view.query) || m_asked_notes != m_state.asset_notes) {
        m_asked = m_state.asset_view.query;
        m_asked_version = scanner->version();
        m_asked_notes = m_state.asset_notes;
        scanner->ask(m_asked, m_asked_notes);
    }
    // The preview pane on the right: shown when asked for and there is room (a narrow panel keeps its tiles).
    const bool preview_fits = ImGui::GetContentRegionAvail().x > ImGui::GetFontSize() * 45.0f;
    draw_bar(index, preview_fits);
    const bool preview = m_preview && preview_fits;
    // (two tables: each keeps its own column widths when the preview comes and goes)
    if (ImGui::BeginTable(preview ? "##assets_split3" : "##assets_split", preview ? 3 : 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("folders", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 12.0f);
        ImGui::TableSetupColumn("assets", ImGuiTableColumnFlags_WidthStretch);
        if (preview) ImGui::TableSetupColumn("preview", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 15.0f);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        if (ImGui::BeginChild("##asset_folders", ImVec2(0.0f, 0.0f))) {
            if (!index.folders.empty()) draw_folders(index);
        }
        ImGui::EndChild();
        ImGui::TableSetColumnIndex(1);
        // Ctrl and the mouse wheel over the tiles: their size, not a scroll.
        const ImGuiIO& io = ImGui::GetIO();
        const AssetView& view_now = m_state.asset_view;
        const bool sizing = view_now.tiles && io.KeyCtrl;
        if (ImGui::BeginChild("##asset_tiles", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, sizing ? ImGuiWindowFlags_NoScrollWithMouse : 0)) {
            if (sizing && io.MouseWheel != 0.0f && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
                show({{"tile_size", std::clamp(view_now.tile_size + io.MouseWheel * 0.5f, AssetView::k_tile_smallest, AssetView::k_tile_largest)}});
            }
            const AssetAnswer* answer = scanner->answer();
            if (index.entries.empty()) {
                ImGui::TextDisabled(scanner->scanning() || !scanner->asked() ? "Looking at the files..."
                                                                             : "No assets yet: drop files or folders here from Explorer.");
            } else if (answer == nullptr) {
                ImGui::TextDisabled("Searching...");
            } else if (answer->found.empty()) {
                const AssetQuery& q = m_state.asset_view.query;
                ImGui::TextDisabled("%s", scanner->searching()                            ? "Searching..."
                                          : q.favorites                                   ? "No favourites yet: click a tile's star to add one."
                                          : q.search.empty() && q.tag.empty() && q.type.empty() ? "Empty: drop files here from Explorer to bring them in."
                                                                                          : "Nothing here matches.");
            } else if (m_state.asset_view.tiles) {
                draw_tiles(*answer);
            } else {
                draw_list(*answer);
            }
            // Right-click on empty space: what can be done in this folder.
            if (ImGui::BeginPopupContextWindow("##here_menu", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
                here_menu_items(m_state.asset_view.query.folder);
                ImGui::EndPopup();
            }
        }
        ImGui::EndChild();
        if (preview) {
            ImGui::TableSetColumnIndex(2);
            if (ImGui::BeginChild("##asset_preview", ImVec2(0.0f, 0.0f))) draw_preview(index);
            ImGui::EndChild();
        }
        ImGui::EndTable();
    }
    // F2 renames the picked asset (as Explorer), while the panel has the keyboard and it is in sight (not one
    // picked earlier and hidden by a search since).
    if (!m_state.asset_view.selected.empty() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F2, false) && selection_shown()) {
        m_rename_path = m_state.asset_view.selected;
        m_open_rename = true;
    }
    draw_popups();
}

bool AssetBrowser::selection_shown() const {
    const AssetAnswer* answer = m_state.assets->answer();
    if (answer == nullptr) return false;
    const std::string& selected = m_state.asset_view.selected;
    for (const u32 i : answer->found) {
        if (answer->index->entries[i].path == selected) return true;
    }
    return false;
}

void AssetBrowser::draw_bar(const AssetIndex& index, bool preview_fits) {
    const AssetQuery& view = m_state.asset_view.query;
    // Where: each folder up the path is a button back to it.
    if (ImGui::SmallButton("All")) show({{"folder", ""}, {"favorites", false}, {"tag", ""}});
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
    // (The rest wraps in a narrow panel.)
    const float em = ImGui::GetFontSize();
    beside(em * 14.0f);
    ImGui::SetNextItemWidth(em * 14.0f);
    if (ImGui::InputTextWithHint("##asset_search", "Search assets", m_search.data(), m_search.size())) {
        show({{"search", std::string(m_search.data())}});
    }
    beside(em * 7.0f);
    ImGui::SetNextItemWidth(em * 7.0f);
    const AssetType* chosen = view.type.empty() ? nullptr : m_state.assets->types().find(view.type);
    if (ImGui::BeginCombo("##asset_type", chosen != nullptr ? chosen->label.c_str() : "All kinds")) {
        if (ImGui::Selectable("All kinds", view.type.empty())) show({{"type", ""}});
        for (const AssetType& t : m_state.assets->types().all()) {
            if (ImGui::Selectable(t.label.c_str(), view.type == t.name)) show({{"type", t.name}});
            item_note(t.about);
        }
        ImGui::EndCombo();
    }
    beside(checkbox_width("Sub-folders"));
    bool below = view.below;
    if (ImGui::Checkbox("Sub-folders", &below)) show({{"below", below}});
    item_help("Show the assets in folders below this one too");
    beside(button_width("Tiles"));
    if (ImGui::SmallButton(m_state.asset_view.tiles ? "List" : "Tiles")) show({{"tiles", !m_state.asset_view.tiles}});
    item_help(m_state.asset_view.tiles ? "Show the assets as a list, with their sizes" : "Show the assets as tiles with pictures");
    beside(checkbox_width("Preview"));
    ImGui::BeginDisabled(!preview_fits);
    ImGui::Checkbox("Preview", &m_preview);
    ImGui::EndDisabled();
    item_help(preview_fits ? "The picked asset, big, with what it is and what can be done with it"
                           : "The picked asset, big: shown once this panel is wide enough for it");
    if (m_state.asset_view.tiles) {
        beside(em * 5.0f);
        ImGui::SetNextItemWidth(em * 5.0f);
        float size = m_state.asset_view.tile_size;
        if (ImGui::SliderFloat("##tile_size", &size, AssetView::k_tile_smallest, AssetView::k_tile_largest, "Size",
                               ImGuiSliderFlags_AlwaysClamp)) show({{"tile_size", size}});
        item_help("How big the tiles are (or hold Ctrl and turn the mouse wheel over them)");
    }
    beside(button_width("Look again"));
    ImGui::BeginDisabled(m_state.assets->scanning());
    if (ImGui::SmallButton("Look again")) run("rescan_assets");
    ImGui::EndDisabled();
    item_help("Look at the files again (it also does by itself every half minute)");
    std::array<char, 96> count{};
    const AssetAnswer* answer = m_state.assets->answer();
    if (m_state.importer != nullptr && m_state.importer->busy()) {
        const usize n = m_state.importer->copied_so_far();
        std::snprintf(count.data(), count.size(), "Copying... %zu file%s", n, n == 1 ? "" : "s");
    } else if (m_state.unreal != nullptr && m_state.unreal->running()) {
        const u32 n = m_state.unreal->files_written();
        std::snprintf(count.data(), count.size(), "From Unreal... %u file%s", n, n == 1 ? "" : "s");
    } else if (m_state.assets->scanning()) {
        std::snprintf(count.data(), count.size(), "Looking...");
    } else {
        std::snprintf(count.data(), count.size(), "%zu of %zu%s", answer != nullptr ? answer->found.size() : usize{0}, index.entries.size(),
                            index.truncated ? " (too many: the first only)" : "");
    }
    beside(ImGui::CalcTextSize(count.data()).x);
    ImGui::TextDisabled("%s", count.data());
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
    const AssetQuery& view = m_state.asset_view.query;
    const std::string& current = view.folder;
    const float indent = ImGui::GetFontSize();
    // Favourites and each tag, above the folders.
    {
        char label[128];
        std::snprintf(label, sizeof label, "Favourites (%zu)", m_state.asset_notes->favorites.size());
        ImGui::Dummy(ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
        ImGui::SameLine();
        if (ImGui::Selectable(label, view.favorites)) show({{"favorites", !view.favorites}, {"tag", ""}, {"folder", ""}});
        if (m_tags_of != m_state.asset_notes) {
            m_tags_of = m_state.asset_notes;
            m_tags = m_tags_of->all_tags();
        }
        for (const auto& [tag, count] : m_tags) {
            std::snprintf(label, sizeof label, "#%s (%zu)", tag.c_str(), count);
            ImGui::Dummy(ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
            ImGui::SameLine();
            ImGui::PushID(tag.c_str());
            if (ImGui::Selectable(label, view.tag == tag)) show({{"tag", view.tag == tag ? std::string() : tag}, {"favorites", false}, {"folder", ""}});
            ImGui::PopID();
        }
        ImGui::Separator();
    }
    const bool filtered = view.favorites || !view.tag.empty();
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
            if (ImGui::Selectable(label, !filtered && f.path == current)) show({{"folder", f.path}, {"favorites", false}, {"tag", ""}});
            move_target(f.path);
            folder_menu(f.path);
            ImGui::PopID();
        }
    }
    clipper.End();
}

void AssetBrowser::toggle_favorite(const std::string& path) {
    run("set_asset_favorite", {{"paths", {path}}, {"favorite", !m_state.asset_notes->favorite(path)}});
}

void AssetBrowser::context_menu(const AssetEntry& entry, const AssetType& type) {
    if (ImGui::BeginPopupContextItem("##asset_menu")) {
        if (!type.verb.empty() && ImGui::MenuItem(type.verb.c_str())) use(entry, type);
        const bool fav = m_state.asset_notes->favorite(entry.path);
        if (ImGui::MenuItem(fav ? "Remove from favourites" : "Add to favourites")) toggle_favorite(entry.path);
        if (ImGui::MenuItem("Tags...")) {
            m_tags_path = entry.path;
            m_open_tags = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Rename...", "F2")) {
            m_rename_path = entry.path;
            m_open_rename = true;
        }
        // A model read already: read again (after it changed on disk), and what its import left out.
        if (const MeshLibrary::Mesh* mesh = m_state.meshes != nullptr ? m_state.meshes->find(entry.path) : nullptr) {
            if (ImGui::MenuItem("Reimport")) run("import_mesh", {{"path", entry.path}, {"reload", true}});
            item_help("Read the file again, as it is on disk now");
            if (!mesh->warnings.empty() && ImGui::BeginMenu("Import notes")) {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
                for (const std::string& w : mesh->warnings) ImGui::TextDisabled("%s", w.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndMenu();
            }
            ImGui::Separator();
        }
        if (ImGui::MenuItem("Show in Explorer")) run("reveal_asset", {{"path", entry.path}});
        if (ImGui::MenuItem("Copy its path")) ImGui::SetClipboardText(entry.path.c_str());
        ImGui::Separator();
        if (ImGui::BeginMenu("Picture")) {
            // Its own picture on its tile (set_asset_picture): from a file, or the view as it is now.
            if (ImGui::MenuItem("Choose a picture...")) choose_picture(entry.path);
            item_help("Pick a picture file (PNG, JPEG, TGA, BMP, DDS, HDR or EXR) to show on its tile");
            if (ImGui::MenuItem("Use the view as it is now")) run("set_asset_picture", {{"path", entry.path}, {"view", true}});
            item_help("Show the viewport, as it looks now, on its tile");
            const bool own = entry.picture == AssetPicture::beside || entry.picture == AssetPicture::own;
            if (ImGui::MenuItem("Remove its picture", nullptr, false, own)) run("set_asset_picture", {{"path", entry.path}, {"clear", true}});
            item_help(own ? "Show the picture drawn from it again" : "It has no picture of its own");
            ImGui::EndMenu();
        }
        // What tools and plugins added for this kind (AssetTypes::add_action).
        bool first = true;
        for (const AssetAction& a : m_state.assets->types().actions()) {
            if (!a.for_kind(type.name)) continue;
            if (std::exchange(first, false)) ImGui::Separator();
            if (ImGui::MenuItem(a.label.c_str())) run(a.command.c_str(), action_args(a, entry.path));
        }
        ImGui::EndPopup();
    }
}

void AssetBrowser::folder_menu(const std::string& folder) {
    if (ImGui::BeginPopupContextItem("##folder_menu")) {
        here_menu_items(folder);
        if (!folder.empty() && ImGui::MenuItem("Rename...")) {
            m_rename_path = folder;
            m_open_rename = true;
        }
        // (Modular pieces: their roles from their files' names, the module measured.)
        if (!folder.empty() && m_state.assets != nullptr) {
            if (ImGui::MenuItem("Make a building set")) {
                // (Its meshes' paths as the Assets panel's are, from the working folder, so a scene keeps no machine's own.)
                std::string path = folder;
                std::error_code error;
                const std::filesystem::path root = m_state.assets->index().root;
                if (!std::filesystem::equivalent(root, std::filesystem::current_path(), error)) {
                    path = path_to_utf8(root / path_from_utf8(folder));
                }
                bool replace = false;
                const std::string name = building_set_name_for(m_state.scene.building_sets, path, &replace);
                (void)build_when_ready(m_commands, m_state, "make_building_set", {{"name", name}, {"folder", path}, {"replace", replace}},
                                       [this, name](const ai::CommandResult& result) {
                                           if (!result.ok) {
                                               log_warning("editor", "make_building_set: " + result.error);
                                               return;
                                           }
                                           run("set_viewport_tool", {{"build_set", name}});
                                           run("show_panel", {{"name", "Building"}});
                                       });
            }
            item_help("Make a building set", "A building set of the modular pieces in this folder, each given a role from its file's name "
                                             "(Wall, Corner, Window, Door, Floor, Roof, Stairs...), named after the folder. Change roles on "
                                             "the Building panel.");
        }
        ImGui::EndPopup();
    }
}

void AssetBrowser::here_menu_items(const std::string& folder) {
    if (ImGui::MenuItem("New folder...")) {
        m_new_folder_in = folder;
        m_open_new_folder = true;
    }
    if (ImGui::MenuItem("Show in Explorer")) run("reveal_asset", {{"path", folder}});
    if (ImGui::MenuItem("Look again")) run("rescan_assets");
}

void AssetBrowser::move_target(const std::string& folder) {
    if (!ImGui::BeginDragDropTarget()) return;
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(k_asset_payload)) {
        if (p->DataSize == static_cast<int>(sizeof(AssetPayload))) {
            AssetPayload asset{};
            std::memcpy(&asset, p->Data, sizeof asset);
            asset.path[sizeof asset.path - 1] = '\0';
            const std::string from = asset.path;
            const std::string name = from.substr(from.find_last_of('/') + 1);
            const std::string to = folder.empty() ? name : folder + "/" + name;
            if (to != from) run("rename_asset", {{"path", from}, {"to", to}});
        }
    }
    ImGui::EndDragDropTarget();
}

void AssetBrowser::draw_popups() {
    const auto copy = [](auto& box, std::string_view text) {
        const usize n = std::min(text.size(), box.size() - 1);
        std::memcpy(box.data(), text.data(), n);
        box[n] = '\0';
    };
    if (m_open_rename) {
        m_open_rename = false;
        copy(m_name, std::string_view(m_rename_path).substr(m_rename_path.find_last_of('/') + 1));
        m_select_stem = true;
        m_popup_error.clear();
        ImGui::OpenPopup("Rename##asset");
    }
    if (m_open_new_folder) {
        m_open_new_folder = false;
        m_popup_error.clear();
        copy(m_name, "New folder");
        ImGui::OpenPopup("New folder##asset");
    }
    if (m_open_tags) {
        m_open_tags = false;
        m_tag[0] = '\0';
        ImGui::OpenPopup("Tags##asset");
    }
    const ImGuiInputTextFlags enter = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll;
    if (ImGui::BeginPopup("Rename##asset")) {
        ImGui::TextUnformatted(m_rename_path.c_str());
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
        // The name without its ending is picked at first (as Explorer), so typing keeps ".glb".
        const auto pick_stem = [](ImGuiInputTextCallbackData* data) -> int {
            bool* once = static_cast<bool*>(data->UserData);
            if (*once) {
                *once = false;
                const std::string_view text(data->Buf, static_cast<usize>(data->BufTextLen));
                const usize dot = text.find_last_of('.');
                const int stem = dot == std::string_view::npos || dot == 0 ? data->BufTextLen : static_cast<int>(dot);
                data->SelectionStart = 0;
                data->SelectionEnd = stem;
                data->CursorPos = stem;
            }
            return 0;
        };
        const bool done = ImGui::InputText("##name", m_name.data(), m_name.size(),
                                           ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways, pick_stem, &m_select_stem);
        if (ImGui::IsItemEdited()) m_popup_error.clear();
        ImGui::TextDisabled("The open world's references follow it (Ctrl+Z undoes it)");
        if ((done || ImGui::Button("Rename")) && m_name[0] != '\0') {
            const usize slash = m_rename_path.find_last_of('/');
            const std::string folder = slash == std::string::npos ? std::string() : m_rename_path.substr(0, slash + 1);
            const ai::CommandResult r = try_run("rename_asset", {{"path", m_rename_path}, {"to", folder + m_name.data()}});
            if (r.ok) {
                ImGui::CloseCurrentPopup();
            } else {
                m_popup_error = r.error; // stays open to try another name
                ImGui::SetKeyboardFocusHere(-1);
            }
        }
        if (!m_popup_error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", m_popup_error.c_str());
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("New folder##asset")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
        const bool done = ImGui::InputText("##name", m_name.data(), m_name.size(), enter);
        if ((done || ImGui::Button("Make it")) && m_name[0] != '\0') {
            const std::string path = m_new_folder_in.empty() ? std::string(m_name.data()) : m_new_folder_in + "/" + m_name.data();
            const ai::CommandResult r = try_run("make_asset_folder", {{"path", path}});
            if (r.ok) {
                ImGui::CloseCurrentPopup();
            } else {
                m_popup_error = r.error;
            }
        }
        if (!m_popup_error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", m_popup_error.c_str());
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("Tags##asset")) {
        ImGui::TextUnformatted(m_tags_path.c_str());
        // Its tags, each a button that takes it off.
        for (const std::string& t : m_state.asset_notes->tags_of(m_tags_path)) {
            ImGui::PushID(t.c_str());
            if (ImGui::SmallButton(("#" + t + "  x").c_str())) {
                run("tag_assets", {{"paths", {m_tags_path}}, {"remove", {t}}});
                ImGui::PopID();
                break; // (the list changed)
            }
            item_help("Take this tag off");
            ImGui::PopID();
            ImGui::SameLine();
        }
        ImGui::NewLine();
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
        if (ImGui::InputTextWithHint("##tag", "add a tag (Enter)", m_tag.data(), m_tag.size(), enter) && m_tag[0] != '\0') {
            run("tag_assets", {{"paths", {m_tags_path}}, {"add", {std::string(m_tag.data())}}});
            m_tag[0] = '\0';
            ImGui::SetKeyboardFocusHere(-1);
        }
        ImGui::EndPopup();
    }
}

const AssetEntry* AssetBrowser::selected_entry(const AssetIndex& index) {
    const std::string& path = m_state.asset_view.selected;
    // Looked up once a list or a pick (not each frame).
    if (path != m_preview_path || m_preview_version != m_state.assets->version()) {
        m_preview_path = path;
        m_preview_version = m_state.assets->version();
        m_preview_entry = path.empty() ? std::nullopt : index.find_entry(path);
    }
    return m_preview_entry && *m_preview_entry < index.entries.size() ? &index.entries[*m_preview_entry] : nullptr;
}

void AssetBrowser::draw_preview(const AssetIndex& index) {
    const AssetEntry* e = selected_entry(index);
    if (e == nullptr) {
        ImGui::TextDisabled("Pick an asset to see it here.");
        return;
    }
    const AssetType& type = index.types[e->type];
    const float side = std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 16.0f);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ThumbnailRef picture = m_state.thumbnails != nullptr ? m_state.thumbnails->get(index.root, *e, type.name) : ThumbnailRef{};
    draw->AddRectFilled(at, ImVec2(at.x + side, at.y + side), dimmed(type.color, 0.45f), ImGui::GetStyle().FrameRounding + 2.0f);
    if (picture.texture != 0) {
        draw->AddImage(ImTextureRef(static_cast<ImTextureID>(picture.texture)), at, ImVec2(at.x + side, at.y + side), ImVec2(0.0f, picture.v0),
                       ImVec2(1.0f, picture.v1));
    } else {
        const float big = ImGui::GetFontSize() * 3.0f;
        const ImVec2 badge = ImGui::GetFont()->CalcTextSizeA(big, FLT_MAX, 0.0f, type.badge.c_str());
        draw->AddText(ImGui::GetFont(), big, ImVec2(at.x + (side - badge.x) * 0.5f, at.y + (side - badge.y) * 0.5f), 0xe0ffffffu,
                      type.badge.c_str());
    }
    ImGui::InvisibleButton("##preview_picture", ImVec2(side, side));
    // Dragged from here as from its tile (a button: a drag needs an item with an id).
    drag_source(index, *e, type);

    const std::string_view name = e->name();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(name.data(), name.data() + name.size());
    ImGui::PopTextWrapPos();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(type.color), "%s", type.label.c_str());
    if (e->bytes > 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", size_text(e->bytes).c_str());
    }
    if (e->modified > 0) {
        const std::time_t t = static_cast<std::time_t>(e->modified);
        std::tm when{};
#if defined(_WIN32)
        localtime_s(&when, &t);
#else
        localtime_r(&t, &when);
#endif
        char text[64];
        std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", &when);
        ImGui::TextDisabled("Changed %s", text);
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", e->path.c_str());
    ImGui::TextDisabled("%s", type.about.c_str());
    ImGui::PopTextWrapPos();
    // What its import left out, when it is a model read already.
    if (const std::vector<std::string>* const left_out = import_notes(e->path)) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.24f, 1.0f), "%s Import notes (%zu)", icons::triangle_alert, left_out->size());
        ImGui::PushTextWrapPos(0.0f);
        for (const std::string& note : *left_out) ImGui::TextDisabled("%s", note.c_str());
        ImGui::PopTextWrapPos();
    }

    // Its tags, and the things to do with it (each a command).
    const std::vector<std::string>& tags = m_state.asset_notes->tags_of(e->path);
    if (!tags.empty()) {
        std::string line;
        for (const std::string& t : tags) line += (line.empty() ? "#" : "  #") + t;
        ImGui::TextWrapped("%s", line.c_str());
    }
    ImGui::Spacing();
    const AssetEntry& entry = *e;
    if (!type.verb.empty() && ImGui::Button(type.verb.c_str())) {
        const AssetEntry chosen = entry; // (copied: the command it runs may look at the files again)
        use(chosen, type);
        return;
    }
    const bool fav = m_state.asset_notes->favorite(entry.path);
    if (ImGui::Button(fav ? "Unstar" : "Star")) toggle_favorite(entry.path);
    item_help(fav ? "Remove from favourites" : "Add to favourites");
    ImGui::SameLine();
    if (ImGui::Button("Tags...")) {
        m_tags_path = entry.path;
        m_open_tags = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Rename...")) {
        m_rename_path = entry.path;
        m_open_rename = true;
    }
    if (ImGui::Button("Show in Explorer")) run("reveal_asset", {{"path", entry.path}});
    for (const AssetAction& a : m_state.assets->types().actions()) {
        if (a.for_kind(type.name) && ImGui::Button(a.label.c_str())) run(a.command.c_str(), action_args(a, entry.path));
    }
}

const std::vector<std::string>* AssetBrowser::import_notes(const std::string& path) const {
    const MeshLibrary::Mesh* const mesh = m_state.meshes != nullptr ? m_state.meshes->find(path) : nullptr;
    return mesh != nullptr && !mesh->warnings.empty() ? &mesh->warnings : nullptr;
}

void AssetBrowser::star(ImDrawList* draw, float cx, float cy, float r, ImU32 colour, bool filled) {
    ImVec2 points[10];
    for (int i = 0; i < 10; ++i) {
        const float a = -1.5707963f + static_cast<float>(i) * 0.62831853f;
        const float rr = (i % 2 == 0) ? r : r * 0.45f;
        points[i] = ImVec2(cx + std::cos(a) * rr, cy + std::sin(a) * rr);
    }
    if (filled) {
        draw->AddConcavePolyFilled(points, 10, colour);
    } else {
        draw->AddPolyline(points, 10, colour, ImDrawFlags_Closed, std::max(1.0f, r * 0.15f));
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
    const float tile_size = m_state.asset_view.tile_size;
    const float side = ImGui::GetFontSize() * tile_size;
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
                // The star in the top right corner (shown when it is a favourite, or the pointer is on the tile).
                const float star_r = std::max(ImGui::GetFontSize() * 0.42f, side * 0.09f); // (grows with the UI's scale)
                const ImVec2 star_at(at.x + side - star_r * 1.6f, at.y + star_r * 1.6f);
                const ImVec2 m = ImGui::GetIO().MousePos;
                const bool on_star = hovered && std::abs(m.x - star_at.x) <= star_r * 1.4f && std::abs(m.y - star_at.y) <= star_r * 1.4f;
                // (a double-click's second click on the star does not take it off again)
                if (ImGui::IsItemClicked() && on_star) {
                    if (ImGui::GetIO().MouseClickedCount[ImGuiMouseButton_Left] == 1) toggle_favorite(e.path);
                } else if (ImGui::IsItemClicked() && selected != e.path) {
                    show({{"select", e.path}});
                }
                if (hovered && !on_star && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) use(e, type);
                drag_source(index, e, type);
                context_menu(e, type);
                const std::vector<std::string>* const left_out = import_notes(e.path);
                if (hovered && !(ImGui::GetDragDropPayload() != nullptr)) {
                    if (on_star) {
                        ImGui::SetTooltip("%s", m_state.asset_notes->favorite(e.path) ? "Remove from favourites" : "Add to favourites");
                    } else {
                        std::string tags;
                        for (const std::string& t : m_state.asset_notes->tags_of(e.path)) tags += (tags.empty() ? "#" : "  #") + t;
                        // (And what its import left out, when it is a model read already: the mark on its tile.)
                        std::string notes;
                        if (left_out != nullptr) {
                            notes = "\n\nImport notes (" + std::to_string(left_out->size()) + "):";
                            for (usize n = 0; n < left_out->size() && n < 4; ++n) notes += "\n- " + (*left_out)[n];
                            if (left_out->size() > 4) notes += "\n... the rest are in the preview";
                        }
                        if (ImGui::BeginTooltip()) {
                            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
                            ImGui::Text("%s\n%s%s\n%s%s%s%s", e.path.c_str(), type.label.c_str(),
                                        e.bytes > 0 ? (", " + size_text(e.bytes)).c_str() : "", type.about.c_str(), tags.empty() ? "" : "\n",
                                        tags.c_str(), notes.c_str());
                            ImGui::PopTextWrapPos();
                            ImGui::EndTooltip();
                        }
                    }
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
                    const float big = ImGui::GetFontSize() * std::clamp(tile_size * 0.35f, 1.2f, 3.0f);
                    const char* icon = kind_icon(type);
                    const ImVec2 badge = ImGui::GetFont()->CalcTextSizeA(big, FLT_MAX, 0.0f, icon);
                    draw->AddText(ImGui::GetFont(), big, ImVec2(at.x + (side - badge.x) * 0.5f, at.y + (side - badge.y) * 0.5f),
                                  0xe0ffffffu, icon);
                }
                const bool fav = m_state.asset_notes->favorite(e.path);
                if (fav || hovered) {
                    star(draw, star_at.x, star_at.y, star_r, fav ? IM_COL32(255, 205, 60, 255) : (on_star ? 0xf0ffffffu : 0x90ffffffu), fav);
                }
                // A mark in the top left corner when its import left something out (the notes: its tooltip, the preview).
                if (left_out != nullptr) {
                    const float mark = std::max(ImGui::GetFontSize(), side * 0.2f);
                    draw->AddText(ImGui::GetFont(), mark, ImVec2(at.x + mark * 0.25f, at.y + mark * 0.2f), IM_COL32(255, 190, 60, 255),
                                  icons::triangle_alert);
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
    if (!ImGui::BeginTable("##asset_list", 4, flags)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("##star", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, ImGui::GetFontSize() * 1.2f);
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
            ImGui::PushID(static_cast<int>(at));
            ImGui::TableSetColumnIndex(0);
            {
                // Its star: filled for a favourite; clicked, it toggles.
                const float r = ImGui::GetFontSize() * 0.4f;
                const ImVec2 at_star = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##star", ImVec2(r * 2.4f, ImGui::GetTextLineHeight()))) toggle_favorite(e.path);
                const bool fav = m_state.asset_notes->favorite(e.path);
                if (fav || ImGui::IsItemHovered()) {
                    star(ImGui::GetWindowDrawList(), at_star.x + r * 1.2f, at_star.y + ImGui::GetTextLineHeight() * 0.5f, r,
                         fav ? IM_COL32(255, 205, 60, 255) : 0xb0ffffffu, fav);
                }
                item_help(fav ? "Remove from favourites" : "Add to favourites");
            }
            ImGui::TableSetColumnIndex(1);
            {
                // Its picture, small (else its kind's icon in its colour), before its name.
                const float h = ImGui::GetTextLineHeight();
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const ThumbnailRef picture =
                    m_state.thumbnails != nullptr ? m_state.thumbnails->get(index.root, e, type.name) : ThumbnailRef{};
                ImDrawList* draw = ImGui::GetWindowDrawList();
                if (picture.texture != 0) {
                    draw->AddImage(ImTextureRef(static_cast<ImTextureID>(picture.texture)), p, ImVec2(p.x + h, p.y + h),
                                   ImVec2(0.0f, picture.v0), ImVec2(1.0f, picture.v1));
                } else {
                    const char* icon = kind_icon(type);
                    const float size = ImGui::GetFontSize() * (icon == type.badge.c_str() ? 0.6f : 1.0f);
                    const ImVec2 t = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, icon);
                    draw->AddText(ImGui::GetFont(), size, ImVec2(p.x + (h - t.x) * 0.5f, p.y + (h - t.y) * 0.5f), type.color | 0xff000000u, icon);
                }
                ImGui::SetCursorScreenPos(ImVec2(p.x + h + ImGui::GetStyle().ItemSpacing.x, p.y));
            }
            const std::string name(e.name());
            if (ImGui::Selectable(name.c_str(), selected == e.path, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                if (selected != e.path) show({{"select", e.path}});
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) use(e, type);
            }
            drag_source(index, e, type);
            if (!(ImGui::GetDragDropPayload() != nullptr)) item_note(e.path);
            context_menu(e, type);
            ImGui::PopID();
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(type.color), "%s", type.label.c_str());
            ImGui::TableSetColumnIndex(3);
            if (e.bytes > 0) ImGui::TextUnformatted(size_text(e.bytes).c_str());
        }
    }
    ImGui::EndTable();
}

} // namespace giant::editor
