#include "road_dress.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace giant::editor {

namespace {

constexpr const char* k_pole = "roadside power pole";
constexpr const char* k_lamp = "roadside street lamp";
constexpr const char* k_speed = "roadside speed sign";
constexpr const char* k_chevron = "roadside bend chevron";
constexpr const char* k_rail = "roadside guard rail";
constexpr const char* k_marker = "roadside marker post";
constexpr const char* k_waymark = "trail waymark";

struct Look {
    Vec3 color;
    float roughness, metallic;
};
constexpr Look k_wood{{0.16f, 0.105f, 0.065f}, 0.9f, 0.0f};
constexpr Look k_steel{{0.52f, 0.53f, 0.54f}, 0.45f, 1.0f};
constexpr Look k_white{{0.82f, 0.82f, 0.8f}, 0.5f, 0.0f};
constexpr Look k_red{{0.55f, 0.02f, 0.02f}, 0.45f, 0.0f};
constexpr Look k_black{{0.02f, 0.02f, 0.02f}, 0.5f, 0.0f};
constexpr Look k_yellow{{0.85f, 0.5f, 0.02f}, 0.5f, 0.0f};
constexpr Look k_ceramic{{0.3f, 0.32f, 0.3f}, 0.2f, 0.0f};

world::KitPiece& piece(world::Kit& kit, const char* name, world::Shape shape, Vec3 at, Vec3 size, const Look& look,
                       Quat turn = {}) {
    world::KitPiece& p = kit.pieces.emplace_back();
    p.name = name;
    p.shape = shape;
    p.transform.position = {static_cast<double>(at.x), static_cast<double>(at.y), static_cast<double>(at.z)};
    p.transform.scale = size;
    p.transform.rotation = turn;
    p.material.base_color = look.color;
    p.material.roughness = look.roughness;
    p.material.metallic = look.metallic;
    return p;
}

// An upright post, eight-sided to the eye (two square ones an eighth of a turn apart), from
// 0.6 m under the ground to `top`.
void post(world::Kit& kit, float x, float z, float top, float width, const Look& look) {
    const float tall = top + 0.6f;
    for (int k = 0; k < 2; ++k) {
        piece(kit, k == 0 ? "post" : "post corners", world::Shape::cube, {x, 0.5f * tall - 0.6f, z}, {width, tall, width}, look,
              quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k == 0 ? 0.0f : 0.7853982f));
    }
}

world::RoadPropRule rule(const char* kit, world::RoadPropPlacing placing, world::RoadPropSide side, float spacing, float offset) {
    world::RoadPropRule r;
    r.kit = kit;
    r.placing = placing;
    r.side = side;
    r.spacing = spacing;
    r.offset = offset;
    return r;
}

// The speed on a speed sign's kit ("roadside speed sign 60"; 0: no such name).
int sign_speed(std::string_view name) {
    const std::string_view start = k_speed;
    if (name.size() < start.size() + 3 || name.size() > start.size() + 4 || !name.starts_with(start) || name[start.size()] != ' ') return 0;
    int out = 0;
    for (const char c : name.substr(start.size() + 1)) {
        if (c < '0' || c > '9') return 0;
        out = out * 10 + (c - '0');
    }
    return out;
}

} // namespace

const char* to_string(Roadside style) {
    switch (style) {
    case Roadside::none: return "none";
    case Roadside::country: return "country";
    case Roadside::town: return "town";
    case Roadside::highway: return "highway";
    case Roadside::trail: return "trail";
    }
    return "none";
}

std::optional<Roadside> roadside_from_string(std::string_view name) {
    for (const Roadside s : {Roadside::none, Roadside::country, Roadside::town, Roadside::highway, Roadside::trail}) {
        if (name == to_string(s)) return s;
    }
    return std::nullopt;
}

std::vector<world::RoadPropRule> roadside_rules(Roadside style, float speed) {
    using Placing = world::RoadPropPlacing;
    using Side = world::RoadPropSide;
    std::vector<world::RoadPropRule> out;
    const auto rails = [&](float usual, float lead) {
        world::RoadPropRule r = rule(k_rail, Placing::guards, Side::both, 2.0f, 0.9f);
        r.speed = speed > 0.0f ? speed : usual;
        r.lead = lead;
        out.push_back(r);
    };
    const auto chevrons = [&](float usual) {
        world::RoadPropRule r = rule(k_chevron, Placing::bends, Side::outside, 14.0f, 1.8f);
        r.speed = speed > 0.0f ? speed : usual;
        r.lead = 0.0f;
        out.push_back(r);
    };
    const auto poles = [&](float spacing, float offset) {
        world::RoadPropRule r = rule(k_pole, Placing::spaced, Side::left, spacing, offset);
        r.start = 12.0f;
        r.wires = true;
        r.wire_height = 8.35f;
        r.wire_count = 3;
        r.wire_spread = 1.9f;
        out.push_back(r);
    };
    const auto signs = [&](float spacing, float offset, float usual) {
        // (The road's own speed on it, to the nearest ten.)
        const int shown = std::clamp(static_cast<int>(std::lround((speed > 0.0f ? speed : usual) / 10.0f)) * 10, 10, 130);
        world::RoadPropRule r = rule((std::string(k_speed) + " " + std::to_string(shown)).c_str(), Placing::spaced, Side::both, spacing, offset);
        r.start = 30.0f;
        out.push_back(r);
    };
    switch (style) {
    case Roadside::none: break;
    case Roadside::country:
        poles(45.0f, 4.0f);
        rails(60.0f, 12.0f);
        chevrons(50.0f);
        signs(900.0f, 1.6f, 60.0f);
        break;
    case Roadside::town: {
        world::RoadPropRule lamps = rule(k_lamp, Placing::spaced, Side::alternate, 28.0f, 0.8f);
        lamps.start = 8.0f;
        out.push_back(lamps);
        signs(400.0f, 0.9f, 50.0f);
        break;
    }
    case Roadside::highway:
        rails(110.0f, 24.0f);
        out.push_back(rule(k_marker, Placing::spaced, Side::both, 50.0f, 0.5f));
        signs(1000.0f, 2.2f, 110.0f); // (a rule's furthest spacing)
        poles(60.0f, 9.0f);
        break;
    case Roadside::trail:
        out.push_back(rule(k_waymark, Placing::spaced, Side::alternate, 80.0f, 0.5f));
        out.back().jitter = 0.2f;
        break;
    }
    return out;
}

std::optional<world::Kit> roadside_kit(std::string_view name) {
    using world::Shape;
    world::Kit kit;
    kit.name = name;
    kit.breakable = true;
    kit.joins = false; // (a guard rail's lengths side by side are not one building)
    const auto about = [](Vec3 axis, float degrees) { return quat_from_axis_angle(axis, degrees * 0.017453293f); };
    if (name == k_pole) {
        post(kit, 0.0f, 0.0f, 8.9f, 0.24f, k_wood);
        piece(kit, "cross-arm", Shape::cube, {0.14f, 8.1f, 0.0f}, {0.1f, 0.13f, 2.2f}, k_wood);
        for (const float z : {-0.95f, 0.0f, 0.95f}) {
            piece(kit, "insulator", Shape::sphere, {0.0f, 8.27f, z}, {0.1f, 0.2f, 0.1f}, k_ceramic);
        }
        // (A second arm the other side of the post, as they are bolted in pairs.)
        piece(kit, "arm back", Shape::cube, {-0.14f, 8.1f, 0.0f}, {0.1f, 0.13f, 2.2f}, k_wood);
        kit.strength = 6000.0f;
    } else if (name == k_lamp) {
        post(kit, 0.0f, 0.0f, 6.2f, 0.13f, k_steel);
        piece(kit, "arm", Shape::cube, {0.0f, 6.15f, -0.75f}, {0.07f, 0.07f, 1.6f}, k_steel);
        piece(kit, "head", Shape::cube, {0.0f, 6.12f, -1.7f}, {0.24f, 0.1f, 0.55f}, k_steel);
        world::KitPiece& glass = piece(kit, "glass", Shape::cube, {0.0f, 6.06f, -1.7f}, {0.18f, 0.03f, 0.42f}, k_white);
        glass.material.emissive = {4.0f, 3.2f, 2.0f};
        glass.lamp.on = true;
        glass.lamp.color = {1.0f, 0.82f, 0.58f};
        glass.lamp.intensity = 14.0f;
        glass.lamp.range = 16.0f;
        glass.lamp.source_radius = 0.12f;
        glass.lamp.at_night = true;
        kit.strength = 2500.0f;
    } else if (sign_speed(name) > 0) {
        // (Round, facing the traffic coming to it: -x.)
        post(kit, 0.0f, 0.0f, 2.5f, 0.06f, k_steel);
        piece(kit, "rim", Shape::sphere, {-0.05f, 2.4f, 0.0f}, {0.03f, 0.75f, 0.75f}, k_red);
        piece(kit, "face", Shape::sphere, {-0.06f, 2.4f, 0.0f}, {0.03f, 0.58f, 0.58f}, k_white);
        // Its number, in the seven bars of a clock's digits. A driver looking along +x has +z on
        // the right.
        const std::string number = std::to_string(sign_speed(name));
        const float wide = number.size() > 2 ? 0.105f : 0.15f, step = wide + 0.05f, bar = 0.032f, tall = 0.26f;
        for (usize k = 0; k < number.size(); ++k) {
            const float mid = (static_cast<float>(k) - 0.5f * static_cast<float>(number.size() - 1)) * step;
            // Bits: top, upper right, lower right, bottom, lower left, upper left, middle.
            constexpr u8 k_bars[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};
            const u8 bars = k_bars[number[k] - '0'];
            const float side = 0.5f * (wide - bar), up = 0.5f * (tall - bar);
            const auto put = [&](int bit, float across, float rise, float w, float h) {
                if ((bars >> bit & 1) != 0) {
                    piece(kit, "digit", Shape::cube, {-0.078f, 2.4f + rise, mid + across}, {0.012f, h, w}, k_black);
                }
            };
            put(0, 0.0f, up, wide, bar);
            put(1, side, 0.5f * up, bar, 0.5f * tall);
            put(2, side, -0.5f * up, bar, 0.5f * tall);
            put(3, 0.0f, -up, wide, bar);
            put(4, -side, -0.5f * up, bar, 0.5f * tall);
            put(5, -side, 0.5f * up, bar, 0.5f * tall);
            put(6, 0.0f, 0.0f, wide, bar);
        }
        kit.strength = 400.0f;
    } else if (name == k_chevron) {
        // On a bend's outside, by the traffic whose right side that is: the road turns to its
        // left, so the arrow points left (-z); seen from behind it points the other way, which
        // is that traffic's bend too.
        post(kit, 0.0f, 0.0f, 1.3f, 0.06f, k_steel);
        piece(kit, "board", Shape::cube, {0.0f, 1.2f, 0.0f}, {0.03f, 0.75f, 0.6f}, k_yellow);
        for (const float face : {-0.021f, 0.021f}) {
            for (const float up : {1.0f, -1.0f}) {
                piece(kit, "arrow", Shape::cube, {face, 1.2f + up * 0.13f, 0.0f}, {0.012f, 0.13f, 0.42f}, k_black,
                      about({1.0f, 0.0f, 0.0f}, up * -45.0f));
            }
        }
        kit.strength = 300.0f;
    } else if (name == k_rail) {
        // 2 m of W-beam held off its post by a block, toward the road (-z): the sheet, and the two folds
        // standing out of it (a square bar on its edge each). All of it is slight enough to be left out past 800 m.
        piece(kit, "post", Shape::cube, {0.0f, 0.06f, 0.13f}, {0.1f, 1.32f, 0.14f}, k_steel);
        piece(kit, "block", Shape::cube, {0.0f, 0.55f, 0.015f}, {0.12f, 0.36f, 0.1f}, k_wood);
        piece(kit, "sheet", Shape::cube, {0.0f, 0.55f, -0.042f}, {2.06f, 0.19f, 0.012f}, k_steel);
        for (const float up : {-1.0f, 1.0f}) {
            piece(kit, "fold", Shape::cube, {0.0f, 0.55f + up * 0.083f, -0.045f}, {2.06f, 0.1f, 0.1f}, k_steel, about({1.0f, 0.0f, 0.0f}, 45.0f));
        }
        kit.strength = 3000.0f;
    } else if (name == k_marker) {
        piece(kit, "post", Shape::cube, {0.0f, 0.35f, 0.0f}, {0.05f, 1.3f, 0.12f}, k_white);
        piece(kit, "band", Shape::cube, {0.0f, 0.8f, 0.0f}, {0.054f, 0.2f, 0.124f}, k_black);
        for (const float face : {-1.0f, 1.0f}) {
            piece(kit, "reflector", Shape::cube, {face * 0.029f, 0.8f, 0.0f}, {0.008f, 0.14f, 0.045f}, face < 0.0f ? k_red : k_white);
        }
        kit.strength = 100.0f;
    } else if (name == k_waymark) {
        post(kit, 0.0f, 0.0f, 1.1f, 0.11f, k_wood);
        piece(kit, "blaze", Shape::cube, {0.0f, 0.95f, 0.0f}, {0.135f, 0.12f, 0.135f}, k_yellow);
        kit.strength = 400.0f;
    } else {
        return std::nullopt;
    }
    return kit;
}

} // namespace giant::editor
