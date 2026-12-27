#include "placed_view.h"

#include "../viewport_pick.h"
#include "entity_kinds.h"
#include "icons.h"
#include "look.h"

#include "giant/core/log.h"

#include <imgui_internal.h> // GetActiveID

#include <ImGuizmo.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>

namespace giant::editor {

namespace {

using ai::Json;

constexpr u64 k_drag_groups = 0x7200000000000000ull; // the handles' undo groups (one a drag)
constexpr double k_marker_reach = 400.0;             // metres: farther markers are left out (the picked one's never)
constexpr usize k_most_markers = 256;                // the nearest ones

bool contains_any_case(std::string_view text, std::string_view needle) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    return needle.empty() ||
           std::search(text.begin(), text.end(), needle.begin(), needle.end(), [&](char a, char b) { return lower(a) == lower(b); }) != text.end();
}

double length(const DVec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

// A line between two world points, cut where it passes behind the camera.
void world_line(ImDrawList* draw, const EditorCamera& camera, DVec3 a, DVec3 b, float width, float height, ImU32 colour, float thick) {
    const Vec3 f = rotate(quat_from_euler({camera.pitch_degrees, camera.yaw_degrees, 0.0f}), Vec3{0.0f, 0.0f, -1.0f});
    const DVec3 ahead{static_cast<double>(f.x), static_cast<double>(f.y), static_cast<double>(f.z)};
    const auto depth = [&](const DVec3& p) {
        const DVec3 d = p - camera.position;
        return d.x * ahead.x + d.y * ahead.y + d.z * ahead.z;
    };
    constexpr double k_near = 0.05;
    const double da = depth(a), db = depth(b);
    if (da < k_near && db < k_near) return;
    if (da < k_near) a = a + (b - a) * ((k_near - da) / (db - da));
    if (db < k_near) b = b + (a - b) * ((k_near - db) / (da - db));
    const std::optional<WindowPoint> p = project_to_window(camera, a, width, height), q = project_to_window(camera, b, width, height);
    if (p && q) draw->AddLine(ImVec2(p->x, p->y), ImVec2(q->x, q->y), colour, thick);
}

// Half way from a point to the next (past the last: to the first).
DVec3 after(const std::vector<DVec3>& points, usize p) {
    const DVec3& to = points[p + 1 < points.size() ? p + 1 : 0];
    return points[p] + (to - points[p]) * 0.5;
}

} // namespace

bool PlacedView::run(const PlacedCommand& command, u64 merge_group) {
    if (command.command.empty()) return false;
    // (A road's may have to wait for its ground, and then goes by itself once that is in.)
    const ai::CommandResult result = m_state.ground_wait.run(m_state, m_commands, command.command, command.args, {merge_group, true});
    m_waits = result.ok && result.value.is_object() && result.value.value("waiting", false);
    if (!result.ok) log_warning("editor", command.command + ": " + result.error);
    return result.ok;
}

void PlacedView::pick_made(ai::Json args) {
    if (m_waits) {
        usize parts = 0;
        if (args.contains("part")) {
            if (const std::optional<PlacedFound> now = picked_placed(m_state); now && now->kind->parts) parts = now->kind->parts(now->index).size();
        }
        m_to_pick = ToPick{std::move(args), m_state.placed_pick, m_state.selected, parts};
    } else {
        run("select_placed", args);
        m_parts_of.reset();
    }
}

void PlacedView::add_new(const PlacedKind& kind, const PlacedKind::Ready* ready) {
    if (ready == nullptr && kind.start) {
        kind.start();
        return;
    }
    // On the ground ahead of the camera, where there is ground near that point.
    DVec3 at = ahead_of_camera(m_state.camera, 6.0);
    if (const auto ground = m_state.scene.terrain.height_at(at.x, at.z); ground && std::abs(*ground - at.y) < 30.0) at.y = *ground;
    const std::optional<PlacedCommand> make = PlacedThings::make_new(kind, at, ready);
    if (!make) return;
    const std::string name = make->args.value(kind.name_field, std::string());
    const std::string id = kind.kind; // (a command could add kinds)
    if (run(*make)) pick_made(id, name);
}

void PlacedView::draw_add_entries() {
    for (const std::string& group : m_state.placed.groups()) {
        bool headed = false;
        for (usize i = 0; i < m_state.placed.kinds().size(); ++i) {
            const PlacedKind& k = m_state.placed.kinds()[i];
            if (k.group != group || !k.listed || (!k.fresh && !k.start && k.ready.empty())) continue;
            if (!headed) menu_heading(group.c_str());
            headed = true;
            ImGui::PushID(k.kind.c_str());
            const PlacedKind::Ready* chosen = nullptr;
            bool plain = false;
            if (k.fresh || k.start) {
                const std::string no = k.refuses ? k.refuses() : std::string();
                plain = ImGui::MenuItem(k.title.c_str(), nullptr, false, no.empty());
                item_help(k.title, no.empty() ? k.about : no);
            }
            for (const PlacedKind::Ready& r : k.ready) {
                const std::string no = k.refuses ? k.refuses() : std::string();
                if (ImGui::MenuItem(r.title.c_str(), nullptr, false, no.empty())) chosen = &r;
                item_help(r.title, no.empty() ? r.about : no);
            }
            ImGui::PopID();
            if (plain || chosen != nullptr) {
                add_new(k, chosen);
                return;
            }
        }
    }
}

usize PlacedView::draw_rows(std::string_view filter) {
    const std::vector<PlacedKind>& kinds = m_state.placed.kinds();
    m_found.resize(kinds.size());
    usize total = 0;
    const std::optional<PlacedFound> picked = picked_placed(m_state);
    std::optional<PlacedCommand> todo; // (after the lists: a command changes them)
    for (usize i = 0; i < kinds.size(); ++i) {
        const PlacedKind& k = kinds[i];
        const usize count = k.listed ? k.count() : 0;
        Found& found = m_found[i];
        if (!filter.empty() && (found.filter != filter || found.of != count || found.scene != m_state.scene_generation ||
                                (found.changes != m_commands.changes() && ImGui::GetTime() - found.at > 0.25))) { // (not each frame of a drag)
            found = {{}, m_commands.changes(), m_state.scene_generation, count, std::string(filter), ImGui::GetTime()};
            for (usize n = 0; n < count; ++n) {
                if (contains_any_case(k.row(n).name, filter) || contains_any_case(k.title, filter)) found.rows.push_back(n);
            }
        }
        total += filter.empty() ? count : found.rows.size();
    }
    if (total == 0) return 0;
    const Rgb accent = look().settings.accent;
    for (const std::string& group : m_state.placed.groups()) {
        usize in_group = 0;
        for (usize i = 0; i < kinds.size(); ++i) {
            if (kinds[i].group == group) in_group += filter.empty() ? (kinds[i].listed ? kinds[i].count() : 0) : m_found[i].rows.size();
        }
        if (in_group == 0) continue;
        ImGui::PushID(group.c_str());
        // (What is picked elsewhere is brought into sight: its group unfolds.)
        const bool open = ImGui::TreeNodeEx("##group", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_NoTreePushOnOpen,
                                            "%s  (%zu)", group.c_str(), in_group);
        item_help(group, "Things with a place in the world that are not models. + Add puts more here. Click to fold.");
        if (open) {
            for (usize i = 0; i < kinds.size(); ++i) {
                const PlacedKind& k = kinds[i];
                if (k.group != group || !k.listed) continue;
                const usize shown = filter.empty() ? k.count() : m_found[i].rows.size();
                const Rgb hue = contrast(k.hue, look().colors->panel) >= 3.0f ? k.hue : accent;
                ImGui::PushID(k.kind.c_str());
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(shown));
                while (clipper.Step()) {
                    for (int line = clipper.DisplayStart; line < clipper.DisplayEnd; ++line) {
                        const usize index = filter.empty() ? static_cast<usize>(line) : m_found[i].rows[static_cast<usize>(line)];
                        const PlacedRow row = k.row(index);
                        ImGui::PushID(line);
                        const float x = ImGui::GetCursorPosX() + ImGui::GetFontSize() * 1.4f; // (in from its heading)
                        const bool is_picked = picked && picked->kind == &k && picked->index == index;
                        if (ImGui::Selectable("##row", is_picked, ImGuiSelectableFlags_AllowOverlap)) {
                            todo = PlacedCommand{"select_placed", {{"kind", k.kind}, {"name", row.name}}};
                        }
                        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && row.at) {
                            todo = PlacedCommand{"focus_placed", {{"kind", k.kind}, {"name", row.name}}};
                        }
                        if (ImGui::BeginPopupContextItem("row")) {
                            const auto item = [&](const char* label, const char* keys, std::optional<PlacedCommand> command) {
                                if (ImGui::MenuItem(label, keys, false, command.has_value())) todo = std::move(command);
                            };
                            item("Look at it", "F", row.at ? std::optional(PlacedCommand{"focus_placed", {{"kind", k.kind}, {"name", row.name}}}) : std::nullopt);
                            item("Copy it", "Ctrl+D", PlacedThings::may_copy(k) ? PlacedThings::copy_of(k, index, DVec3{2.0, 0.0, 0.0}) : std::nullopt);
                            item("Delete", "Del", PlacedThings::take_away(k, row.name));
                            ImGui::EndPopup();
                        } else {
                            item_help(row.name, k.title + (row.on ? "" : ", turned off") + ". Click to pick it, double-click to look at it, right-click for more.");
                        }
                        ImGui::SameLine(x, 0.0f);
                        ImGui::TextColored(to_imvec(hue, row.on ? 1.0f : 0.5f), "%s", k.icon);
                        ImGui::SameLine();
                        if (row.on) {
                            ImGui::TextUnformatted(row.name.data(), row.name.data() + row.name.size());
                        } else {
                            ImGui::TextDisabled("%.*s", static_cast<int>(row.name.size()), row.name.data());
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::PopID();
    }
    ImGui::Separator();
    if (todo) (void)run(*todo);
    return total;
}

void PlacedView::frame_picked() {
    if (const std::optional<PlacedFound> found = picked_placed(m_state); found && placed_reach(*found->kind, found->index)) {
        run("focus_placed", {{"kind", found->kind->kind}, {"name", m_state.placed_pick->name}});
    }
}

void PlacedView::delete_picked() {
    const std::optional<PlacedFound> found = picked_placed(m_state);
    if (!found) return;
    const PlacedKind& k = *found->kind;
    // A point picked: that alone, when its kind lets one go.
    if (m_state.placed_pick->part && k.remove_part) {
        const PlacedCommand one = k.remove_part(found->index, *m_state.placed_pick->part);
        if (run(one) && m_state.placed_pick) { // (refused, it stays: not all of it at the next Delete)
            m_state.placed_pick->part.reset();
            m_parts_of.reset();
        }
        return;
    }
    (void)run(PlacedThings::take_away(k, m_state.placed_pick->name));
}

bool PlacedView::can_copy() {
    const std::optional<PlacedFound> found = picked_placed(m_state);
    if (!found) return false;
    (void)fields_of(*found);
    return m_copies;
}

void PlacedView::copy_picked() {
    const std::optional<PlacedFound> found = picked_placed(m_state);
    if (!found) return;
    const std::optional<PlacedCommand> copy = PlacedThings::copy_of(*found->kind, found->index, DVec3{2.0, 0.0, 0.0});
    if (!copy) return;
    const std::string kind = found->kind->kind;
    const std::string name = copy->args.value(found->kind->name_field, std::string());
    if (run(*copy)) pick_made(kind, name);
}

const Json& PlacedView::fields_of(const PlacedFound& found) {
    const PlacedPick& pick = *m_state.placed_pick;
    if (!(m_fields_of == pick) || m_fields_changes != m_commands.changes() || m_fields_scene != m_state.scene_generation) {
        if (m_fields_of.kind != pick.kind || m_fields_of.name != pick.name) m_new_name = pick.name;
        m_fields = found.kind->fields(found.index);
        // (One of a kind that is copied may be the only one there can be: a sea.)
        m_copies = PlacedThings::may_copy(*found.kind) && PlacedThings::copy_of(*found.kind, found.index, DVec3{2.0, 0.0, 0.0}).has_value();
        m_fields_of = pick;
        m_fields_changes = m_commands.changes();
        m_fields_scene = m_state.scene_generation;
    }
    return m_fields;
}

bool PlacedView::draw_details(Cards& cards) {
    const std::optional<PlacedFound> found = picked_placed(m_state);
    if (!found) return false;
    const PlacedKind& k = *found->kind;
    const std::string name = m_state.placed_pick->name; // (a command may let it go)
    (void)fields_of(*found);
    // (Not shown a while: it was let go, and one made since may have the same name.)
    const int frame = ImGui::GetFrameCount();
    if (m_details_frame + 1 < frame) m_form.of("");
    m_details_frame = frame;
    m_form.of(k.kind + "/" + name);
    // One undo step while one control is held.
    if (const u32 held = ImGui::GetActiveID(); held == 0 || held != m_edit_active) {
        ++m_edit_epoch;
        m_edit_active = held;
    }
    const auto group = [this](u32 control) { return (static_cast<u64>(control) << 32) | (m_edit_epoch & 0xffffffffull); };

    // (Its own ids: what is being typed as another is picked is never put on that one.)
    const struct OwnIds {
        explicit OwnIds(const std::string& of) { ImGui::PushID(of.c_str()); }
        ~OwnIds() { ImGui::PopID(); }
        OwnIds(const OwnIds&) = delete;
        OwnIds& operator=(const OwnIds&) = delete;
    } own_ids(k.kind + "/" + name);
    // Its name and kind, and what can be done with the whole of it.
    ImGui::TextColored(to_imvec(contrast(k.hue, look().colors->panel) >= 3.0f ? k.hue : look().settings.accent), "%s", k.icon);
    ImGui::SameLine();
    ImGui::PushFont(look().bold_font, 0.0f);
    ImGui::TextUnformatted(k.title.c_str());
    ImGui::PopFont();
    item_help(k.title, k.about);
    std::array<char, 257> text{};
    std::snprintf(text.data(), text.size(), "%s", m_new_name.c_str());
    const bool may_rename = k.fresh != nullptr || !k.rename_field.empty();
    if (ImGui::InputText("Name", text.data(), text.size(), may_rename ? ImGuiInputTextFlags_None : ImGuiInputTextFlags_ReadOnly)) m_new_name = text.data();
    if (may_rename && ImGui::IsItemDeactivatedAfterEdit() && !m_new_name.empty() && m_new_name != name) {
        if (PlacedThings::index_of(k, m_new_name)) {
            log_warning("editor", "there is a " + k.title + " named '" + m_new_name + "' already");
            m_new_name = name;
        } else if (!k.rename_field.empty()) {
            const std::string to = m_new_name, kind = k.kind;
            if (run(PlacedThings::change(k, name, k.rename_field, to))) {
                pick_made(kind, to);
            } else {
                m_new_name = name;
            }
            return true;
        } else if (std::optional<PlacedCommand> renamed = PlacedThings::copy_of(k, found->index, DVec3{})) {
            // (Made again under the new name and the old one taken away.)
            renamed->args[k.name_field] = m_new_name;
            const std::string to = m_new_name, kind = k.kind;
            const PlacedCommand old = PlacedThings::take_away(k, name);
            const PlacedCommand back = PlacedThings::take_away(k, to);
            const bool made = run(*renamed);
            if (made && run(old)) {
                run("select_placed", {{"kind", kind}, {"name", to}});
            } else {
                if (made) (void)run(back); // (the old one may not go, someone lives there: no second one is left)
                m_new_name = name;
            }
            return true;
        }
    }
    item_help("Name", "What commands, triggers and scripts call it. One that names it already must be told the new name.");
    if (ImGui::SmallButton("Look at it")) frame_picked();
    item_help("Look at it", "Moves the view to where all of it is seen.", "F");
    beside(button_width("Copy it"));
    ImGui::BeginDisabled(!m_copies);
    const bool copies = ImGui::SmallButton("Copy it");
    ImGui::EndDisabled();
    if (copies) {
        copy_picked();
        return true;
    }
    item_help("Copy it", "Another like it beside it.", "Ctrl+D");
    beside(button_width("Delete"));
    if (ImGui::SmallButton("Delete")) {
        delete_picked();
        return true;
    }
    item_help("Delete", "Takes it away. Undo brings it back.", "Del");

    cards.find_box();
    const std::vector<const PlacedCard*> own = m_state.placed.cards(k.kind);
    std::vector<std::string> covered = k.hidden;
    covered.push_back(k.name_field);
    covered.push_back(k.rename_field);
    for (const PlacedCard* c : own) covered.insert(covered.end(), c->covers.begin(), c->covers.end());
    // Everything a control changed runs at the end: the thing, its kind and the cards stay as they are until then.
    std::vector<std::pair<PlacedCommand, u64>> todo;
    if (const ai::CommandDesc* set = m_commands.find(k.set)) {
        const auto properties = set->input_schema.find("properties");
        const auto section = [&](const char* title, const char* icon, bool of_place) {
            std::vector<std::string> names, labels;
            for (const std::string& field : field_order(set->input_schema)) {
                const bool place = field == "position" || field == "from" || field == "to" || field == "yaw" || field == "pitch" || field == "size" || field == "shape" ||
                                   field == "radius" || field == "entity";
                if (place != of_place || std::find(covered.begin(), covered.end(), field) != covered.end()) continue;
                if (!m_fields.contains(field)) continue;
                names.push_back(field);
                labels.push_back(field_label(field, *properties));
            }
            if (names.empty() || !cards.begin(title, icon, std::span<const std::string>(labels))) return;
            for (const std::string& field : names) {
                if (std::optional<Json> to = m_form.field(field, (*properties)[field], m_fields[field], set->description, field_label(field, *properties))) {
                    todo.emplace_back(PlacedThings::change(k, name, field, std::move(*to)), group(m_form.changed()));
                }
            }
            cards.end();
        };
        if (properties != set->input_schema.end()) {
            section("Place", icons::move, true);
            section("Settings", icons::sliders_horizontal, false);
        }
    }
    DetailsEdit edit;
    edit.set = [&](std::string_view field, Json value) { todo.emplace_back(PlacedThings::change(k, name, field, std::move(value)), group(ImGui::GetItemID())); };
    edit.run = [&](std::string_view command, Json args) { todo.emplace_back(PlacedCommand{std::string(command), std::move(args)}, group(ImGui::GetItemID())); };
    const PlacedItem item{k.kind, name, found->index, m_fields, m_state.placed_pick->part};
    for (const PlacedCard* c : own) {
        if (c->shows && !c->shows(item)) continue;
        ImGui::PushID(c->title.c_str());
        if (cards.begin(c->title, c->icon, std::span<const std::string>(c->settings), c->about)) {
            c->draw(item, edit);
            cards.end();
        }
        ImGui::PopID();
    }
    cards.finish();
    for (const auto& [command, merge] : todo) (void)run(command, merge);
    return true;
}

void PlacedView::begin_frame() {
    if (m_to_pick && !m_state.ground_wait.waiting()) {
        const ToPick to = std::move(*m_to_pick);
        m_to_pick.reset();
        const PlacedKind* kind = m_state.placed.find(to.args.value("kind", ""));
        const std::optional<usize> index = kind != nullptr ? PlacedThings::index_of(*kind, to.args.value("name", "")) : std::nullopt;
        // (Not when it was dropped, something else was picked meanwhile, or a handle is held.)
        if (!m_dragging && to.was == m_state.placed_pick && to.entity == m_state.selected &&
            index && (!to.args.contains("part") || (kind->parts && kind->parts(*index).size() > to.parts))) {
            run("select_placed", to.args);
            m_parts_of.reset();
        }
    }
    if (!m_state.placed_pick) return;
    const std::optional<PlacedFound> found = m_state.selected == 0 ? picked_placed(m_state) : std::nullopt;
    if (!found) {
        m_state.placed_pick.reset();
        return;
    }
    if (!m_state.placed_pick->part || !found->kind->parts) {
        m_parts_of.reset();
        return;
    }
    const usize parts = found->kind->parts(found->index).size();
    // (Or past the last: picked and undone within one frame.)
    if (*m_state.placed_pick->part >= parts || (m_parts_of && *m_parts_of == *m_state.placed_pick && m_parts != parts)) m_state.placed_pick->part.reset();
    m_parts_of = *m_state.placed_pick;
    m_parts = parts;
}

void PlacedView::look_near(const EditorCamera& camera) {
    const double now = ImGui::GetTime();
    const std::vector<PlacedKind>& kinds = m_state.placed.kinds();
    if (kinds.data() != m_near_kinds || kinds.size() != m_near_kinds_count || m_near_scene != m_state.scene_generation || !m_state.placed_markers) {
        m_near.clear();
        m_near_at = -1.0;
        m_looking = false;
        m_near_kinds = kinds.data();
        m_near_kinds_count = kinds.size();
        m_near_scene = m_state.scene_generation;
    }
    if (!m_state.placed_markers) return;
    // Again when something changed, the view moved, or half a second went by (a use point may ride on something
    // that moves). Those a little out of reach count too, so that the view may move meanwhile.
    constexpr double k_slack = 25.0;
    if (!m_looking && (m_near_at < 0.0 || now - m_near_at > 0.5 || m_near_changes != m_commands.changes() || length(camera.position - m_near_from) > k_slack * 0.5)) {
        m_looking = true;
        m_look_kind = m_look_row = 0;
        m_gathered.clear();
        m_near_changes = m_commands.changes();
        m_near_from = camera.position;
    }
    if (!m_looking) return;
    for (usize left = 4096; left > 0 && m_look_kind < kinds.size();) {
        const PlacedKind& k = kinds[m_look_kind];
        const usize n = k.listed ? k.count() : 0;
        for (; m_look_row < n && left > 0; ++m_look_row, --left) {
            const PlacedRow row = k.row(m_look_row);
            if (!row.at) continue;
            const double d = length(*row.at - m_near_from);
            if (d <= k_marker_reach + k_slack) m_gathered.push_back({&k, m_look_row, std::nullopt, false, d, {}});
        }
        if (m_look_row >= n) {
            ++m_look_kind;
            m_look_row = 0;
        }
    }
    if (m_look_kind < kinds.size()) return;
    m_looking = false;
    m_near_at = now;
    if (m_gathered.size() > k_most_markers) {
        std::nth_element(m_gathered.begin(), m_gathered.begin() + k_most_markers, m_gathered.end(), [](const Marker& a, const Marker& b) { return a.distance < b.distance; });
        m_gathered.resize(k_most_markers);
    }
    m_near.swap(m_gathered);
}

void PlacedView::draw_viewport(ImVec2 view_min, ImVec2 view_max, bool over) {
    m_markers.clear();
    m_hovered.reset();
    const ImGuiIO& io = ImGui::GetIO();
    const float width = io.DisplaySize.x, height = io.DisplaySize.y;
    if (width <= 0.0f || height <= 0.0f) return;
    const EditorCamera& camera = m_state.camera;
    const std::optional<PlacedFound> picked = picked_placed(m_state);
    look_near(camera);
    for (const Marker& m : m_near) {
        if (m.index >= m.kind->count()) continue;
        const PlacedRow row = m.kind->row(m.index);
        if (!row.at) continue;
        const double d = length(*row.at - camera.position);
        if (d > k_marker_reach) continue;
        m_markers.push_back(m);
        m_markers.back().distance = d;
    }
    if (picked) {
        std::erase_if(m_markers, [&](const Marker& m) { return m.kind == picked->kind && m.index == picked->index; });
        if (const PlacedRow row = picked->kind->row(picked->index); row.at) m_markers.push_back({picked->kind, picked->index, std::nullopt, false, length(*row.at - camera.position), {}});
    }
    std::sort(m_markers.begin(), m_markers.end(), [](const Marker& a, const Marker& b) { return a.distance > b.distance; });
    // The picked one's points, over its own marker.
    if (picked && picked->kind->parts) {
        const std::vector<DVec3> parts = picked->kind->parts(picked->index);
        for (usize p = 0; p < parts.size(); ++p) {
            if (picked->kind->insert_part && (p + 1 < parts.size() || (picked->kind->closed && parts.size() > 2))) {
                if (const double d = length(after(parts, p) - camera.position); d <= k_marker_reach) m_markers.push_back({picked->kind, picked->index, p, true, d, {}});
            }
            if (const double d = length(parts[p] - camera.position); d <= k_marker_reach || p == m_state.placed_pick->part) m_markers.push_back({picked->kind, picked->index, p, false, d, {}});
        }
    }
    const float em = ImGui::GetFontSize();
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    draw->PushClipRect(view_min, view_max, true);
    // Where each is on the screen, and the one under the pointer (the nearest: the last).
    const float radius = em * 0.95f;
    const std::vector<DVec3> points = picked && picked->kind->parts ? picked->kind->parts(picked->index) : std::vector<DVec3>();
    for (Marker& m : m_markers) {
        const DVec3 at = m.between ? after(points, *m.part) : m.part ? (m_held && m_held_pick.part == m.part ? m_held->position : points[*m.part]) : *m.kind->row(m.index).at;
        const std::optional<WindowPoint> p = project_to_window(camera, at, width, height);
        m.at = p ? ImVec2(p->x, p->y) : ImVec2(-FLT_MAX, -FLT_MAX);
        const float dx = io.MousePos.x - m.at.x, dy = io.MousePos.y - m.at.y, r = m.part ? radius * 0.7f : radius;
        if (over && dx * dx + dy * dy <= r * r) m_hovered = m;
    }
    if (m_held && (!picked || !m_state.placed_pick || !(m_held_pick == *m_state.placed_pick))) m_held.reset(); // (another is picked now)
    const auto outline = [&](const PlacedKind& k, usize index, float alpha) {
        const bool held = m_held && picked && picked->kind == &k && picked->index == index && k.moving;
        if (!k.shape && !held) return;
        const ImU32 colour = ImGui::ColorConvertFloat4ToU32(to_imvec(k.hue, alpha));
        for (const auto& [a, b] : outline_of(held ? k.moving(index, m_held_pick.part, m_held->position) : k.shape(index))) world_line(draw, camera, a, b, width, height, colour, em * 0.12f);
    };
    if (m_hovered && !(picked && picked->kind == m_hovered->kind && picked->index == m_hovered->index)) outline(*m_hovered->kind, m_hovered->index, 0.45f);
    if (picked) outline(*picked->kind, picked->index, 0.95f);
    for (const Marker& m : m_markers) {
        if (m.at.x < view_min.x - em || m.at.y < view_min.y - em || m.at.x > view_max.x + em || m.at.y > view_max.y + em) continue;
        const bool is_picked = picked && picked->kind == m.kind && picked->index == m.index;
        const bool hot = m_hovered && m_hovered->kind == m.kind && m_hovered->index == m.index && m_hovered->part == m.part && m_hovered->between == m.between;
        const float fade = is_picked || hot ? 1.0f : static_cast<float>(std::clamp(1.2 - m.distance / k_marker_reach, 0.35, 0.9));
        if (m.between) {
            const ImU32 colour = ImGui::ColorConvertFloat4ToU32(to_imvec(m.kind->hue, hot ? 1.0f : 0.7f));
            const float arm = radius * 0.3f;
            draw->AddCircleFilled(m.at, radius * 0.45f, IM_COL32(20, 20, 24, 200));
            draw->AddLine(ImVec2(m.at.x - arm, m.at.y), ImVec2(m.at.x + arm, m.at.y), colour, em * 0.12f);
            draw->AddLine(ImVec2(m.at.x, m.at.y - arm), ImVec2(m.at.x, m.at.y + arm), colour, em * 0.12f);
            continue;
        }
        if (m.part) {
            const bool held = is_picked && m_state.placed_pick->part == m.part;
            draw->AddCircleFilled(m.at, radius * (hot || held ? 0.5f : 0.4f), ImGui::ColorConvertFloat4ToU32(to_imvec(held ? look().settings.accent : m.kind->hue)));
            draw->AddCircle(m.at, radius * (hot || held ? 0.5f : 0.4f), IM_COL32(15, 15, 18, 230), 0, em * 0.1f);
            continue;
        }
        // A dark disc with the kind's icon on it: read over any ground.
        const bool on = m.kind->row(m.index).on;
        draw->AddCircleFilled(m.at, radius, IM_COL32(20, 20, 24, static_cast<int>(210.0f * fade)));
        draw->AddCircle(m.at, radius, ImGui::ColorConvertFloat4ToU32(is_picked ? to_imvec(look().settings.accent) : to_imvec(m.kind->hue, fade * (on ? 1.0f : 0.4f))), 0,
                        em * (is_picked ? 0.16f : 0.09f));
        const ImVec2 size = ImGui::CalcTextSize(m.kind->icon);
        draw->AddText(ImVec2(m.at.x - size.x * 0.5f, m.at.y - size.y * 0.5f), ImGui::ColorConvertFloat4ToU32(to_imvec(m.kind->hue, fade * (on ? 1.0f : 0.4f))), m.kind->icon);
    }
    draw->PopClipRect();
    if (m_hovered && !m_dragging && ImGui::BeginTooltip()) {
        const PlacedRow row = m_hovered->kind->row(m_hovered->index);
        help_card(row.name, m_hovered->between ? std::string("Click to put another point here.") : m_hovered->part ? "Point " + std::to_string(*m_hovered->part + 1) + ". Click to move it." : m_hovered->kind->title + ". Click to pick it.", {});
        ImGui::EndTooltip();
    }
    if (picked) {
        draw_handle(*picked);
    } else {
        m_dragging = false;
    }
}

bool PlacedView::pick_marker(double than) {
    if (!m_hovered || m_hovered->distance > than) return false;
    const PlacedKind& k = *m_hovered->kind;
    if (m_hovered->index >= k.count()) return false;
    Json args{{"kind", k.kind}, {"name", k.row(m_hovered->index).name}};
    if (m_hovered->between) {
        const std::vector<DVec3> parts = k.parts(m_hovered->index);
        const usize p = *m_hovered->part;
        if (p >= parts.size() || (p + 1 == parts.size() && !k.closed) || !run(k.insert_part(m_hovered->index, p, after(parts, p)))) return true;
        args["part"] = p + 1; // (the new one, to drag at once)
        pick_made(std::move(args));
        return true;
    }
    if (m_hovered->part) args["part"] = *m_hovered->part;
    run("select_placed", args);
    return true;
}

bool PlacedView::pick_surface(ImVec2 mouse, double than) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.DisplaySize.x <= 0.0f || io.DisplaySize.y <= 0.0f) return false;
    const Ray ray{m_state.camera.position, camera_ray(m_state.camera, mouse.x, mouse.y, io.DisplaySize.x, io.DisplaySize.y)};
    const std::optional<PlacedClick> hit = hit_placed(m_state.placed, ray, than);
    if (!hit) return false;
    Json args{{"kind", hit->pick.kind}, {"name", hit->pick.name}};
    if (hit->pick.part) args["part"] = *hit->pick.part;
    run("select_placed", args);
    return true;
}

void PlacedView::draw_handle(const PlacedFound& found) {
    const PlacedKind& k = *found.kind;
    const ViewportTool& tool = m_state.tool;
    using Kind = ViewportTool::Kind;
    const std::optional<usize> part = m_state.placed_pick->part;
    std::optional<DVec3> at;
    if (k.movable && !k.movable(found.index)) {
        // (none of its own)
    } else if (k.parts) {
        if (part && k.move_part) {
            const std::vector<DVec3> parts = k.parts(found.index);
            if (*part < parts.size()) at = parts[*part];
        } else if (!part && k.move_all) {
            at = k.row(found.index).at;
        }
    } else if (k.moves) {
        at = k.row(found.index).at;
    }
    const bool can = tool.kind == Kind::position || (!k.parts && ((tool.kind == Kind::rotation && k.turns) || (tool.kind == Kind::scale && k.sizes)));
    if (!at || !can || m_state.mouse_tool_active()) {
        m_dragging = false;
        m_held.reset();
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    ImGuizmo::SetDrawlist(ImGui::GetBackgroundDrawList());
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetRect(0.0f, 0.0f, io.DisplaySize.x, io.DisplaySize.y);
    ImGuizmo::Enable(ImGuizmo::IsUsing() || (!ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !ImGui::IsMouseDown(ImGuiMouseButton_Right)));
    const Json& fields = fields_of(found);
    const float yaw = fields.contains("yaw") && fields["yaw"].is_number() ? fields["yaw"].get<float>() : 0.0f;
    Vec3 size{1.0f, 1.0f, 1.0f};
    if (const auto s = fields.find("size"); k.sizes && s != fields.end() && s->is_array() && s->size() == 3) {
        size = {(*s)[0].get<float>(), (*s)[1].get<float>(), (*s)[2].get<float>()};
    }
    world::Transform t;
    t.position = *at;
    t.rotation = quat_from_euler({0.0f, yaw, 0.0f});
    // (A ball or a ring has one width, its x: its handle starts from that on all sides.)
    const PlacedShape::Form form = k.shape ? k.shape(found.index).form : PlacedShape::Form::none;
    const bool round = form == PlacedShape::Form::ball || form == PlacedShape::Form::ring;
    if (tool.kind == Kind::scale) t.scale = round ? Vec3{size.x, size.x, size.x} : size;
    if (m_held) t = *m_held;
    const Mat4 view = handle_view(m_state.camera);
    const Mat4 projection = handle_projection(m_state.camera, io.DisplaySize.x / io.DisplaySize.y);
    Mat4 model = handle_matrix(t, m_state.camera.position);
    const ImGuizmo::OPERATION operation = tool.kind == Kind::position ? ImGuizmo::TRANSLATE : tool.kind == Kind::rotation ? ImGuizmo::ROTATE_Y : ImGuizmo::SCALE;
    const bool snapping = tool.snap != io.KeyCtrl;
    const float step = tool.kind == Kind::position ? tool.snap_position : tool.kind == Kind::rotation ? tool.snap_rotation : tool.snap_scale;
    const float snap[3] = {step, step, step};
    const bool changed = ImGuizmo::Manipulate(view.m, projection.m, operation, tool.local || tool.kind == Kind::scale ? ImGuizmo::LOCAL : ImGuizmo::WORLD, model.m, nullptr,
                                              snapping ? snap : nullptr);
    const bool using_now = ImGuizmo::IsUsing();
    if (using_now && !m_dragging) {
        ++m_drag;
        m_size_from = t.scale;
    }
    m_dragging = using_now;
    if (changed) {
        world::Transform to = transform_from_handle(model, m_state.camera.position);
        if (tool.kind == Kind::scale && round) to.scale = sized_alike(m_size_from, to.scale);
        if (!k.on_release) {
            (void)run(handle_command(found, *at, to), k_drag_groups | m_drag);
            return;
        }
        m_held = to;
        m_held_pick = *m_state.placed_pick;
    }
    if (m_held && !using_now) {
        const PlacedCommand command = handle_command(found, *at, *m_held);
        m_held.reset();
        (void)run(command, k_drag_groups | m_drag);
    }
}

PlacedCommand PlacedView::handle_command(const PlacedFound& found, const DVec3& from, const world::Transform& to) const {
    using Kind = ViewportTool::Kind;
    const PlacedKind& k = *found.kind;
    const ViewportTool& tool = m_state.tool;
    const std::optional<usize> part = m_state.placed_pick->part;
    const std::string& name = m_state.placed_pick->name;
    PlacedCommand command;
    if (tool.kind == Kind::position) {
        if (part && k.move_part) {
            command = k.move_part(found.index, *part, to.position);
        } else if (k.parts) {
            command = k.move_all(found.index, to.position - from);
        } else {
            const DVec3 p = k.local ? k.local(found.index, to.position) : to.position;
            command = PlacedThings::change(k, name, "position", Json::array({p.x, p.y, p.z}));
        }
    } else if (tool.kind == Kind::rotation) {
        command = PlacedThings::change(k, name, "yaw", euler_from_quat(to.rotation).yaw);
    } else {
        command = PlacedThings::change(k, name, "size", Json::array({std::max(to.scale.x, 0.011f), std::max(to.scale.y, 0.011f), std::max(to.scale.z, 0.011f)}));
    }
    return command;
}

} // namespace giant::editor
