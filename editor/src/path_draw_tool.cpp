#include "path_draw_tool.h"

#include "road_edit.h"
#include "terrain_brush_tool.h"

#include <cmath>

namespace giant::editor {

DrawnPath drawn_path_steps(const world::GroundRecipe& recipe, const PathDrawSettings& draw) {
    DrawnPath out;
    if (draw.points.size() < 2) {
        out.error = "a path needs 2 points or more: click the ground to lay them";
        return out;
    }
    if (recipe.steps.size() >= world::k_max_recipe_steps) {
        out.error = "the ground recipe is full (" + std::to_string(world::k_max_recipe_steps) + " steps)";
        return out;
    }
    if (draw.points.size() > world::k_max_recipe_path) {
        out.error = "a path takes at most " + std::to_string(world::k_max_recipe_path) + " points";
        return out;
    }
    out.steps = ai::Json::parse(world::save_ground_recipe(recipe));
    const float width = std::clamp(draw.width, 0.5f, world::k_max_recipe_path_width);
    ai::Json points = ai::Json::array();
    for (const world::GroundPoint& p : draw.points) points.push_back({{"x", p.x}, {"z", p.z}, {"width", width}});
    ai::Json step = {{"kind", "path"},
                     {"name", new_path_name(recipe, draw.surface)},
                     {"surface", world::path_surface_name(draw.surface)},
                     {"path", std::move(points)},
                     // Blended into the ground over about its width (a road a little more).
                     {"falloff", draw.surface == world::PathSurface::road ? std::max(4.0f, width) : std::max(1.5f, 0.75f * width)}};
    if (draw.layer > 0 && draw.layer <= world::k_paintable_layers) step["layer"] = draw.layer;
    out.steps.push_back(std::move(step));
    return out;
}

bool finish_path_draw(EditorState& state, ai::CommandRegistry& commands) {
    PathDrawSettings& d = state.path_draw;
    DrawnPath drawn = drawn_path_steps(state.scene.recipe, d);
    if (!drawn.error.empty()) {
        d.error = std::move(drawn.error);
        return false;
    }
    const std::string name = drawn.steps.back()["name"].get<std::string>();
    const ai::CommandResult r = state.ground_wait.run(state, commands, "set_ground_recipe", {{"steps", std::move(drawn.steps)}});
    if (!r.ok) {
        d.error = r.error;
        return false;
    }
    d.error.clear();
    d.points.clear();
    if (d.surface == world::PathSurface::road && d.roadside != "none") {
        // (Its own undo step: one undo takes the props off, the next the road.)
        const ai::CommandResult dressed =
            state.ground_wait.run(state, commands, "dress_road", {{"name", name}, {"style", d.roadside}});
        if (!dressed.ok) d.error = "the road is laid, its roadside is not: " + dressed.error;
    }
    return true;
}

void PathDrawTool::update(const std::vector<platform::InputEvent>& events, bool ui_has_mouse, bool ui_has_keyboard,
                          float window_width, float window_height, EditorState& state, ai::CommandRegistry& commands) {
    PathDrawSettings& d = state.path_draw;
    bool clicked = false;
    for (const platform::InputEvent& e : events) {
        if (e.type == platform::InputEvent::Type::mouse_move || e.type == platform::InputEvent::Type::mouse_button) {
            m_x = e.x;
            m_y = e.y;
        }
        if (e.type == platform::InputEvent::Type::mouse_left) m_x = m_y = -1.0f;
        if (!d.enabled) continue;
        if (e.type == platform::InputEvent::Type::mouse_button && e.button == platform::MouseButton::left && e.down &&
            !ui_has_mouse) {
            clicked = true;
        }
        if (e.type == platform::InputEvent::Type::key && e.down && !e.repeat && !ui_has_keyboard) {
            if (e.key == platform::Key::backspace && !d.points.empty()) d.points.pop_back();
            if (e.key == platform::Key::enter) finish_path_draw(state, commands);
            if (e.key == platform::Key::escape) {
                d.points.clear();
                d.enabled = false;
            }
        }
    }
    if (!d.enabled) {
        d.hover.reset();
        return;
    }
    d.hover = m_x < 0.0f ? std::nullopt
                         : terrain_ray_hit(state.scene.terrain, state.camera.position,
                                           camera_ray(state.camera, m_x, m_y, window_width, window_height), 20000.0);
    if (clicked && d.hover && d.points.size() < world::k_max_recipe_path) {
        const world::GroundPoint p{d.hover->x, d.hover->z};
        const bool apart = d.points.empty() || std::hypot(p.x - d.points.back().x, p.z - d.points.back().z) >= k_path_draw_least_gap;
        if (apart) d.points.push_back(p);
        d.error.clear();
    }
}

} // namespace giant::editor
