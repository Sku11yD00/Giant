#include "road_kinds.h"

#include "editor_commands.h"
#include "placed_things.h"
#include "road_edit.h"
#include "road_props.h"
#include "ui/icons.h"
#include "ui/road_cards.h"
#include "viewport_pick.h"

#include "giant/world/road_props.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <utility>

namespace giant::editor {

namespace {

using ai::Json;

constexpr double k_degrees = 57.29577951308232;

// The recipe's paths as a list, and the picked prop: worked out again only when what it is made from differs.
class RoadList {
public:
    RoadList(EditorState& state, const ai::CommandRegistry& commands) : m_state(state), m_commands(commands) {}

    const std::vector<u32>& steps() { // the recipe steps that are paths
        look();
        return m_paths;
    }
    const std::string& name(usize index) {
        look();
        return index < m_paths.size() ? m_names[m_paths[index]] : m_none;
    }
    const world::RecipeStep* step(usize index) {
        look();
        return index < m_paths.size() ? &m_state.scene.recipe.steps[m_paths[index]] : nullptr;
    }
    std::optional<usize> index_of_step(usize step) {
        look();
        const auto at = std::find(m_paths.begin(), m_paths.end(), static_cast<u32>(step));
        return at == m_paths.end() ? std::nullopt : std::optional<usize>(static_cast<usize>(at - m_paths.begin()));
    }
    std::optional<usize> index_of_name(std::string_view name) {
        look();
        for (usize i = 0; i < m_paths.size(); ++i) {
            if (m_names[m_paths[i]] == name) return i;
        }
        return std::nullopt;
    }
    DVec3 on_ground(double x, double z) const { return {x, m_state.scene.terrain.height_at(x, z).value_or(0.0) + 0.1, z}; }

    PathPicker picker;
    RoadCards cards;

    // --- The one prop asked about, held as index 0 (a kind too many to list) ---
    struct Prop {
        u32 step = 0, rule = 0, slot = 0;
        std::string name;
        world::RoadPropPlace stands;
        // What it was found from.
        std::vector<world::RecipePathPoint> path;
        std::vector<world::RoadPropRule> rules;
        std::vector<world::RoadPropChange> changes;
    };
    // The held one as it is now: found again by its name when anything changed.
    const std::optional<Prop>& prop() {
        if (m_prop) (void)find_prop(std::string(m_prop->name));
        return m_prop;
    }
    // Finds it as it stands now (its road may have moved, or it may be gone) and holds it.
    std::optional<usize> find_prop(std::string_view name) {
        const Key now = key();
        const bool held = m_prop && m_prop->name == name;
        if (held && m_prop_key == now) return 0;
        const std::optional<PlacedPick>& pick = m_state.placed_pick;
        const bool picked = pick && pick->kind == "roadside_prop" && pick->name == name;
        if (!picked || m_lost != name) m_lost.clear();
        if (!m_lost.empty()) return std::nullopt; // (until the pick is let go, the next frame)
        std::optional<Prop> was;
        if (held) {
            const std::vector<world::RecipeStep>& steps = m_state.scene.recipe.steps;
            const std::optional<RoadPropName> of = read_road_prop_name(name);
            const std::optional<usize> its = of ? index_of_name(of->road) : std::nullopt;
            const bool same_line = its && steps[m_paths[*its]].path == m_prop->path && steps[m_paths[*its]].props == m_prop->rules;
            // (Something else changed, the roads and ground streaming in round it among them: looked at again now and
            // then, not each frame, for its place is worked out from its whole road.)
            const auto clock = std::chrono::steady_clock::now();
            if (same_line && steps[m_paths[*its]].prop_changes == m_prop->changes && clock - m_prop_looked < std::chrono::milliseconds(250)) {
                m_prop->step = m_paths[*its];
                return 0;
            }
            if (!same_line) was = m_prop;
        }
        m_prop.reset();
        const std::optional<RoadPropName> named = read_road_prop_name(name);
        const std::optional<usize> road = named ? index_of_name(named->road) : std::nullopt;
        if (!road) return std::nullopt;
        const u32 step = m_paths[*road];
        const std::optional<world::RoadPropPlace> stands = road_prop_stands(m_state.scene, step, named->rule, named->slot);
        if (!stands) return std::nullopt;
        // Slots count along the line: its road or rule changed, the slot may be another prop's now. Not where it
        // stood, the pick lets go of it.
        if (was && picked && std::hypot(stands->x - was->stands.x, stands->z - was->stands.z) > 1.0) {
            m_lost = name;
            return std::nullopt;
        }
        const world::RecipeStep& of = m_state.scene.recipe.steps[step];
        m_prop = Prop{step, named->rule, named->slot, std::string(name), *stands, of.path, of.props, of.prop_changes};
        m_prop_key = now;
        m_prop_looked = std::chrono::steady_clock::now();
        return 0;
    }
    const world::RoadPropChange* change() {
        if (!prop() || m_prop->step >= m_state.scene.recipe.steps.size()) return nullptr;
        for (const world::RoadPropChange& c : m_state.scene.recipe.steps[m_prop->step].prop_changes) {
            if (c.rule == m_prop->rule && c.slot == m_prop->slot) return &c;
        }
        return nullptr;
    }
    std::string prop_name(u32 step, u32 rule, u32 slot) {
        look();
        return road_prop_name(step < m_names.size() ? m_names[step] : m_none, rule, slot);
    }
    bool full() const { return m_state.scene.recipe.steps.size() >= world::k_max_recipe_steps; }

private:
    // What the list is made from: commands are what change a recipe, or another scene; props also wait for ground.
    struct Key {
        u64 changes = ~u64{0}, scene = 0, makes = 0;
        usize steps = 0;
        bool operator==(const Key&) const = default;
    };
    Key key() const {
        return {m_commands.changes(), m_state.scene_generation, m_state.road_props != nullptr ? m_state.road_props->stats().makes : 0,
                m_state.scene.recipe.steps.size()};
    }
    void look() {
        Key now = key();
        now.makes = 0; // (the list is not of the props)
        if (now == m_key) return;
        m_key = now;
        const std::vector<world::RecipeStep>& steps = m_state.scene.recipe.steps;
        m_paths.clear();
        for (usize k = 0; k < steps.size(); ++k) {
            if (steps[k].kind == world::RecipeStepKind::path) m_paths.push_back(static_cast<u32>(k));
        }
        m_names = path_names(m_state.scene.recipe);
    }

    EditorState& m_state;
    const ai::CommandRegistry& m_commands;
    Key m_key;
    std::vector<u32> m_paths;
    std::vector<std::string> m_names; // by step
    std::string m_none;
    std::optional<Prop> m_prop;
    Key m_prop_key;
    std::chrono::steady_clock::time_point m_prop_looked{};
    std::string m_lost; // the picked prop's name, when what it names is another now
};

std::vector<DVec3> line_of(const RoadList& list, const std::vector<world::RecipePathPoint>& path) {
    const std::vector<world::RecipePathSample> samples = world::recipe_path_spline(path);
    std::vector<DVec3> out;
    // (At most a few hundred pieces: a long road's outline is a guide, not its surface.)
    const usize stride = std::max<usize>(1, samples.size() / 256);
    for (usize i = 0; i < samples.size(); i += stride) out.push_back(list.on_ground(samples[i].x, samples[i].z));
    if (samples.size() > 1 && (samples.size() - 1) % stride != 0) out.push_back(list.on_ground(samples.back().x, samples.back().z));
    return out;
}

Json points_json(const std::vector<world::RecipePathPoint>& path, double dx = 0.0, double dz = 0.0) {
    Json out = Json::array();
    for (const world::RecipePathPoint& p : path) out.push_back({{"x", p.x + dx}, {"z", p.z + dz}, {"width", p.width}});
    return out;
}

DVec3 middle_of(const RoadList& list, const world::RecipeStep& s) {
    if (s.path.empty()) return {};
    const world::RecipePathPoint& p = s.path[s.path.size() / 2];
    return list.on_ground(p.x, p.z);
}

// A card while a change waits for its ground: greyed, saying so, until that one is in or given up.
class Waits {
public:
    explicit Waits(EditorState& state) {
        const bool waiting = state.ground_wait.waiting();
        if (waiting) {
            ImGui::TextDisabled("Loading the ground this reaches...");
            ImGui::SameLine();
            if (ImGui::SmallButton("Give up")) state.ground_wait.give_up(state);
        }
        ImGui::BeginDisabled(waiting);
    }
    ~Waits() { ImGui::EndDisabled(); }
    Waits(const Waits&) = delete;
    Waits& operator=(const Waits&) = delete;
};

void add_path_kind(EditorState& state, const std::shared_ptr<RoadList>& list, world::PathSurface surface) {
    const bool road = surface == world::PathSurface::road;
    // (One kind lists both: a path is a trail or a road by a setting, and stays the same thing when it changes. The other
    // is only its entry in + Add.)
    PlacedKind k;
    k.kind = road ? "road" : "trail";
    k.title = road ? "Road" : "Trail";
    k.group = "Roads and trails";
    k.icon = icons::route;
    k.hue = road ? Rgb{0xf0, 0xc8, 0x5a} : Rgb{0x96, 0xdc, 0x78};
    k.about = road ? "Asphalt laid over the land, with its own wear, puddles and things along it. Click the ground to lay its points, Enter to finish."
                   : "A path worn into the ground. Click the ground to lay its points, Enter to finish.";
    k.order = road ? 700 : 701;
    k.set = "set_path";
    k.remove = "remove_path";
    k.rename_field = "new_name";
    k.start = [&state, surface] {
        PathDrawSettings& pen = state.path_draw;
        if (pen.surface != surface) pen.width = surface == world::PathSurface::road ? 7.0f : 2.5f;
        pen.surface = surface;
        pen.enabled = true;
        state.brush.enabled = false; // (one tool has the mouse)
        state.scatter_brush.enabled = false;
    };
    k.refuses = [&state]() -> std::string {
        if (state.scene.terrain.empty()) return "There is no ground to lay it on yet: make some in the Terrain panel.";
        if (state.scene.recipe.steps.size() >= world::k_max_recipe_steps) return "The ground recipe is full.";
        return {};
    };
    if (!road) {
        k.count = [] { return usize{0}; };
        k.row = [](usize) { return PlacedRow{}; };
        k.fields = [](usize) { return Json::object(); };
        (void)state.placed.add(std::move(k));
        return;
    }
    k.count = [list] { return list->steps().size(); };
    k.row = [list](usize i) {
        const world::RecipeStep* s = list->step(i);
        return s == nullptr ? PlacedRow{} : PlacedRow{list->name(i), middle_of(*list, *s), s->enabled};
    };
    k.index_by_name = [list](std::string_view name) { return list->index_of_name(name); };
    k.fields = [](usize) { return Json::object(); }; // (its cards read the step)
    k.hidden = {"enabled", "surface", "path", "amount", "falloff", "layer", "edge", "dip", "wear", "wear_pictures", "props", "prop_changes", "road", "step"};
    // (Asked for every frame of the picked one and the one pointed at: kept while the path is. Its heights, some
    // 260 of them, are read each time: ground is dented and streams in at any moment.)
    struct Outline {
        std::vector<world::RecipePathPoint> path;
        std::vector<DVec3> line;
        u64 asked = 0;
    };
    struct Outlines {
        std::array<Outline, 2> of;
        u64 asked = 0;
    };
    const auto line_kept = [list, kept = std::make_shared<Outlines>()](const world::RecipeStep* s) -> std::vector<DVec3>& {
        Outline* at = kept->of[0].path == s->path ? &kept->of[0] : &kept->of[1];
        if (at->path != s->path) {
            at = kept->of[0].asked < kept->of[1].asked ? &kept->of[0] : &kept->of[1];
            *at = {s->path, line_of(*list, s->path), 0};
        }
        at->asked = ++kept->asked;
        return at->line;
    };
    k.shape = [list, line_kept](usize i) {
        const world::RecipeStep* s = list->step(i);
        if (s == nullptr) return PlacedShape{};
        std::vector<DVec3>& line = line_kept(s);
        for (DVec3& p : line) p = list->on_ground(p.x, p.z);
        return PlacedShape::line(line);
    };
    k.hit = [list, &state](const Ray& ray, double max_distance) -> std::optional<PlacedHit> {
        const std::optional<PathHit> hit = list->picker.pick(state.scene, ray, std::min(max_distance, 20000.0)); // (a click on the sky)
        if (!hit) return std::nullopt;
        const std::optional<usize> i = list->index_of_step(hit->step);
        return i ? std::optional<PlacedHit>(PlacedHit{*i, std::nullopt, hit->distance}) : std::nullopt;
    };
    k.parts = [list](usize i) {
        std::vector<DVec3> out;
        if (const world::RecipeStep* s = list->step(i)) {
            for (const world::RecipePathPoint& p : s->path) out.push_back(list->on_ground(p.x, p.z));
        }
        return out;
    };
    k.on_release = true;
    k.moving = [list, line_kept](usize i, std::optional<usize> part, const DVec3& to) {
        const world::RecipeStep* s = list->step(i);
        if (s == nullptr) return PlacedShape{};
        std::vector<world::RecipePathPoint> path = s->path;
        if (part) {
            if (*part < path.size()) {
                path[*part].x = to.x;
                path[*part].z = to.z;
                // (Only the stretch round it bends with it: a long road's whole line is not worked out each frame.)
                constexpr usize k_round = 4;
                if (*part + k_round + 1 < path.size()) path.resize(*part + k_round + 1);
                if (*part > k_round) path.erase(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(*part - k_round));
            }
        } else {
            const DVec3 from = middle_of(*list, *s);
            std::vector<DVec3> line = line_kept(s);
            for (DVec3& p : line) p = list->on_ground(p.x + to.x - from.x, p.z + to.z - from.z);
            return PlacedShape::line(std::move(line));
        }
        return PlacedShape::line(line_of(*list, path));
    };
    k.move_part = [list](usize i, usize part, const DVec3& to) {
        return PlacedCommand{"change_path_point", {{"name", list->name(i)}, {"point", part}, {"x", to.x}, {"z", to.z}}};
    };
    k.remove_part = [list](usize i, usize part) {
        return PlacedCommand{"change_path_point", {{"name", list->name(i)}, {"point", part}, {"do", "remove"}}};
    };
    k.insert_part = [list](usize i, usize part, const DVec3& at) {
        return PlacedCommand{"change_path_point", {{"name", list->name(i)}, {"point", part + 1}, {"do", "add"}, {"x", at.x}, {"z", at.z}}};
    };
    k.move_all = [list](usize i, const DVec3& by) {
        const world::RecipeStep* s = list->step(i);
        return PlacedCommand{"set_path", {{"name", list->name(i)}, {"path", s == nullptr ? Json::array() : points_json(s->path, by.x, by.z)}}};
    };
    // (Beside it, clear of it: laid 2 m along it would be the same road.)
    k.copy = [list](usize i, const DVec3& by) -> std::optional<PlacedCommand> {
        const world::RecipeStep* s = list->step(i);
        if (s == nullptr || list->full()) return std::nullopt;
        double widest = 0.0;
        for (const world::RecipePathPoint& p : s->path) widest = std::max(widest, static_cast<double>(p.width));
        const bool east = !s->path.empty() && std::fabs(s->path.back().x - s->path.front().x) > std::fabs(s->path.back().z - s->path.front().z);
        const double aside = 2.0 * widest + static_cast<double>(s->falloff);
        return PlacedCommand{"copy_path", {{"of", list->name(i)}, {"dx", by.x + (east ? 0.0 : aside)}, {"dz", by.z + (east ? aside : 0.0)}}};
    };
    if (!state.placed.add(std::move(k))) return;

    const auto card = [&state, list](const char* title, const char* icon, const char* about, std::vector<std::string> settings, i32 order,
                                     void (RoadCards::*draw)(const RoadCards::Item&, DetailsEdit&)) {
        PlacedCard c;
        c.title = title;
        c.icon = icon;
        c.about = about;
        c.settings = std::move(settings);
        c.order = order;
        c.draw = [list, &state, draw](const PlacedItem& item, DetailsEdit& edit) {
            const world::RecipeStep* s = list->step(item.index);
            if (s == nullptr) return;
            const Waits waits(state);
            const world::RecipeStep now = *s; // (a control's command replaces the step mid-draw)
            (list->cards.*draw)({now, item.name, item.part}, edit);
        };
        (void)state.placed.add_card("road", std::move(c));
    };
    card("Road", icons::route, "Where it runs and how it lies in the land.",
         {"There", "Surface", "Width", "Steepest", "Blend into land", "Worn dip", "Length"}, 700, &RoadCards::road);
    card("Look", icons::palette, "What it looks like.",
         {"Ground under it", "Paint fades over", "Colour", "Roughness", "Soft edge", "Pictures", "Picture size", "Bumps", "Texture maps"}, 710, &RoadCards::look);
    card("Wear and weather", icons::droplet, "Cracks and potholes, puddles in rain, tracks in snow.",
         {"Wear", "Puddles", "Tracks in snow", "Dry roughness", "Your own wear pictures"}, 720, &RoadCards::wear);
    PlacedCard side;
    side.title = "Roadside";
    side.icon = icons::lamp;
    side.about = "Poles and wires, signs, guard rails and anything of your own, placed along it by themselves.";
    side.settings = {"Roadside", "Kit", "Where", "Side", "Every", "From the edge", "Wires", "Guard rails", "Signs", "Power poles"};
    side.order = 730;
    side.draw = [list, &state](const PlacedItem& item, DetailsEdit& edit) {
        const world::RecipeStep* s = list->step(item.index);
        if (s == nullptr) return;
        const Waits waits(state);
        const world::RecipeStep now = *s;
        list->cards.roadside({now, item.name, item.part}, state.scene, edit);
    };
    (void)state.placed.add_card("road", std::move(side));
    card("Bake", icons::save, "Keep its wear and plants exactly as they are now.", {"Bake", "Unbake"}, 740, &RoadCards::bake);
}

void add_prop_kind(EditorState& state, const std::shared_ptr<RoadList>& list) {
    PlacedKind k;
    k.kind = "roadside_prop";
    k.title = "Roadside prop";
    k.group = "Roads and trails";
    k.icon = icons::lamp;
    k.hue = {0xf0, 0xc8, 0x5a};
    k.about = "One pole, sign or rail placed along a road.";
    k.order = 702;
    k.listed = false;
    k.set = "place_road_prop";
    k.remove = "remove_road_prop";
    k.name_field = "prop";
    k.turns = true;
    k.on_release = true;
    // (Always the one: a name is looked up only among as many as there are, and which one is held is found by its name.)
    k.count = [] { return usize{1}; };
    k.row = [list](usize) {
        if (!list->prop()) return PlacedRow{};
        const RoadList::Prop& p = *list->prop();
        return PlacedRow{p.name, list->on_ground(p.stands.x, p.stands.z)};
    };
    k.index_by_name = [list](std::string_view name) { return list->find_prop(name); };
    k.fields = [list](usize) {
        if (!list->prop()) return Json::object();
        const world::RoadPropPlace& p = list->prop()->stands;
        const DVec3 at = list->on_ground(p.x, p.z);
        return Json{{"position", {at.x, at.y, at.z}}, {"yaw", -static_cast<double>(p.yaw) * k_degrees}};
    };
    k.hidden = {"prop", "position", "yaw"};
    k.shape = [list](usize) {
        if (!list->prop()) return PlacedShape{};
        const world::RoadPropPlace& p = list->prop()->stands;
        return PlacedShape::ring(list->on_ground(p.x, p.z), 1.5f);
    };
    k.moving = [list](usize, std::optional<usize>, const DVec3& to) { return PlacedShape::ring(list->on_ground(to.x, to.z), 1.5f); };
    k.hit = [list, &state](const Ray& ray, double max_distance) -> std::optional<PlacedHit> {
        if (state.road_props == nullptr) return std::nullopt;
        const std::optional<RoadPropHit> hit = pick_road_prop(state.scene, state.meshes, *state.road_props, ray, std::min(max_distance, 2000.0));
        if (!hit || !list->find_prop(list->prop_name(static_cast<u32>(hit->step), hit->rule, hit->slot))) return std::nullopt;
        return PlacedHit{0, std::nullopt, hit->distance};
    };
    if (!state.placed.add(std::move(k))) return;
    PlacedCard c;
    c.title = "Roadside prop";
    c.icon = icons::lamp;
    c.about = "This one alone: moved, turned or swapped by hand. The rest stay automatic.";
    c.settings = {"Kit", "Moved", "Turned", "Back to automatic"};
    c.order = 700;
    c.draw = [list, &state](const PlacedItem&, DetailsEdit& edit) {
        if (!list->prop() || list->prop()->step >= state.scene.recipe.steps.size()) return;
        const RoadList::Prop held = *list->prop();
        const world::RecipeStep now = state.scene.recipe.steps[held.step];
        if (held.rule >= now.props.size()) return;
        const std::optional<usize> road = list->index_of_step(held.step);
        if (!road) return;
        const Waits waits(state);
        const std::string name = list->name(*road);
        std::optional<world::RoadPropChange> change;
        if (const world::RoadPropChange* by_hand = list->change()) change = *by_hand;
        world::RoadPropPlace place;
        place.rule = held.rule;
        place.slot = held.slot;
        place.along = held.stands.along;
        place.left = held.stands.left;
        const std::string kit = change && !change->kit.empty() ? change->kit : now.props[held.rule].kit;
        place.kit = kit;
        list->cards.prop({now, name, std::nullopt}, place, change ? &*change : nullptr, state.scene, edit);
    };
    (void)state.placed.add_card("roadside_prop", std::move(c));
}

} // namespace

void add_road_kinds(EditorState& state, const ai::CommandRegistry& commands) {
    const auto list = std::make_shared<RoadList>(state, commands);
    add_path_kind(state, list, world::PathSurface::road);
    add_path_kind(state, list, world::PathSurface::trail);
    add_prop_kind(state, list);
}

} // namespace giant::editor
