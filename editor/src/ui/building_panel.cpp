#include "building_panel.h"

#include "../building_commands.h"
#include "../play_state.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/world/building_set.h"

#include "cards.h"
#include "icons.h"
#include "living_card.h"
#include "look.h"

#include <imgui.h>

#include <algorithm>
#include <filesystem>

namespace giant::editor {

namespace {

using ai::Json;
using world::BuildingRole;

// A piece's name in lists: its file's name, else its kit's.
std::string piece_label(const world::BuildingPiece& p) {
    if (!p.mesh.empty()) return path_to_utf8(path_from_utf8(p.mesh).stem());
    return p.kit;
}

Json piece_json(const world::BuildingPiece& p) {
    Json j{{"role", world::to_string(p.role)}, {"weight", p.weight}};
    if (!p.mesh.empty()) j["mesh"] = p.mesh;
    else j["kit"] = p.kit;
    return j;
}

const world::BuildingSet* find_set(const world::Scene& scene, const std::string& name) {
    for (const world::BuildingSet& s : scene.building_sets) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

} // namespace

BuildingPanel::BuildingPanel(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {
    // The picked piece's set, role and variant (its role and variant changed where it stands).
    EditorState* s = &state;
    add_living_building_card(commands, state);
    const bool added = state.details_cards.add(
        {.title = "Building piece",
         .icon = icons::house,
         .about = "A piece placed from a building set: its role and variant, swapped where it stands (V: the next variant).",
         .settings = {"Role", "Variant", "Next variant"},
         .order = 50,
         .shows = [s](const world::Entity& e) { return building_piece_of(s->scene, e).has_value(); },
         .draw = [s, &commands](const world::Entity& e, DetailsEdit& edit) {
             // (A file not read yet is read in the background; in play none is, and nothing waits.)
             const auto swap = [&](Json args) {
                 if (s->play != nullptr && s->play->playing()) edit.run("swap_building_pieces", std::move(args));
                 else build_next_frame(commands, *s, "swap_building_pieces", std::move(args));
             };
             const std::optional<PlacedPiece> of = building_piece_of(s->scene, e);
             if (!of) return;
             const world::BuildingSet& set = *of->set;
             ImGui::TextDisabled("From the building set %s%s", set.name.c_str(), of->by.x != 1.0f || of->by.y != 1.0f || of->by.z != 1.0f ? ", cut to fit" : "");
             const Json id = Json::array({e.id});
             if (ImGui::BeginCombo("Role", world::to_string(of->role))) {
                 for (usize r = 0; r < world::k_building_role_count; ++r) {
                     const auto role = static_cast<BuildingRole>(r);
                     if (world::pieces_of(set, role).empty()) continue;
                     if (ImGui::Selectable(world::to_string(role), role == of->role) && role != of->role) {
                         swap( {{"ids", id}, {"role", world::to_string(role)}});
                     }
                 }
                 ImGui::EndCombo();
             }
             item_help("Role", "What the piece is in its building (a wall, a window, a door...): another role swaps in that role's piece of "
                               "the set where it stands, cut the same.");
             const std::vector<const world::BuildingPiece*> variants = world::pieces_of(set, of->role);
             if (of->variant < variants.size() && ImGui::BeginCombo("Variant", piece_label(*variants[of->variant]).c_str())) {
                 for (usize v = 0; v < variants.size(); ++v) {
                     ImGui::PushID(static_cast<int>(v));
                     if (ImGui::Selectable(piece_label(*variants[v]).c_str(), v == of->variant) && v != of->variant) {
                         swap( {{"ids", id}, {"variant", v}});
                     }
                     ImGui::PopID();
                 }
                 ImGui::EndCombo();
             }
             item_help("Variant", "Which of the set's pieces of this role it is.");
             ImGui::BeginDisabled(variants.size() < 2);
             if (ImGui::Button("Next variant")) swap( {{"ids", id}});
             ImGui::EndDisabled();
             item_help("Next variant", "The set's next piece of this role, in its place.", "V");
         }});
    GIANT_ASSERT(added, "a Details card named Building piece already");
}

bool BuildingPanel::run(const char* command, const Json& args, Json* value) {
    const ai::CommandResult result = m_commands.execute(command, args, {});
    if (!result.ok) {
        log_warning("editor", std::string(command) + ": " + result.error);
        m_note = result.error;
        m_note_bad = true;
        return false;
    }
    if (value != nullptr) *value = result.value;
    return true;
}

void BuildingPanel::made(const Json& set) {
    // The new set is the one built with, and what it could not sort is said.
    const std::string name = set.value("name", std::string());
    run("set_viewport_tool", {{"build_set", name}});
    m_note = "Made the set " + name + " (" + std::to_string(set.contains("pieces") ? set["pieces"].size() : 0) + " pieces).";
    m_note_bad = false;
    if (set.contains("unsorted") && !set["unsorted"].empty()) {
        m_note += " No role from the names of: ";
        for (usize i = 0; i < set["unsorted"].size(); ++i) {
            const Json& u = set["unsorted"][i];
            m_note += (i > 0 ? ", " : "") + path_to_utf8(path_from_utf8(u.is_string() ? u.get<std::string>() : u.dump()).filename());
        }
        m_note += " (left out: name them Wall, Corner, Window, Door, Floor, Roof or Stairs...).";
        m_note_bad = true;
    }
    if (set.contains("misfits") && !set["misfits"].empty()) {
        m_note += " Not the size of the set's walls: ";
        for (usize i = 0; i < set["misfits"].size(); ++i) {
            const Json& file = set["misfits"][i]["file"];
            m_note += (i > 0 ? ", " : "") + path_to_utf8(path_from_utf8(file.is_string() ? file.get<std::string>() : file.dump()).filename());
        }
        m_note += " (left out: give one a role by hand to keep it).";
        m_note_bad = true;
    }
    if (set.contains("made") && !set["made"].empty()) {
        m_note += " Made for it:";
        for (const Json& role : set["made"]) m_note += " " + (role.is_string() ? role.get<std::string>() : role.dump());
        m_note += ".";
    }
}

bool BuildingPanel::module_drag(const char* label, float& value, float speed, float lo, float hi, const char* format) {
    // (The value dragged is kept here while the drag lasts: the set's own changes only when it ends.)
    const ImGuiID id = ImGui::GetID(label);
    float v = m_drag == id ? m_drag_value : value;
    ImGui::DragFloat(label, &v, speed, lo, hi, format, ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemActive()) {
        m_drag = id;
        m_drag_value = v;
    }
    const bool done = ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::IsItemDeactivated() && m_drag == id) m_drag = 0;
    if (done) value = v;
    return done;
}

void BuildingPanel::draw() {
    draw_sets();
    ImGui::Spacing();
    draw_new_buildings();
}

void BuildingPanel::draw_sets() {
    ImGui::SeparatorText("Building sets");
    const ViewportTool& tool = m_state.tool;
    // (The Build tool's set, else the first, as the Build tool takes.)
    const world::BuildingSet* set = find_set(m_state.scene, tool.build_set);
    if (set == nullptr && !m_state.scene.building_sets.empty()) set = &m_state.scene.building_sets.front();
    if (!m_note.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, m_note_bad ? ImVec4(0.94f, 0.75f, 0.31f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", m_note.c_str());
        ImGui::PopStyleColor();
        if (ImGui::SmallButton("OK##note")) m_note.clear();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##set", set != nullptr ? set->name.c_str() : "No building set")) {
        for (const world::BuildingSet& b : m_state.scene.building_sets) {
            if (ImGui::Selectable(b.name.c_str(), set == &b)) run("set_viewport_tool", {{"build_set", b.name}});
        }
        ImGui::EndCombo();
    }
    item_help("Building set", "The set the Build tool (B) builds with: modular pieces of one module, each with a role.");
    // (Commands below change the sets: `set` is not used after one, the panel draws them next frame.)
    const bool has_grey = find_set(m_state.scene, "grey box") != nullptr;
    if (has_grey) {
        if (ImGui::Button("Use the grey-box set")) run("set_viewport_tool", {{"build_set", "grey box"}});
        item_help("Use the grey-box set", "Build with the grey-box set (its module is changed below, on its Module).");
    } else if (ImGui::Button("Make a grey-box set")) {
        Json value;
        if (run("make_grey_box_set", Json::object(), &value)) made(value);
        return;
    }
    if (!has_grey) {
        item_help("Make a grey-box set", "Breakable concrete blocks for every role (walls, windows, doors, corners, floors, stairs), "
                                         "to block out buildings before the art exists.");
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool entered = ImGui::InputTextWithHint("##folder", "A folder of modular pieces (.glb .gltf .fbx .obj)", m_folder.data(),
                                                  m_folder.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    item_help("Folder of pieces", "A folder of mesh files, from the editor's working folder (as the Assets panel shows them).");
    ImGui::BeginDisabled(m_folder[0] == '\0');
    const bool clicked = ImGui::Button("Make a set from the folder");
    ImGui::EndDisabled();
    item_help("Make a set from the folder", "Each file's role comes from its name (Wall, Corner, Window, Door, Floor, Roof, Stairs...), "
                                            "the module from the walls' size. Named after the folder (that folder's set made again; "
                                            "another folder of the name gets \"name 2\"). Or right-click a folder in the Assets panel.");
    if (clicked || (entered && m_folder[0] != '\0')) {
        const std::string folder = m_folder.data();
        bool replace = false;
        const std::string name = building_set_name_for(m_state, folder, &replace);
        m_note = "Reading the pieces of " + folder + "...";
        m_note_bad = false;
        (void)build_when_ready(m_commands, m_state, "make_building_set", {{"name", name}, {"folder", folder}, {"replace", replace}},
                               [this](const ai::CommandResult& result) {
                                   if (result.ok) {
                                       made(result.value);
                                       return;
                                   }
                                   log_warning("editor", "make_building_set: " + result.error);
                                   m_note = result.error;
                                   m_note_bad = true;
                               });
        return;
    }
    if (set == nullptr) return;
    draw_pieces(*set);
}

void BuildingPanel::draw_pieces(const world::BuildingSet& set) {
    ImGui::SeparatorText("Module");
    const std::string name = set.name;
    // (A grey-box set's kits are cut to its module: a new module makes them again, make_grey_box_set.)
    const bool grey = is_grey_box_set(set);
    float width = set.width, height = set.height, thickness = set.thickness;
    bool changed = false;
    const auto module = [&](const char* label, float& value, float lo, float hi, const char* about) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
        changed = module_drag(label, value, 0.01f, lo, hi, "%.2f m") || changed;
        item_help(label, about);
    };
    module("Width", width, 0.1f, 100.0f, "A wall piece's width: walls are laid this far apart.");
    module("Storey height", height, 0.1f, 100.0f, "How far one storey is over the last.");
    module("Wall thickness", thickness, 0.0f, 10.0f, "How thick its walls are.");
    if (grey) ImGui::TextDisabled("Grey boxes: a new module makes its blocks again (placed ones change too).");
    if (changed) {
        if (grey) {
            run("make_grey_box_set", {{"name", name}, {"replace", true}, {"width", width}, {"height", height}, {"thickness", thickness}});
        } else {
            run("set_building_set", {{"name", name}, {"width", width}, {"height", height}, {"thickness", thickness}});
        }
        return;
    }
    bool breakable = set.breakable;
    if (ImGui::Checkbox("Breakable", &breakable)) {
        run("set_building_set", {{"name", name}, {"breakable", breakable}});
        return;
    }
    item_help("Breakable", "Pieces placed from it are breakable kits, so a building breaks as one structure.");

    ImGui::SeparatorText("Pieces");
    // Each piece's role and weight; a change sends the whole list (set_building_set takes it anew).
    const auto send = [&](const std::vector<world::BuildingPiece>& pieces) {
        Json list = Json::array();
        for (const world::BuildingPiece& p : pieces) list.push_back(piece_json(p));
        run("set_building_set", {{"name", name}, {"pieces", list}});
    };
    // (At most eight rows high, scrolling past that: a set of fifty pieces does not push the new buildings'
    // options, drawn under it, off the panel.)
    const float row = ImGui::GetFrameHeightWithSpacing();
    const float rows = static_cast<float>(std::min<usize>(set.pieces.size(), 8)) + 1.25f;
    if (ImGui::BeginTable("##pieces", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, row * rows))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Piece");
        ImGui::TableSetupColumn("Role");
        ImGui::TableSetupColumn("Weight");
        ImGui::TableHeadersRow();
        bool sent = false; // (a change replaces set.pieces: the rows stop there this frame)
        for (usize i = 0; i < set.pieces.size() && !sent; ++i) {
            const world::BuildingPiece p = set.pieces[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(piece_label(p).c_str());
            if (!p.mesh.empty()) item_help(piece_label(p), p.mesh);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::BeginDisabled(grey); // (a grey box's block is made for its role)
            if (ImGui::BeginCombo("##role", world::to_string(p.role))) {
                for (usize r = 0; r < world::k_building_role_count; ++r) {
                    const auto role = static_cast<BuildingRole>(r);
                    if (ImGui::Selectable(world::to_string(role), role == p.role) && role != p.role) {
                        std::vector<world::BuildingPiece> pieces = set.pieces;
                        pieces[i].role = role;
                        send(pieces);
                        sent = true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            item_help("Role", grey ? "A grey box's blocks are made for their roles." :
                                     "What this piece is in a building. Guessed from its file's name; change it if the guess is wrong.");
            ImGui::TableNextColumn();
            float weight = p.weight;
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (!sent && module_drag("##weight", weight, 0.05f, 0.0f, 100.0f, "%.2f")) {
                std::vector<world::BuildingPiece> pieces = set.pieces;
                pieces[i].weight = weight;
                send(pieces);
                sent = true;
            }
            item_help("Weight", "How often it is picked among its role's variants (0: never by itself).");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Remove this set")) run("remove_building_set", {{"name", name}});
    item_help("Remove this set", "The set goes; its kits and what was built with it stay.");
}

void BuildingPanel::draw_new_buildings() {
    ImGui::SeparatorText("New buildings (Build tool, B)");
    const ViewportTool& tool = m_state.tool;
    const bool whole = tool.build_mode == ViewportTool::BuildMode::building;
    if (ImGui::RadioButton("Walls along the points", !whole)) run("set_viewport_tool", {{"build_mode", "walls"}});
    item_help("Walls along the points", "Clicks put down walls along a line, corners where it turns.");
    if (ImGui::RadioButton("A building round them", whole)) run("set_viewport_tool", {{"build_mode", "building"}});
    item_help("A building round them", "Clicks draw a footprint; a whole building goes up round it: walls, floors, roof, windows, a door and stairs.");
    ImGui::BeginDisabled(!whole);
    int storeys = static_cast<int>(tool.build_storeys);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    if (ImGui::SliderInt("Storeys", &storeys, 1, 50)) run("set_viewport_tool", {{"build_storeys", storeys}});
    item_help("Storeys", "How many storeys, each the set's storey height over the last.");
    bool roofed = tool.build_roof;
    if (ImGui::Checkbox("Roof", &roofed)) run("set_viewport_tool", {{"build_roof", roofed}});
    item_help("Roof", "Put a roof on top.");
    ImGui::BeginDisabled(!tool.build_roof);
    constexpr const char* k_shapes[] = {"auto", "flat", "gable", "hip"};
    constexpr const char* k_shape_labels[] = {"Automatic (a gable on rectangles, else flat)", "Flat", "Gable", "Hip"};
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    usize shape = 0;
    for (usize i = 0; i < std::size(k_shapes); ++i) {
        if (tool.build_roof_shape == k_shapes[i]) shape = i;
    }
    if (ImGui::BeginCombo("Roof shape", k_shape_labels[shape])) {
        for (usize i = 0; i < std::size(k_shapes); ++i) {
            if (ImGui::Selectable(k_shape_labels[i], i == shape)) run("set_viewport_tool", {{"build_roof_shape", k_shapes[i]}});
        }
        ImGui::EndCombo();
    }
    item_help("Roof shape", "Automatic and Gable give a gable on four-sided footprints with right angles, else a flat roof. Hip slopes all four sides (a set with a hip triangle piece, as the grey box).");
    ImGui::BeginDisabled(tool.build_roof_shape == "flat");
    float pitch = tool.build_pitch;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    if (ImGui::SliderFloat("Roof pitch", &pitch, 5.0f, 75.0f, "%.0f deg")) run("set_viewport_tool", {{"build_pitch", pitch}});
    item_help("Roof pitch", "How steep a gable or hip roof is.");
    ImGui::EndDisabled();
    float overhang = tool.build_overhang;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    if (ImGui::SliderFloat("Roof overhang", &overhang, 0.0f, 2.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp)) run("set_viewport_tool", {{"build_overhang", overhang}});
    item_help("Roof overhang", "How far a gable or hip roof reaches past the walls. At most half a module, and less at a steep roof's eaves. 0 for houses built wall to wall (a flat roof then has no edge either).");
    bool edges = tool.build_roof_edges;
    if (ImGui::Checkbox("Roof edges", &edges)) run("set_viewport_tool", {{"build_roof_edges", edges}});
    item_help("Roof edges", "The set's trim, fascia or gutter along the eaves, up a gable's slanting ends and round a flat roof, when it has one (role roof_edge). A gutter only runs level. With no overhang, only the eaves.");
    ImGui::EndDisabled();
    int windows = static_cast<int>(tool.build_windows);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    if (ImGui::SliderInt("Windows every", &windows, 0, 16, windows == 0 ? "no windows" : windows == 1 ? "wall" : "%d walls")) {
        run("set_viewport_tool", {{"build_windows", windows}});
    }
    item_help("Windows every", "From each side's middle out, every this many walls a window (the ends kept solid). 0: no windows.");
    bool living = tool.build_living;
    if (ImGui::Checkbox("Living buildings", &living)) run("set_viewport_tool", {{"build_living", living}});
    item_help("Living buildings", "A new building keeps its shape and look: pick it to drag its sides and storeys or change its look, and its pieces follow. "
                                  "Off: plain pieces, each on its own.");
    bool door = tool.build_door;
    if (ImGui::Checkbox("Front door", &door)) run("set_viewport_tool", {{"build_door", door}});
    item_help("Front door", "A door in the middle of the longest side, on the ground storey.");
    bool stairs = tool.build_stairs;
    ImGui::BeginDisabled(tool.build_storeys < 2);
    if (ImGui::Checkbox("Stairs between storeys", &stairs)) run("set_viewport_tool", {{"build_stairs", stairs}});
    ImGui::EndDisabled();
    item_help("Stairs between storeys", "A stairwell, its flights switching back, placed so every storey is reached.");
    ImGui::EndDisabled();
    ImGui::TextDisabled("V swaps a picked piece for its next variant.");
}

} // namespace giant::editor
