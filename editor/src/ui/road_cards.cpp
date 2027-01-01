#include "road_cards.h"

#include "asset_browser.h"
#include "cards.h"
#include "look.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace giant::editor {

namespace {

using ai::Json;

constexpr float k_degrees = 57.29578f;

// A slider over a look: follows the mouse; the dot puts it back to its default. Its new value, or null for the default.
std::optional<Json> slider(const char* label, float value, float usual, float min, float max, const char* format, const char* about) {
    std::optional<Json> out;
    if (Cards::reset_dot(value != usual, label)) out = Json(nullptr);
    if (ImGui::SliderFloat(label, &value, min, max, format, ImGuiSliderFlags_AlwaysClamp)) out = Json(value);
    item_help(about);
    return out;
}

void say_length(char (&out)[64], double metres) {
    if (metres < 1000.0) std::snprintf(out, sizeof out, "%.0f m long", metres);
    else std::snprintf(out, sizeof out, "%.2f km long", metres / 1000.0);
}

} // namespace

std::optional<float> RoadCards::held(const char* label, float value, float speed, float min, float max, const char* format,
                                     const char* about) {
    const ImGuiID id = ImGui::GetID(label);
    float shown = m_held == id ? m_value : value;
    std::optional<float> out;
    if (ImGui::DragFloat(label, &shown, speed, min, max, format, ImGuiSliderFlags_AlwaysClamp)) {
        m_held = id;
        m_value = shown;
    }
    if (m_held == id && !ImGui::IsItemActive()) {
        if (ImGui::IsItemDeactivatedAfterEdit()) out = m_value;
        m_held = 0; // (let go, or never seen let go: its card folded, another road picked)
    }
    item_help(about);
    return out;
}

std::optional<std::string> RoadCards::file(const char* label, const std::string& now, const char* about) {
    const ImGuiID id = ImGui::GetID(label);
    std::optional<std::string> out;
    std::array<char, 1024> still{};
    std::array<char, 1024>& text = m_typing == id ? m_text : still;
    if (m_typing != id) std::memcpy(text.data(), now.data(), std::min(now.size(), text.size() - 1));
    if (Cards::reset_dot(!now.empty(), label)) out = std::string();
    ImGui::InputTextWithHint(label, "drop a picture here", text.data(), text.size());
    if (ImGui::IsItemDeactivatedAfterEdit()) out = std::string(text.data());
    if (ImGui::IsItemActive()) {
        if (m_typing != id) m_text = still;
        m_typing = id;
    } else if (m_typing == id) {
        m_typing = 0;
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(k_asset_payload); p != nullptr && p->DataSize == static_cast<int>(sizeof(AssetPayload))) {
            AssetPayload asset{};
            std::memcpy(&asset, p->Data, sizeof asset);
            asset.path[sizeof asset.path - 1] = '\0';
            out = std::string(asset.path);
        }
        ImGui::EndDragDropTarget();
    }
    item_help(about);
    return out;
}

void RoadCards::road(const Item& item, DetailsEdit& edit) {
    const world::RecipeStep& s = item.step;
    if (m_measured != s.path) {
        m_measured = s.path;
        const std::vector<world::RecipePathSample> line = world::recipe_path_spline(s.path);
        m_length = line.empty() ? 0.0 : line.back().along;
    }
    char length[64];
    say_length(length, m_length);
    ImGui::TextDisabled("%s, %zu points", length, s.path.size());
    bool on = s.enabled;
    if (ImGui::Checkbox("There", &on)) edit.set("enabled", on ? Json(nullptr) : Json(false));
    item_help("Off: kept with all its settings, but not in the world.");
    int surface = static_cast<int>(s.surface);
    if (ImGui::Combo("Surface", &surface, "Bare ground\0Trail\0Road\0")) {
        edit.set("surface", world::path_surface_name(static_cast<world::PathSurface>(surface)));
    }
    item_help("A road lays asphalt, a trail wears a path into the ground, bare ground only levels the way.");

    if (s.path.empty()) return;
    const float widest = s.surface == world::PathSurface::plain ? world::k_max_recipe_path_width : world::k_max_surfaced_path_width;
    if (item.point && *item.point < s.path.size()) {
        if (const auto w = held("Width at this point (m)", s.path[*item.point].width, 0.05f, 0.5f, widest, "%.1f",
                                "How wide it is at the picked point. It widens and narrows evenly between points.")) {
            edit.run("change_path_point", {{"name", item.name}, {"point", *item.point}, {"width", *w}});
        }
    }
    // (All of it: each point by the same share, so a road that narrows still does.)
    float widths = 0.0f;
    for (const world::RecipePathPoint& p : s.path) widths = std::max(widths, p.width);
    if (const auto w = held("Width (m)", widths, 0.05f, 0.5f, widest, "%.1f", "How wide it is where it is widest. The rest widens with it.");
        w && widths > 0.0f) {
        Json path = Json::array();
        for (const world::RecipePathPoint& p : s.path) {
            path.push_back({{"x", p.x}, {"z", p.z}, {"width", std::clamp(p.width * *w / widths, 0.5f, widest)}});
        }
        edit.set("path", std::move(path));
    }
    if (Cards::reset_dot(std::fabs(s.amount - 0.1f) > 1e-6f, "Steepest")) edit.set("amount", nullptr);
    if (const auto g = held("Steepest (%)", s.amount * 100.0f, 0.1f, 1.0f, 100.0f, "%.1f",
                            "How steeply it may climb. On steeper land it cuts into the hill or is built up over the dip.")) {
        edit.set("amount", *g / 100.0f);
    }
    if (const auto f = held("Blend into land (m)", s.falloff, 0.05f, 0.0f, 256.0f, "%.1f",
                            "How far past its sides the ground slopes back to the land around it.")) {
        edit.set("falloff", *f);
    }
    if (s.surface == world::PathSurface::trail) {
        const world::RecipeStep usual;
        if (Cards::reset_dot(s.dip != usual.dip, "Worn dip")) edit.set("dip", nullptr);
        if (const auto d = held("Worn dip (m)", s.dip, 0.005f, 0.0f, world::k_max_path_dip, "%.2f", "How deep feet have worn its middle down.")) {
            edit.set("dip", *d);
        }
    }
}

void RoadCards::look(const Item& item, DetailsEdit& edit) {
    const world::RecipeStep& s = item.step;
    const world::RecipeStep usual;
    int layer = static_cast<int>(s.layer);
    if (Cards::reset_dot(s.layer != 0, "Ground under it")) edit.set("layer", nullptr);
    if (ImGui::Combo("Ground under it", &layer, "As it is\0Layer 1\0Layer 2\0Layer 3\0Layer 4\0Layer 5\0Layer 6\0Layer 7\0")) edit.set("layer", layer);
    item_help("The terrain layer painted along it, such as gravel or dirt (Terrain panel, Layers).");
    if (const auto v = slider("Paint fades over (m)", s.edge, usual.edge, 0.0f, world::k_max_path_edge, "%.2f", "How far past its sides that paint fades out.")) {
        edit.set("edge", *v);
    }
    if (s.surface != world::PathSurface::road) return;
    float color[3] = {s.road_color.x, s.road_color.y, s.road_color.z};
    if (Cards::reset_dot(!(s.road_color == usual.road_color), "Colour")) edit.set("road", {{"color", nullptr}});
    if (ImGui::ColorEdit3("Colour", color, ImGuiColorEditFlags_Float)) edit.set("road", {{"color", {color[0], color[1], color[2]}}});
    item_help("The road's colour. With a colour picture it tints the picture: white leaves it as it is.");
    if (const auto v = slider("Roughness", s.road_roughness, usual.road_roughness, 0.0f, 1.0f, "%.2f", "0 mirror smooth, 1 dull. Fresh asphalt is about 0.8.")) {
        edit.set("road", {{"roughness", *v}});
    }
    if (const auto v = slider("Soft edge", s.road_soft_edge, usual.road_soft_edge, 0.0f, 1.0f, "%.2f",
                              "How raggedly its sides break up into the ground. 0: a clean edge.")) {
        edit.set("road", {{"soft_edge", *v}});
    }
    if (!ImGui::TreeNode("Pictures")) return;
    if (Cards::reset_dot(s.road_tiling != usual.road_tiling, "Picture size")) edit.set("road", {{"tiling", nullptr}});
    if (const auto v = held("Picture size (m)", s.road_tiling, 0.02f, world::k_min_road_tiling, world::k_max_road_tiling, "%.2f",
                            "How many metres of road one picture covers, as a tile. A picture of the whole road goes by Picture length.")) {
        edit.set("road", {{"tiling", *v}});
    }
    const auto map = [&](const char* label, const char* key, const std::string& now, const char* about) {
        if (const auto path = file(label, now, about)) edit.set("road", {{"maps", {{key, path->empty() ? Json(nullptr) : Json(*path)}}}});
    };
    map("Colour picture", "base_color", s.road_maps.base_color, "What the road looks like from above. Set Colour to white to see it as it is.");
    map("Bumps", "normal", s.road_maps.normal, "Its normal map: small bumps that catch the light.");
    map("Roughness picture", "roughness", s.road_maps.roughness, "Where it is dull and where it shines.");
    map("Shaded cracks", "occlusion", s.road_maps.occlusion, "Its ambient occlusion map: dark where light does not reach.");
    // (A road pack's picture is of the road itself, verges and lines in it.)
    if (Cards::reset_dot(s.road_image != usual.road_image, "Picture shows")) edit.set("road", {{"image", nullptr}});
    int kind = static_cast<int>(s.road_image);
    if (ImGui::Combo("Picture shows", &kind, "Auto\0A tile, repeated\0The whole road\0Half the road\0")) {
        edit.set("road", {{"image", world::road_image_kind_name(static_cast<world::RoadImageKind>(kind))}});
    }
    item_help("A tile is repeated all over. A picture of the road, with its lines and verges, is fitted from side to side; half a road is "
              "mirrored. Auto: a picture that fades out (its transparency) along its sides is one of a road.");
    if (s.road_image != world::RoadImageKind::tile) {
        if (Cards::reset_dot(s.road_image_way != usual.road_image_way, "Road runs")) edit.set("road", {{"image_way", nullptr}});
        int way = static_cast<int>(s.road_image_way);
        if (ImGui::Combo("Road runs", &way, "Auto\0Up the picture\0Left to right\0")) {
            edit.set("road", {{"image_way", world::road_image_way_name(static_cast<world::RoadImageWay>(way))}});
        }
        item_help("Which way the road goes in a picture of a road.");
        bool flipped = s.road_image_flipped;
        if (Cards::reset_dot(flipped, "Swap sides")) edit.set("road", {{"image_flipped", nullptr}});
        if (ImGui::Checkbox("Swap sides", &flipped)) edit.set("road", {{"image_flipped", flipped ? Json(true) : Json(nullptr)}});
        item_help("The picture the other way round. For half a road whose verge came out in the middle.");
        if (Cards::reset_dot(s.road_image_length != usual.road_image_length, "Picture length")) edit.set("road", {{"image_length", nullptr}});
        if (const auto v = held("Picture length (m)", s.road_image_length, 0.05f, 0.0f, world::k_max_road_image_length, "%.2f",
                                "How many metres along the road a picture of a road covers. 0: as many as leave it unstretched.")) {
            edit.set("road", {{"image_length", *v}});
        }
        bool clear = s.road_clear_crossings;
        if (Cards::reset_dot(!clear, "Clear crossings")) edit.set("road", {{"clear_crossings", nullptr}});
        if (ImGui::Checkbox("Clear crossings", &clear)) edit.set("road", {{"clear_crossings", clear ? Json(nullptr) : Json(false)}});
        item_help("Where roads cross, a picture's painted lines and verges stop instead of running over the other road, and its light and dark stretches turn to one even tone there.");
    }
    ImGui::TreePop();
}

void RoadCards::wear(const Item& item, DetailsEdit& edit) {
    const world::RecipeStep& s = item.step;
    const world::RecipeStep usual;
    if (s.surface == world::PathSurface::plain) {
        ImGui::TextDisabled("Bare ground does not wear.");
        return;
    }
    if (const auto v = slider("Wear", s.wear, usual.wear, 0.0f, 1.0f, "%.2f",
                              s.surface == world::PathSurface::road ? "0 new, 1 worn out: cracks, patches and potholes placed along it."
                                                                    : "0 new, 1 worn out: ruts and mud holes placed along it.")) {
        edit.set("wear", *v);
    }
    if (s.surface == world::PathSurface::road) {
        if (const auto v = slider("Puddles", s.road_puddles, usual.road_puddles, 0.0f, world::k_max_road_puddles, "%.2f",
                                  "How much water stands in its wheel tracks and along its sides while it rains. The weather makes and dries them.")) {
            edit.set("road", {{"puddles", *v}});
        }
        // (Only with a roughness image to shift; a value given stays in reach so it can be taken back.)
        if (!s.road_maps.roughness_metal.empty() || !s.road_maps.roughness.empty() || s.road_dry_roughness >= 0.0f) {
            // (Automatic shows the mean it brings a glossy image to: what a dry road gets unless the image is right already.)
            const AutoEdit<float> dry = Cards::auto_float(
                "Dry roughness", world::k_road_dry_roughness,
                s.road_dry_roughness >= 0.0f ? std::optional<float>(s.road_dry_roughness) : std::nullopt, 0.0f, 1.0f, "%.2f",
                "What its roughness image comes to on a dry day. Automatic: an image that looks wet or polished is made dull as dry "
                "tarmac, a right one is left alone. 0: exactly as the image has it. Rain and ice still make the road shine.");
            if (dry.changed) edit.set("road", {{"dry_roughness", dry.value ? Json(*dry.value) : Json(nullptr)}});
        }
        if (const auto v = slider("Tracks in snow", s.road_snow_tracks, usual.road_snow_tracks, 0.0f, 1.0f, "%.2f",
                                  "How far wheels have packed the snow down. 0: nobody has driven here.")) {
            edit.set("road", {{"snow_tracks", *v}});
        }
    }
    if (s.wear > 0.0f && ImGui::TreeNode("pictures", "Your own wear pictures (%zu)", s.wear_pictures.size())) {
        // (The list as commands take it, one entry changed.)
        const auto with = [&](usize i, const char* key, const Json& value) {
            world::GroundRecipe one;
            one.steps.push_back(s);
            Json list = Json::parse(world::save_ground_recipe(one, false))[0]["wear_pictures"];
            list[i][key] = value;
            edit.set("wear_pictures", std::move(list));
        };
        for (usize i = 0; i < s.wear_pictures.size(); ++i) {
            const world::WearPicture& w = s.wear_pictures[i];
            const world::WearPicture plain;
            ImGui::PushID(static_cast<int>(i));
            const std::string& path = w.maps.base_color;
            const std::string shown = path.empty() ? "Picture " + std::to_string(i + 1) : path.substr(path.find_last_of('/') + 1);
            const bool open = ImGui::TreeNode("picture", "%s", shown.c_str());
            if (open) {
                if (const auto v = slider("Size (m)", w.size, plain.size, 0.1f, 8.0f, "%.2f", "How long each one is.")) with(i, "size", v->is_null() ? Json(plain.size) : *v);
                if (const auto v = slider("One every (m)", w.every, plain.every, 1.0f, 200.0f, "%.0f", "How far apart they lie on a worn out road.")) {
                    with(i, "every", v->is_null() ? Json(plain.every) : *v);
                }
                if (const auto v = slider("Depth (m)", w.depth, plain.depth, 0.0f, 0.5f, "%.2f", "How deep its dark parts sink, with a height picture.")) {
                    with(i, "depth", v->is_null() ? Json(plain.depth) : *v);
                }
                if (ImGui::SmallButton("Take it out")) {
                    world::GroundRecipe one;
                    one.steps.push_back(s);
                    Json list = Json::parse(world::save_ground_recipe(one, false))[0]["wear_pictures"];
                    list.erase(i);
                    edit.set("wear_pictures", list.empty() ? Json(nullptr) : std::move(list));
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (s.wear_pictures.size() < world::k_max_wear_pictures) {
            if (const auto path = file("Add a picture", {}, "A crack, a patch or a stain with a see-through background: drop it here and it is scattered along the road.");
                path && !path->empty()) {
                world::GroundRecipe one;
                one.steps.push_back(s);
                Json list = Json::parse(world::save_ground_recipe(one, false))[0].value("wear_pictures", Json::array());
                list.push_back({{"maps", {{"base_color", *path}}}});
                edit.set("wear_pictures", std::move(list));
            }
        }
        ImGui::TreePop();
    }
}

void RoadCards::roadside(const Item& item, const world::Scene& scene, DetailsEdit& edit) {
    const world::RecipeStep& s = item.step;
    if (s.surface == world::PathSurface::plain) {
        ImGui::TextDisabled("Make it a trail or a road to stand things along it.");
        return;
    }
    static constexpr const char* k_styles[] = {"none", "country", "town", "highway", "trail"};
    int style = -1;
    const std::string preview = s.props.empty() ? "Bare" : std::to_string(s.props.size()) + (s.props.size() == 1 ? " kind of thing" : " kinds of things");
    if (ImGui::BeginCombo("Roadside", preview.c_str())) {
        static constexpr const char* k_names[] = {"Bare", "Country: power poles, rails, signs", "Town: street lamps, signs", "Highway: rails, posts, signs",
                                                  "Trail: marker posts"};
        for (int i = 0; i < 5; ++i) {
            if (ImGui::Selectable(k_names[i], false)) style = i;
        }
        ImGui::EndCombo();
    }
    item_help("A ready-made set placed along it by itself: poles and wires, signs before bends, guard rails where it bends or drops. Choosing one replaces what is there.");
    if (style >= 0) {
        edit.run("dress_road", {{"name", item.name}, {"style", k_styles[style]}});
        return;
    }
    if (!s.prop_changes.empty()) {
        ImGui::TextDisabled("%zu changed by hand", s.prop_changes.size());
        ImGui::SameLine();
        if (ImGui::SmallButton("Put them back")) edit.set("prop_changes", nullptr);
        item_help("Every pole, sign or rail you moved, turned, swapped or took away goes back to where it places itself.");
    }
    // The rules as commands take them, one changed.
    const auto rules = [&s] {
        world::GroundRecipe one;
        one.steps.push_back(s);
        return Json::parse(world::save_ground_recipe(one, false))[0].value("props", Json::array());
    };
    const auto with = [&](usize i, const char* key, Json value) {
        Json list = rules();
        list[i][key] = std::move(value);
        edit.set("props", std::move(list));
    };
    const world::RoadPropRule usual;
    for (usize i = 0; i < s.props.size(); ++i) {
        const world::RoadPropRule& r = s.props[i];
        ImGui::PushID(static_cast<int>(i));
        const bool open = ImGui::TreeNode("rule", "%s", r.kit.c_str());
        if (!open) {
            ImGui::PopID();
            continue;
        }
        if (ImGui::BeginCombo("Kit", r.kit.c_str())) {
            for (const world::Kit& kit : scene.kits) {
                if (ImGui::Selectable(kit.name.c_str(), kit.name == r.kit) && kit.name != r.kit) with(i, "kit", kit.name);
            }
            ImGui::EndCombo();
        }
        item_help("What stands there. Make a kit of your own model to use it here.");
        int placing = static_cast<int>(r.placing);
        if (ImGui::Combo("Where", &placing, "Evenly along it\0On tight bends\0Where the ground drops\0On bends and drops\0")) {
            with(i, "placing", world::to_string(static_cast<world::RoadPropPlacing>(placing)));
        }
        item_help("Placed by themselves, and again whenever the road or the ground changes.");
        const bool spaced = r.placing == world::RoadPropPlacing::spaced;
        if (r.placing != world::RoadPropPlacing::bends) {
            int side = static_cast<int>(r.side);
            if (ImGui::Combo("Side", &side, "Left\0Right\0Both\0Left and right in turn\0Outside of bends\0")) {
                with(i, "side", world::to_string(static_cast<world::RoadPropSide>(side)));
            }
        }
        // (Spacing gives every one of them another place: taken when let go.)
        if (const auto v = held("Every (m)", r.spacing, 0.1f, 0.5f, 1000.0f, "%.1f", "How far from one to the next.")) with(i, "spacing", *v);
        if (const auto v = held("From the edge (m)", r.offset, 0.02f, -32.0f, 64.0f, "%.2f", "How far past the road's side it stands.")) with(i, "offset", *v);
        if (const auto v = held("Turned (degrees)", r.turn * k_degrees, 1.0f, -360.0f, 360.0f, "%.0f", "Turned from facing the way the traffic beside it goes.")) {
            with(i, "turn", *v / k_degrees);
        }
        if (spaced) {
            if (const auto v = held("Uneven", r.jitter, 0.005f, 0.0f, 0.45f, "%.2f", "How far each strays from its even place.")) with(i, "jitter", *v);
            bool wires = r.wires;
            if (Cards::reset_dot(r.wires != usual.wires, "Wires")) with(i, "wires", usual.wires);
            if (ImGui::Checkbox("Wires", &wires)) with(i, "wires", wires);
            item_help("Hangs wires from each one to the next, as between power poles.");
            if (r.wires) {
                if (const auto v = held("Wire height (m)", r.wire_height, 0.05f, 0.5f, 60.0f, "%.1f", "Where they hang on it.")) with(i, "wire_height", *v);
                if (const auto v = held("Wire sag", r.wire_sag, 0.001f, 0.0f, 0.2f, "%.3f", "How far they hang down in the middle, as a share of the way across.")) {
                    with(i, "wire_sag", *v);
                }
                int count = static_cast<int>(r.wire_count);
                if (ImGui::SliderInt("How many wires", &count, 1, 6, "%d", ImGuiSliderFlags_AlwaysClamp)) with(i, "wire_count", count);
            }
        } else {
            if (r.placing != world::RoadPropPlacing::drops) {
                if (const auto v = held("Driven at (km/h)", r.speed, 1.0f, 10.0f, 300.0f, "%.0f", "Bends too tight for this speed get them.")) with(i, "speed", *v);
            }
            if (const auto v = held("Before and after (m)", r.lead, 0.2f, 0.0f, 100.0f, "%.0f", "How far they begin before and end after.")) with(i, "lead", *v);
            if (r.placing != world::RoadPropPlacing::bends) {
                if (const auto v = held("Drop (m)", r.drop, 0.05f, 0.25f, 100.0f, "%.1f", "Where the ground beside it falls this much, they stand.")) with(i, "drop", *v);
            }
        }
        if (ImGui::SmallButton("Take these away")) {
            Json list = rules();
            list.erase(i);
            edit.set("props", list.empty() ? Json(nullptr) : std::move(list));
        }
        ImGui::TreePop();
        ImGui::PopID();
    }
    ImGui::BeginDisabled(scene.kits.empty() || s.props.size() >= world::k_max_road_prop_rules);
    if (ImGui::BeginCombo("Add along it", "choose a kit...")) {
        for (const world::Kit& kit : scene.kits) {
            if (!ImGui::Selectable(kit.name.c_str())) continue;
            Json list = rules();
            list.push_back({{"kit", kit.name}});
            edit.set("props", std::move(list));
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    item_help(scene.kits.empty() ? "The scene has no kits yet: choose a ready-made roadside, or make a kit of your model."
                                 : "Stands one of your kits along it, one every 40 m until you change that.");
}

void RoadCards::bake(const Item& item, DetailsEdit& edit) {
    const world::RecipeStep& s = item.step;
    if (s.baked.empty()) {
        ImGui::TextDisabled("All of it still follows its settings.");
    } else {
        usize things = 0;
        for (const world::BakedStretch& b : s.baked) things += b.items.size() + b.decals.size();
        ImGui::TextDisabled("%zu stretches kept as they are, to %.0f m: %zu things", s.baked.size(), s.baked.back().to, things);
    }
    ImGui::BeginDisabled(!s.enabled);
    if (ImGui::Button("Bake the next 64 m")) edit.run("bake_path", {{"name", item.name}, {"mode", "next"}, {"length", 64}});
    item_help("Keeps the wear and the plants placed along it exactly as they are now, from where the last baked stretch ends.");
    if (ImGui::Button("Bake all of it")) edit.run("bake_path", {{"name", item.name}, {"mode", "whole"}});
    item_help("Keeps the wear and the plants placed along it exactly as they are now, whatever you change later.");
    ImGui::EndDisabled();
    if (!s.baked.empty()) {
        if (ImGui::Button("Unbake")) edit.run("unbake_path", {{"name", item.name}});
        item_help("Lets all of it follow its settings again.");
    }
}

void RoadCards::prop(const Item& item, const world::RoadPropPlace& place, const world::RoadPropChange* change, const world::Scene& scene,
                     DetailsEdit& edit) {
    world::RoadPropChange now;
    if (change != nullptr) now = *change;
    now.rule = place.rule;
    now.slot = place.slot;
    const auto give = [&](const world::RoadPropChange& c) {
        Json args = {{"name", item.name}, {"rule", c.rule}, {"slot", c.slot}};
        if (c.dx == 0.0f && c.dz == 0.0f && c.turn == 0.0f && c.kit.empty()) {
            args["reset"] = true;
        } else {
            args["dx"] = c.dx;
            args["dz"] = c.dz;
            args["turn"] = c.turn;
            if (!c.kit.empty()) args["kit"] = c.kit;
        }
        edit.run("change_road_prop", std::move(args));
    };
    ImGui::TextDisabled("On %s, %.0f m along it", item.name.c_str(), static_cast<double>(place.along));
    const std::string kit(place.kit);
    if (Cards::reset_dot(!now.kit.empty(), "Kit")) {
        now.kit.clear();
        give(now);
        return;
    }
    if (ImGui::BeginCombo("Kit", kit.c_str())) {
        for (const world::Kit& k : scene.kits) {
            if (!ImGui::Selectable(k.name.c_str(), k.name == kit) || k.name == kit) continue;
            now.kit = item.step.props.size() > place.rule && item.step.props[place.rule].kit == k.name ? std::string() : k.name;
            give(now);
        }
        ImGui::EndCombo();
    }
    item_help("What stands here, in place of what its rule puts.");
    if (Cards::reset_dot(now.dx != 0.0f || now.dz != 0.0f, "Moved")) {
        now.dx = now.dz = 0.0f;
        give(now);
        return;
    }
    float moved[2] = {now.dx, now.dz};
    if (ImGui::DragFloat2("Moved (m)", moved, 0.02f, -64.0f, 64.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
        now.dx = moved[0];
        now.dz = moved[1];
        give(now);
    }
    item_help("How far east and south it stands from where it places itself.");
    if (Cards::reset_dot(now.turn != 0.0f, "Turned")) {
        now.turn = 0.0f;
        give(now);
        return;
    }
    float turn = now.turn * k_degrees;
    if (ImGui::DragFloat("Turned (degrees)", &turn, 1.0f, -360.0f, 360.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp)) {
        now.turn = turn / k_degrees;
        give(now);
    }
    item_help("Turned from the way it places itself.");
    ImGui::BeginDisabled(change == nullptr);
    if (ImGui::Button("Back to automatic")) edit.run("change_road_prop", {{"name", item.name}, {"rule", place.rule}, {"slot", place.slot}, {"reset", true}});
    ImGui::EndDisabled();
    item_help("Its rule places it again.");
}

} // namespace giant::editor
