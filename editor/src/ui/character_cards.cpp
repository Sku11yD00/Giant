#include "character_cards.h"

#include "../animation_state.h"
#include "../details_cards.h"
#include "../editor_commands.h"
#include "../growth_state.h"
#include "../material_maps.h"
#include "../physics_state.h"
#include "cards.h"
#include "icons.h"
#include "look.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

namespace giant::editor {

using ai::Json;

const char* look_key(CharacterLook look) {
    switch (look) {
    case CharacterLook::skin: return "skin";
    case CharacterLook::eye: return "eye";
    case CharacterLook::hair_cards: break;
    }
    return "hair_cards";
}

namespace {

bool has_look(const world::Material& m, CharacterLook look) {
    switch (look) {
    case CharacterLook::skin: return m.skin.has_value();
    case CharacterLook::eye: return m.eye.has_value();
    case CharacterLook::hair_cards: break;
    }
    return m.hair_cards.has_value();
}

// (`m` null, or not of the kind: the kind's defaults.)
Json look_json(const world::Material* m, CharacterLook look) {
    switch (look) {
    case CharacterLook::skin: return skin_json(m != nullptr && m->skin ? *m->skin : world::SkinLook{});
    case CharacterLook::eye: return eye_json(m != nullptr && m->eye ? *m->eye : world::EyeLook{});
    case CharacterLook::hair_cards: break;
    }
    return hair_cards_json(m != nullptr && m->hair_cards ? *m->hair_cards : world::HairCardLook{});
}

// "shine.cavity": the shine's cavity; null when it is not there (a value left at its default).
const Json* field_of(const Json& look, std::string_view field) {
    const usize dot = field.find('.');
    const auto it = look.find(std::string(field.substr(0, dot)));
    if (it == look.end()) return nullptr;
    if (dot == std::string_view::npos) return &*it;
    const auto in = it->find(std::string(field.substr(dot + 1)));
    return in != it->end() ? &*in : nullptr;
}

// A look's fields left out of its json are at their defaults: read from here then.
const Json& defaults_of(CharacterLook look) {
    static const Json skin = look_json(nullptr, CharacterLook::skin);
    static const Json eye = look_json(nullptr, CharacterLook::eye);
    static const Json hair = [] {
        Json j = look_json(nullptr, CharacterLook::hair_cards);
        const world::HairCardLook d;
        j["recolor"] = d.recolor;
        j["root_tip"] = d.root_tip;
        j["id_shift_dark"] = d.id_shift_dark;
        j["id_shift_light"] = d.id_shift_light;
        j["root_color"] = {d.root_color.x, d.root_color.y, d.root_color.z};
        j["tip_color"] = {d.tip_color.x, d.tip_color.y, d.tip_color.z};
        return j;
    }();
    return look == CharacterLook::skin ? skin : look == CharacterLook::eye ? eye : hair;
}

} // namespace

std::vector<CharacterPart> character_parts(const world::Entity& e, const MeshLibrary::Mesh* mesh, CharacterLook look) {
    std::vector<CharacterPart> out;
    const auto file_look = [look](const std::optional<world::Material>& m) {
        return m && has_look(*m, look) ? &*m : nullptr;
    };
    if (has_look(e.material, look)) {
        CharacterPart p;
        p.own = true;
        p.now = &e.material;
        if (mesh != nullptr) {
            p.file = file_look(mesh->material);
            if (!mesh->parts.empty()) p.name = mesh->parts.front().name;
        }
        out.push_back(std::move(p));
    }
    for (usize i = 1; mesh != nullptr && i < mesh->parts.size(); ++i) {
        const MeshLibrary::Part& part = mesh->parts[i];
        const auto own = std::find_if(e.parts.begin(), e.parts.end(), [&](const world::PartLook& l) { return l.name == part.name; });
        const world::Material* now = own != e.parts.end() ? &own->material : !part.hidden && part.material ? &*part.material : nullptr;
        if (now == nullptr || !has_look(*now, look)) continue;
        out.push_back({part.name, false, now, file_look(part.material)});
    }
    return out;
}

Json look_now(const CharacterPart& part, CharacterLook look) { return look_json(part.now, look); }
Json look_automatic(const CharacterPart& part, CharacterLook look) { return look_json(part.file, look); }

Json look_edit(std::span<const CharacterPart> parts, CharacterLook look, std::string_view field, const std::optional<Json>& value) {
    Json out = Json::object();
    const char* const key = look_key(look);
    const usize dot = field.find('.');
    for (const CharacterPart& part : parts) {
        Json to;
        if (value) {
            to = *value;
        } else {
            const Json automatic = look_automatic(part, look);
            const Json* v = field_of(automatic, field);
            if (v == nullptr) v = field_of(defaults_of(look), field);
            if (v == nullptr) continue; // (neither has it: nothing to put back)
            to = *v;
        }
        Json set = Json::object();
        if (dot == std::string_view::npos) set[std::string(field)] = std::move(to);
        else set[std::string(field.substr(0, dot))][std::string(field.substr(dot + 1))] = std::move(to);
        if (part.own) out[key] = std::move(set);
        else out["parts"][part.name][key] = std::move(set);
    }
    return out;
}

bool has_jiggle(const MeshLibrary::Mesh& mesh) {
    if (mesh.skinned == nullptr) return false;
    const std::vector<std::string>& joints = mesh.skinned->skeleton.names;
    return !mesh.skinned->soft_parts.empty() ||
           std::any_of(joints.begin(), joints.end(), [](const std::string& name) { return jiggle_joint_name(name); });
}

bool shown_shape(std::string_view name) {
    return !name.empty() && !name.starts_with(geometry::k_soft_morph_prefix) && !name.starts_with(geometry::k_swell_morph_prefix);
}

namespace {

enum class Kind : u8 { number, whole, color };

// A setting of a look: its field in set_entity, and how its control shows it.
struct Setting {
    const char* field;
    const char* label;
    float min = 0.0f;
    float max = 1.0f;
    const char* format = "%.2f";
    const char* about = "";
    float shown = 1.0f; // times the field's value (metres shown in millimetres: 1000)
    Kind kind = Kind::number;
    bool more = false;  // under "More"
    const char* needs = nullptr; // shown only when the look has this field (a map it works through)
};

constexpr std::array k_skin{
    Setting{"scatter", "Light spread", 0.5f, 100.0f, "%.1f mm", "How far light travels under the skin before it comes out again, red furthest.", 1000.0f},
    Setting{"strength", "Softness", 0.0f, 1.0f, "%.2f", "How much of the light on it spreads: 0 is hard, like painted plastic."},
    Setting{"transmission", "Light through thin parts", 0.0f, 1.0f, "%.2f", "How much light from behind glows red through ears and fingers."},
    Setting{"gloss", "Gloss", 0.0f, 1.0f, "%.2f", "How glossy it is, of what its roughness map says. Lower is more matte."},
    Setting{"lobe_mix", "Broad shine", 0.0f, 1.0f, "%.2f", "How much of the highlight is the wide, soft one."},
    Setting{"detail_strength", "Pores", 0.0f, 1.0f, "%.2f", "How deep the fine pores and wrinkles are.", 1.0f, Kind::number, false, "detail_normal"},
    Setting{"shine.cavity", "Dull pores", 0.0f, 1.0f, "%.2f", "How much less the pores and creases shine than the skin between them.", 1.0f,
            Kind::number, false, "shine.cavity_map"},
    Setting{"detail_tiling", "Pore size", 1.0f, 256.0f, "%.0f times", "How many times the pore map repeats: more is finer.", 1.0f, Kind::number, true,
            "detail_normal"},
    Setting{"displacement_depth", "Relief depth", 0.0f, 50.0f, "%.2f mm", "How deep the skin's relief is close up, at her own size.", 1000.0f,
            Kind::number, true, "displacement"},
    Setting{"relief_levels", "Relief detail", 0.0f, 6.0f, "%.0f", "How finely the skin is cut near the camera; 0 is none.", 1.0f, Kind::whole, true},
};

constexpr std::array k_eye{
    Setting{"iris_radius", "Iris size", 0.02f, 0.5f, "%.3f", "The iris's radius, of the eye's picture."},
    Setting{"iris_brightness", "Iris brightness", 0.0f, 2.0f, "%.2f", "How bright the iris is drawn."},
    Setting{"iris_color", "Iris colour", 0.0f, 1.0f, "", "The drawn iris's colour.", 1.0f, Kind::color},
    Setting{"pupil_radius", "Pupil size", 0.0f, 0.95f, "%.2f", "The drawn pupil's radius, of the iris's."},
    Setting{"white_brightness", "White brightness", 0.0f, 2.0f, "%.2f", "How bright the white is drawn."},
    Setting{"limbal_darkness", "Iris edge darkness", 0.0f, 1.0f, "%.2f", "How dark the ring round the iris is."},
    Setting{"lid_shade", "Lid shade", 0.0f, 1.0f, "%.2f", "How far the upper lid shades the eye under it."},
    Setting{"shade", "Corner shade", 0.0f, 1.0f, "%.2f", "How much darker the white gets toward its corners."},
    Setting{"cornea_roughness", "Wet shine width", 0.045f, 1.0f, "%.3f", "Low is a small sharp glint, high a wide dull one."},
    Setting{"bulge", "Cornea bulge", 0.0f, 1.0f, "%.2f", "How far the clear front of the eye bulges.", 1.0f, Kind::number, true},
    Setting{"iris_depth", "Iris depth", 0.0f, 0.45f, "%.2f", "How far the iris lies behind it.", 1.0f, Kind::number, true},
    Setting{"limbal", "Iris edge width", 0.0f, 0.5f, "%.2f", "The dark ring's width, of the iris.", 1.0f, Kind::number, true},
    Setting{"limbal_from", "Edge fade start", 0.0f, 4.0f, "%.2f", "Where the iris starts to darken, of its radius.", 1.0f, Kind::number, true},
    Setting{"limbal_to", "Edge fade end", 0.0f, 4.0f, "%.2f", "Where it is darkest; 0 draws the ring instead.", 1.0f, Kind::number, true},
    Setting{"white_from", "White blend start", 0.0f, 4.0f, "%.2f", "Where a painted iris starts to give way to the white.", 1.0f, Kind::number, true},
    Setting{"white_to", "White blend end", 0.0f, 4.0f, "%.2f", "Where it has; 0 leaves it as painted.", 1.0f, Kind::number, true},
    Setting{"white_color", "White blend colour", 0.0f, 1.0f, "", "The white a painted iris gives way to.", 1.0f, Kind::color, true},
    Setting{"shade_from", "Corner shade start", 0.0f, 1.0f, "%.3f", "Where the corner shade starts, from the eye's middle.", 1.0f, Kind::number, true},
    Setting{"shade_to", "Corner shade end", 0.0f, 1.0f, "%.3f", "Where it is whole; 0 goes by the iris.", 1.0f, Kind::number, true},
    Setting{"shade_color", "Corner shade colour", 0.0f, 1.0f, "", "What the corners darken toward.", 1.0f, Kind::color, true},
    Setting{"lid_from", "Lid shade start", -1.0f, 1.0f, "%.3f", "Where the lid's shade starts, up from the eye's middle.", 1.0f, Kind::number, true},
    Setting{"lid_to", "Lid shade end", -1.0f, 1.0f, "%.3f", "Where it is whole.", 1.0f, Kind::number, true},
    Setting{"lid_color", "Lid shade colour", 0.0f, 1.0f, "", "What the lid's shade darkens toward.", 1.0f, Kind::color, true},
    Setting{"lid_angle", "Lid direction", -180.0f, 180.0f, "%.0f deg", "Which way the upper lid lies in the eye's picture.", 1.0f, Kind::number, true},
};

constexpr std::array k_hair{
    Setting{"shine", "Shine", 0.0f, 4.0f, "%.2f", "The white highlight across the strands."},
    Setting{"second_shine", "Coloured shine", 0.0f, 4.0f, "%.2f", "The wider highlight in the hair's own colour."},
    Setting{"backlight", "Light from behind", 0.0f, 1.0f, "%.2f", "How much light glows through it."},
    Setting{"root_darkness", "Dark roots", 0.0f, 1.0f, "%.2f", "How much darker the roots are."},
    Setting{"variation", "Strand variety", 0.0f, 1.0f, "%.2f", "How much the strands differ from each other."},
    Setting{"recolor", "Recolour", 0.0f, 1.0f, "%.2f", "How much of the painted colour gives way to the two below."},
    Setting{"root_color", "Root colour", 0.0f, 1.0f, "", "The roots' colour, by Recolour.", 1.0f, Kind::color},
    Setting{"tip_color", "Tip colour", 0.0f, 1.0f, "", "The tips' colour, by Recolour.", 1.0f, Kind::color},
    Setting{"depth_shade", "Depth shade", 0.0f, 1.0f, "%.2f", "How much darker the deep strands are.", 1.0f, Kind::number, true},
    Setting{"shift", "Highlight shift", -0.5f, 0.5f, "%.2f", "How far the highlights sit from each other, root to tip.", 1.0f, Kind::number, true},
    Setting{"strands", "Strands across", 1.0f, 1024.0f, "%.0f", "Strands across the whole picture.", 1.0f, Kind::number, true},
    Setting{"root_tip", "Root to tip blend", 0.0f, 1.0f, "%.2f", "How much of the new colour is the root and tip blend.", 1.0f, Kind::number, true},
    Setting{"id_shift_dark", "Dark strands' shift", -0.5f, 0.5f, "%.2f", "How far the dark strands' highlights move.", 1.0f, Kind::number, true, "id_map"},
    Setting{"id_shift_light", "Light strands' shift", -0.5f, 0.5f, "%.2f", "How far the light strands' highlights move.", 1.0f, Kind::number, true, "id_map"},
};

// What the cards keep between frames: which part each look's card shows, the shapes' search, the growth asked.
struct CharacterCardsState {
    std::array<std::string, 3> part{}; // by CharacterLook: a part's name; "" for all of them
    std::array<char, 64> find{};
    bool only_changed = false;
    float grow_to = 2.0f;
    float grow_seconds = 8.0f;
};

// The part chosen in a combo ("All N" first when there are several): the parts a control changes.
std::span<const CharacterPart> choose_part(const char* what, const std::vector<CharacterPart>& parts, std::string& chosen) {
    if (parts.size() < 2) return parts;
    usize at = parts.size();
    for (usize i = 0; i < parts.size(); ++i) {
        if (parts[i].name == chosen) at = i;
    }
    char all[48];
    std::snprintf(all, sizeof all, "All %zu", parts.size());
    if (ImGui::BeginCombo(what, at < parts.size() ? parts[at].name.c_str() : all)) {
        if (ImGui::Selectable(all, at == parts.size())) {
            chosen.clear();
            at = parts.size();
        }
        for (usize i = 0; i < parts.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(parts[i].name.c_str(), at == i)) {
                chosen = parts[i].name;
                at = i;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    item_help("Which part the settings below change. All of them: each setting shows the first one's value, and a "
              "change goes to every one, in one undo step.");
    return at < parts.size() ? std::span<const CharacterPart>(parts).subspan(at, 1) : std::span<const CharacterPart>(parts);
}

void send(const world::Entity& e, DetailsEdit& edit, Json args) {
    if (args.empty()) return;
    args["id"] = e.id;
    edit.run("set_entity", std::move(args));
}

// The parts shown, each with its look now and its file's, read once a frame.
struct Shown {
    std::span<const CharacterPart> parts;
    CharacterLook look;
    std::vector<Json> now, automatic;
    Shown(std::span<const CharacterPart> of, CharacterLook kind) : parts(of), look(kind) {
        for (const CharacterPart& p : of) {
            now.push_back(look_now(p, kind));
            automatic.push_back(look_automatic(p, kind));
        }
    }
    // A field's value in one of those; null where it means nothing (a shine it does not have).
    const Json* value(const Json& from, const char* field) const {
        const Json* v = field_of(from, field);
        return v != nullptr ? v : field_of(defaults_of(look), field);
    }
    // Any part's is not its file's (all of them shown: the dot is there though the first's is).
    bool differs(const char* field) const {
        for (usize i = 0; i < parts.size(); ++i) {
            const Json* const a = value(now[i], field);
            const Json* const b = value(automatic[i], field);
            if (a != nullptr && b != nullptr && *a != *b) return true;
        }
        return false;
    }
};

void draw_setting(const world::Entity& e, DetailsEdit& edit, const Shown& of, const Setting& s) {
    if (s.needs != nullptr && field_of(of.now.front(), s.needs) == nullptr) return;
    const Json* const at = of.value(of.now.front(), s.field);
    if (at == nullptr) return;
    const Json* own = of.value(of.automatic.front(), s.field);
    if (own == nullptr) own = at; // (the file's look has none: nothing to go back to)
    const bool differs = of.differs(s.field);
    if (s.kind == Kind::color) {
        if (Cards::reset_dot(differs, s.label, "Chosen by hand. Click the dot to put the file's back (one undo step).")) {
            send(e, edit, look_edit(of.parts, of.look, s.field, std::nullopt));
        }
        float c[3] = {(*at)[0].get<float>(), (*at)[1].get<float>(), (*at)[2].get<float>()};
        room_for_numbers(s.label);
        if (ImGui::ColorEdit3(s.label, c, ImGuiColorEditFlags_Float)) {
            for (float& v : c) v = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
            send(e, edit, look_edit(of.parts, of.look, s.field, Json::array({c[0], c[1], c[2]})));
        }
        item_help(s.label, s.about);
        return;
    }
    const AutoEdit<float> out = Cards::auto_float(s.label, own->get<float>() * s.shown, differs ? std::optional<float>(at->get<float>() * s.shown) : std::nullopt,
                                                  s.min, s.max, s.format, s.about);
    if (!out.changed) return;
    std::optional<Json> to;
    if (out.value) {
        const double unit = static_cast<double>(s.shown);
        const double v = std::clamp(static_cast<double>(*out.value), static_cast<double>(s.min), static_cast<double>(s.max));
        if (s.kind == Kind::whole) to = static_cast<int>(std::lround(v));
        else to = v / unit;
    }
    send(e, edit, look_edit(of.parts, of.look, s.field, to));
}

void draw_settings(const world::Entity& e, DetailsEdit& edit, std::span<const CharacterPart> parts, CharacterLook look,
                   std::span<const Setting> settings) {
    const Shown of(parts, look);
    // (A drawn iris's colour and pupil do nothing on an eye whose picture has them.)
    const bool painted = look == CharacterLook::eye && of.now.front().value("painted", false);
    const auto skipped = [&](const Setting& s) {
        return painted && (std::string_view(s.field) == "iris_color" || std::string_view(s.field) == "pupil_radius");
    };
    for (const Setting& s : settings) {
        if (!s.more && !skipped(s)) draw_setting(e, edit, of, s);
    }
    if (!ImGui::TreeNodeEx("More", ImGuiTreeNodeFlags_NoTreePushOnOpen)) return;
    for (const Setting& s : settings) {
        if (s.more && !skipped(s)) draw_setting(e, edit, of, s);
    }
}

// What each channel of an area mask is, by how Character Creator names its file.
const char* area_name(std::string_view mask, usize channel) {
    static constexpr const char* face[4] = {"Nose", "Around the mouth", "Upper lids", "Inner lids"};
    static constexpr const char* front[4] = {"Cheeks", "Forehead", "Upper lip", "Chin"};
    static constexpr const char* side[4] = {"Neck", "Ears", nullptr, nullptr};
    static constexpr const char* plain[4] = {"Red area", "Green area", "Blue area", "Alpha area"};
    const usize slash = mask.find_last_of("/\\");
    const std::string_view name = slash == std::string_view::npos ? mask : mask.substr(slash + 1);
    const auto has = [&name](const char* what) { return name.find(what) != std::string_view::npos; };
    if (has("NMUIL")) return face[channel];
    if (has("CFULC")) return front[channel];
    if (has("ENMask")) return side[channel];
    return plain[channel];
}

// One part's shine by area: the mask's four channels, each times the skin's smoothness.
void draw_areas(const world::Entity& e, DetailsEdit& edit, std::span<const CharacterPart> parts) {
    const world::SkinShine& shine = parts.front().now->skin->shine;
    if (shine.areas.empty() || !ImGui::TreeNodeEx("Shine by area", ImGuiTreeNodeFlags_NoTreePushOnOpen)) return;
    if (parts.size() > 1) {
        ImGui::TextDisabled("Pick one part above: each has areas of its own.");
        return;
    }
    const world::SkinShine* const file = parts.front().file != nullptr ? &parts.front().file->skin->shine : nullptr;
    for (usize i = 0; i < shine.areas.size(); ++i) {
        const world::SkinShineArea& area = shine.areas[i];
        const bool known = file != nullptr && i < file->areas.size() && file->areas[i].mask == area.mask;
        ImGui::PushID(static_cast<int>(i));
        for (usize c = 0; c < 4; ++c) {
            const char* const name = area_name(area.mask, c);
            if (name == nullptr) continue;
            const float own = known ? file->areas[i].gloss[c] : 1.0f;
            const AutoEdit<float> out = Cards::auto_float(name, own, area.gloss[c] != own ? std::optional<float>(area.gloss[c]) : std::nullopt, 0.0f, 2.0f,
                                                          "%.2f", "How smooth this area is, times the rest of the skin: over 1 shines more.");
            if (!out.changed) continue;
            world::SkinLook to = *parts.front().now->skin;
            to.shine.areas[i].gloss[c] = out.value.value_or(own);
            send(e, edit, look_edit(parts, CharacterLook::skin, "shine.areas", skin_json(to)["shine"]["areas"]));
        }
        ImGui::PopID();
    }
}

// The pictures a part's look works through, by name: what came in with the character.
void draw_maps(const Json& now, std::span<const std::pair<const char*, const char*>> maps) {
    if (!ImGui::TreeNodeEx("Pictures", ImGuiTreeNodeFlags_NoTreePushOnOpen)) return;
    for (const auto& [field, label] : maps) {
        const Json* const v = field_of(now, field);
        const std::string path = v != nullptr && v->is_string() ? v->get<std::string>() : std::string();
        const usize slash = path.find_last_of("/\\");
        ImGui::TextDisabled("%s: %s", label, path.empty() ? "none" : path.c_str() + (slash == std::string::npos ? 0 : slash + 1));
        if (!path.empty()) item_note(path);
    }
}

const MeshLibrary::Mesh* mesh_of(const EditorState& state, const world::Entity& e) {
    return e.shape == world::Shape::mesh && state.meshes != nullptr ? state.meshes->find_normalized(e.mesh) : nullptr;
}
const MeshLibrary::Mesh* skinned_of(const EditorState& state, const world::Entity& e) {
    const MeshLibrary::Mesh* mesh = mesh_of(state, e);
    return mesh != nullptr && mesh->skinned != nullptr ? mesh : nullptr;
}

std::vector<std::string> labels_of(std::initializer_list<std::span<const Setting>> lists, std::initializer_list<const char*> more = {}) {
    std::vector<std::string> out;
    for (const auto& list : lists) {
        for (const Setting& s : list) out.emplace_back(s.label);
    }
    for (const char* m : more) out.emplace_back(m);
    return out;
}

void draw_skin(EditorState& state, CharacterCardsState& keep, const world::Entity& e, DetailsEdit& edit) {
    const std::vector<CharacterPart> all = character_parts(e, mesh_of(state, e), CharacterLook::skin);
    if (all.empty()) return;
    const auto parts = choose_part("Part", all, keep.part[0]);
    draw_settings(e, edit, parts, CharacterLook::skin, k_skin);
    draw_areas(e, edit, parts);
    static constexpr std::array<std::pair<const char*, const char*>, 5> maps{{{"detail_normal", "Pores"},
                                                                              {"transmission_map", "Thin parts"},
                                                                              {"shine.mask", "Shine"},
                                                                              {"shine.cavity_map", "Pore shine"},
                                                                              {"displacement", "Relief"}}};
    draw_maps(look_now(parts.front(), CharacterLook::skin), maps);
}

void draw_eyes_and_hair(EditorState& state, CharacterCardsState& keep, const world::Entity& e, DetailsEdit& edit) {
    const MeshLibrary::Mesh* const mesh = mesh_of(state, e);
    if (const std::vector<CharacterPart> eyes = character_parts(e, mesh, CharacterLook::eye); !eyes.empty()) {
        ImGui::PushID("eyes");
        ImGui::SeparatorText("Eyes");
        draw_settings(e, edit, choose_part("Eye", eyes, keep.part[1]), CharacterLook::eye, k_eye);
        ImGui::PopID();
    }
    if (const std::vector<CharacterPart> hair = character_parts(e, mesh, CharacterLook::hair_cards); !hair.empty()) {
        ImGui::PushID("hair");
        ImGui::SeparatorText("Hair cards, brows and lashes");
        const auto parts = choose_part("Part", hair, keep.part[2]);
        draw_settings(e, edit, parts, CharacterLook::hair_cards, k_hair);
        static constexpr std::array<std::pair<const char*, const char*>, 3> maps{{{"flow_map", "Strand direction"},
                                                                                  {"root_map", "Root to tip"},
                                                                                  {"id_map", "Strand numbers"}}};
        draw_maps(look_now(parts.front(), CharacterLook::hair_cards), maps);
        ImGui::PopID();
    }
}

bool found(std::string_view name, std::string_view words) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    return std::search(name.begin(), name.end(), words.begin(), words.end(),
                       [&](char a, char b) { return lower(a) == lower(b); }) != name.end() || words.empty();
}

void draw_shapes(EditorState& state, CharacterCardsState& keep, const world::Entity& e, DetailsEdit& edit) {
    const MeshLibrary::Mesh* const mesh = skinned_of(state, e);
    if (mesh == nullptr) return;
    const std::vector<geometry::MorphTarget>& targets = mesh->skinned->clusters().morphs;
    const auto own_of = [&e](const std::string& name) -> const world::ShapeWeight* {
        const auto at = std::lower_bound(e.character.shapes.begin(), e.character.shapes.end(), name,
                                         [](const world::ShapeWeight& s, const std::string& n) { return s.name < n; });
        return at != e.character.shapes.end() && at->name == name ? &*at : nullptr;
    };
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##find_shape", "Find a shape: smile, jaw, nose", keep.find.data(), keep.find.size(), ImGuiInputTextFlags_EscapeClearsAll);
    ImGui::Checkbox("Only those set", &keep.only_changed);
    item_help("Lists only the shapes set by hand on this character.");
    beside(button_width("Let all go"));
    ImGui::BeginDisabled(e.character.shapes.empty());
    if (ImGui::SmallButton("Let all go")) edit.set("character", {{"clear_shapes", true}});
    ImGui::EndDisabled();
    item_help("Every shape goes back to what the animation gives (one undo step).");
    // (Those listed, then drawn in a box of their own height: a face has hundreds.)
    std::vector<usize> listed;
    for (usize t = 0; t < targets.size(); ++t) {
        if (!shown_shape(targets[t].name) || !found(targets[t].name, keep.find.data())) continue;
        if (keep.only_changed && own_of(targets[t].name) == nullptr) continue;
        listed.push_back(t);
    }
    if (listed.empty()) {
        ImGui::TextDisabled(keep.only_changed ? "None set by hand." : "No shape by that name.");
        return;
    }
    // (No child window: the reset dots stand in the card's margin. A page at a time instead.)
    constexpr usize k_page = 24;
    const usize pages = (listed.size() + k_page - 1) / k_page;
    int page = std::clamp(ImGui::GetStateStorage()->GetInt(ImGui::GetID("page"), 0), 0, static_cast<int>(pages) - 1);
    if (pages > 1) {
        ImGui::BeginDisabled(page == 0);
        if (ImGui::SmallButton("Previous")) --page;
        ImGui::EndDisabled();
        beside(button_width("Next"));
        ImGui::BeginDisabled(page + 1 >= static_cast<int>(pages));
        if (ImGui::SmallButton("Next")) ++page;
        ImGui::EndDisabled();
        char of[64];
        std::snprintf(of, sizeof of, "%d of %zu (%zu shapes)", page + 1, pages, listed.size());
        beside(ImGui::CalcTextSize(of).x);
        ImGui::TextDisabled("%s", of);
        page = std::clamp(page, 0, static_cast<int>(pages) - 1);
    }
    ImGui::GetStateStorage()->SetInt(ImGui::GetID("page"), page);
    const AnimationState::Animated* const posed = state.animation != nullptr ? state.animation->find(e.id) : nullptr;
    const usize first = static_cast<usize>(page) * k_page;
    for (usize i = first; i < std::min(listed.size(), first + k_page); ++i) {
        const usize t = listed[i];
        const std::string& name = targets[t].name;
        const world::ShapeWeight* const own = own_of(name);
        // (Not its own: as its animation has it now.)
        const float now = own == nullptr && posed != nullptr && posed->mesh == mesh && t < posed->morphs.size() ? posed->morphs[t] : targets[t].weight;
        const AutoEdit<float> out = Cards::auto_float(name, now, own != nullptr ? std::optional<float>(own->weight) : std::nullopt, -1.0f, 1.0f, "%.2f",
                                                      "0 is off, 1 the whole shape, below 0 its opposite. Kept while she moves; a line she says and a "
                                                      "cutscene's own shapes go over it.");
        if (!out.changed) continue;
        Json shapes = Json::object();
        shapes[name] = out.value ? Json(*out.value) : Json(nullptr);
        edit.set("character", Json{{"shapes", std::move(shapes)}});
    }
}

void draw_jiggle(EditorState& state, CharacterCardsState& keep, const world::Entity& e, DetailsEdit& edit) {
    const MeshLibrary::Mesh* const mesh = skinned_of(state, e);
    if (mesh == nullptr) return;
    if (has_jiggle(*mesh) && state.animation != nullptr) {
        ImGui::SeparatorText("Jiggle");
        const JiggleSettings all = state.animation->jiggle_settings;
        const world::EntityCharacter& own = e.character;
        const auto send_own = [&edit](const char* key, const auto& changed) {
            if (changed.changed) edit.set("character", Json{{key, changed.value ? Json(*changed.value) : Json(nullptr)}});
        };
        send_own("jiggle", Cards::auto_check("Soft parts move", all.on, own.jiggle, "Breasts, buttocks, belly and thighs lag behind the body and spring back."));
        send_own("jiggle_amount", Cards::auto_float("How far", all.amount, own.jiggle_amount, 0.0f, 3.0f, "%.2f", "Times how far they stray, at any size."));
        send_own("jiggle_hz", Cards::auto_float("Bounce speed", all.hz, own.jiggle_hz, 0.5f, 8.0f, "%.1f a second",
                                                "Swings a second at a person's size; a giant's are slower by herself."));
        send_own("jiggle_damping", Cards::auto_float("Settles", all.damping, own.jiggle_damping, 0.05f, 1.0f, "%.2f",
                                                     "How soon they come to rest: 1 does not bounce at all."));
        if (!all.on) ImGui::TextDisabled("Jiggle is off for everyone now.");
    }
    if (state.growth == nullptr) return;
    ImGui::SeparatorText("Growth");
    const bool running = state.physics != nullptr && state.physics->simulating();
    ImGui::Text("Size now: %.2f times", static_cast<double>(state.growth->size(e.id)));
    ImGui::DragFloat("Grow to", &keep.grow_to, std::max(0.01f, keep.grow_to * 0.01f), GrowthState::k_least_size, GrowthState::k_most_size, "%.2f times",
                     ImGuiSliderFlags_AlwaysClamp);
    item_help("Times the size the scene gives her.");
    ImGui::DragFloat("Over", &keep.grow_seconds, 0.1f, 0.0f, 3600.0f, "%.1f s", ImGuiSliderFlags_AlwaysClamp);
    item_help("How long it takes; 0 is at once.");
    ImGui::BeginDisabled(!running);
    if (ImGui::Button("Grow")) edit.run("grow", {{"id", e.id}, {"size", keep.grow_to}, {"seconds", keep.grow_seconds}});
    beside(button_width("Pulse"));
    if (ImGui::Button("Pulse")) edit.run("growth_pulse", {{"id", e.id}});
    const bool grown = state.growth->find(e.id) != nullptr;
    beside(button_width("Stop"));
    ImGui::BeginDisabled(!grown);
    if (ImGui::Button("Stop")) edit.run("stop_growth", {{"id", e.id}});
    beside(button_width("Own size"));
    if (ImGui::Button("Own size")) edit.run("stop_growth", {{"id", e.id}, {"reset", true}});
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::TextDisabled(running ? "Stopping play puts her size back." : "Press Play or Simulate to grow her.");
}

} // namespace

void add_character_cards(EditorState& state) {
    const auto keep = std::make_shared<CharacterCardsState>();
    DetailsCardSpec skin;
    skin.title = "Skin";
    skin.icon = icons::droplet;
    skin.about = "How light goes into the skin, how it shines and how deep its pores are, for one part of the body or all of it.";
    skin.settings = labels_of({k_skin}, {"Part", "Shine by area", "Pictures"});
    skin.order = 100;
    skin.shows = [&state](const world::Entity& e) { return !character_parts(e, mesh_of(state, e), CharacterLook::skin).empty(); };
    skin.draw = [&state, keep](const world::Entity& e, DetailsEdit& edit) {
        const world::Entity as_shown = e; // (a change replaces its parts under what is drawn from them)
        draw_skin(state, *keep, as_shown, edit);
    };
    state.details_cards.add(std::move(skin));

    DetailsCardSpec eyes;
    eyes.title = "Eyes and hair cards";
    eyes.icon = icons::eye;
    eyes.about = "The iris, the white and the wet shine of the eyes; the shine and colour of hair, brows and lashes made of cards.";
    eyes.settings = labels_of({k_eye, k_hair}, {"Eye", "Part", "Brows", "Lashes", "Pictures"});
    eyes.order = 110;
    eyes.shows = [&state](const world::Entity& e) {
        const MeshLibrary::Mesh* const mesh = mesh_of(state, e);
        return !character_parts(e, mesh, CharacterLook::eye).empty() || !character_parts(e, mesh, CharacterLook::hair_cards).empty();
    };
    eyes.draw = [&state, keep](const world::Entity& e, DetailsEdit& edit) {
        const world::Entity as_shown = e; // (a change replaces its parts under what is drawn from them)
        draw_eyes_and_hair(state, *keep, as_shown, edit);
    };
    state.details_cards.add(std::move(eyes));

    DetailsCardSpec shapes;
    shapes.title = "Face and body shapes";
    shapes.icon = icons::sliders_horizontal;
    shapes.about = "The shapes that came with the character (a smile, a wider nose, fuller hips), kept while she moves and saved with the scene.";
    shapes.settings = {"Shapes", "Morphs", "Blend shapes", "Expression"};
    shapes.order = 120;
    shapes.shows = [&state](const world::Entity& e) {
        const MeshLibrary::Mesh* const mesh = skinned_of(state, e);
        if (mesh == nullptr) return false;
        const auto& targets = mesh->skinned->clusters().morphs;
        return std::any_of(targets.begin(), targets.end(), [](const geometry::MorphTarget& t) { return shown_shape(t.name); });
    };
    shapes.draw = [&state, keep](const world::Entity& e, DetailsEdit& edit) {
        const world::Entity as_shown = e; // (a change replaces its parts under what is drawn from them)
        draw_shapes(state, *keep, as_shown, edit);
    };
    state.details_cards.add(std::move(shapes));

    DetailsCardSpec jiggle;
    jiggle.title = "Jiggle and growth";
    jiggle.icon = icons::activity;
    jiggle.about = "How her soft parts move, saved with the scene, and growing her while playing.";
    jiggle.settings = {"Soft parts move", "How far", "Bounce speed", "Settles", "Grow to", "Pulse"};
    jiggle.order = 140;
    jiggle.shows = [&state](const world::Entity& e) { return skinned_of(state, e) != nullptr; };
    jiggle.draw = [&state, keep](const world::Entity& e, DetailsEdit& edit) {
        const world::Entity as_shown = e; // (a change replaces its parts under what is drawn from them)
        draw_jiggle(state, *keep, as_shown, edit);
    };
    state.details_cards.add(std::move(jiggle));
}

} // namespace giant::editor
