#include "command_form.h"

#include "../building_commands.h"
#include "../key_binds.h"
#include "../trigger_state.h"
#include "../viewport_pick.h"
#include "icons.h"
#include "look.h"
#include "setting_tips.h"

#include "giant/core/log.h"
#include "giant/world/people.h"

#include <imgui.h>
#include <imgui_internal.h> // GetActiveID

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace giant::editor {

namespace {

using ai::Json;

constexpr const char* k_who = "Whoever set it off";
constexpr std::string_view k_form_tips = "form"; // (setting_tips.cpp: "form/Position")

std::string type_of(const Json& schema) {
    const auto it = schema.find("type");
    if (it == schema.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    // (["number", "null"]: the first that is not null.)
    if (it->is_array()) {
        for (const Json& t : *it) {
            if (t.is_string() && t.get_ref<const std::string&>() != "null") return t.get<std::string>();
        }
    }
    return {};
}

bool named_entity(std::string_view name) {
    return name == "entity" || name == "id" || name == "target" || name == "on_entity" || name == "leader_id" || name.ends_with("_entity");
}

usize fixed_count(const Json& schema) {
    const auto lo = schema.find("minItems"), hi = schema.find("maxItems");
    if (lo == schema.end() || hi == schema.end() || !lo->is_number_integer() || !hi->is_number_integer() || *lo != *hi) return 0;
    return hi->get<usize>();
}

double limit(const Json& schema, const char* key, double none) {
    const auto it = schema.find(key);
    return it != schema.end() && it->is_number() ? it->get<double>() : none;
}

// The least it may be: `minimum`, or a little over an `exclusiveMinimum`.
double least_of(const Json& schema, double none) {
    const double over = limit(schema, "exclusiveMinimum", std::numeric_limits<double>::quiet_NaN());
    if (std::isnan(over)) return limit(schema, "minimum", none);
    return type_of(schema) == "integer" ? std::floor(over) + 1.0 : over + 1e-4;
}

bool may_be_null(const Json& schema) {
    const auto it = schema.find("type");
    return it != schema.end() && it->is_array() && std::find(it->begin(), it->end(), Json("null")) != it->end();
}

bool contains_any_case(std::string_view text, std::string_view needle) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    return std::search(text.begin(), text.end(), needle.begin(), needle.end(), [&](char a, char b) { return lower(a) == lower(b); }) != text.end() ||
           needle.empty();
}

} // namespace

FieldKind field_kind(std::string_view name, const Json& schema) {
    if (schema.contains("oneOf") || schema.contains("anyOf")) return FieldKind::json;
    const std::string type = type_of(schema);
    if (const auto choices = schema.find("enum"); choices != schema.end() && choices->is_array() && !choices->empty()) return FieldKind::choice;
    if (type == "boolean") return FieldKind::check;
    if (type == "string") return FieldKind::text;
    // (An id of something that is no entity says of what: "x-ref".)
    const std::string ref = schema.value("x-ref", std::string("entity"));
    if (type == "integer" && ref == "person") return FieldKind::person;
    if (type == "integer") return named_entity(name) && ref == "entity" ? FieldKind::entity : FieldKind::whole;
    if (type == "number") return FieldKind::number;
    if (type == "object") {
        const auto it = schema.find("properties");
        return it != schema.end() && it->is_object() && !it->empty() ? FieldKind::group : FieldKind::json;
    }
    if (type == "array") {
        const auto items = schema.find("items");
        if (items == schema.end() || !items->is_object()) return name == "size" || name == "scale" ? FieldKind::triple : FieldKind::json;
        const std::string of = type_of(*items);
        const usize count = fixed_count(schema);
        if (of == "number" && count == 3) {
            return name.ends_with("color") || name.ends_with("colour") || name.starts_with("color_") || name.starts_with("colour_") ? FieldKind::colour : FieldKind::triple;
        }
        if (of == "number" && count == 2) return FieldKind::pair;
        if (of == "string" && !items->contains("enum")) return FieldKind::words;
        if (of == "integer" && ref == "entity" && (name == "entities" || name == "ids" || name == "from_entities" || name == "add")) return FieldKind::entities;
        if (of == "object") {
            const auto p = items->find("properties");
            if (p != items->end() && p->size() == 2 && p->contains("command") && p->contains("args")) return FieldKind::actions;
        }
        // (Of people, of a road's points...: "ids" that are no entities.)
        if (of == "integer" && ref != "entity") return FieldKind::list;
        // (Not a list of bare numbers: a tile's heights are thousands.)
        if (of == "object" || of == "array" || items->contains("enum")) return FieldKind::list;
    }
    return FieldKind::json;
}

std::string field_label(std::string_view name) {
    std::string out(name);
    for (char& c : out) {
        if (c == '_') c = ' ';
    }
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 32);
    return out;
}

std::string field_label(std::string_view name, const Json& properties) {
    // (As the Transform card and the Picture panel say it.)
    static constexpr std::pair<std::string_view, std::string_view> k_plain[] = {
        {"yaw", "Rotation"}, {"pitch", "Tilt"}, {"occlude", "Muffled by walls"}, {"through", "Heard through walls"},
        {"wet", "Echo amount"}, {"lift", "Lift (darks)"}, {"gamma", "Gamma (middle)"}, {"gain", "Gain (all)"},
        {"fov", "Width of view"}, {"each", "For each one"},
    };
    const std::string own = field_label(name);
    for (const auto& [raw, plain] : k_plain) {
        if (raw != name) continue;
        if (properties.is_object()) {
            for (const auto& [other, unused] : properties.items()) {
                if (other != name && field_label(other) == plain) return own;
            }
        }
        return std::string(plain);
    }
    return own;
}

namespace {
// What stands from `from` to the end of its part of the sentence, when it tells of a name just before it.
std::string told_after(std::string_view description, usize from) {
    // To the end of its part: a semicolon or a full stop outside brackets.
    int depth = 0;
    usize to = from;
    for (; to < description.size(); ++to) {
        const char c = description[to];
        if (c == '(' || c == '[') ++depth;
        if ((c == ')' || c == ']') && depth > 0) --depth;
        if (depth > 0) continue;
        if (c == ';' || c == '\n') break;
        if (c == '.' && (to + 1 == description.size() || description[to + 1] == ' ' || description[to + 1] == '\n')) break;
    }
    // (Right after the name comes what it is: ": metres...", " metres...", " (metres...)". A bracket or a list
    // that ends there, or another name, says nothing of it.)
    if (from < to && (description[from] == ')' || description[from] == ']')) return {};
    while (from < to && (description[from] == ' ' || description[from] == ':' || description[from] == ',')) ++from;
    std::string text(description.substr(from, to - from));
    if (text.starts_with("and ") || text.starts_with("or ") || text.starts_with('`')) return {};
    std::erase(text, '`');
    while (!text.empty() && text.back() == ' ') text.pop_back();
    if (text.size() < 6) return {};
    if (text.front() == '(' && text.back() == ')' && text.find(')') == text.size() - 1) text = text.substr(1, text.size() - 2);
    if (std::isalnum(static_cast<unsigned char>(text[0])) == 0 && text[0] != '(' && text[0] != '"' && text[0] != '-') return {};
    if (!text.empty() && text[0] >= 'a' && text[0] <= 'z') text[0] = static_cast<char>(text[0] - 32);
    return text;
}
} // namespace

std::string field_help(std::string_view description, std::string_view name) {
    const std::string quoted = "`" + std::string(name) + "`";
    // (Named in passing first, "(a new one needs `position`)", and told of later: the first place that tells.)
    for (usize at = description.find(quoted); at != std::string_view::npos; at = description.find(quoted, at + quoted.size())) {
        if (std::string text = told_after(description, at + quoted.size()); !text.empty()) return text;
    }
    return {};
}

Json field_start(std::string_view name, const Json& schema, const Json& ahead, u64 picked) {
    if (const auto it = schema.find("default"); it != schema.end()) return *it;
    if (const auto it = schema.find("x-start"); it != schema.end()) return *it;
    const double lo = least_of(schema, -std::numeric_limits<double>::infinity());
    const double hi = limit(schema, "maximum", std::numeric_limits<double>::infinity());
    const auto held = [&](double v) { return std::min(std::max(v, lo), hi); };
    switch (field_kind(name, schema)) {
    case FieldKind::check: return true;
    case FieldKind::choice: return schema["enum"].empty() ? Json("") : schema["enum"][0];
    case FieldKind::whole: return static_cast<i64>(held(0.0));
    case FieldKind::number: return held(schema.contains("exclusiveMinimum") ? 1.0 : 0.0);
    case FieldKind::person: return {};
    case FieldKind::text: return "";
    case FieldKind::triple: {
        if (name == "size" || name == "scale") return Json::array({1.0, 1.0, 1.0});
        // (A point in the world, unless its numbers may not be that big: then as near none as they may be.)
        const auto items = schema.find("items");
        if (items == schema.end() || limit(*items, "maximum", 1e12) >= 1e4) return ahead;
        const double none = std::min(std::max(0.0, least_of(*items, -1e12)), limit(*items, "maximum", 1e12));
        return Json::array({none, none, none});
    }
    case FieldKind::pair: {
        // (From and to: a size's as it is, else as near none as its numbers may be.)
        const Json& of = schema["items"];
        const double from = name == "size" || name == "scale" ? 1.0 : 0.0;
        const double start = std::min(std::max(from, least_of(of, -1e12)), limit(of, "maximum", 1e12));
        return Json::array({start, start});
    }
    case FieldKind::colour: return Json::array({1.0, 1.0, 1.0});
    case FieldKind::entity: return picked;
    case FieldKind::entities: return picked != 0 ? Json::array({picked}) : Json::array();
    case FieldKind::words:
    case FieldKind::actions: return Json::array();
    case FieldKind::list: {
        Json list = Json::array();
        if (limit(schema, "minItems", 0.0) >= 1.0) grow_list(name, schema, list, ahead, picked);
        return list;
    }
    case FieldKind::group: {
        Json made = Json::object();
        const auto required = schema.find("required");
        if (required == schema.end() || !required->is_array()) return made;
        for (const Json& r : *required) {
            const std::string field = r.get<std::string>();
            const auto of = schema["properties"].find(field);
            if (of == schema["properties"].end()) continue;
            if (Json start = field_start(field, *of, ahead, picked); !start.is_null()) made[field] = std::move(start);
        }
        return made;
    }
    case FieldKind::json: return type_of(schema) == "array" ? Json::array() : type_of(schema) == "object" ? Json::object() : Json();
    }
    return {};
}

namespace {
// What one of a list is called, for its kind: one of "tints" is a colour.
std::string_view one_of(std::string_view name) {
    return name.ends_with("tints") || name.ends_with("colors") || name.ends_with("colours") ? std::string_view("color") : name;
}

// Where a list's thing stands: itself when it is a point ([x, z] or [x, y, z]), or its position.
Json* place_of(Json& one) {
    if (one.is_object()) {
        for (const char* field : {"position", "at", "point"}) {
            if (const auto it = one.find(field); it != one.end()) return place_of(*it);
        }
        return nullptr;
    }
    const auto number = [](const Json& n) { return n.is_number(); };
    return one.is_array() && (one.size() == 2 || one.size() == 3) && std::all_of(one.begin(), one.end(), number) ? &one : nullptr;
}
} // namespace

void grow_list(std::string_view name, const Json& schema, Json& list, const Json& ahead, u64 picked) {
    if (!list.is_array()) list = Json::array();
    const auto items = schema.find("items");
    if (items == schema.end()) return;
    const std::string_view called = one_of(name);
    const bool points = called != "color";
    const usize least = std::max(list.size() + 1, static_cast<usize>(std::clamp(limit(schema, "minItems", 0.0), 0.0, 64.0)));
    const usize most = static_cast<usize>(std::clamp(limit(schema, "maxItems", 1e6), 0.0, 1e6));
    const usize begun = list.size();
    while (list.size() < std::min(least, most)) {
        Json one = field_start(called, *items, ahead, picked);
        Json* place = points ? place_of(one) : nullptr;
        if (place != nullptr && ahead.is_array() && ahead.size() == 3) {
            const usize up = place->size() == 3 ? 1 : 0; // (its z is the last)
            double x = ahead[0].get<double>(), z = ahead[2].get<double>();
            if (begun == 0) {
                // A square of 5 m, and on from there.
                const usize n = list.size();
                x += n % 4 == 1 || n % 4 == 2 ? 5.0 : 0.0;
                z += n % 4 >= 2 ? 5.0 : 0.0;
                z += static_cast<double>(n / 4) * 10.0;
            } else if (const Json* last = place_of(list.back()); last != nullptr) {
                const double lx = (*last)[0].get<double>(), lz = last->back().get<double>();
                if (std::hypot(x - lx, z - lz) < 1.0) x = lx + 5.0, z = lz;
            }
            (*place)[0] = x;
            if (up == 1) (*place)[1] = ahead[1];
            place->back() = z;
        }
        list.push_back(std::move(one));
    }
}

std::vector<std::string> field_order(const Json& schema) {
    std::vector<std::string> out;
    const auto properties = schema.find("properties");
    if (properties == schema.end() || !properties->is_object()) return out;
    const auto take = [&](const std::string& name) {
        if (properties->contains(name) && std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
    };
    if (const auto required = schema.find("required"); required != schema.end() && required->is_array()) {
        for (const Json& r : *required) {
            if (r.is_string()) take(r.get<std::string>());
        }
    }
    for (const char* first : {"enabled", "playing", "kind", "shape", "position", "from", "to", "rotation", "yaw", "pitch", "size", "radius", "sound", "label", "who", "entity", "target"}) take(first);
    for (const auto& [name, unused] : properties->items()) take(name);
    return out;
}

std::string value_text(const Json& value) {
    if (value.is_null()) return "none";
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number_float()) {
        char text[32];
        std::snprintf(text, sizeof text, "%.4g", value.get<double>());
        return text;
    }
    return value.dump(-1, ' ', false, Json::error_handler_t::replace);
}

// --- Drawing ---

// The controls of a form never take a panel's tips for the same words (an "Id" is another thing there).
struct CommandForm::OwnTips {
    std::string_view before = set_tip_panel(k_form_tips);
    OwnTips() = default;
    ~OwnTips() { set_tip_panel(before); }
    OwnTips(const OwnTips&) = delete;
    OwnTips& operator=(const OwnTips&) = delete;
};

std::optional<Json> CommandForm::field(std::string_view name, const Json& schema, const Json& now, std::string_view about, std::string_view called) {
    const OwnTips own_tips;
    const std::string label = called.empty() ? field_label(name) : std::string(called);
    // What it is for, looked for only when asked (a pointer on it): what the field says of itself, else the command.
    const auto told = [&] {
        const auto it = schema.find("description");
        return it != schema.end() && it->is_string() ? it->get<std::string>() : field_help(about, name);
    };
    const auto help = [&] {
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
        if (const std::string tip = told(); !tip.empty()) item_help(label, tip);
    };
    const bool unset = now.is_null();
    const FieldKind kind = field_kind(name, schema);
    std::optional<Json> to;
    ImGui::PushID(label.c_str());
    if (unset) ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
    const auto range = [&](double& lo, double& hi) {
        lo = least_of(schema, -1e12);
        hi = limit(schema, "maximum", 1e12);
    };
    // (A drag crosses a small range in about 200 points; an open one in twentieths.)
    const auto speed_of = [](double lo, double hi) { return static_cast<float>(hi - lo > 200.0 ? 0.05 : std::max((hi - lo) / 200.0, 0.0005)); };
    // Numbers in a row (2 or 3): whether one was dragged.
    const auto numbers = [&](int count) {
        double v[3] = {};
        if (now.is_array()) {
            for (int i = 0; i < count && i < static_cast<int>(now.size()); ++i) {
                const Json& n = now[static_cast<usize>(i)];
                v[i] = n.is_number() ? n.get<double>() : 0.0;
            }
        } else if (now.is_number()) {
            for (double& n : v) n = now.get<double>();
        }
        double lo = -1e12, hi = 1e12;
        if (const auto items = schema.find("items"); items != schema.end() && items->is_object()) {
            lo = least_of(*items, lo);
            hi = limit(*items, "maximum", hi);
        }
        room_for_numbers(label.c_str());
        if (ImGui::DragScalarN(label.c_str(), ImGuiDataType_Double, v, count, speed_of(lo, hi), &lo, &hi, "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
            Json out = Json::array();
            for (int i = 0; i < count; ++i) out.push_back(v[i]);
            to = std::move(out);
        }
    };
    switch (kind) {
    case FieldKind::check: {
        bool on = now.is_boolean() && now.get<bool>();
        if (ImGui::Checkbox(label.c_str(), &on)) to = on;
        break;
    }
    case FieldKind::choice: {
        if (ImGui::BeginCombo(label.c_str(), unset ? "(not set)" : field_label(value_text(now)).c_str())) {
            for (const Json& choice : schema["enum"]) {
                if (!choice.is_null() && ImGui::Selectable(field_label(value_text(choice)).c_str(), choice == now)) to = choice;
            }
            ImGui::EndCombo();
        }
        break;
    }
    case FieldKind::whole: {
        double lo = 0.0, hi = 0.0;
        range(lo, hi);
        i64 v = now.is_number() ? now.get<i64>() : static_cast<i64>(std::min(std::max(0.0, lo), hi));
        const i64 least = static_cast<i64>(std::max(lo, -9.0e15)), most = static_cast<i64>(std::min(hi, 9.0e15));
        if (ImGui::DragScalar(label.c_str(), ImGuiDataType_S64, &v, 0.2f, &least, &most, "%lld", ImGuiSliderFlags_AlwaysClamp)) to = v;
        break;
    }
    case FieldKind::number: {
        double lo = 0.0, hi = 0.0;
        range(lo, hi);
        double v = now.is_number() ? now.get<double>() : std::min(std::max(0.0, lo), hi);
        // A setting of a small range is a slider: both its ends can be seen. One of a range whose ends are a
        // thousand times apart gives its small values as much room as its big ones. The rest are dragged, a
        // hundredth of what they are at a time; so is one far smaller than its range (0.0007 of 1).
        const double size = std::abs(v), wide = hi - lo;
        const u32 id = ImGui::GetID(label.c_str());
        if (ImGui::GetActiveID() != id || m_drag_id != id) {
            m_drag_id = id;
            m_drag_speed = static_cast<float>(size > 0.0 ? std::clamp(size * 0.01, 1e-6, 5.0) : wide > 200.0 ? 0.05 : std::max(wide / 200.0, 0.0005));
            m_drag_small = size > 0.0 && size < wide * 0.002;
        }
        const char* format = size > 0.0 && size < 0.01 ? "%.6f" : wide <= 1.0 || (size > 0.0 && size < 1.0) ? "%.4f" : wide <= 10.0 ? "%.3f" : "%.2f";
        const bool logarithmic = lo > 0.0 && hi / lo >= 1000.0;
        const bool changed = wide <= 100.0 && (logarithmic || !m_drag_small)
                                 ? ImGui::SliderScalar(label.c_str(), ImGuiDataType_Double, &v, &lo, &hi, format,
                                                       ImGuiSliderFlags_AlwaysClamp | (logarithmic ? ImGuiSliderFlags_Logarithmic : ImGuiSliderFlags_None))
                                 : ImGui::DragScalar(label.c_str(), ImGuiDataType_Double, &v, m_drag_speed, &lo, &hi, format, ImGuiSliderFlags_AlwaysClamp);
        if (changed) to = v;
        break;
    }
    case FieldKind::text: {
        std::array<char, 4096> text{};
        std::snprintf(text.data(), text.size(), "%s", now.is_string() ? now.get_ref<const std::string&>().c_str() : "");
        const usize most = std::min(static_cast<usize>(limit(schema, "maxLength", 4095.0)) + 1, text.size());
        ImGui::InputText(label.c_str(), text.data(), most);
        if (ImGui::IsItemDeactivatedAfterEdit()) to = std::string(text.data());
        break;
    }
    case FieldKind::triple: numbers(3); break;
    case FieldKind::pair: numbers(2); break;
    case FieldKind::colour: {
        float c[3] = {1.0f, 1.0f, 1.0f};
        if (now.is_array() && now.size() == 3) {
            for (usize i = 0; i < 3; ++i) c[i] = now[i].is_number() ? now[i].get<float>() : 1.0f;
        }
        if (ImGui::ColorEdit3(label.c_str(), c, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)) to = Json::array({c[0], c[1], c[2]});
        break;
    }
    case FieldKind::words: {
        std::string joined;
        if (now.is_array()) {
            for (const Json& w : now) {
                if (!w.is_string()) continue;
                if (!joined.empty()) joined += ", ";
                joined += w.get_ref<const std::string&>();
            }
        }
        std::array<char, 4096> text{};
        std::snprintf(text.data(), text.size(), "%s", joined.c_str());
        ImGui::InputTextWithHint(label.c_str(), "one, two, three", text.data(), text.size());
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            Json out = Json::array();
            std::string_view rest(text.data());
            while (!rest.empty()) {
                const usize comma = rest.find(',');
                std::string_view word = rest.substr(0, comma);
                while (!word.empty() && word.front() == ' ') word.remove_prefix(1);
                while (!word.empty() && word.back() == ' ') word.remove_suffix(1);
                if (!word.empty()) out.push_back(std::string(word));
                rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
            }
            to = std::move(out);
        }
        break;
    }
    case FieldKind::entity: to = entity_choice(label.c_str(), now, limit(schema, "minimum", 0.0) < 1.0); break;
    case FieldKind::person: to = person_choice(label.c_str(), now); break;
    case FieldKind::entities: {
        Json list = now.is_array() ? now : Json::array();
        ImGui::TextUnformatted(label.c_str());
        help();
        ImGui::Indent();
        for (usize i = 0; i < list.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (const std::optional<Json> one = entity_choice("##one", list[i], false)) {
                list[i] = *one;
                to = list;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(icons::x)) {
                list.erase(i);
                to = list;
                ImGui::PopID();
                break;
            }
            item_help("Take out", "Takes it off this list. The thing itself stays.");
            ImGui::PopID();
        }
        if (const std::optional<Json> one = entity_choice("Add##more", Json(), false)) {
            if (std::find(list.begin(), list.end(), *one) == list.end()) list.push_back(*one);
            to = list;
        }
        ImGui::Unindent();
        break;
    }
    case FieldKind::actions: to = actions_list(label.c_str(), now, static_cast<i64>(limit(schema, "maxItems", 8.0))); break;
    case FieldKind::group: {
        if (unset) ImGui::PopStyleColor();
        const bool shown = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
        help();
        if (shown) {
            Json inner = now.is_object() ? now : Json::object();
            if (fields(schema, told(), inner)) to = std::move(inner);
            ImGui::TreePop();
        }
        if (unset) ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
        break;
    }
    case FieldKind::list: to = any_list(name, label, schema, now, told()); break;
    case FieldKind::json: to = json_text(label.c_str(), now, type_of(schema) == "object", type_of(schema).empty()); break;
    }
    if (unset) ImGui::PopStyleColor();
    if (kind != FieldKind::group && kind != FieldKind::entities && kind != FieldKind::actions && kind != FieldKind::list) help();
    // (A list's or a group's own field that changed has said so already.)
    if (to && kind != FieldKind::group && kind != FieldKind::actions && kind != FieldKind::list) m_changed = ImGui::GetID("##changed");
    ImGui::PopID();
    return to;
}

bool CommandForm::fields(const Json& schema, std::string_view description, Json& args, const std::vector<std::string>& skip) {
    const auto properties = schema.find("properties");
    if (properties == schema.end() || !properties->is_object()) return false;
    bool changed = false;
    const auto required = schema.find("required");
    for (const std::string& name : field_order(schema)) {
        if (std::find(skip.begin(), skip.end(), name) != skip.end()) continue;
        const bool must = required != schema.end() && required->is_array() && std::find(required->begin(), required->end(), name) != required->end();
        ImGui::PushID(name.c_str());
        // An optional field that is set can be left out again: a cross before it.
        if (!must && args.contains(name)) {
            if (ImGui::SmallButton(icons::x)) {
                args.erase(name);
                changed = true;
            }
            item_help("Leave it out", "Back to not set: the command then does as it does by itself.");
            ImGui::SameLine();
        }
        const Json now = args.contains(name) ? args[name] : Json();
        const std::string label = field_label(name, *properties);
        // (Nothing at all is a value of its own for some: "no area", which is not "leave the area as it is".)
        const bool none = may_be_null((*properties)[name]);
        if (none && args.contains(name) && now.is_null()) {
            ImGui::TextDisabled("None");
            ImGui::SameLine();
            ImGui::TextUnformatted(label.c_str());
            if (const std::string tip = field_help(description, name); !tip.empty()) item_help(label, tip);
        } else {
            if (std::optional<Json> to = field(name, (*properties)[name], now, description, label)) {
                args[name] = std::move(*to);
                changed = true;
            }
            if (none) {
                if (ImGui::SmallButton("None")) {
                    args[name] = nullptr;
                    m_changed = ImGui::GetItemID();
                    changed = true;
                }
                item_help(label + ": none", "Takes it away. Not the same as leaving it out, which keeps what there is.");
            }
        }
        ImGui::PopID();
    }
    return changed;
}

std::optional<Json> CommandForm::person_choice(const char* label, const Json& now) {
    std::optional<Json> to;
    const std::vector<world::Person>& people = m_state.scene.people;
    std::string current = "(choose)";
    if (now.is_number_integer()) {
        const world::Person* p = world::find_person(people, now.get<world::PersonId>());
        current = p == nullptr ? "#" + std::to_string(now.get<u64>()) + " (not here)" : p->name.empty() ? "#" + std::to_string(p->id) : p->name;
    }
    if (!ImGui::BeginCombo(label, current.c_str())) return to;
    if (ImGui::IsWindowAppearing()) {
        m_search[0] = '\0';
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##search", "Find a person", m_search, sizeof m_search);
    constexpr usize k_most = 100;
    if (ImGui::IsWindowAppearing() || m_found_for != m_search || m_found_in != m_state.scene_generation) {
        m_found_for = m_search;
        m_found_in = m_state.scene_generation;
        m_found.clear();
        for (const world::Person& p : people) {
            if (!contains_any_case(p.name, m_search)) continue;
            m_found.push_back(p.id);
            if (m_found.size() == k_most) break;
        }
    }
    for (const u64 id : m_found) {
        const world::Person* p = world::find_person(people, static_cast<world::PersonId>(id));
        if (p == nullptr) continue;
        ImGui::PushID(static_cast<int>(id));
        if (ImGui::Selectable(p->name.empty() ? "(unnamed)" : p->name.c_str(), now.is_number_integer() && now.get<u64>() == id)) to = id;
        ImGui::PopID();
    }
    if (m_found.empty()) ImGui::TextDisabled("Nobody is called that.");
    if (m_found.size() == k_most) ImGui::TextDisabled("More: search by name.");
    ImGui::EndCombo();
    return to;
}

std::optional<Json> CommandForm::entity_choice(const char* label, const Json& now, bool may_be_none) {
    std::optional<Json> to;
    std::string current = "(choose)";
    if (now.is_number_integer() && now.get<u64>() != 0) {
        const world::Entity* e = m_state.scene.find(now.get<u64>());
        current = e == nullptr ? "#" + std::to_string(now.get<u64>()) + " (not here)" : e->name.empty() ? "#" + std::to_string(e->id) : e->name;
    } else if (now.is_number_integer() && may_be_none) {
        current = "(none)";
    } else if (now == "$other") {
        current = k_who;
    }
    if (ImGui::BeginCombo(label, current.c_str())) {
        if (ImGui::IsWindowAppearing()) {
            m_search[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##search", "Search the scene", m_search, sizeof m_search);
        if (may_be_none && ImGui::Selectable("(none)")) to = 0;
        if (m_in_actions && ImGui::Selectable(k_who, now == "$other")) to = "$other";
        if (const world::Entity* picked = m_state.scene.find(m_state.selected)) {
            if (ImGui::Selectable(("Picked now: " + picked->name).c_str())) to = picked->id;
        }
        // (The first 100 found, looked for again only when the words or the scene change: a big world stays smooth.)
        constexpr usize k_most = 100;
        const u64 scene = (m_state.scene.identity() * 0x9E3779B97F4A7C15ull) ^ m_state.scene.list_edits();
        if (ImGui::IsWindowAppearing() || m_found_for != m_search || m_found_in != scene) {
            m_found_for = m_search;
            m_found_in = scene;
            m_found.clear();
            for (const world::Entity& e : m_state.scene.entities()) {
                if (!contains_any_case(e.name, m_search)) continue;
                m_found.push_back(e.id);
                if (m_found.size() == k_most) break;
            }
        }
        for (usize i = 0; i < m_found.size(); ++i) {
            const world::Entity* e = m_state.scene.find(m_found[i]);
            if (e == nullptr) continue;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(e->name.empty() ? "(unnamed)" : e->name.c_str(), now.is_number_integer() && now.get<u64>() == e->id)) to = e->id;
            ImGui::PopID();
        }
        if (m_found.empty()) ImGui::TextDisabled("Nothing is called that.");
        if (m_found.size() == k_most) ImGui::TextDisabled("More: search by name, or pick it in the view first.");
        ImGui::EndCombo();
    }
    return to;
}

std::string action_problem(const ai::CommandRegistry& commands, const Json& action) {
    const std::string name = action.value("command", std::string());
    const ai::CommandDesc* c = commands.find(name);
    if (c == nullptr) return "there is no command '" + name + "'";
    const Json args = action.contains("args") ? action["args"] : Json::object();
    return ai::validate_args(c->input_schema, trigger_args_with_other(args, 1));
}

std::optional<Json> CommandForm::actions_list(const char* label, const Json& now, i64 most) {
    // A list with a command still missing something (a message with no words) is kept here, not in the scene.
    const u32 id = ImGui::GetID(label);
    auto draft = m_action_drafts.find(id);
    if (draft != m_action_drafts.end() && draft->second.from != now) {
        m_action_drafts.erase(draft);
        draft = m_action_drafts.end();
    }
    Json list = draft != m_action_drafts.end() ? draft->second.written : now.is_array() ? now : Json::array();
    bool changed = false;
    const auto choose = [&](const char* combo, const std::string& current) -> std::optional<std::string> {
        std::optional<std::string> chosen;
        if (ImGui::BeginCombo(combo, current.c_str())) {
            for (const std::string_view name : key_commands()) {
                if (!trigger_may_run(name)) continue;
                const std::string text(name);
                if (ImGui::Selectable(field_label(name).c_str(), text == current)) chosen = text;
                if (const ai::CommandDesc* c = m_commands.find(name)) {
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) item_help(field_label(name), c->description);
                }
            }
            ImGui::EndCombo();
        }
        return chosen;
    };
    const auto begun = [&](const std::string& name) {
        Json args = Json::object();
        const ai::CommandDesc* c = m_commands.find(name);
        const auto required = c != nullptr ? c->input_schema.find("required") : Json::const_iterator();
        if (c != nullptr && required != c->input_schema.end() && required->is_array()) {
            const DVec3 at = ahead_of_camera(m_state.camera, 5.0);
            for (const Json& r : *required) {
                const std::string field = r.get<std::string>();
                const Json& schema = c->input_schema["properties"][field];
                const FieldKind kind = field_kind(field, schema);
                if (kind == FieldKind::person) continue; // (said to be missing until one is chosen)
                args[field] = kind == FieldKind::entity ? Json("$other")
                                                                             : field_start(field, schema, Json::array({at.x, at.y, at.z}), m_state.selected);
            }
        }
        return Json{{"command", name}, {"args", std::move(args)}};
    };
    ImGui::TextUnformatted(label);
    item_help(label, "Commands run one after another, as the game's own logic: open a door, play a sound, show a message.");
    ImGui::Indent();
    const bool outer = std::exchange(m_in_actions, true);
    for (usize i = 0; i < list.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const std::string command = list[i].value("command", std::string());
        ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - button_width(icons::x) - ImGui::GetStyle().ItemSpacing.x * 2.0f, ImGui::GetFontSize() * 6.0f));
        if (const std::optional<std::string> other = choose("##command", field_label(command)); other && *other != command) {
            list[i] = begun(*other);
            m_changed = ImGui::GetID("##command");
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(icons::x)) {
            list.erase(i);
            m_changed = ImGui::GetItemID();
            changed = true;
            ImGui::PopID();
            break;
        }
        item_help("Take out", "Takes this command off the list.");
        if (const ai::CommandDesc* c = m_commands.find(command); c != nullptr && c->input_schema.contains("properties") && !c->input_schema["properties"].empty()) {
            if (ImGui::TreeNodeEx("Settings", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen)) {
                Json args = list[i].contains("args") && list[i]["args"].is_object() ? list[i]["args"] : Json::object();
                if (fields(c->input_schema, c->description, args)) {
                    list[i]["args"] = std::move(args);
                    changed = true;
                }
                ImGui::TreePop();
            }
        }
        if (draft != m_action_drafts.end()) {
            if (const std::string wrong = action_problem(m_commands, list[i]); !wrong.empty()) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(to_imvec(k_error), "Not kept until this is filled in: %s", wrong.c_str());
                ImGui::PopTextWrapPos();
            }
        }
        ImGui::PopID();
    }
    m_in_actions = outer;
    if (static_cast<i64>(list.size()) < most) {
        if (const std::optional<std::string> added = choose("##add", "+ Add a command")) {
            list.push_back(begun(*added));
            m_changed = ImGui::GetID("##add");
            changed = true;
        }
    }
    ImGui::Unindent();
    if (!changed) return std::nullopt;
    if (std::any_of(list.begin(), list.end(), [&](const Json& a) { return !action_problem(m_commands, a).empty(); })) {
        m_action_drafts[id] = {std::move(list), now};
        return std::nullopt;
    }
    m_action_drafts.erase(id);
    return list;
}

std::optional<Json> CommandForm::any_list(std::string_view name, const std::string& label, const Json& schema, const Json& now, std::string_view about) {
    constexpr usize k_most_shown = 200; // (a longer one is written as a whole)
    if (now.is_array() && now.size() > k_most_shown) return json_text(label.c_str(), now, false, false);
    Json list = now.is_array() ? now : Json::array();
    bool changed = false;
    ImGui::TextUnformatted(label.c_str());
    item_help(label, about.empty() ? "A list: add to it with the button under it." : about);
    ImGui::Indent();
    Json items = schema["items"];
    if (const auto ref = schema.find("x-ref"); ref != schema.end()) items["x-ref"] = *ref;
    const usize least = static_cast<usize>(std::max(limit(schema, "minItems", 0.0), 0.0));
    for (usize i = 0; i < list.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(list.size() <= least);
        const bool out = ImGui::SmallButton(icons::x);
        ImGui::EndDisabled();
        item_help("Take out", "Takes this one off the list.");
        if (out) {
            list.erase(i);
            m_changed = ImGui::GetItemID();
            changed = true;
            ImGui::PopID();
            break;
        }
        ImGui::SameLine();
        if (std::optional<Json> to = field(one_of(name), items, list[i], about, std::to_string(i + 1))) {
            list[i] = std::move(*to);
            changed = true;
        }
        ImGui::PopID();
    }
    ImGui::BeginDisabled(static_cast<double>(list.size()) >= limit(schema, "maxItems", 1e6));
    if (ImGui::SmallButton("+ Add")) {
        const DVec3 at = ahead_of_camera(m_state.camera, 5.0);
        grow_list(name, schema, list, Json::array({at.x, at.y, at.z}), m_state.selected);
        m_changed = ImGui::GetItemID();
        changed = true;
    }
    ImGui::EndDisabled();
    item_help("Add one more", "A point begins where the camera looks: fly along and add as you go.");
    ImGui::Unindent();
    if (!changed) return std::nullopt;
    return list;
}

void CommandForm::of(std::string_view what) {
    if (m_of == what) return;
    m_of = what;
    m_drafts.clear();
    m_action_drafts.clear();
}

std::optional<Json> CommandForm::json_text(const char* label, const Json& now, bool object, bool words) {
    std::optional<Json> to;
    const u32 id = ImGui::GetID(label);
    auto draft = m_drafts.find(id);
    if (draft != m_drafts.end() && draft->second.from != now) {
        m_drafts.erase(draft);
        draft = m_drafts.end();
    }
    std::array<char, 16384> text{};
    const std::string shown = draft != m_drafts.end() ? draft->second.written : now.is_null() ? std::string() : now.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (shown.size() >= text.size()) {
        ImGui::TextDisabled("%s: too long to edit here (%zu letters)", label, shown.size());
        return to;
    }
    std::memcpy(text.data(), shown.c_str(), shown.size() + 1);
    ImGui::InputTextWithHint(label, object ? "{\"name\": value}" : words ? "a name, a number or [x, y, z]" : "[1, 2, 3]", text.data(), text.size());
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        const std::string written(text.data());
        Json read = Json::parse(written, nullptr, false);
        if (written.empty()) {
            m_drafts.erase(id);
        } else if (read.is_discarded() && words && std::isalpha(static_cast<unsigned char>(written[0])) != 0) {
            m_drafts.erase(id);
            to = written;
        } else if (read.is_discarded()) {
            m_drafts[id] = {written, now}; // (kept as written, and said below)
        } else {
            m_drafts.erase(id);
            to = std::move(read);
        }
    }
    if (m_drafts.contains(id)) {
        ImGui::TextColored(to_imvec(k_error), "Not written right yet: a word needs \"quotes\", a list [brackets].");
    }
    return to;
}

// --- The Commands panel ---

void CommandsPanel::open(const std::string& name) {
    m_form.of("");
    m_form.of(name);
    m_open = name;
    m_args = Json::object();
    m_result.clear();
    m_ok = true;
    const ai::CommandDesc* c = m_commands.find(name);
    if (c == nullptr) {
        m_open.clear();
        return;
    }
    // The required ones begin with a value that is allowed, so the form says what it needs.
    const DVec3 at = ahead_of_camera(m_state.camera, 5.0);
    const Json ahead = Json::array({at.x, at.y, at.z});
    const auto required = c->input_schema.find("required");
    if (required == c->input_schema.end() || !required->is_array()) return;
    for (const Json& r : *required) {
        const std::string field = r.get<std::string>();
        if (Json start = field_start(field, c->input_schema["properties"][field], ahead, m_state.selected); !start.is_null()) m_args[field] = std::move(start);
    }
}

void CommandsPanel::draw() {
    if (!m_state.command_form.empty()) {
        open(m_state.command_form);
        m_state.command_form.clear();
    }
    if (!m_open.empty()) {
        if (const ai::CommandDesc* c = m_commands.find(m_open)) {
            draw_one(*c);
            return;
        }
        m_open.clear();
    }
    draw_history();
    draw_list();
}

void CommandsPanel::draw_history() {
    ImGui::SeparatorText("History");
    ImGui::BeginDisabled(!m_commands.can_undo() && !undo_can_drop(m_state));
    if (ImGui::Button("Undo")) (void)m_state.ground_wait.run(m_state, m_commands, "undo", ai::Json::object());
    ImGui::EndDisabled();
    item_help("Undo", "Takes the last change back.", "Ctrl+Z");
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_commands.can_redo());
    if (ImGui::Button("Redo")) (void)m_commands.execute("redo");
    ImGui::EndDisabled();
    item_help("Redo", "Makes the change taken back again.", "Ctrl+Y");
    const std::vector<std::string> undo = m_commands.undo_names();
    const std::vector<std::string> redo = m_commands.redo_names();
    if (undo.empty() && redo.empty()) {
        ImGui::TextDisabled("Nothing to undo yet.");
        return;
    }
    // At most six lines high (it scrolls), its newest step in sight: the commands under it stay in reach.
    const float rows = std::min(static_cast<float>(undo.size() + redo.size()), 6.0f);
    if (ImGui::BeginChild("history", ImVec2(0.0f, rows * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().WindowPadding.y * 2.0f), ImGuiChildFlags_Borders)) {
        ImGuiListClipper clipper; // (only the steps in sight drawn)
        clipper.Begin(static_cast<int>(undo.size() + redo.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const usize i = static_cast<usize>(row);
                if (i < undo.size()) {
                    ImGui::BulletText("%s", field_label(undo[i]).c_str());
                } else {
                    ImGui::TextDisabled("  (undone) %s", field_label(redo[redo.size() - 1 - (i - undo.size())]).c_str());
                }
            }
        }
        if (undo.size() != m_history_shown) ImGui::SetScrollY(std::max(0.0f, static_cast<float>(undo.size()) - rows) * ImGui::GetTextLineHeightWithSpacing());
        m_history_shown = undo.size();
    }
    ImGui::EndChild();
}

void CommandsPanel::draw_list() {
    ImGui::SeparatorText("All commands");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##command_filter", "Search by name or by what it does", m_filter, sizeof m_filter);
    const auto& commands = m_commands.commands();
    if (m_found_for != m_filter || m_found_of != commands.size()) {
        m_found_for = m_filter;
        m_found_of = commands.size();
        m_found.clear();
        // Those named so first ("sound emitter" finds set_sound_emitter), then those that speak of it.
        std::string name = m_found_for;
        std::replace(name.begin(), name.end(), ' ', '_');
        for (usize i = 0; i < commands.size(); ++i) {
            if (contains_any_case(commands[i].name, name)) m_found.push_back(i);
        }
        if (!m_found_for.empty()) {
            for (usize i = 0; i < commands.size(); ++i) {
                if (!contains_any_case(commands[i].name, name) && contains_any_case(commands[i].description, m_found_for)) m_found.push_back(i);
            }
        }
    }
    if (m_found.empty()) {
        ImGui::TextDisabled("No command is called that or speaks of it.");
        return;
    }
    if (!ImGui::BeginTable("commands", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY)) return;
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 11.0f);
    ImGui::TableSetupColumn("What it does");
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    // One line a command, its whole description in its card, and only the rows in sight drawn: a few
    // hundred commands cost what a screenful does. A click opens its form.
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(m_found.size()));
    std::string clicked;
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const ai::CommandDesc& command = commands[m_found[static_cast<usize>(row)]];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Selectable(command.name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) clicked = command.name;
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) item_help(command.name, command.description);
            ImGui::TableNextColumn();
            const usize end = std::min(command.description.find('\n'), command.description.size());
            ImGui::TextUnformatted(command.description.data(), command.description.data() + end);
        }
    }
    ImGui::EndTable();
    if (!clicked.empty()) open(clicked);
}

void CommandsPanel::draw_one(const ai::CommandDesc& command) {
    if (ImGui::Button("< All commands")) {
        m_open.clear();
        return;
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(look().bold_font, 0.0f);
    ImGui::TextUnformatted(command.name.c_str());
    ImGui::PopFont();
    // What it does: its first lines, the rest by scrolling.
    if (ImGui::BeginChild("about", ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 5.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY)) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(command.description.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
    (void)m_form.fields(command.input_schema, command.description, m_args);
    if (ImGui::Button(command.read_only ? "Ask" : "Run")) {
        const ai::CommandResult result = m_commands.execute(command.name, m_args, {});
        m_ok = result.ok;
        m_result = result.ok ? (result.value.is_null() ? std::string("Done.") : result.value.dump(2, ' ', false, Json::error_handler_t::replace)) : result.error;
        constexpr usize k_most = 20000; // (letters: a report of a whole world stays quick to draw)
        if (m_result.size() > k_most) m_result = m_result.substr(0, k_most) + "\n... (cut here)";
    }
    item_help(command.read_only ? "Ask" : "Run", command.read_only ? "Changes nothing: says what it finds below." : "Runs it with what is set here. Undo takes a change back.");
    if (m_result.empty()) return;
    ImGui::SameLine();
    if (ImGui::Button("Copy the answer")) ImGui::SetClipboardText(m_result.c_str());
    item_help("Copy the answer", "Puts it on the clipboard, to paste elsewhere.");
    if (ImGui::BeginChild("answer", ImVec2(0.0f, std::max(ImGui::GetContentRegionAvail().y, ImGui::GetTextLineHeightWithSpacing() * 6.0f)), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
        if (m_ok) {
            ImGui::TextUnformatted(m_result.data(), m_result.data() + m_result.size());
        } else {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(to_imvec(k_error), "%s", m_result.c_str());
            ImGui::PopTextWrapPos();
        }
    }
    ImGui::EndChild();
}

} // namespace giant::editor
