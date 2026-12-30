#include "editor_layout.h"

#include "ui/theme.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace giant::editor {

namespace {

constexpr float k_min_scale = EditorLayout::k_min_ui_scale;
constexpr float k_max_scale = EditorLayout::k_max_ui_scale;

template <typename T>
bool has_name(const std::vector<T>& list, std::string_view name) {
    return std::any_of(list.begin(), list.end(), [name](const T& t) { return t.name == name; });
}

void add_once(std::vector<std::string>& to, const std::string& s) {
    if (std::find(to.begin(), to.end(), s) == to.end()) to.push_back(s);
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

} // namespace

const char* dock_slot_name(DockSlot slot) {
    switch (slot) {
    case DockSlot::left: return "left";
    case DockSlot::left_bottom: return "left_bottom";
    case DockSlot::right: return "right";
    case DockSlot::right_bottom: return "right_bottom";
    case DockSlot::bottom: return "bottom";
    case DockSlot::floating: return "floating";
    }
    return "floating";
}

EditorLayout::EditorLayout() {
    add_preset({"Default", "Every panel in its usual place.", {}});
}

bool EditorLayout::add_panel(PanelSpec spec) {
    if (spec.name.empty() || has_name(m_panels, spec.name)) return false;
    if (spec.menu.empty()) spec.menu = "Tools";
    if (spec.open) m_default_open.push_back(spec.name);
    m_panels.push_back(std::move(spec));
    return true;
}

bool EditorLayout::add_placeable(Placeable placeable) {
    if (placeable.name.empty() || has_name(m_placeables, placeable.name)) return false;
    if (placeable.group.empty()) placeable.group = "Other";
    m_placeables.push_back(std::move(placeable));
    return true;
}

bool EditorLayout::add_preset(LayoutPreset preset) {
    if (preset.name.empty() || has_name(m_presets, preset.name)) return false;
    m_presets.push_back(std::move(preset));
    return true;
}

std::vector<std::string> EditorLayout::menus() const {
    std::vector<std::string> out;
    for (const PanelSpec& p : m_panels) add_once(out, p.menu);
    return out;
}

std::vector<std::string> EditorLayout::placeable_groups() const {
    std::vector<std::string> out;
    for (const Placeable& p : m_placeables) add_once(out, p.group);
    return out;
}

PanelSpec* EditorLayout::find(std::string_view name) {
    const auto it = std::find_if(m_panels.begin(), m_panels.end(), [name](const PanelSpec& p) { return p.name == name; });
    return it == m_panels.end() ? nullptr : &*it;
}

const PanelSpec* EditorLayout::find(std::string_view name) const {
    return const_cast<EditorLayout*>(this)->find(name);
}

bool EditorLayout::set_open(std::string_view name, bool open) {
    PanelSpec* p = find(name);
    if (p == nullptr) return false;
    p->open = open;
    return true;
}

bool EditorLayout::show(std::string_view name) {
    if (!set_open(name, true)) return false;
    if (std::find(m_to_front.begin(), m_to_front.end(), name) == m_to_front.end()) m_to_front.emplace_back(name);
    return true;
}

bool EditorLayout::apply_preset(std::string_view name) {
    const auto it = std::find_if(m_presets.begin(), m_presets.end(), [name](const LayoutPreset& p) { return p.name == name; });
    if (it == m_presets.end()) return false;
    const std::vector<std::string>& shown = it->panels.empty() ? m_default_open : it->panels;
    for (PanelSpec& p : m_panels) {
        p.open = std::find(shown.begin(), shown.end(), p.name) != shown.end();
    }
    m_preset = it->name;
    m_dock_request = it->name;
    return true;
}

std::optional<std::string> EditorLayout::take_dock_request() {
    std::optional<std::string> out = std::move(m_dock_request);
    m_dock_request.reset();
    return out;
}

bool EditorLayout::set_ui_scale_setting(float scale) {
    if (!std::isfinite(scale) || (scale != 0.0f && (scale < k_min_scale || scale > k_max_scale))) return false;
    m_ui_scale = scale;
    return true;
}

float EditorLayout::auto_ui_scale(float points_high, float system_scale) {
    // About the size 1080p-to-1200p screens are drawn at, as many points high
    // as the window is; bigger where the system's display scaling asks for it
    // (Windows at 150%: points are pixels there), as long as the window still
    // holds 700 points of the UI. In steps of a twentieth, so resizing a
    // window does not make the text crawl.
    if (!std::isfinite(points_high) || points_high <= 0.0f) return 1.0f;
    const float by_window = std::clamp(points_high / 1200.0f, 1.0f, 2.5f);
    const float by_system = std::isfinite(system_scale) ? std::min({system_scale, points_high / 700.0f, k_max_scale}) : 1.0f;
    return std::round(std::max(by_window, by_system) * 20.0f) / 20.0f;
}

float EditorLayout::ui_scale(float points_high, float system_scale) const {
    return m_ui_scale > 0.0f ? m_ui_scale : auto_ui_scale(points_high, system_scale);
}

float EditorLayout::settled_ui_scale(float points_high, double now, float system_scale) {
    if (points_high != m_seen_high || system_scale != m_seen_system) {
        m_seen_high = points_high;
        m_seen_system = system_scale;
        m_seen_since = now;
    }
    if (m_settled_high <= 0.0f || now - m_seen_since >= k_resize_settle_seconds) {
        m_settled_high = points_high; // (the first height is taken at once)
        m_settled_system = system_scale;
    }
    return ui_scale(m_settled_high, m_settled_system);
}

std::vector<std::string> EditorLayout::settings_lines() const {
    std::string open;
    for (const PanelSpec& p : m_panels) {
        if (!p.open) continue;
        if (!open.empty()) open += ',';
        open += p.name;
    }
    char scale[32];
    const auto [end, ec] = std::to_chars(scale, scale + sizeof(scale), m_ui_scale);
    (void)ec;
    std::string closed;
    for (const PanelSpec& p : m_panels) {
        if (p.open) continue;
        if (!closed.empty()) closed += ',';
        closed += p.name;
    }
    std::vector<std::string> out{"Open=" + open, "Closed=" + closed, "Preset=" + m_preset, "UiScale=" + std::string(scale, end),
                                 std::string("Muted=") + (m_muted ? "1" : "0"), "Theme=" + m_theme.theme,
                                 "Accent=" + to_hex(m_theme.accent), "Density=" + std::string(density_name(m_theme.density))};
    if (m_dock_frame.valid()) {
        std::string line = "Docked=";
        for (const float v : {m_dock_frame.width, m_dock_frame.height, m_dock_frame.em}) {
            const auto [to, bad] = std::to_chars(scale, scale + sizeof(scale), v);
            (void)bad;
            if (line.back() != '=') line += ',';
            line.append(scale, to);
        }
        out.push_back(std::move(line));
    }
    return out;
}

void EditorLayout::read_setting_line(std::string_view line) {
    const usize eq = line.find('=');
    if (eq == std::string_view::npos) return;
    const std::string_view key = trim(line.substr(0, eq));
    const std::string_view value = trim(line.substr(eq + 1));
    m_settings_read = true;
    if (key == "Open" || key == "Closed") {
        // The panels named are opened (or closed); panels named in neither list (added since the file was
        // written) keep their own default, so a new feature's panel shows up.
        const bool open = key == "Open";
        for (usize at = 0; at <= value.size();) {
            const usize comma = std::min(value.find(',', at), value.size());
            if (comma > at) {
                if (PanelSpec* p = find(trim(value.substr(at, comma - at)))) p->open = open;
            }
            at = comma + 1;
        }
    } else if (key == "Preset") {
        if (has_name(m_presets, value)) m_preset = std::string(value);
    } else if (key == "UiScale") {
        float scale = 0.0f;
        const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), scale);
        if (ec == std::errc() && ptr == value.data() + value.size()) (void)set_ui_scale_setting(scale);
    } else if (key == "Docked") {
        DockFrame frame;
        const char* at = value.data();
        const char* const end = value.data() + value.size();
        for (float* v : {&frame.width, &frame.height, &frame.em}) {
            const auto [ptr, ec] = std::from_chars(at, end, *v);
            const bool last = v == &frame.em;
            if (ec != std::errc() || !std::isfinite(*v) || (last ? ptr != end : ptr == end || *ptr != ',')) return;
            at = ptr + 1;
        }
        if (frame.valid()) m_dock_frame = frame;
    } else if (key == "Muted") {
        if (value == "1" || value == "0") m_muted = value == "1";
    } else if (key == "Theme") {
        if (find_theme(value) != nullptr) m_theme.theme = std::string(value);
    } else if (key == "Accent") {
        if (const std::optional<Rgb> rgb = parse_hex(value)) m_theme.accent = *rgb;
    } else if (key == "Density") {
        if (const std::optional<Density> d = density_from(value)) m_theme.density = *d;
    }
}

bool EditorLayout::set_theme(const ThemeSettings& theme) {
    if (find_theme(theme.theme) == nullptr) return false;
    m_theme = theme;
    return true;
}

void EditorLayout::note_ui_ms(std::string_view panel, float ms) {
    for (auto& [name, cost] : m_ui_costs) {
        if (name == panel) {
            cost += (ms - cost) * 0.05f; // (about the last 20 frames)
            return;
        }
    }
    m_ui_costs.emplace_back(std::string(panel), ms);
}

float EditorLayout::ui_ms(std::string_view panel) const {
    for (const auto& [name, cost] : m_ui_costs) {
        if (name == panel) return cost;
    }
    return 0.0f;
}

ai::Json EditorLayout::to_json() const {
    ai::Json panels = ai::Json::array();
    for (const PanelSpec& p : m_panels) {
        panels.push_back({{"name", p.name}, {"menu", p.menu}, {"about", p.about}, {"open", p.open}, {"slot", dock_slot_name(p.slot)},
                          {"ui_ms", ui_ms(p.name)}});
    }
    ai::Json costs = ai::Json::object();
    for (const auto& [name, cost] : m_ui_costs) costs[name] = cost;
    ai::Json presets = ai::Json::array();
    for (const LayoutPreset& p : m_presets) {
        presets.push_back({{"name", p.name}, {"about", p.about}, {"panels", p.panels.empty() ? ai::Json(m_default_open) : ai::Json(p.panels)}});
    }
    ai::Json placeables = ai::Json::array();
    for (const Placeable& p : m_placeables) {
        placeables.push_back({{"name", p.name}, {"group", p.group}, {"args", p.args}, {"command", p.command.empty() ? "create_entity" : p.command}});
    }
    return {{"panels", panels},
            {"presets", presets},
            {"preset", m_preset},
            {"placeables", placeables},
            {"ui_scale", m_ui_scale},
            {"ui_ms", std::move(costs)},
            {"muted", muted()},
            {"theme", {{"theme", m_theme.theme}, {"accent", to_hex(m_theme.accent)}, {"density", density_name(m_theme.density)}}}};
}

std::vector<Placeable> default_placeables() {
    using ai::Json;
    return {
        {"Cube", "Shapes", {{"shape", "cube"}}},
        {"Sphere", "Shapes", {{"shape", "sphere"}}},
        {"Plane", "Shapes", {{"shape", "plane"}}},
        // A glowing bulb giving warm light all round.
        {"Lamp", "Lights", {{"shape", "sphere"}, {"scale", {0.15, 0.15, 0.15}}, {"emissive", {4.0, 3.2, 2.2}}, {"body", "none"}, {"lamp", {{"on", true}}}}},
        // A lantern hanging half a metre below its hook, swinging in the wind.
        {"Lantern",
         "Lights",
         {{"shape", "cube"},
          {"scale", {0.25, 0.35, 0.25}},
          {"base_color", {0.2, 0.15, 0.08}},
          {"metallic", 1.0},
          {"roughness", 0.5},
          {"emissive", {2.0, 1.4, 0.6}},
          {"swing", {{"on", true}, {"length", 0.5}, {"weight", 1.5}}},
          {"lamp", {{"on", true}, {"intensity", 2.0}, {"range", 8.0}, {"source_radius", 0.08}, {"shadows", true}, {"shadow_near", 0.25}}}}},
        // A dark 2 m splat reaching half a metre up and down.
        {"Decal",
         "Surface",
         {{"shape", "decal"}, {"scale", {2.0, 1.0, 2.0}}, {"base_color", {0.05, 0.04, 0.03}}, {"roughness", 0.9}, {"decal", {{"shape", "splat"}}}}},
        // A wall mirror: a thin slab of mirror glass, its front face the mirror.
        {"Mirror",
         "Surface",
         {{"shape", "cube"},
          {"scale", {1.2, 1.8, 0.04}},
          {"base_color", {0.92, 0.92, 0.92}},
          {"metallic", 1.0},
          {"roughness", 0.03},
          {"mirror", {{"on", true}, {"offset", {0.0, 0.0, 0.5}}}}}},
        // A window pane: clear glass 8 mm thick, standing, wearing as glass does by itself.
        {"Glass pane",
         "Surface",
         {{"shape", "cube"}, {"scale", {1.2, 1.2, 0.008}}, {"base_color", {1.0, 1.0, 1.0}}, {"roughness", 0.03}, {"glass", true}}},
        // A red banner hanging from its top edge.
        {"Cloth", "Soft", {{"shape", "cloth"}, {"base_color", {0.6, 0.08, 0.06}}, {"roughness", 0.8}}},
        {"Rope", "Soft", {{"shape", "rope"}, {"base_color", {0.55, 0.42, 0.26}}, {"roughness", 0.9}}},
        {"Chain", "Soft", {{"shape", "rope"}, {"rope", {{"look", "chain"}, {"thickness", 0.06}, {"weight", 3.0}}}, {"base_color", {0.45, 0.45, 0.47}}, {"roughness", 0.45}, {"metallic", 1.0}}},
        // A head of brown hair to the shoulders (put hair on a character in its own settings).
        {"Hair",
         "Soft",
         {{"shape", "sphere"},
          {"scale", {0.18, 0.22, 0.2}},
          {"base_color", {0.8, 0.6, 0.5}},
          {"hair", {{"on", true}, {"strands", 40000}, {"top", 0.55}, {"length", 0.3}, {"clump", 0.2}, {"melanin", 0.6}}}}},
        // A two-storey grey-box house (the grey-box building set made first if there is none).
        {"Grey-box building", "Buildings", Json::object(), "add_grey_box_building"},
    };
}

} // namespace giant::editor
