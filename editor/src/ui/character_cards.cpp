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
    case CharacterLook::colour_shade: return "maps";
    case CharacterLook::hair_cards: break;
    }
    return "hair_cards";
}

namespace {

bool has_look(const world::Material& m, CharacterLook look) {
    switch (look) {
    case CharacterLook::skin: return m.skin.has_value();
    case CharacterLook::eye: return m.eye.has_value();
    case CharacterLook::colour_shade:
        return (!m.maps.base_color.empty() && m.maps.shade.kept()) || (!m.maps.normal.empty() && !m.maps.normal_second.empty());
    case CharacterLook::hair_cards: break;
    }
    return m.hair_cards.has_value();
}

// (`m` null, or not of the kind: the kind's defaults.)
Json look_json(const world::Material* m, CharacterLook look) {
    switch (look) {
    case CharacterLook::skin: return skin_json(m != nullptr && m->skin ? *m->skin : world::SkinLook{});
    case CharacterLook::eye: return eye_json(m != nullptr && m->eye ? *m->eye : world::EyeLook{});
    case CharacterLook::colour_shade: {
        // (Only the shade: the card sets nothing else of the maps.)
        Json j = Json::object();
        if (m == nullptr) return j;
        const Json all = maps_json(m->maps);
        for (const char* key : {"shade", "normal_second", "normal_second_strength"}) {
            if (const auto it = all.find(key); it != all.end()) j[key] = *it;
        }
        return j;
    }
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

enum class Kind : u8 { number, whole, color, toggle };

// A setting of a look: its field in set_entity, and how its control shows it.
struct Setting {
    const char* field;
    const char* label;
    // As shown; in double, so that a limit is just the schema's own (0.02f is under 0.02).
    double min = 0.0;
    double max = 1.0;
    const char* format = "%.2f";
    const char* about = "";
    double shown = 1.0; // times the field's value (metres shown in millimetres: 1000)
    Kind kind = Kind::number;
    bool more = false;  // under "More"
    const char* needs = nullptr; // shown only when the look has this field (a map it works through)
    bool slow = false; // each value makes a new texture: set once the drag ends
};

constexpr std::array k_skin{
    Setting{"scatter", "Light spread", 0.5, 100.0, "%.1f mm", "How far light travels under the skin before it comes out again, red furthest.", 1000.0},
    Setting{"strength", "Softness", 0.0, 1.0, "%.2f", "How much of the light on it spreads: 0 is hard, like painted plastic."},
    Setting{"transmission", "Light through thin parts", 0.0, 1.0, "%.2f", "How much light from behind glows red through ears and fingers."},
    Setting{"gloss", "Gloss", 0.0, 1.0, "%.2f", "How glossy it is, of what its roughness map says. Lower is more matte."},
    Setting{"lobe_mix", "Broad shine", 0.0, 1.0, "%.2f", "How much of the highlight is the wide, soft one."},
    Setting{"detail_strength", "Pores", 0.0, 1.0, "%.2f", "How deep the fine pores and wrinkles are.", 1.0, Kind::number, false, "detail_normal"},
    Setting{"shine.cavity", "Dull pores", 0.0, 1.0, "%.2f", "How much less the pores and creases shine than the skin between them.", 1.0,
            Kind::number, false, "shine.cavity_map", true},
    Setting{"shine.wet", "Wet eye corners", 0.0, 1.0, "%.2f", "How wet the pink inner corners of her eyes are: 1 glints like water.", 1.0,
            Kind::number, false, "shine.wet_spots", true},
    Setting{"detail_tiling", "Pore size", 1.0, 256.0, "%.0f times", "How many times the pore map repeats: more is finer.", 1.0, Kind::number, true,
            "detail_normal"},
    Setting{"displacement_depth", "Relief depth", 0.0, 50.0, "%.2f mm", "How deep the skin's relief is close up, at her own size.", 1000.0,
            Kind::number, true, "displacement"},
    Setting{"relief_levels", "Relief detail", 0.0, 6.0, "%.0f", "How finely the skin is cut near the camera; 0 is none.", 1.0, Kind::whole, true},
    Setting{"detail_green_down", "Pore map is DirectX's", 0.0, 1.0, "", "Turn on if pores look like bumps where they should be dents.", 1.0, Kind::toggle,
            true, "detail_normal"},
};

constexpr std::array k_eye{
    Setting{"iris_radius", "Iris size", 0.02, 0.5, "%.3f", "The iris's radius, of the eye's picture."},
    Setting{"iris_brightness", "Iris brightness", 0.0, 2.0, "%.2f", "How bright the iris is drawn."},
    Setting{"iris_color", "Iris colour", 0.0, 1.0, "", "The drawn iris's colour.", 1.0, Kind::color},
    Setting{"pupil_radius", "Pupil size", 0.0, 0.95, "%.2f", "The drawn pupil's radius, of the iris's."},
    Setting{"white_brightness", "White brightness", 0.0, 2.0, "%.2f", "How bright the white is drawn."},
    Setting{"limbal_darkness", "Iris edge darkness", 0.0, 1.0, "%.2f", "How dark the ring round the iris is."},
    Setting{"lid_shade", "Lid shade", 0.0, 1.0, "%.2f", "How far the upper lid shades the eye under it."},
    Setting{"tear_line", "Tear line", 0.0, 1.0, "%.2f", "How strongly the wet line along the lower lid catches the light; 0 is none."},
    Setting{"shade", "Corner shade", 0.0, 1.0, "%.2f", "How much darker the white gets toward its corners."},
    Setting{"cornea_roughness", "Wet shine width", 0.045, 1.0, "%.3f", "Low is a small sharp glint, high a wide dull one."},
    Setting{"painted", "Iris is in the picture", 0.0, 1.0, "", "On: the eye's own picture has the iris and pupil. Off: they are drawn.", 1.0, Kind::toggle, true},
    Setting{"bulge", "Cornea bulge", 0.0, 1.0, "%.2f", "How far the clear front of the eye bulges.", 1.0, Kind::number, true},
    Setting{"iris_depth", "Iris depth", 0.0, 0.45, "%.2f", "How far the iris lies behind it.", 1.0, Kind::number, true},
    Setting{"limbal", "Iris edge width", 0.0, 0.5, "%.2f", "The dark ring's width, of the iris.", 1.0, Kind::number, true},
    Setting{"limbal_from", "Edge fade start", 0.0, 4.0, "%.2f", "Where the iris starts to darken, of its radius.", 1.0, Kind::number, true},
    Setting{"limbal_to", "Edge fade end", 0.0, 4.0, "%.2f", "Where it is darkest; 0 draws the ring instead.", 1.0, Kind::number, true},
    Setting{"white_from", "White blend start", 0.0, 4.0, "%.2f", "Where a painted iris starts to give way to the white.", 1.0, Kind::number, true},
    Setting{"white_to", "White blend end", 0.0, 4.0, "%.2f", "Where it has; 0 leaves it as painted.", 1.0, Kind::number, true},
    Setting{"white_color", "White blend colour", 0.0, 1.0, "", "The white a painted iris gives way to.", 1.0, Kind::color, true},
    Setting{"shade_from", "Corner shade start", 0.0, 1.0, "%.3f", "Where the corner shade starts, from the eye's middle.", 1.0, Kind::number, true},
    Setting{"shade_to", "Corner shade end", 0.0, 1.0, "%.3f", "Where it is whole; 0 goes by the iris.", 1.0, Kind::number, true},
    Setting{"shade_color", "Corner shade colour", 0.0, 1.0, "", "What the corners darken toward.", 1.0, Kind::color, true},
    Setting{"lid_from", "Lid shade start", -1.0, 1.0, "%.3f", "Where the lid's shade starts, up from the eye's middle.", 1.0, Kind::number, true},
    Setting{"lid_to", "Lid shade end", -1.0, 1.0, "%.3f", "Where it is whole.", 1.0, Kind::number, true},
    Setting{"lid_color", "Lid shade colour", 0.0, 1.0, "", "What the lid's shade darkens toward.", 1.0, Kind::color, true},
    Setting{"lid_angle", "Lid direction", -180.0, 180.0, "%.0f deg", "Which way the upper lid lies in the eye's picture.", 1.0, Kind::number, true},
    Setting{"tear_width", "Tear line width", 0.002, 0.1, "%.3f", "How wide the wet line is, of the eye's picture.", 1.0, Kind::number, true},
};

constexpr std::array k_hair{
    Setting{"shine", "Shine", 0.0, 4.0, "%.2f", "The white highlight across the strands."},
    Setting{"second_shine", "Coloured shine", 0.0, 4.0, "%.2f", "The wider highlight in the hair's own colour."},
    Setting{"backlight", "Light from behind", 0.0, 1.0, "%.2f", "How much light glows through it."},
    Setting{"root_darkness", "Dark roots", 0.0, 1.0, "%.2f", "How much darker the roots are."},
    Setting{"variation", "Strand variety", 0.0, 1.0, "%.2f", "How much the strands differ from each other."},
    Setting{"recolor", "Recolour", 0.0, 1.0, "%.2f", "How much of the painted colour gives way to the two below."},
    Setting{"root_color", "Root colour", 0.0, 1.0, "", "The roots' colour, by Recolour.", 1.0, Kind::color},
    Setting{"tip_color", "Tip colour", 0.0, 1.0, "", "The tips' colour, by Recolour.", 1.0, Kind::color},
    Setting{"painted", "Painted shade", 0.0, 1.0, "%.2f", "How strongly the shade painted on the hair (mostly at the scalp) shows."},
    Setting{"painted_color", "Painted shade colour", 0.0, 1.0, "", "The colour the painted shade turns the hair to.", 1.0, Kind::color, true},
    Setting{"depth_shade", "Depth shade", 0.0, 1.0, "%.2f", "How much darker the deep strands are.", 1.0, Kind::number, true},
    Setting{"shift", "Highlight shift", -0.5, 0.5, "%.2f", "How far the highlights sit from each other, root to tip.", 1.0, Kind::number, true},
    Setting{"strands", "Strands across", 1.0, 1024.0, "%.0f", "Strands across the whole picture.", 1.0, Kind::number, true},
    Setting{"root_tip", "Root to tip blend", 0.0, 1.0, "%.2f", "How much of the new colour is the root and tip blend.", 1.0, Kind::number, true},
    Setting{"id_shift_dark", "Dark strands' shift", -0.5, 0.5, "%.2f", "How far the dark strands' highlights move.", 1.0, Kind::number, true, "id_map"},
    Setting{"id_shift_light", "Light strands' shift", -0.5, 0.5, "%.2f", "How far the light strands' highlights move.", 1.0, Kind::number, true, "id_map"},
    Setting{"along_u", "Strands run sideways", 0.0, 1.0, "", "The strands run across the picture, not down it.", 1.0, Kind::toggle, true},
    Setting{"flip", "Roots at the bottom", 0.0, 1.0, "", "The roots are at the bottom of the picture, not the top.", 1.0, Kind::toggle, true},
    Setting{"flow_green_down", "Direction map is DirectX's", 0.0, 1.0, "", "Turn on if the highlights run across the strands.", 1.0, Kind::toggle, true, "flow_map"},
};

// (Each value makes the colour texture again: set once the drag ends.)
constexpr std::array k_shade{
    Setting{"shade.brightness", "Brightness", 0.0, 2.0, "%.2f", "How bright this part is drawn: 1 is as painted, lower is darker.", 1.0,
            Kind::number, false, nullptr, true},
    Setting{"shade.saturation", "Colour strength", 0.0, 2.0, "%.2f", "How strong its colour is: 0 is grey, 1 is as painted.", 1.0, Kind::number,
            false, nullptr, true},
    Setting{"shade.second_brightness", "Gum brightness", 0.0, 2.0, "%.2f", "How bright the gums are drawn: 1 is as painted, lower is darker.", 1.0, Kind::number,
            false, "shade.kinds", true},
    Setting{"shade.second_saturation", "Gum colour strength", 0.0, 2.0, "%.2f", "How strong the gums' colour is: 0 is grey, 1 is as painted.", 1.0,
            Kind::number, false, "shade.kinds", true},
    Setting{"shade.front", "Front of the mouth", 0.0, 2.0, "%.2f", "How bright the front is: 1 as painted.", 1.0, Kind::number, false,
            "shade.gradient", true},
    Setting{"shade.back", "Back of the mouth", 0.0, 2.0, "%.2f", "How bright the back is: 0 fades to black down the throat.", 1.0, Kind::number,
            false, "shade.gradient", true},
    Setting{"shade.hollow_green", "Inside of the mouth", 0.0, 8.0, "%.1f", "How dark the skin gets going into the mouth: 0 is not at all, higher is darker.", 1.0,
            Kind::number, false, "shade.hollows", true},
    Setting{"shade.hollow_blue", "Nostrils", 0.0, 8.0, "%.1f", "How dark the inside of the nostrils is: 0 is not at all, higher is darker.", 1.0, Kind::number, false,
            "shade.hollows", true},
    Setting{"shade.hollow_alpha", "Gap of the lips", 0.0, 8.0, "%.1f", "How dark the line where the lips meet is: 0 is not at all, higher is darker.", 1.0,
            Kind::number, false, "shade.hollows", true},
    Setting{"shade.overlay_strength", "Second colour layer", 0.0, 1.0, "%.2f",
            "How much of the second colour picture is laid over the first: its darks darken, its lights lighten.", 1.0, Kind::number, false,
            "shade.overlay", true},
    Setting{"shade.overlay_multiplies", "Second layer only darkens", 0.0, 1.0, "",
            "On: the second colour picture only darkens (white leaves the colour alone), as on hair's deep strands.", 1.0, Kind::toggle, false,
            "shade.overlay", true},
    Setting{"normal_second_strength", "Second bump layer", 0.0, 2.0, "%.2f", "How deep the second layer of fine bumps is, on top of the first.",
            1.0, Kind::number, false, "normal_second", true},
};

std::span<const Setting> settings_of(CharacterLook look) {
    if (look == CharacterLook::skin) return k_skin;
    if (look == CharacterLook::eye) return k_eye;
    if (look == CharacterLook::colour_shade) return k_shade;
    return k_hair;
}

// A look's fields left out of its json are at their defaults: read from here then.
const Json& defaults_of(CharacterLook look) {
    static const Json skin = [] {
        Json j = look_json(nullptr, CharacterLook::skin);
        j["detail_green_down"] = false;
        j["shine"]["cavity"] = world::SkinShine{}.cavity;
        j["shine"]["wet"] = world::SkinShine{}.wet;
        return j;
    }();
    static const Json eye = [] {
        Json j = look_json(nullptr, CharacterLook::eye);
        j["painted"] = false;
        return j;
    }();
    static const Json hair = [] {
        Json j = look_json(nullptr, CharacterLook::hair_cards);
        const world::HairCardLook d;
        for (const char* off : {"along_u", "flip", "flow_green_down"}) j[off] = false;
        j["recolor"] = d.recolor;
        j["root_tip"] = d.root_tip;
        j["painted"] = d.painted;
        j["painted_color"] = {d.painted_color.x, d.painted_color.y, d.painted_color.z};
        j["id_shift_dark"] = d.id_shift_dark;
        j["id_shift_light"] = d.id_shift_light;
        j["root_color"] = {d.root_color.x, d.root_color.y, d.root_color.z};
        j["tip_color"] = {d.tip_color.x, d.tip_color.y, d.tip_color.z};
        return j;
    }();
    static const Json shade = [] {
        world::MaterialMaps maps;
        maps.shade.gradient = "x"; // (written though at its defaults)
        Json j = Json::object();
        j["shade"] = maps_json(maps)["shade"];
        j["shade"].erase("gradient");
        j["normal_second_strength"] = maps.normal_second_strength;
        return j;
    }();
    if (look == CharacterLook::colour_shade) return shade;
    return look == CharacterLook::skin ? skin : look == CharacterLook::eye ? eye : hair;
}

} // namespace

std::vector<CharacterPart> character_parts(const world::Entity& e, const MeshLibrary::Mesh* mesh, CharacterLook look) {
    std::vector<CharacterPart> out;
    const auto file_look = [look](const std::optional<world::Material>& m) {
        return m && has_look(*m, look) ? &*m : nullptr;
    };
    // (A shade's part stays listed while its file has one, though its own was set to nothing:
    // else the card, and the way back, would go with the last setting put to 1.)
    const auto listed = [look](const world::Material& now, const std::optional<world::Material>& file) {
        return has_look(now, look) || (look == CharacterLook::colour_shade && !now.maps.base_color.empty() && file && has_look(*file, look));
    };
    if (listed(e.material, mesh != nullptr ? mesh->material : std::optional<world::Material>())) {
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
        if (now == nullptr || !listed(*now, part.material)) continue;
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
    const Setting* setting = nullptr;
    for (const Setting& s : settings_of(look)) {
        if (field == s.field) setting = &s;
    }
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
        // (Within what set_entity takes: a float a file has at a limit is a hair past it in double.)
        if (setting != nullptr && setting->kind == Kind::number && to.is_number()) {
            to = std::clamp(to.get<double>(), setting->min / setting->shown, setting->max / setting->shown);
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

// What the cards keep between frames: which part each look's card shows, the shapes' search, the growth asked.
struct CharacterCardsState {
    std::array<std::string, 4> part{}; // by CharacterLook: a part's name; "" for all of them
    std::array<char, 64> find{};
    bool only_changed = false;
    // A slow setting being dragged (Setting::slow): what it is, and the value to set when let go.
    std::string held;
    float held_value = 0.0f;
    float grow_to = 2.0f;
    float grow_seconds = 8.0f;
};

// Cards::auto_float for a setting whose every value makes a new texture: it shows what is dragged, and
// changes once, when the drag ends. `key`: which setting of which thing.
AutoEdit<float> slow_float(CharacterCardsState& keep, const std::string& key, const char* label, float automatic, std::optional<float> chosen, float min,
                           float max, const char* format, std::string_view about) {
    const bool holding = keep.held == key;
    AutoEdit<float> out = Cards::auto_float(label, automatic, holding ? std::optional<float>(keep.held_value) : chosen, min, max, format, about);
    if (out.changed && !out.value) { // (the dot)
        if (holding) keep.held.clear();
        return out;
    }
    if (out.changed) {
        keep.held = key;
        keep.held_value = *out.value;
        out = {};
    }
    if (keep.held == key && !ImGui::IsItemActive()) {
        out.changed = true;
        out.value = keep.held_value;
        keep.held.clear();
    }
    return out;
}

// The part chosen in a combo ("All N" first when there are several): the parts a control changes.
// (`together` false: parts of different kinds, as a head and its teeth, that no one setting fits:
// one at a time, the first until another is chosen.)
std::span<const CharacterPart> choose_part(const char* what, const std::vector<CharacterPart>& parts, std::string& chosen, bool together = true) {
    if (parts.size() < 2) return parts;
    usize at = parts.size();
    for (usize i = 0; i < parts.size(); ++i) {
        if (parts[i].name == chosen) at = i;
    }
    if (!together && at == parts.size()) at = 0;
    char all[48];
    std::snprintf(all, sizeof all, "All %zu", parts.size());
    if (ImGui::BeginCombo(what, at < parts.size() ? parts[at].name.c_str() : all)) {
        if (together && ImGui::Selectable(all, at == parts.size())) {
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
    item_help(together ? "Which part the settings below change. All of them: each setting shows the first one's value, and a "
                         "change goes to every one, in one undo step."
                       : "Which part the settings below change.");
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

// Where an eye's shade, fade or blend starts and ends: a start past its end means nothing, so each is
// held by the other, put back together, and a start waits until there is an end.
struct Pair {
    const char* from;
    const char* to;
    bool zero_off; // an end of 0: off
};
constexpr std::array k_pairs{Pair{"limbal_from", "limbal_to", true}, Pair{"white_from", "white_to", true}, Pair{"shade_from", "shade_to", true},
                             Pair{"lid_from", "lid_to", false}};

void draw_setting(CharacterCardsState& keep, const world::Entity& e, DetailsEdit& edit, const Shown& of, const Setting& s) {
    if (s.needs != nullptr && field_of(of.now.front(), s.needs) == nullptr) return;
    const Json* const at = of.value(of.now.front(), s.field);
    if (at == nullptr) return;
    const Json* own = of.value(of.automatic.front(), s.field);
    if (own == nullptr) own = at; // (the file's look has none: nothing to go back to)
    const Pair* pair = nullptr;
    for (const Pair& p : k_pairs) {
        if (of.look == CharacterLook::eye && (std::string_view(p.from) == s.field || std::string_view(p.to) == s.field)) pair = &p;
    }
    const bool differs = of.differs(s.field);
    const auto put_back = [&] {
        Json args = look_edit(of.parts, of.look, pair != nullptr ? pair->from : s.field, std::nullopt);
        if (pair != nullptr) args.merge_patch(look_edit(of.parts, of.look, pair->to, std::nullopt));
        send(e, edit, std::move(args));
    };
    if (s.kind == Kind::color) {
        if (Cards::reset_dot(differs, s.label, "Chosen by hand. Click the dot to put the file's back (one undo step).")) put_back();
        float c[3] = {(*at)[0].get<float>(), (*at)[1].get<float>(), (*at)[2].get<float>()};
        room_for_numbers(s.label);
        if (ImGui::ColorEdit3(s.label, c, ImGuiColorEditFlags_Float)) {
            for (float& v : c) v = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
            send(e, edit, look_edit(of.parts, of.look, s.field, Json::array({c[0], c[1], c[2]})));
        }
        item_help(s.label, s.about);
        return;
    }
    if (s.kind == Kind::toggle) {
        const AutoEdit<bool> out = Cards::auto_check(s.label, own->get<bool>(), differs ? std::optional<bool>(at->get<bool>()) : std::nullopt, s.about);
        if (out.changed && out.value) send(e, edit, look_edit(of.parts, of.look, s.field, Json(*out.value)));
        else if (out.changed) put_back();
        return;
    }
    double min = s.min, max = s.max;
    bool waits = false;
    if (pair != nullptr) {
        const bool start = std::string_view(pair->from) == s.field;
        const double other = of.value(of.now.front(), start ? pair->to : pair->from)->get<double>();
        if (start) {
            max = std::max(min, other);
            waits = pair->zero_off && other <= 0.0;
        } else {
            min = std::min(max, other);
        }
    }
    const float shown = static_cast<float>(s.shown);
    const float automatic = own->get<float>() * shown;
    const std::optional<float> chosen = differs ? std::optional<float>(at->get<float>() * shown) : std::nullopt;
    ImGui::BeginDisabled(waits);
    const AutoEdit<float> out =
        s.slow ? slow_float(keep, std::to_string(e.id) + s.field, s.label, automatic, chosen, static_cast<float>(min), static_cast<float>(max), s.format, s.about)
               : Cards::auto_float(s.label, automatic, chosen, static_cast<float>(min), static_cast<float>(max), s.format, s.about);
    ImGui::EndDisabled();
    if (!out.changed) return;
    if (!out.value) {
        put_back();
        return;
    }
    const double v = std::clamp(static_cast<double>(*out.value), min, max);
    send(e, edit, look_edit(of.parts, of.look, s.field, s.kind == Kind::whole ? Json(std::lround(v)) : Json(v / s.shown)));
}

void draw_settings(CharacterCardsState& keep, const world::Entity& e, DetailsEdit& edit, std::span<const CharacterPart> parts, CharacterLook look) {
    const Shown of(parts, look);
    // (A drawn iris's colour and pupil do nothing on an eye whose picture has them, nor its blend on one drawn.)
    const bool painted = look == CharacterLook::eye && of.now.front().value("painted", false);
    const auto skipped = [&](const Setting& s) {
        const std::string_view field = s.field;
        if (look != CharacterLook::eye) return false;
        return painted ? field == "iris_color" || field == "pupil_radius" : field.starts_with("white_") && field != "white_brightness";
    };
    for (const Setting& s : settings_of(look)) {
        if (!s.more && !skipped(s)) draw_setting(keep, e, edit, of, s);
    }
    const std::span<const Setting> all = settings_of(look);
    if (std::none_of(all.begin(), all.end(), [](const Setting& s) { return s.more; })) return;
    if (!ImGui::TreeNodeEx("More", ImGuiTreeNodeFlags_NoTreePushOnOpen)) return;
    for (const Setting& s : settings_of(look)) {
        if (s.more && !skipped(s)) draw_setting(keep, e, edit, of, s);
    }
}

// The highlight's two widths: one field, a list of two.
void draw_lobes(const world::Entity& e, DetailsEdit& edit, std::span<const CharacterPart> parts) {
    static constexpr const char* labels[2] = {"Sharp shine width", "Broad shine width"};
    static constexpr const char* about[2] = {"How wide the skin's small sharp highlight is, times its roughness.",
                                             "How wide its soft highlight is, times its roughness."};
    const world::SkinLook& now = *parts.front().now->skin;
    const world::SkinLook file = parts.front().file != nullptr ? *parts.front().file->skin : world::SkinLook{};
    for (usize i = 0; i < 2; ++i) {
        const float at = now.lobe_roughness[i], own = file.lobe_roughness[i];
        const AutoEdit<float> out = Cards::auto_float(labels[i], own, at != own ? std::optional<float>(at) : std::nullopt, 0.1f, 4.0f, "%.2f", about[i]);
        if (!out.changed) continue;
        Json both = Json::array({now.lobe_roughness[0], now.lobe_roughness[1]});
        both[i] = std::clamp(static_cast<double>(out.value.value_or(own)), 0.1, 4.0);
        for (Json& v : both) v = std::clamp(v.get<double>(), 0.1, 4.0);
        send(e, edit, look_edit(parts, CharacterLook::skin, "lobe_roughness", both));
    }
}

// The two dyes over the strands, by their numbers in the strand map.
void draw_dyes(const world::Entity& e, DetailsEdit& edit, std::span<const CharacterPart> parts) {
    const world::HairCardLook& now = *parts.front().now->hair_cards;
    if (now.id_map.empty() || !ImGui::TreeNodeEx("Dyes", ImGuiTreeNodeFlags_NoTreePushOnOpen)) return;
    const world::HairCardLook file = parts.front().file != nullptr ? *parts.front().file->hair_cards : world::HairCardLook{};
    for (usize i = 0; i < 2; ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::TextDisabled(i == 0 ? "First dye" : "Second dye");
        world::HairDye dye = now.dyes[i];
        const world::HairDye& own = file.dyes[i];
        bool changed = false;
        const auto number = [&](const char* label, float world::HairDye::*field, float min, float max, const char* about) {
            const float at = dye.*field;
            const AutoEdit<float> out = Cards::auto_float(label, own.*field, at != own.*field ? std::optional<float>(at) : std::nullopt, min, max, "%.2f", about);
            if (!out.changed) return;
            dye.*field = std::clamp(out.value.value_or(own.*field), min, max);
            changed = true;
        };
        const auto color = [&] {
            if (Cards::reset_dot(!(dye.color == own.color), "Colour", "Chosen by hand. Click the dot to put the file's back (one undo step).")) {
                dye.color = own.color;
                changed = true;
            }
            float c[3] = {dye.color.x, dye.color.y, dye.color.z};
            room_for_numbers("Colour");
            if (ImGui::ColorEdit3("Colour", c, ImGuiColorEditFlags_Float)) {
                for (float& v : c) v = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
                dye.color = {c[0], c[1], c[2]};
                changed = true;
            }
        };
        const auto send_dye = [&] { // (at once after its control: the undo step goes by it)
            if (!changed) return;
            changed = false;
            world::HairCardLook to = now;
            to.dyes[i] = dye;
            Json list = Json::array();
            for (const world::HairDye& d : to.dyes) {
                list.push_back({{"color", {d.color.x, d.color.y, d.color.z}},
                                {"strength", d.strength},
                                {"from", d.from},
                                {"peak", d.peak},
                                {"to", d.to},
                                {"root_mask", d.root_mask},
                                {"root_mask_invert", d.root_mask_invert}});
            }
            send(e, edit, look_edit(parts, CharacterLook::hair_cards, "dyes", list));
        };
        color();
        send_dye();
        number("Strength", &world::HairDye::strength, 0.0f, 1.0f, "How much of the dye shows; 0 is none.");
        send_dye();
        number("First strand", &world::HairDye::from, 0.0f, dye.peak, "The lowest strand number it dyes.");
        send_dye();
        number("Strongest strand", &world::HairDye::peak, dye.from, dye.to, "The strand number it dyes wholly.");
        send_dye();
        number("Last strand", &world::HairDye::to, dye.peak, 1.0f, "The highest strand number it dyes.");
        send_dye();
        number("Kept to the tips", &world::HairDye::root_mask, 0.0f, 1.0f, "How far it keeps off the roots.");
        send_dye();
        number("Toward the roots", &world::HairDye::root_mask_invert, 0.0f, 1.0f, "Turns that round, toward the roots.");
        send_dye();
        ImGui::PopID();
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
void draw_areas(CharacterCardsState& keep, const world::Entity& e, DetailsEdit& edit, std::span<const CharacterPart> parts) {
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
            const std::string key = std::to_string(e.id) + "area" + std::to_string(i * 4 + c) + parts.front().name;
            const AutoEdit<float> out = slow_float(keep, key, name, own, area.gloss[c] != own ? std::optional<float>(area.gloss[c]) : std::nullopt, 0.0f, 2.0f,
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
    draw_settings(keep, e, edit, parts, CharacterLook::skin);
    draw_lobes(e, edit, parts);
    draw_areas(keep, e, edit, parts);
    static constexpr std::array<std::pair<const char*, const char*>, 7> maps{{{"detail_normal", "Pores"},
                                                                              {"detail_mask", "Where pores show"},
                                                                              {"spread_mask", "Where light spreads"},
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
        draw_settings(keep, e, edit, choose_part("Eye", eyes, keep.part[1]), CharacterLook::eye);
        ImGui::PopID();
    }
    if (const std::vector<CharacterPart> hair = character_parts(e, mesh, CharacterLook::hair_cards); !hair.empty()) {
        ImGui::PushID("hair");
        ImGui::SeparatorText("Hair cards, brows and lashes");
        const auto parts = choose_part("Part", hair, keep.part[2]);
        draw_settings(keep, e, edit, parts, CharacterLook::hair_cards);
        draw_dyes(e, edit, parts);
        static constexpr std::array<std::pair<const char*, const char*>, 4> maps{{{"flow_map", "Strand direction"},
                                                                                  {"root_map", "Root to tip"},
                                                                                  {"id_map", "Strand numbers"},
                                                                                  {"shine_mask", "Where it shines"}}};
        draw_maps(look_now(parts.front(), CharacterLook::hair_cards), maps);
        ImGui::PopID();
    }
}

void draw_mouth(EditorState& state, CharacterCardsState& keep, const world::Entity& e, DetailsEdit& edit) {
    const std::vector<CharacterPart> all = character_parts(e, mesh_of(state, e), CharacterLook::colour_shade);
    if (all.empty()) return;
    ImGui::PushID("mouth");
    const auto parts = choose_part("Part", all, keep.part[3], false);
    draw_settings(keep, e, edit, parts, CharacterLook::colour_shade);
    static constexpr std::array<std::pair<const char*, const char*>, 5> maps{{{"shade.gradient", "Front to back of the mouth"},
                                                                              {"shade.kinds", "Teeth and gums"},
                                                                              {"shade.hollows", "Mouth, nostrils and lips"},
                                                                              {"shade.overlay", "Second colour layer"},
                                                                              {"normal_second", "Second bump layer"}}};
    draw_maps(look_now(parts.front(), CharacterLook::colour_shade), maps);
    ImGui::PopID();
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
        item_help("The page of shapes before this one.");
        ImGui::EndDisabled();
        beside(button_width("Next"));
        ImGui::BeginDisabled(page + 1 >= static_cast<int>(pages));
        if (ImGui::SmallButton("Next")) ++page;
        item_help("The next page of shapes.");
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
    if (ImGui::Button("Grow")) edit.run("grow", {{"id", e.id}, {"size", std::clamp(static_cast<double>(keep.grow_to), 0.01, 1000.0)}, {"seconds", keep.grow_seconds}});
    item_help("Grows her to the size above over that time, while playing or simulating.");
    beside(button_width("Pulse"));
    if (ImGui::Button("Pulse")) edit.run("growth_pulse", {{"id", e.id}});
    item_help("One growth pulse: she surges a step bigger, glows, and her soft parts bounce.");
    const bool grown = state.growth->find(e.id) != nullptr;
    beside(button_width("Stop"));
    ImGui::BeginDisabled(!grown);
    if (ImGui::Button("Stop")) edit.run("stop_growth", {{"id", e.id}});
    item_help("Stops her growing and keeps the size she has now.");
    beside(button_width("Own size"));
    if (ImGui::Button("Own size")) edit.run("stop_growth", {{"id", e.id}, {"reset", true}});
    item_help("Stops her growing and puts her back to the size the scene gives her.");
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
    skin.settings = labels_of({k_skin}, {"Part", "Sharp shine width", "Broad shine width", "Shine by area", "Pictures"});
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
    eyes.settings = labels_of({k_eye, k_hair}, {"Eye", "Part", "Brows", "Lashes", "Dyes", "Pictures"});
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

    DetailsCardSpec mouth;
    mouth.title = "Mouth and face shading";
    mouth.icon = icons::droplet;
    mouth.about = "How bright the teeth, gums and tongue are, how dark the back of the mouth is, the shade inside the nostrils and "
                  "between the lips, a second colour layer (a face's, or the one that darkens hair's deep strands) and a face's second "
                  "bump layer. These are painted into the part's pictures: a "
                  "change shows a moment after the slider is let go, and costs nothing while the game runs.";
    mouth.settings = labels_of({k_shade}, {"Part", "Teeth", "Gums", "Tongue", "Pictures"});
    mouth.order = 115;
    mouth.shows = [&state](const world::Entity& e) { return !character_parts(e, mesh_of(state, e), CharacterLook::colour_shade).empty(); };
    mouth.draw = [&state, keep](const world::Entity& e, DetailsEdit& edit) {
        const world::Entity as_shown = e; // (a change replaces its parts under what is drawn from them)
        draw_mouth(state, *keep, as_shown, edit);
    };
    state.details_cards.add(std::move(mouth));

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
    jiggle.shows = [&state](const world::Entity& e) { 
        const MeshLibrary::Mesh* const mesh = skinned_of(state, e);
        return mesh != nullptr && (state.growth != nullptr || (state.animation != nullptr && has_jiggle(*mesh)));
    };
    jiggle.draw = [&state, keep](const world::Entity& e, DetailsEdit& edit) {
        const world::Entity as_shown = e; // (a change replaces its parts under what is drawn from them)
        draw_jiggle(state, *keep, as_shown, edit);
    };
    state.details_cards.add(std::move(jiggle));
}

} // namespace giant::editor
