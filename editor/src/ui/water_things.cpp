#include "water_things.h"

#include "../editor_commands.h"
#include "../placed_things.h"
#include "../terrain_brush_tool.h"
#include "../viewport_pick.h"
#include "../water_place.h"
#include "icons.h"
#include "look.h"

#include "giant/world/water.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace giant::editor {

namespace {

using ai::Json;
using world::Water;
using world::WaterKind;

constexpr WaterKind k_kinds[] = {WaterKind::lake, WaterKind::river, WaterKind::sea};

// The `index`th body of a kind, in the scene's order.
const Water* body(const EditorState& state, WaterKind kind, usize index) {
    for (const Water& w : state.scene.water) {
        if (w.kind == kind && index-- == 0) return &w;
    }
    return nullptr;
}

std::vector<DVec3> points_of(const Water& w) {
    std::vector<DVec3> out;
    if (w.kind == WaterKind::river) {
        for (const world::RiverPoint& p : w.path) out.push_back({p.x, static_cast<double>(p.level), p.z});
    } else {
        for (const world::WaterPoint& p : w.outline) out.push_back({p.x, static_cast<double>(w.level), p.z});
    }
    return out;
}

// Its marker's place: a river's middle point, the middle of a lake's shore; the sea has none.
std::optional<DVec3> middle(const Water& w) {
    if (w.kind == WaterKind::river && !w.path.empty()) {
        const world::RiverPoint& p = w.path[w.path.size() / 2];
        return DVec3{p.x, static_cast<double>(p.level), p.z};
    }
    if (w.kind != WaterKind::lake || w.outline.empty()) return std::nullopt;
    // (Of at most 32 of its points: asked for each frame.)
    const usize step = 1 + (w.outline.size() - 1) / 32;
    DVec3 sum{0.0, static_cast<double>(w.level), 0.0};
    double count = 0.0;
    for (usize i = 0; i < w.outline.size(); i += step) sum.x += w.outline[i].x, sum.z += w.outline[i].z, count += 1.0;
    sum.x /= count;
    sum.z /= count;
    return sum;
}

Json triple(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }

// Where a ray meets its surface (metres along the ray), and the river stretch it is in.
std::optional<std::pair<double, usize>> surface_hit(const Water& w, const Ray& ray, double most) {
    if (!w.visible) return std::nullopt;
    const DVec3 way{static_cast<double>(ray.direction.x), static_cast<double>(ray.direction.y), static_cast<double>(ray.direction.z)};
    std::optional<std::pair<double, usize>> best;
    // Met at `along`, where the water stands at the ray's height there.
    const auto meets = [&](double along, usize stretch) {
        if (!(along > 0.0) || along > most || (best && along >= best->first)) return;
        double nearness = 0.0;
        const auto here = world::water_part_at(w, stretch, ray.origin.x + along * way.x, ray.origin.z + along * way.z, nearness);
        if (here && std::abs(static_cast<double>(here->level) - (ray.origin.y + along * way.y)) < 0.05) best = {along, stretch};
    };
    const auto flat = [&](double level, usize stretch) { meets((level - ray.origin.y) / way.y, stretch); };
    if (w.kind != WaterKind::river) {
        flat(static_cast<double>(w.level), 0);
        return best;
    }
    for (usize k = 0; k + 1 < w.path.size(); ++k) {
        const world::RiverPoint &a = w.path[k], &b = w.path[k + 1];
        const double level = static_cast<double>(a.level), fall = static_cast<double>(b.level) - level;
        const double dx = b.x - a.x, dz = b.z - a.z, squared = dx * dx + dz * dz;
        if (squared > 0.0) {
            // On the stretch the level goes evenly from a's to b's: a sloping plane.
            const double at_origin = level + fall * ((ray.origin.x - a.x) * dx + (ray.origin.z - a.z) * dz) / squared;
            const double rises = fall * (way.x * dx + way.z * dz) / squared;
            meets((at_origin - ray.origin.y) / (way.y - rises), k);
        }
        // (Round a bend's outside it stands at the point's own.)
        flat(level, k);
        flat(static_cast<double>(b.level), k);
    }
    return best;
}

// How far into it things are still seen, metres: where a twentieth of its clearest colour is left (as water.slang
// shades it, a turbidity of 1 scattering 1.5 of the light a metre).
double seen_into(const Water& w) {
    const double lost = static_cast<double>(std::min({w.absorption.x, w.absorption.y, w.absorption.z})) + 1.5 * static_cast<double>(w.turbidity);
    return 3.0 / std::max(lost, 1e-3);
}

// (`most`: how far the entity under the pointer is, or no end. One seen through the water is what was clicked.)
std::optional<PlacedHit> hit(const EditorState& state, WaterKind kind, const Ray& ray, double most) {
    if (!state.render_settings.water || ray.direction.y >= 0.0f) return std::nullopt; // (not drawn; its underside)
    std::optional<PlacedHit> best;
    double seen = 0.0;
    usize index = 0;
    for (const Water& w : state.scene.water) {
        if (w.kind != kind) continue;
        if (const auto met = surface_hit(w, ray, best ? best->distance : most)) {
            best = PlacedHit{index, std::nullopt, met->first};
            seen = seen_into(w);
        }
        ++index;
    }
    if (!best || most - best->distance < seen) return std::nullopt;
    const auto ground = terrain_ray_hit(state.scene.terrain, ray.origin, ray.direction, best->distance);
    if (ground) return std::nullopt; // (a hill in front, or ground over the water)
    return best;
}

double level_of(double y) {
    return std::clamp(y, -static_cast<double>(world::k_max_terrain_height), static_cast<double>(world::k_max_terrain_height));
}

bool stays(double x, double z, double level, const DVec3& to) {
    return std::hypot(to.x - x, to.z - z) < 1e-4 && std::abs(to.y - level) <= 1e-4;
}

bool straight_up(double x, double z, float level, const DVec3& to) {
    return std::hypot(to.x - x, to.z - z) < 1e-4 && std::abs(to.y - static_cast<double>(level)) > 1e-4;
}

// (Water whose ground is its author's keeps it so, unless `dig`.)
PlacedCommand edit_points(const Water& w, const char* op, Json args, bool dig = false) {
    args["name"] = w.name;
    args["op"] = op;
    if (w.bed_depth <= 0.0f && !dig) args["dig"] = false;
    return {"edit_water_points", std::move(args)};
}

// A number that digs the ground anew: shown as it is dragged, set once when it is let go (a long river's bed is too
// much for every frame).
template <typename Draw>
bool when_let_go(const char* id, float& value, Draw&& draw) {
    ImGuiStorage& kept = *ImGui::GetStateStorage();
    const ImGuiID on = ImGui::GetID((std::string(id) + "/on").c_str()), at = ImGui::GetID((std::string(id) + "/at").c_str());
    if (kept.GetBool(on)) value = kept.GetFloat(at);
    if (draw(value)) {
        kept.SetBool(on, true);
        kept.SetFloat(at, value);
    }
    if (ImGui::IsItemActive()) return false;
    const bool set = kept.GetBool(on);
    kept.SetBool(on, false);
    return set;
}

void draw_look(const EditorState& state, const PlacedItem& item, DetailsEdit& edit) {
    const Water* w = body(state, world::water_kind_from_name(item.kind).value_or(WaterKind::lake), item.index);
    if (w == nullptr) return;
    // (Copied: the first command run replaces the body.)
    const Water water = *w;
    if (water.from_recipe) {
        ImGui::TextWrapped("Made by the ground recipe (Terrain panel): made anew, with its first look, when the recipe changes.");
    }
    const WaterPreset* preset = water_preset_of(water);
    if (ImGui::BeginCombo("Kind of water", preset != nullptr ? preset->title : "Its own")) {
        for (const WaterPreset& p : water_presets()) {
            if (ImGui::Selectable(p.title, preset == &p)) {
                Json args = water_look_args(p, water.kind);
                args["name"] = water.name;
                edit.run("set_water", std::move(args));
            }
            item_help(p.title, p.about);
        }
        ImGui::EndCombo();
    }
    item_help("Kind of water", "Ready-made looks: colour, clearness, murk and waves (a river's flow and a lake's lily pads too). Its shape stays.");
    bool visible = water.visible;
    if (ImGui::Checkbox("Shown", &visible)) edit.set("visible", visible);
    item_help("Shown", "Off: neither drawn nor wet, and nothing floats in it.");
    float waves = water.waves;
    if (ImGui::SliderFloat("Waves", &waves, 0.0f, 4.0f, "%.2f")) edit.set("waves", std::clamp(waves, 0.0f, 4.0f));
    item_help("Waves", "How high the wind raises its waves, and the sea's swell: 0 still, 1 as real water that size.");
    if (water.kind == WaterKind::river) {
        float flow = water.flow;
        if (ImGui::SliderFloat("Flow (m/s)", &flow, 0.0f, 20.0f, "%.1f")) edit.set("flow", std::clamp(flow, 0.0f, 20.0f));
        item_help("Flow (m/s)", "How fast it runs, and carries what floats.");
    }
    float murk = water.turbidity;
    if (ImGui::SliderFloat("Murk", &murk, 0.0f, 1.0f, "%.2f")) edit.set("turbidity", std::clamp(murk, 0.0f, 1.0f));
    item_help("Murk", "Mud and silt in it: 0 clear, 1 as brown soup.");
    if (water.kind != WaterKind::sea) {
        float litter = water.litter;
        if (ImGui::SliderFloat("Leaves and twigs", &litter, 0.0f, 1.0f, "%.2f")) edit.set("litter", std::clamp(litter, 0.0f, 1.0f));
        item_help("Leaves and twigs", "How many float on it: carried down a river, at rest on a lake. 0 none, 1 as under trees in autumn.");
    }
    if (water.kind == WaterKind::lake) {
        float lilies = water.lilies;
        if (ImGui::SliderFloat("Lily pads", &lilies, 0.0f, 1.0f, "%.2f")) edit.set("lilies", std::clamp(lilies, 0.0f, 1.0f));
        item_help("Lily pads", "How much of its shallows they cover, in rafts where it is 0.1 to 2 m deep.");
    }
    float fish = water.fish;
    if (ImGui::SliderFloat("Fish", &fish, 0.0f, 1.0f, "%.2f")) edit.set("fish", std::clamp(fish, 0.0f, 1.0f));
    item_help("Fish", "How many schools of small fish live in it, where it is half a metre deep and not too fast. They dart off from who wades in.");
    float plankton = water.plankton;
    if (ImGui::SliderFloat("Night glow", &plankton, 0.0f, 1.0f, "%.2f")) edit.set("plankton", std::clamp(plankton, 0.0f, 1.0f));
    item_help("Night glow", "Plankton that lights up blue by night where the water is stirred: breakers, wakes, someone wading.");
    const auto unit = [](float v, float most) { return std::clamp(v, 0.0f, most); };
    float color[3] = {water.color.x, water.color.y, water.color.z};
    room_for_numbers("Deep colour");
    if (ImGui::ColorEdit3("Deep colour", color, ImGuiColorEditFlags_Float)) {
        edit.set("color", triple({unit(color[0], 1.0f), unit(color[1], 1.0f), unit(color[2], 1.0f)}));
    }
    item_help("Deep colour", "Its colour where it is too deep to see the bottom.");
    float lost[3] = {water.absorption.x, water.absorption.y, water.absorption.z};
    room_for_numbers("Light lost");
    if (ImGui::DragFloat3("Light lost", lost, 0.005f, 0.0f, 10.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
        edit.set("absorption", triple({unit(lost[0], 10.0f), unit(lost[1], 10.0f), unit(lost[2], 10.0f)}));
    }
    item_help("Light lost", "Red, green and blue light it takes up a metre: small numbers see far down, a big red one makes shallows turquoise.");
}

void draw_shape(const EditorState& state, const PlacedItem& item, DetailsEdit& edit) {
    const Water* w = body(state, world::water_kind_from_name(item.kind).value_or(WaterKind::lake), item.index);
    if (w == nullptr) return;
    const Water water = *w;
    const bool river = water.kind == WaterKind::river;
    const float high = world::k_max_terrain_height;
    if (water.from_recipe) {
        ImGui::TextWrapped("Made by the ground recipe (Terrain panel), with its bed: its course is changed there.");
        return;
    }
    if (!river) {
        float level = water.level;
        if (when_let_go("level", level, [&](float& v) { return ImGui::DragFloat("Water level (m)", &v, 0.02f, -high, high, "%.2f"); })) edit.set("level", std::clamp(level, -high, high));
        item_help("Water level (m)", water.kind == WaterKind::sea ? "Its height: the shore is where the ground rises over it."
                                                                 : "Its height. With a bed of its own its banks are raised with it.");
    }
    if (water.kind == WaterKind::sea) {
        float tide = water.tide;
        if (when_let_go("tide", tide, [&](float& v) { return ImGui::SliderFloat("Tide (m)", &v, 0.0f, 12.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp); })) edit.set("tide", std::clamp(tide, 0.0f, world::k_most_tide));
        item_help("Tide (m)", "How far it rises from low to high water, about twice a day by the scene's clock, the most at a new and a full moon. 0: none.");
        if (tide > 0.0f && !state.scene.clock.on) ImGui::TextWrapped("The scene has no clock: the sea stands at its level (turn on Time of day).");
        return;
    }
    const usize count = river ? water.path.size() : water.outline.size();
    if (item.part && *item.part < count) {
        ImGui::TextDisabled("Point %zu of %zu", *item.part + 1, count);
        if (river) {
            const world::RiverPoint& p = water.path[*item.part];
            float width = p.width;
            if (when_let_go("width", width, [](float& v) { return ImGui::DragFloat("Width here (m)", &v, 0.1f, 0.5f, 2000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp); })) {
                PlacedCommand c = edit_points(water, "move", {{"point", *item.part}, {"width", width}});
                edit.run(c.command, std::move(c.args));
            }
            item_help("Width here (m)", "The river's width at the picked point; it narrows and widens smoothly between points.");
            float level = p.level;
            if (when_let_go("level here", level, [&](float& v) { return ImGui::DragFloat("Water level here (m)", &v, 0.02f, -high, high, "%.2f", ImGuiSliderFlags_AlwaysClamp); })) {
                PlacedCommand c = edit_points(water, "move", {{"point", *item.part}, {"level", level}});
                edit.run(c.command, std::move(c.args));
            }
            item_help("Water level here (m)", "Its height at the picked point. A steep drop to the next point is a waterfall; keep it no higher than the point before, or it runs uphill.");
        }
    } else {
        if (river) {
            float width = river_width(water);
            if (when_let_go("whole width", width, [](float& v) { return ImGui::DragFloat("Width (m)", &v, 0.1f, 0.5f, 2000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp); })) {
                PlacedCommand c = edit_points(water, "widen", {{"width", width}});
                edit.run(c.command, std::move(c.args));
            }
            item_help("Width (m)", "How wide it is on the whole. Every part of it grows by the same share, so it stays broader and narrower where it was. Pick a point to set the width there.");
        }
        hint("%zu points. Pick one in the view to move it%s.", count, river ? " or set its width" : "");
    }
    if (ImGui::Button("Fit to the ground")) {
        PlacedCommand c = edit_points(water, "shift", {{"x", 0.0}, {"z", 0.0}}, true);
        edit.run(c.command, std::move(c.args));
    }
    item_help("Fit to the ground", river ? "Lays its levels down the ground again, never uphill, and digs its bed."
                                         : "Sets its level by the lowest ground on its shore, and digs its bed.");
    {
        const char* round = river ? "Round the bends" : "Round the shore";
        ImGui::SameLine();
        ImGui::BeginDisabled(river ? rounded_river(water.path).size() == water.path.size() : !shore_rounds(water.outline));
        if (ImGui::Button(round)) {
            PlacedCommand c = edit_points(water, "round", Json::object());
            edit.run(c.command, std::move(c.args));
        }
        ImGui::EndDisabled();
        item_help(round, !river ? "Cuts each corner of the shore into two of half the turn; the water keeps its level. Press again for a rounder one, until more would not show." : "Cuts each corner into two bends of half the turn; the water keeps its levels. Press again for rounder ones, until more would not show. Waterfalls stay as they are.");
    }
    bool dug = water.bed_depth > 0.0f;
    if (ImGui::Checkbox("Digs its own bed", &dug)) edit.set("bed_depth", dug ? usual_bed_depth(water) : 0.0f);
    item_help("Digs its own bed", "The ground under it is kept dug and its banks high enough to hold it, wherever it is moved; the "
                                  "ground it left is put back. Off: the ground stays as it is now, yours to sculpt.");
    if (dug && water.bed_depth > 0.0f) {
        float depth = water.bed_depth;
        if (when_let_go("depth", depth, [](float& v) { return ImGui::SliderFloat("Depth (m)", &v, 0.1f, world::k_most_water_bed, "%.1f", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp); })) {
            edit.set("bed_depth", depth);
        }
        item_help("Depth (m)", "Metres of water at its deepest. Narrow water stays shallower: its sides are never steep.");
    }
}

const Water* sea_of(const EditorState& state) { return body(state, WaterKind::sea, 0); }

const world::GiantWave* giant_of(const EditorState& state, usize index) {
    const Water* sea = sea_of(state);
    return sea != nullptr && index < sea->giants.size() ? &sea->giants[index] : nullptr;
}

void draw_giant(const EditorState& state, const PlacedItem& item, DetailsEdit& edit) {
    const world::GiantWave* given = giant_of(state, item.index);
    if (given == nullptr) return;
    const world::GiantWave g = *given;
    const auto slider = [&](const char* label, const char* field, float value, float least, float most, const char* format, const char* help, int flags = 0) {
        if (ImGui::SliderFloat(label, &value, least, most, format, flags | ImGuiSliderFlags_AlwaysClamp)) edit.set(field, std::clamp(value, least, most));
        item_help(label, help);
    };
    bool comes = g.visible;
    if (ImGui::Checkbox("Comes", &comes)) edit.set("visible", comes);
    item_help("Comes", "Off: it is not there. A game can turn it on when it wants the wave (set_giant_wave).");
    slider("Height (m)", "height", g.height, 1.0f, 60.0f, "%.1f", "How high its crest stands over the sea.");
    slider("Width (m)", "width", g.width, 20.0f, 5000.0f, "%.0f", "From one end of its crest to the other. It breaks in the middle first, then out to the ends.", ImGuiSliderFlags_Logarithmic);
    slider("Length (m)", "length", g.length, 0.0f, 2000.0f, g.length > 0.0f ? "%.0f" : "By its height", "From its foot to its back. Longer: it rises more gently and runs faster. 0: ten times its height.", ImGuiSliderFlags_Logarithmic);
    slider("Run (m)", "run", g.run, 50.0f, 5000.0f, "%.0f", "How far out it starts to rise, and how far past its place its white water runs.", ImGuiSliderFlags_Logarithmic);
    slider("Every (s)", "every", g.every, 5.0f, 3600.0f, "%.0f", "Seconds from one to the next.", ImGuiSliderFlags_Logarithmic);
    const double takes = world::giant_wave_takes(g);
    ImGui::TextDisabled("It takes %.0f s to come through, at %.0f km/h.", takes, takes > 0.0 ? 7.2 * static_cast<double>(g.run) / takes : 0.0);
    if (takes > static_cast<double>(g.every)) hint("The next comes when it is gone: every %.0f s.", takes);
}

void add_giant_waves(EditorState& state, i32 order) {
    PlacedKind k;
    k.kind = "giant_wave";
    k.title = "Giant wave";
    k.group = "Water";
    k.icon = icons::waves;
    k.hue = {0x5a, 0xb0, 0xf0};
    k.about = "A wall of water that comes in over and over and breaks where you put it, then runs on as white water. It needs a sea and runs to the nearest shore; turn it to send it elsewhere.";
    k.order = order;
    k.count = [&state] { return sea_of(state) != nullptr ? sea_of(state)->giants.size() : usize{0}; };
    const auto place = [&state](const world::GiantWave& g) { return DVec3{g.x, static_cast<double>(sea_of(state)->level), g.z}; };
    k.row = [&state, place](usize i) {
        const world::GiantWave* g = giant_of(state, i);
        return g == nullptr ? PlacedRow{} : PlacedRow{g->name, place(*g), g->visible};
    };
    k.fields = [&state, place](usize i) {
        const world::GiantWave* g = giant_of(state, i);
        if (g == nullptr) return Json::object();
        const DVec3 at = place(*g);
        return Json{{"position", Json::array({at.x, at.y, at.z})}, {"yaw", g->yaw}, {"height", g->height}, {"length", g->length}, {"width", g->width}, {"run", g->run}, {"every", g->every}, {"visible", g->visible}};
    };
    // Its crest where it breaks, and the way it comes and goes.
    k.shape = [&state, place](usize i) {
        const world::GiantWave* g = giant_of(state, i);
        if (g == nullptr) return PlacedShape{};
        const double yaw = static_cast<double>(g->yaw) * 0.017453292519943295, dx = -std::sin(yaw), dz = -std::cos(yaw);
        const double half = 0.5 * static_cast<double>(g->width), run = static_cast<double>(g->run), high = static_cast<double>(g->height);
        const DVec3 at = place(*g);
        const auto beside = [&](double along, double across, double up) { return DVec3{at.x + dx * along - dz * across, at.y + up, at.z + dz * along + dx * across}; };
        return PlacedShape::line({beside(-run, 0.0, 0.0), beside(0.0, 0.0, 0.0), beside(0.0, -half, 0.0), beside(0.0, -0.5 * half, 0.56 * high), beside(0.0, 0.0, high),
                                  beside(0.0, 0.5 * half, 0.56 * high), beside(0.0, half, 0.0), beside(0.0, 0.0, 0.0), beside(run, 0.0, 0.0)});
    };
    k.turns = true;
    k.set = "set_giant_wave";
    k.remove = "remove_giant_wave";
    k.rename_field = "new_name";
    k.create = "place_giant_wave";
    const auto at = [](const DVec3& p) { return Json{{"position", Json::array({p.x, p.y, p.z})}}; };
    k.fresh = at;
    k.ready.push_back({"Huge wave", icons::waves, "Thirty metres, as at Nazare in Portugal: slow to rise, a wall as it breaks.", [at](const DVec3& p) {
        Json j = at(p);
        j["height"] = 30.0;
        j["width"] = 600.0;
        j["run"] = 700.0;
        j["every"] = 90.0;
        return j;
    }});
    k.ready.push_back({"Flood wave", icons::waves, "Low and very broad: it runs far up the land, as a tsunami does.", [at](const DVec3& p) {
        Json j = at(p);
        j["height"] = 7.0;
        j["length"] = 400.0;
        j["width"] = 2000.0;
        j["run"] = 1200.0;
        j["every"] = 180.0;
        return j;
    }});
    k.refuses = [&state]() -> std::string {
        const Water* sea = sea_of(state);
        if (sea == nullptr) return "It needs a sea: add one first.";
        return sea->giants.size() >= world::k_max_giant_waves ? "A sea has at most four giant waves." : "";
    };
    if (!state.placed.add(std::move(k))) return;
    PlacedCard card{.title = "Giant wave", .icon = icons::waves, .about = "How big it is, how far it runs and how often it comes.",
                    .settings = {"Comes", "Height", "Width", "Length", "Run", "Every"},
                    .covers = {"visible", "height", "width", "length", "run", "every"}, .order = 100};
    card.draw = [&state](const PlacedItem& item, DetailsEdit& edit) { draw_giant(state, item, edit); };
    (void)state.placed.add_card("giant_wave", std::move(card));
}

} // namespace

void add_water_things(EditorState& state) {
    i32 order = 700;
    add_giant_waves(state, order + 10 * static_cast<i32>(std::size(k_kinds)));
    for (const WaterKind kind : k_kinds) {
        const std::string name(world::water_kind_name(kind));
        PlacedKind k;
        k.kind = name;
        k.title = kind == WaterKind::lake ? "Lake" : kind == WaterKind::river ? "River" : "Sea";
        k.group = "Water";
        k.icon = icons::waves;
        k.hue = {0x5a, 0xb0, 0xf0};
        k.about = kind == WaterKind::lake    ? "A lake or a pond: finds its level and digs its bed by itself. Drag the points of its shore."
                  : kind == WaterKind::river ? "A river or a brook: runs downhill from where it is put and digs its bed by itself. Drag its points."
                                             : "The sea: as high as the ground where it is put, everywhere the ground is lower.";
        k.order = order;
        order += 10;
        k.count = [&state, kind] {
            return static_cast<usize>(std::count_if(state.scene.water.begin(), state.scene.water.end(), [kind](const Water& w) { return w.kind == kind; }));
        };
        k.row = [&state, kind](usize i) {
            const Water* w = body(state, kind, i);
            return w == nullptr ? PlacedRow{} : PlacedRow{w->name, middle(*w), w->visible};
        };
        k.index_by_name = [&state, kind](std::string_view wanted) -> std::optional<usize> {
            usize i = 0;
            for (const Water& w : state.scene.water) {
                if (w.kind != kind) continue;
                if (w.name == wanted) return i;
                ++i;
            }
            return std::nullopt;
        };
        k.fields = [&state, kind](usize i) {
            const Water* w = body(state, kind, i);
            if (w == nullptr) return Json::object();
            Json j = {{"visible", w->visible}, {"waves", w->waves}, {"turbidity", w->turbidity}, {"color", triple(w->color)}, {"absorption", triple(w->absorption)}, {"bed_depth", w->bed_depth}};
            if (kind != WaterKind::sea) j["litter"] = w->litter;
            if (kind == WaterKind::lake) j["lilies"] = w->lilies;
            j["plankton"] = w->plankton;
            if (kind == WaterKind::sea) j["tide"] = w->tide;
            j["fish"] = w->fish;
            j[kind == WaterKind::river ? "flow" : "level"] = kind == WaterKind::river ? w->flow : w->level;
            return j;
        };
        k.hidden = {"kind", "outline", "path", "level", "flow"};
        k.hit = [&state, kind](const Ray& ray, double most) { return hit(state, kind, ray, most); };
        k.set = "set_water";
        k.remove = "remove_water";
        k.rename_field = "new_name";
        k.create = "place_water";
        k.name_taken = [&state](std::string_view wanted) {
            return std::any_of(state.scene.water.begin(), state.scene.water.end(), [wanted](const Water& w) { return w.name == wanted; });
        };
        // (A lake's near shore, not its middle, goes where it is put: the view does not end up in it.)
        const auto put = [&state, kind](const DVec3& at, double size) {
            const double dx = at.x - state.camera.position.x, dz = at.z - state.camera.position.z, away = std::hypot(dx, dz);
            const double on = kind == WaterKind::lake && away > 1e-3 ? 0.5 * size / away : 0.0;
            return Json{{"x", at.x + dx * on}, {"z", at.z + dz * on}};
        };
        k.fresh = [name, kind, put](const DVec3& at) {
            double size = 0.0; // (the first of its kind's, as place_water takes it)
            for (const WaterPreset& p : water_presets()) {
                if (p.kind == kind && size == 0.0) size = static_cast<double>(p.size);
            }
            Json args = put(at, size);
            args["kind"] = name;
            return args;
        };
        for (const WaterPreset& p : water_presets()) {
            if (p.kind != kind) continue;
            k.ready.push_back({p.title, icons::waves, p.about, [&p, put](const DVec3& at) {
                Json args = put(at, static_cast<double>(p.size));
                args["preset"] = p.name;
                return args;
            }});
        }
        if (kind == WaterKind::sea) {
            k.moves = false;
            k.refuses = [&state]() -> std::string {
                const Water* sea = body(state, WaterKind::sea, 0);
                return sea == nullptr ? "" : "A scene has one sea: \"" + sea->name + "\" is there already.";
            };
            k.copy = [](usize, const DVec3&) -> std::optional<PlacedCommand> { return std::nullopt; };
        } else {
            k.shape = [&state, kind](usize i) {
                const Water* w = body(state, kind, i);
                if (w == nullptr) return PlacedShape{};
                std::vector<DVec3> points = points_of(*w);
                if (kind == WaterKind::lake && !points.empty()) points.push_back(points.front());
                return PlacedShape::line(std::move(points));
            };
            k.closed = kind == WaterKind::lake;
            // (A recipe's goes where its recipe says.)
            k.movable = [&state, kind](usize i) {
                const Water* w = body(state, kind, i);
                return w != nullptr && !w->from_recipe;
            };
            k.parts = [&state, kind](usize i) {
                const Water* w = body(state, kind, i);
                return w == nullptr || w->from_recipe ? std::vector<DVec3>{} : points_of(*w);
            };
            k.move_part = [&state, kind](usize i, usize part, const DVec3& to) {
                const Water* w = body(state, kind, i);
                if (w == nullptr) return PlacedCommand{};
                // Straight up or down: a river's level there, a lake's. Else over the ground, the level found from it.
                // (Let go where it was: nothing, or the level set by hand would be found anew.)
                if (kind == WaterKind::lake) {
                    if (part < w->outline.size() && stays(w->outline[part].x, w->outline[part].z, static_cast<double>(w->level), to)) return PlacedCommand{};
                    if (part < w->outline.size() && straight_up(w->outline[part].x, w->outline[part].z, w->level, to)) {
                        return PlacedCommand{"set_water", {{"name", w->name}, {"level", level_of(to.y)}}};
                    }
                } else if (part < w->path.size() && stays(w->path[part].x, w->path[part].z, static_cast<double>(w->path[part].level), to)) {
                    return PlacedCommand{};
                } else if (part < w->path.size() && straight_up(w->path[part].x, w->path[part].z, w->path[part].level, to)) {
                    return edit_points(*w, "move", {{"point", part}, {"level", level_of(to.y)}});
                }
                return edit_points(*w, "move", {{"point", part}, {"x", to.x}, {"z", to.z}});
            };
            k.insert_part = [&state, kind](usize i, usize part, const DVec3& at) {
                const Water* w = body(state, kind, i);
                return w == nullptr ? PlacedCommand{} : edit_points(*w, "insert", {{"point", part}, {"x", at.x}, {"z", at.z}});
            };
            k.remove_part = [&state, kind](usize i, usize part) {
                const Water* w = body(state, kind, i);
                return w == nullptr ? PlacedCommand{} : edit_points(*w, "remove", {{"point", part}});
            };
            k.move_all = [&state, kind](usize i, const DVec3& by) {
                const Water* w = body(state, kind, i);
                if (w == nullptr) return PlacedCommand{};
                if (std::hypot(by.x, by.z) >= 1e-4) return edit_points(*w, "shift", {{"x", by.x}, {"z", by.z}});
                if (std::abs(by.y) <= 1e-4) return PlacedCommand{};
                // Straight up or down: its level, or all of a river's.
                if (kind == WaterKind::lake) return PlacedCommand{"set_water", {{"name", w->name}, {"level", level_of(static_cast<double>(w->level) + by.y)}}};
                Json path = Json::array();
                for (const world::RiverPoint& p : w->path) {
                    path.push_back({{"x", p.x}, {"z", p.z}, {"width", p.width}, {"level", level_of(static_cast<double>(p.level) + by.y)}});
                }
                return PlacedCommand{"set_water", {{"name", w->name}, {"path", std::move(path)}}};
            };
            // A bed dug again all the way is too much for every frame of a drag: the shape goes along, the ground
            // follows when it is let go.
            k.on_release = true;
            k.moving = [&state, kind](usize i, std::optional<usize> part, const DVec3& to) {
                const Water* w = body(state, kind, i);
                if (w == nullptr) return PlacedShape{};
                std::vector<DVec3> points = points_of(*w);
                if (part && *part < points.size()) {
                    points[*part] = to;
                } else if (const auto from = middle(*w); from && !part) {
                    for (DVec3& p : points) p = {p.x + to.x - from->x, p.y + to.y - from->y, p.z + to.z - from->z};
                }
                if (kind == WaterKind::lake && !points.empty()) points.push_back(points.front());
                return PlacedShape::line(std::move(points));
            };
            k.copy = [&state, kind](usize i, const DVec3& by) -> std::optional<PlacedCommand> {
                const Water* w = body(state, kind, i);
                if (w == nullptr) return std::nullopt;
                Json args = {{"kind", std::string(world::water_kind_name(kind))}, {"level", w->level}, {"flow", w->flow}, {"color", triple(w->color)}, {"absorption", triple(w->absorption)}, {"turbidity", w->turbidity}, {"waves", w->waves}, {"litter", w->litter}, {"lilies", w->lilies}, {"plankton", w->plankton}, {"fish", w->fish}, {"visible", w->visible}, {"bed_depth", w->from_recipe ? usual_bed_depth(*w) : w->bed_depth}};
                Json points = Json::array();
                for (const world::RiverPoint& p : w->path) points.push_back({{"x", p.x + by.x}, {"z", p.z + by.z}, {"width", p.width}, {"level", p.level}});
                for (const world::WaterPoint& p : w->outline) points.push_back(Json::array({p.x + by.x, p.z + by.z}));
                args[kind == WaterKind::river ? "path" : "outline"] = std::move(points);
                return PlacedCommand{"create_water", std::move(args)};
            };
        }
        if (!state.placed.add(std::move(k))) continue; // (there already)
        PlacedCard look{.title = "Look", .icon = icons::droplet, .about = "What kind of water it is: its colour, how clear it is, its waves.",
                        .settings = {"Kind of water", "Shown", "Waves", "Murk", "Deep colour", "Light lost"},
                        .covers = {"visible", "waves", "flow", "turbidity", "color", "absorption", "litter", "lilies", "plankton", "fish"}, .order = 100};
        if (kind == WaterKind::river) look.settings.push_back("Flow");
        if (kind != WaterKind::sea) look.settings.push_back("Leaves and twigs");
        if (kind == WaterKind::lake) look.settings.push_back("Lily pads");
        look.settings.push_back("Fish");
        look.settings.push_back("Night glow");
        look.draw = [&state](const PlacedItem& item, DetailsEdit& edit) { draw_look(state, item, edit); };
        PlacedCard shape{.title = kind == WaterKind::sea ? "Level" : "Shape and bed", .icon = icons::waves, .about = "Its level, its points and the bed it lies in.",
                         .settings = {}, .covers = {"level", "bed_depth"}, .order = 110};
        if (kind == WaterKind::river) shape.settings = {"Width", "Water level", "Fit to the ground", "Round the bends", "Digs its own bed", "Depth"};
        if (kind == WaterKind::lake) shape.settings = {"Water level", "Fit to the ground", "Round the shore", "Digs its own bed", "Depth"};
        if (kind == WaterKind::sea) shape.settings = {"Water level", "Tide"};
        shape.draw = [&state](const PlacedItem& item, DetailsEdit& edit) { draw_shape(state, item, edit); };
        (void)state.placed.add_card(name, std::move(look));
        (void)state.placed.add_card(name, std::move(shape));
    }
}

} // namespace giant::editor
