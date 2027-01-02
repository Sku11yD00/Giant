// Building sets' commands (world/building_set.h): make_building_set (a folder
// of modular pieces, their roles guessed from their names and the module
// measured from the walls), make_grey_box_set (a set of breakable block kits
// to build with before any art exists), set_building_set, get_building_sets,
// remove_building_set, and place_building_pieces, which puts a set's pieces
// down by role: each mesh piece once as a breakable kit of its own, fitted so
// that every wall runs from its place along x, every floor lies under it,
// every corner stands on it; placements share the kit.
#include "building_commands.h"

#include "material_maps.h"
#include "mesh_library.h"
#include "physics_state.h"
#include "play_state.h"
#include "viewport_pick.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/core/math.h"
#include "giant/core/text.h"
#include "giant/core/thread_time.h"
#include "giant/geometry/breakable.h"
#include "giant/geometry/fbx.h"
#include "giant/geometry/gltf.h"
#include "giant/world/building_set.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <tuple>
#include <set>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::BuildingPiece;
using world::BuildingRole;
using world::BuildingSet;

constexpr usize k_max_set_files = 2048;   // files looked at in a folder
constexpr usize k_max_placed = 20000;     // pieces put down in one command

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a building command is registered twice");
}

Json name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}; }
Json number_schema(double lo, double hi) { return {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}; }
Json role_schema() {
    Json names = Json::array();
    for (usize r = 0; r < world::k_building_role_count; ++r) names.push_back(world::to_string(static_cast<BuildingRole>(r)));
    return {{"type", "string"}, {"enum", std::move(names)}};
}

Json set_json(const BuildingSet& set) {
    Json pieces = Json::array();
    std::array<usize, world::k_building_role_count> counts{};
    for (const BuildingPiece& p : set.pieces) {
        Json one{{"role", world::to_string(p.role)}, {"weight", p.weight}};
        if (!p.mesh.empty()) one["mesh"] = p.mesh;
        else one["kit"] = p.kit;
        pieces.push_back(std::move(one));
        ++counts[static_cast<usize>(p.role)];
    }
    Json roles = Json::object();
    for (usize r = 0; r < counts.size(); ++r) {
        if (counts[r] > 0) roles[world::to_string(static_cast<BuildingRole>(r))] = counts[r];
    }
    return {{"name", set.name},       {"width", set.width},         {"height", set.height}, {"thickness", set.thickness},
            {"breakable", set.breakable}, {"pieces", std::move(pieces)}, {"roles", std::move(roles)}};
}

template <typename Sets>
auto find_set(Sets& sets, const std::string& name) -> decltype(&sets.front()) {
    const auto at = std::find_if(sets.begin(), sets.end(), [&](const BuildingSet& s) { return s.name == name; });
    return at == sets.end() ? nullptr : &*at;
}

void put_sets(EditorState& state, CommandContext& context, std::vector<BuildingSet> to) {
    std::vector<BuildingSet> before = state.scene.building_sets;
    state.scene.building_sets = to;
    context.record(scene_change(
        state, [&state, before = std::move(before)] { state.scene.building_sets = before; },
        [&state, to = std::move(to)] { state.scene.building_sets = to; }));
}

bool is_mesh_file(const std::filesystem::path& p) {
    std::string ext = path_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".glb" || ext == ".gltf" || ext == ".fbx" || ext == ".obj";
}

// Roles that run along a line (a wall's kind): fitted from their place along x.
bool runs(BuildingRole r) {
    switch (r) {
    case BuildingRole::wall:
    case BuildingRole::window:
    case BuildingRole::door:
    case BuildingRole::half_wall:
    case BuildingRole::gable:
    case BuildingRole::trim:
    case BuildingRole::roof_edge:
    case BuildingRole::roof_ridge: return true;
    default: return false;
    }
}
// Roles that stand on a point (a post): centred on their place.
bool stands(BuildingRole r) {
    return r == BuildingRole::corner || r == BuildingRole::inner_corner || r == BuildingRole::pillar;
}
// Roles with a hole through them: a hull round all of one would fill it.
bool holed(BuildingRole r) { return r == BuildingRole::window || r == BuildingRole::door || r == BuildingRole::gable; }

} // namespace

// How a piece of `role` with its own box `lo`..`hi` sits in its kit: turned (a wall made along z
// turned to run along x) and moved so that a wall runs from the kit's origin along x with its
// bottom on it and its middle on the line; a floor lies from the origin along x and z, its top at
// it; a post stands on it, centred; anything else stands on it from its low corner.
world::Transform fit_building_piece(BuildingRole role, const Vec3& lo, const Vec3& hi) {
    world::Transform t;
    const float across_x = hi.x - lo.x;
    const float across_z = hi.z - lo.z;
    if (runs(role) && across_z > across_x * 1.2f) t.rotation = normalize(quat_from_euler({0.0f, -90.0f, 0.0f}));
    const WorldBox b = world_box(DVec3{}, t.rotation, Vec3{1.0f, 1.0f, 1.0f}, lo, hi);
    const DVec3 mid = (b.lo + b.hi) * 0.5;
    DVec3 to{};
    if (runs(role)) to = {-b.lo.x, -b.lo.y, -mid.z};
    else if (role == BuildingRole::floor || role == BuildingRole::ceiling || role == BuildingRole::roof || role == BuildingRole::roof_hip) to = {-b.lo.x, -b.hi.y, -b.lo.z};
    else if (stands(role)) to = {-mid.x, -b.lo.y, -mid.z};
    else to = {-b.lo.x, -b.lo.y, -b.lo.z};
    t.position = to;
    return t;
}

// The grey-box set's kits: blocks about a metre each (so a wall breaks in blocks), a wall from
// the origin along x, `holes` [x0, y0, x1, y1] left open in it.
namespace {

// The half landing's name in a grey box's stairs (stairs_have_landings).
constexpr std::string_view k_landing = "landing";

// Whether the set's gable is the one made for a grey box (its own kit of wedges, a storey high), whatever
// else the set has been given since.
std::string kit_name(const std::string& set, const std::string& what);
// (Its name: "<set>: gable", numbered on when a set from files had to make it anew beside one in use.)
bool made_gable(const BuildingSet& set) {
    const std::string base = kit_name(set.name, std::string(world::to_string(BuildingRole::gable)));
    return std::any_of(set.pieces.begin(), set.pieces.end(), [&](const BuildingPiece& p) {
        return p.role == BuildingRole::gable && p.mesh.empty() && p.kit.starts_with(base);
    });
}

struct Rect {
    double x0, y0, x1, y1;
};

// A box from lo to hi in blocks about a metre (so it breaks in blocks), drawn while whole as one
// cube (a `whole` piece: the blocks are drawn only once the placement breaks, so an unbroken
// building costs a draw a box, not a draw a block).
void blocks(world::Kit& kit, const std::string& name, const DVec3& lo, const DVec3& hi, const Vec3& colour) {
    const DVec3 size = hi - lo;
    if (size.x < 0.01 || size.y < 0.01 || size.z < 0.001) return;
    const auto count = [](double d) { return std::max<usize>(1, static_cast<usize>(std::lround(d))); };
    const usize nx = count(size.x);
    const usize ny = count(size.y);
    const usize nz = count(size.z);
    const auto cube = [&](const DVec3& from, const DVec3& to, bool whole) {
        world::KitPiece p;
        p.name = name + (whole ? " whole " : " ") + std::to_string(kit.pieces.size() + 1);
        p.shape = world::Shape::cube;
        p.whole = whole;
        p.transform.position = (from + to) * 0.5;
        p.transform.scale = {static_cast<float>(to.x - from.x), static_cast<float>(to.y - from.y), static_cast<float>(to.z - from.z)};
        p.material.surface = world::Surface::concrete;
        p.material.base_color = colour;
        p.material.roughness = 0.85f;
        kit.pieces.push_back(std::move(p));
    };
    cube(lo, hi, true);
    const DVec3 step{size.x / static_cast<double>(nx), size.y / static_cast<double>(ny), size.z / static_cast<double>(nz)};
    for (usize k = 0; k < nz; ++k) {
        for (usize j = 0; j < ny; ++j) {
            for (usize i = 0; i < nx; ++i) {
                const DVec3 from{lo.x + step.x * static_cast<double>(i), lo.y + step.y * static_cast<double>(j),
                                 lo.z + step.z * static_cast<double>(k)};
                cube(from, from + step, false);
            }
        }
    }
}

constexpr Vec3 k_wall_grey{0.62f, 0.62f, 0.6f};
constexpr Vec3 k_floor_grey{0.55f, 0.55f, 0.53f};

void blocks(world::Kit& kit, const std::string& name, const Rect& r, double z0, double z1) {
    blocks(kit, name, DVec3{r.x0, r.y0, z0}, DVec3{r.x1, r.y1, z1}, k_wall_grey);
}

// A wall `width` x `height` with one hole (none if hole is empty), split round it.
void wall_with_hole(world::Kit& kit, double width, double height, double t, std::optional<Rect> hole) {
    const double z0 = -t * 0.5;
    const double z1 = t * 0.5;
    if (!hole) {
        blocks(kit, "wall", {0, 0, width, height}, z0, z1);
        return;
    }
    const Rect h = *hole;
    blocks(kit, "wall", {0, 0, h.x0, height}, z0, z1);         // left
    blocks(kit, "wall", {h.x1, 0, width, height}, z0, z1);     // right
    blocks(kit, "wall", {h.x0, 0, h.x1, h.y0}, z0, z1);        // under
    blocks(kit, "wall", {h.x0, h.y1, h.x1, height}, z0, z1);   // over
}

// A flat right triangle as a kit's pieces: its right angle at the origin, `along` metres along x and `down` along z, its top
// at the origin's height, `thick` deep. Strips along z, each a wedge on its side (sixteen at most; drawn whole as one).
void flat_triangle(world::Kit& k, double along, double down, double thick, const std::string& called, const world::Material& look) {
    const usize n = std::clamp<usize>(static_cast<usize>(std::lround(along)), 1, 16);
    const double step = along / static_cast<double>(n);
    const Quat flat = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 1.57079632679489661923f); // (a wedge's y along z, its depth down)
    const auto strip = [&](double from, double to, bool whole) {
        const auto deep = [&](double x) { return static_cast<float>(std::max(0.0, along - x) * (down / along)); };
        const MeshLibrary::Wedge wedge{static_cast<float>(to - from), deep(from), deep(to), static_cast<float>(thick)};
        world::KitPiece p;
        p.name = (whole ? called + "whole " : called) + std::to_string(k.pieces.size() + 1);
        p.shape = world::Shape::mesh;
        p.whole = whole;
        p.mesh = MeshLibrary::wedge_path(wedge);
        p.transform.position = {from, -thick * 0.5, 0.0};
        p.transform.rotation = flat;
        p.material = look;
        const float z = wedge.depth * 0.5f;
        for (const float side : {-z, z}) {
            if (whole) break;
            p.hull.push_back({0.0f, 0.0f, side});
            p.hull.push_back({wedge.width, 0.0f, side});
            if (wedge.from > 0.001f) p.hull.push_back({0.0f, wedge.from, side});
            if (wedge.to > 0.001f) p.hull.push_back({wedge.width, wedge.to, side});
        }
        k.pieces.push_back(std::move(p));
    };
    strip(0.0, along, true);
    for (usize i = 0; i < n; ++i) strip(step * static_cast<double>(i), step * static_cast<double>(i + 1), false);
}

} // namespace

std::vector<std::pair<BuildingRole, world::Kit>> grey_box_kits(const std::string& set, double width, double height,
                                                               double thickness, bool straight_stairs, double hip_thickness) {
    std::vector<std::pair<BuildingRole, world::Kit>> out;
    const auto make = [&](BuildingRole role) -> world::Kit& {
        world::Kit k;
        k.name = set + ": " + world::to_string(role);
        k.breakable = true;
        out.emplace_back(role, std::move(k));
        return out.back().second;
    };
    const double t = std::max(thickness, 0.05);
    wall_with_hole(make(BuildingRole::wall), width, height, t, std::nullopt);
    {
        // A window 1.2 m wide (at most half the wall), its sill 0.9 m up, 1.2 m high (held under the top).
        const double w = std::min(1.2, width * 0.5);
        const double sill = std::min(0.9, height * 0.3);
        const double top = std::min(sill + 1.2, height - 0.3);
        wall_with_hole(make(BuildingRole::window), width, height, t,
                       top > sill + 0.1 ? std::optional<Rect>{Rect{(width - w) * 0.5, sill, (width + w) * 0.5, top}} : std::nullopt);
    }
    {
        const double w = std::min(1.0, width * 0.5);
        const double top = std::min(2.1, height - 0.2);
        wall_with_hole(make(BuildingRole::door), width, height, t,
                       top > 0.5 ? std::optional<Rect>{Rect{(width - w) * 0.5, 0.0, (width + w) * 0.5, top}} : std::nullopt);
    }
    wall_with_hole(make(BuildingRole::half_wall), width * 0.5, height, t, std::nullopt);
    {
        // A post as thick as the wall, filling the square where two walls meet.
        world::Kit& k = make(BuildingRole::corner);
        blocks(k, "corner", Rect{-t * 0.5, 0, t * 0.5, height}, -t * 0.5, t * 0.5);
    }
    {
        world::Kit& k = make(BuildingRole::pillar);
        const double s = std::max(0.3, t * 1.5);
        blocks(k, "pillar", Rect{-s * 0.5, 0, s * 0.5, height}, -s * 0.5, s * 0.5);
    }
    {
        // A slab with its top at the origin, from it along x and z, in blocks about 1 m.
        blocks(make(BuildingRole::floor), "slab", DVec3{0.0, -t, 0.0}, DVec3{width, 0.0, width}, k_floor_grey);
    }
    if (straight_stairs) {
        // Steps rising a storey over the module's width, half of it wide (along z), from the origin.
        world::Kit& k = make(BuildingRole::stairs);
        const usize n = std::max<usize>(2, static_cast<usize>(std::lround(height / 0.18)));
        const double rise = height / static_cast<double>(n);
        const double run = width / static_cast<double>(n);
        for (usize i = 0; i < n; ++i) {
            world::KitPiece p;
            p.name = "step " + std::to_string(i + 1);
            p.shape = world::Shape::cube;
            const double top = rise * static_cast<double>(i + 1);
            p.transform.position = {run * (static_cast<double>(i) + 0.5), top * 0.5, width * 0.25};
            p.transform.scale = {static_cast<float>(run), static_cast<float>(top), static_cast<float>(width * 0.5)};
            p.material.surface = world::Surface::concrete;
            p.material.base_color = {0.58f, 0.58f, 0.56f};
            p.material.roughness = 0.9f;
            k.pieces.push_back(std::move(p));
        }
    } else {
        // Two flights and a half landing in one module (a dog-leg): up along x on the near half (z under
        // half the module) to a landing across the far end at half a storey, and back on the other half to
        // the next floor over where it began. So every storey's stairs stand alike, one over the other, and
        // are stepped onto and off from the same side. Treads are slabs, not blocks to the ground: the
        // flight over one leaves a storey's headroom less a tread.
        world::Kit& k = make(BuildingRole::stairs);
        const double deep = std::clamp(width * 0.25, std::min(0.9, width * 0.5), width * 0.5); // the landing, along x
        const usize n = std::max<usize>(2, static_cast<usize>(std::lround(height * 0.5 / 0.18)));
        const double rise = height * 0.5 / static_cast<double>(n);
        const double run = (width - deep) / static_cast<double>(n);
        const auto box = [&](std::string name, const DVec3& lo, const DVec3& hi) {
            world::KitPiece p;
            p.name = std::move(name);
            p.shape = world::Shape::cube;
            p.transform.position = (lo + hi) * 0.5;
            p.transform.scale = {static_cast<float>(hi.x - lo.x), static_cast<float>(hi.y - lo.y), static_cast<float>(hi.z - lo.z)};
            p.material.surface = world::Surface::concrete;
            p.material.base_color = {0.58f, 0.58f, 0.56f};
            p.material.roughness = 0.9f;
            k.pieces.push_back(std::move(p));
        };
        const double slab = rise + 0.15;
        for (usize i = 0; i < n; ++i) {
            const double top = rise * static_cast<double>(i + 1);
            const double x = run * static_cast<double>(i);
            box("step " + std::to_string(i + 1), {x, std::max(0.0, top - slab), 0.0}, {x + run, top, width * 0.5});
        }
        // (No thicker than a tread's slab, however thick the walls: the landing a storey up is over this one.)
        box(std::string(k_landing), {width - deep, height * 0.5 - std::min(std::max(t, 0.15), slab), 0.0}, {width, height * 0.5, width});
        for (usize i = 0; i < n; ++i) {
            const double top = height * 0.5 + rise * static_cast<double>(i + 1);
            const double x = width - deep - run * static_cast<double>(i + 1);
            box("step " + std::to_string(n + i + 1), {x, top - slab, width * 0.5}, {x + run, top, width});
        }
    }
    {
        // A gable a module wide and a storey high (stretched to each roof's span and rise): columns about
        // 1 m wide, each a wedge under the slope, so it is a true triangle and breaks by its columns.
        world::Kit& k = make(BuildingRole::gable);
        // (Sixteen columns at most, however wide the module. While whole it is drawn as its two halves, like a
        // wall its one box: two draws a gable, not one a column.)
        const usize n = std::clamp<usize>(static_cast<usize>(std::lround(width * 0.5)), 1, 8) * 2;
        const double step = width / static_cast<double>(n);
        const auto high = [&](double x) { return height * (1.0 - std::abs(x - width * 0.5) / (width * 0.5)); };
        const auto wedge_piece = [&](double from, double to, bool whole) {
            const MeshLibrary::Wedge wedge{static_cast<float>(to - from), static_cast<float>(high(from)), static_cast<float>(high(to)),
                                           static_cast<float>(t)};
            world::KitPiece p;
            p.name = std::string(whole ? "gable whole " : "gable ") + std::to_string(k.pieces.size() + 1);
            p.shape = world::Shape::mesh;
            p.whole = whole;
            p.mesh = MeshLibrary::wedge_path(wedge);
            p.transform.position = {from, 0.0, 0.0};
            p.material.surface = world::Surface::concrete;
            p.material.base_color = k_wall_grey;
            p.material.roughness = 0.85f;
            const float z = wedge.depth * 0.5f;
            for (const float side : {-z, z}) {
                if (whole) break; // (the look while whole: no body of its own)
                p.hull.push_back({0.0f, 0.0f, side});
                p.hull.push_back({wedge.width, 0.0f, side});
                if (wedge.from > 0.001f) p.hull.push_back({0.0f, wedge.from, side});
                if (wedge.to > 0.001f) p.hull.push_back({wedge.width, wedge.to, side});
            }
            k.pieces.push_back(std::move(p));
        };
        wedge_piece(0.0, width * 0.5, true);
        wedge_piece(width * 0.5, width, true);
        for (usize i = 0; i < n; ++i) wedge_piece(step * static_cast<double>(i), step * static_cast<double>(i + 1), false);
    }
    {
        // A hip's triangle of roof: lying as the floor slab does (its top at the origin's height, the slab
        // under it), its right angle at the origin, a module along x and along z. Strips along z, each a wedge
        // on its side (sixteen at most; drawn whole as one triangle).
        world::Kit& k = make(BuildingRole::roof_hip);
        const double thick = hip_thickness > 0.0 ? std::max(hip_thickness, 0.01) : t;
        world::Material look;
        look.surface = world::Surface::concrete;
        look.base_color = k_floor_grey;
        look.roughness = 0.85f;
        flat_triangle(k, width, width, thick, "hip ", look);
    }
    return out;
}

namespace {

// A placement's pick among the variants of a role: by weight, the same for the same place.
const BuildingPiece* pick_variant(const std::vector<const BuildingPiece*>& of, const DVec3& at, u64 seed) {
    if (of.empty()) return nullptr;
    double total = 0.0;
    for (const BuildingPiece* p : of) total += static_cast<double>(p->weight);
    u64 h = seed ^ 0x9E3779B97F4A7C15ull;
    for (const double v : {at.x, at.y, at.z}) {
        h ^= static_cast<u64>(std::llround(v * 100.0)) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 31;
    }
    // (All weighing nothing: each alike.)
    const bool alike = total <= 0.0;
    double pick = static_cast<double>(h >> 11) / 9007199254740992.0 * (alike ? static_cast<double>(of.size()) : total);
    for (const BuildingPiece* p : of) {
        pick -= alike ? 1.0 : static_cast<double>(p->weight);
        if (pick < 0.0) return p;
    }
    return of.back();
}

std::string stem_of(const std::string& path) {
    const usize bar = path.find('|');
    return path_to_utf8(path_from_utf8(path.substr(0, bar)).stem());
}

// `text` cut to at most `most` bytes, whole characters only.
std::string clipped(std::string text, usize most) {
    if (text.size() <= most) return text;
    usize keep = most;
    while (keep > 0 && (static_cast<unsigned char>(text[keep]) & 0xC0) == 0x80) --keep;
    text.resize(keep);
    return text;
}

// "<set>: <what>" within a name's bytes: the set's name is what is cut, so two kits of one set never
// come out the same however long its name.
std::string kit_name(const std::string& set, const std::string& what) {
    const std::string tail = ": " + clipped(what, world::k_max_name_bytes / 2);
    return clipped(set, world::k_max_name_bytes - tail.size()) + tail;
}

// Whether `text` is UTF-8 (a scene's text must be: a file name read from a folder may not be).
bool is_utf8(std::string_view text) {
    for (usize i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        const usize n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (n == 0 || i + n > text.size()) return false;
        for (usize k = 1; k < n; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) return false;
        }
        i += n;
    }
    return true;
}

// Why a mesh file cannot be a set's piece ("": it can).
std::string file_problem(const std::string& file) {
    if (!is_utf8(file)) return "its name is not UTF-8 (rename it)";
    if (file.find('|') != std::string::npos) return "its name has a | (which names an object inside a file)";
    if (file.size() > world::k_max_mesh_path_bytes) return "its path is longer than 1024 bytes";
    return {};
}

// What a scene keeps for undo of kits changed by name: each one's value before (none: it was not there).
struct KitsBefore {
    std::vector<std::pair<std::string, std::optional<world::Kit>>> kits;
    void put_back(world::Scene& scene) const {
        for (const auto& [name, kit] : kits) {
            const auto at = std::find_if(scene.kits.begin(), scene.kits.end(), [&](const world::Kit& k) { return k.name == name; });
            if (kit && at != scene.kits.end()) *at = *kit;
            else if (kit) scene.kits.push_back(*kit);
            else if (at != scene.kits.end()) scene.kits.erase(at);
        }
    }
};
void put_kits(world::Scene& scene, const std::vector<world::Kit>& kits) {
    for (const world::Kit& kit : kits) {
        const auto at = std::find_if(scene.kits.begin(), scene.kits.end(), [&](const world::Kit& k) { return k.name == kit.name; });
        if (at != scene.kits.end()) *at = kit;
        else scene.kits.push_back(kit);
    }
}

} // namespace

namespace {

bool has_role(const BuildingSet& set, BuildingRole role) {
    return std::any_of(set.pieces.begin(), set.pieces.end(), [&](const BuildingPiece& p) { return p.role == role; });
}

// The yaw (degrees) that turns a piece's x to run along (dx, dz): yaw 90 runs along -z.
float yaw_along(double dx, double dz) { return static_cast<float>(std::atan2(-dz, dx) * 180.0 / 3.14159265358979323846); }


} // namespace

std::vector<PiecePlace> plan_walls(const BuildingSet& set, std::span<const DVec3> points, bool closed, bool corners, usize* cut) {
    std::vector<PiecePlace> out;
    if (cut != nullptr) *cut = 0;
    if (points.size() < 2) return out;
    const double w = static_cast<double>(set.width);
    const bool half = has_role(set, BuildingRole::half_wall);
    const usize sides = closed && points.size() > 2 ? points.size() : points.size() - 1;
    for (usize i = 0; i < sides; ++i) {
        const DVec3 a = points[i];
        const DVec3 b = points[(i + 1) % points.size()];
        const double dx = b.x - a.x;
        const double dz = b.z - a.z;
        const double length = std::sqrt(dx * dx + dz * dz);
        if (length < 1e-3) continue;
        const DVec3 dir{dx / length, 0.0, dz / length};
        const float yaw = yaw_along(dx, dz);
        // (A hair under a whole number of modules is that number: a grid's floats are not exact.)
        const auto whole = static_cast<usize>(std::floor(length / w + 1e-4));
        for (usize k = 0; k < whole; ++k) {
            PiecePlace place{BuildingRole::wall, a + dir * (w * static_cast<double>(k)), yaw, 1.0f, {}};
            place.side = static_cast<u32>(i);
            place.along = static_cast<u32>(k);
            out.push_back(place);
        }
        const double left = length - w * static_cast<double>(whole);
        if (left > 0.01) {
            const DVec3 at = a + dir * (w * static_cast<double>(whole));
            if (half && std::abs(left - w * 0.5) < w * 0.02) {
                out.push_back({BuildingRole::half_wall, at, yaw, 1.0f, {}});
            } else {
                out.push_back({BuildingRole::wall, at, yaw, static_cast<float>(left / w), {}});
                if (cut != nullptr) ++*cut;
            }
        }
    }
    if (corners) {
        const BuildingRole post = has_role(set, BuildingRole::corner) ? BuildingRole::corner : BuildingRole::pillar;
        const bool loop = closed && points.size() > 2;
        const usize n = points.size();
        if (has_role(set, post)) {
            for (usize i = 0; i < n; ++i) {
                // The sides in and out of it (an open line's ends have one); a point the line runs straight
                // through needs no post, nor one the same as the point before.
                const bool has_in = loop || i > 0;
                const bool has_out = loop || i + 1 < n;
                const DVec3 p = points[i];
                const DVec3 in = has_in ? p - points[(i + n - 1) % n] : DVec3{};
                const DVec3 next = has_out ? points[(i + 1) % n] - p : DVec3{};
                if (has_in && in.x * in.x + in.z * in.z < 1e-6) continue;
                if (has_in && has_out) {
                    const double cross = in.x * next.z - in.z * next.x;
                    const double dot = in.x * next.x + in.z * next.z;
                    const double scale = std::sqrt((in.x * in.x + in.z * in.z) * (next.x * next.x + next.z * next.z));
                    if (scale > 0.0 && std::abs(cross) < scale * 1e-6 && dot > 0.0) continue;
                }
                const DVec3 along = has_out && next.x * next.x + next.z * next.z > 1e-6 ? next : in;
                out.push_back({post, p, yaw_along(along.x, along.z), 1.0f, {}});
            }
        }
    }
    return out;
}

void add_openings(const BuildingSet& set, std::span<PiecePlace> storey, usize window_every, bool door) {
    const bool windows = window_every > 0 && has_role(set, BuildingRole::window);
    door = door && has_role(set, BuildingRole::door);
    if (!windows && !door) return;
    // Each side's whole walls.
    std::unordered_map<u32, u32> count;
    for (const PiecePlace& p : storey) {
        if (p.side != PiecePlace::k_no_side && p.role == BuildingRole::wall) count[p.side] = std::max(count[p.side], p.along + 1);
    }
    u32 door_side = PiecePlace::k_no_side;
    u32 longest = 0;
    for (const PiecePlace& p : storey) {
        // (In the order the sides come: the first of equal ones.)
        if (p.side == PiecePlace::k_no_side || p.role != BuildingRole::wall) continue;
        if (const u32 n = count[p.side]; n > longest) {
            longest = n;
            door_side = p.side;
        }
    }
    for (PiecePlace& p : storey) {
        if (p.side == PiecePlace::k_no_side || p.role != BuildingRole::wall) continue;
        const u32 n = count[p.side];
        // (An even side's door: the left of its two middle walls.)
        if (door && p.side == door_side && p.along == (n - 1) / 2) {
            p.role = BuildingRole::door;
            continue;
        }
        if (!windows) continue;
        if (n >= 3 && (p.along == 0 || p.along + 1 == n)) continue;
        // Steps out from the middle, the same both ways (an even side's two middle walls both step 0), so a
        // side is symmetric and the sides facing each other match.
        const u64 twice = static_cast<u64>(std::abs(2 * static_cast<i64>(p.along) - static_cast<i64>(n - 1)));
        const u64 out = n % 2 == 1 ? twice / 2 : (twice - 1) / 2;
        if (out % window_every == 0) p.role = BuildingRole::window;
    }
}

namespace {

// Whether `points` are a rectangle (four corners, sides at right angles), and its corners in order.
bool rectangle(std::span<const DVec3> points) {
    if (points.size() != 4) return false;
    for (usize i = 0; i < 4; ++i) {
        const DVec3 a = points[(i + 1) % 4] - points[i];
        const DVec3 b = points[(i + 2) % 4] - points[(i + 1) % 4];
        const double la = std::sqrt(a.x * a.x + a.z * a.z);
        const double lb = std::sqrt(b.x * b.x + b.z * b.z);
        if (la < 1e-3 || lb < 1e-3 || std::abs(a.x * b.x + a.z * b.z) > la * lb * 1e-3) return false;
    }
    return true;
}

} // namespace

bool gable_fits(std::span<const DVec3> points) { return rectangle(points); }

std::string made_tile_mesh(const RoofTile& tile) {
    return MeshLibrary::box_path({static_cast<float>(tile.cover), static_cast<float>(tile.thick), static_cast<float>(tile.exposure + tile.lap)});
}

namespace {

// Whether plan_floor's whole tiles end at an outline's sides, as they do on the module.
bool floor_fits(const BuildingSet& set, std::span<const DVec3> points) {
    const double w = static_cast<double>(set.width);
    DVec3 x{};
    bool fits = true;
    for (usize i = 0; i < points.size(); ++i) {
        DVec3 d = points[(i + 1) % points.size()] - points[i];
        const double n = std::sqrt(d.x * d.x + d.z * d.z);
        if (n < 1e-3) continue;
        d = d * (1.0 / n);
        if (x.x == 0.0 && x.z == 0.0) x = {d.x, 0.0, d.z};
        const double off = std::min(std::abs(d.x * x.x + d.z * x.z), std::abs(d.x * x.z - d.z * x.x));
        if (off * n > 2e-3 && (off > 5e-3 || off * n > 0.03)) return false; // (as plan_flat_roof has it: points rounded to centimetres)
        fits = fits && std::abs(n - w * std::round(n / w)) < 5e-3;
    }
    return fits;
}

// A flat roof's tiles cut to end on its outline's sides wherever those lie. It is parted in rows at each corner's line
// along its first side and at the module's lines; a row's tiles lie on the module's lines and end at
// the outline, a slanting side closed by a right triangle (a roof's the set's roof_hip piece, laid flat; a floor's, and a
// roof's of a set without it, sawn from the tile itself: PiecePlace::sawn), a narrow tip by up to four. `out_by`: how far past the
// outline, all round (to the walls' faces).
std::vector<PiecePlace> plan_flat_roof(const BuildingSet& set, std::span<const DVec3> points, BuildingRole role, double out_by, usize most, bool* over) {
    struct At {
        double u = 0.0, v = 0.0;
    };
    const double w = static_cast<double>(set.width);
    DVec3 xs{};
    bool square = true;
    for (usize i = 0; i < points.size(); ++i) {
        DVec3 d = points[(i + 1) % points.size()] - points[i];
        d.y = 0.0;
        const double n = std::sqrt(d.x * d.x + d.z * d.z);
        if (n < 1e-3) continue;
        d = d * (1.0 / n);
        if (xs.x == 0.0 && xs.z == 0.0) xs = d;
        // (By how far its end lies off the line too, not by the angle alone: a long side may not drift. Points rounded to
        // centimetres are still square.)
        const double off = std::min(std::abs(d.x * xs.x + d.z * xs.z), std::abs(d.x * xs.z - d.z * xs.x));
        square = square && (off * n < 2e-3 || (off < 5e-3 && off * n < 0.03));
    }
    const DVec3 zs{-xs.z, 0.0, xs.x};
    std::vector<At> line; // the outline in that frame, no point twice
    for (const DVec3& p : points) {
        const DVec3 d = p - points[0];
        const At at{d.x * xs.x + d.z * xs.z, d.x * zs.x + d.z * zs.z};
        if (line.empty() || std::hypot(at.u - line.back().u, at.v - line.back().v) > 1e-3) line.push_back(at);
    }
    while (line.size() > 1 && std::hypot(line.front().u - line.back().u, line.front().v - line.back().v) <= 1e-3) line.pop_back();
    const BuildingRole slant = role != BuildingRole::roof || !has_role(set, BuildingRole::roof_hip) ? role : BuildingRole::roof_hip;
    if (line.size() < 3) return plan_floor(set, points, role, 0.0, most, over);
    if (square) {
        // Nearly square is laid as square: the ends of sides along one axis, one after another, at one line between them.
        const auto level_by = [&](double At::* across, double At::* along) {
            const usize n = line.size();
            const auto runs = [&](usize i) { // the side from point i lies along `along`
                const At &a = line[i % n], &b = line[(i + 1) % n];
                return std::abs(b.*across - a.*across) < std::abs(b.*along - a.*along);
            };
            usize first = 0;
            while (first < n && runs(first)) ++first; // (a side across, where a run may begin after)
            for (usize i = 1; i <= n; ++i) {
                if (!runs(first + i)) continue;
                usize last = i;
                double low = line[(first + i) % n].*across, high = low;
                for (; last <= n && runs(first + last); ++last) {
                    low = std::min(low, line[(first + last + 1) % n].*across);
                    high = std::max(high, line[(first + last + 1) % n].*across);
                }
                for (usize k = i; k <= last; ++k) line[(first + k) % n].*across = (low + high) * 0.5;
                i = last;
            }
        };
        level_by(&At::v, &At::u);
        level_by(&At::u, &At::v);
    }
    std::vector<At> poly = line;
    double area = 0.0; // (twice it, by its way round)
    for (usize i = 0, k = line.size() - 1; i < line.size(); k = i++) area += line[k].u * line[i].v - line[i].u * line[k].v;
    // (A ragged outline of a hundred corners would take a few pieces at each side in every corner's row: those have whole
    // tiles too, rather than thousands of slivers.)
    double all_round = 0.0;
    for (usize i = 0, k = line.size() - 1; i < line.size(); k = i++) all_round += std::hypot(line[i].u - line[k].u, line[i].v - line[k].v);
    const usize enough = square ? most : std::min(most, 64 + 12 * line.size() + static_cast<usize>(std::min(1e6, std::abs(area) / (w * w) + 2.0 * all_round / w)));
    if (out_by > 0.0) {
        const double by = area > 0.0 ? out_by : -out_by;
        poly.clear();
        for (usize i = 0; i < line.size(); ++i) {
            // (Out to where its two sides, each moved out, meet; a sharp corner's point is cut off four times as far out, both
            // its sides staying where they are.)
            const At& before = line[(i + line.size() - 1) % line.size()];
            const At& after = line[(i + 1) % line.size()];
            const double la = std::hypot(line[i].u - before.u, line[i].v - before.v), lb = std::hypot(after.u - line[i].u, after.v - line[i].v);
            const At ta{(line[i].u - before.u) / la, (line[i].v - before.v) / la}, tb{(after.u - line[i].u) / lb, (after.v - line[i].v) / lb};
            const At na{ta.v, -ta.u}, nb{tb.v, -tb.u};
            const double meet = 1.0 + na.u * nb.u + na.v * nb.v;
            const bool outward = (ta.u * tb.v - ta.v * tb.u) * area > 0.0;
            if (meet < 0.125 && outward) {
                const double on = 4.0 * out_by;
                poly.push_back({line[i].u + na.u * by + ta.u * on, line[i].v + na.v * by + ta.v * on});
                poly.push_back({line[i].u + nb.u * by - tb.u * on, line[i].v + nb.v * by - tb.v * on});
                continue;
            }
            const double k = by / std::max(0.01, meet);
            poly.push_back({line[i].u + (na.u + nb.u) * k, line[i].v + (na.v + nb.v) * k});
        }
    }
    std::vector<PiecePlace> out;
    *over = false;
    // (A leftover under a sixteenth of the module is no piece, nor is what the roof reaches past the outline: the one
    // before reaches over it.)
    const auto least = [&](double past) { return std::max(1.0 / 16.0, std::min(0.25, past / w + 1e-3)); };
    std::vector<double> corners;
    for (const At& p : poly) corners.push_back(p.v);
    std::sort(corners.begin(), corners.end());
    const float yaw = yaw_along(xs.x, xs.z);
    const auto place = [&](const At& p) { return points[0] + xs * p.u + zs * p.v; };
    const auto add = [&](PiecePlace p) {
        p.at.y = points[0].y;
        out.push_back(p);
    };
    // A right triangle, its right angle at c, its legs to a and b.
    const auto right = [&](const At& c, At a, At b) {
        double la = std::hypot(a.u - c.u, a.v - c.v), lb = std::hypot(b.u - c.u, b.v - c.v);
        if (std::min(la, lb) < 5e-3) return;
        if ((a.u - c.u) * (b.v - c.v) - (a.v - c.v) * (b.u - c.u) < 0.0) { // (z lies a quarter turn from x, the one way)
            std::swap(a, b);
            std::swap(la, lb);
        }
        const DVec3 x = (place(a) - place(c)) * (1.0 / la);
        PiecePlace p{slant, place(c), yaw_along(x.x, x.z), static_cast<float>(la / w), {}};
        p.stretch_z = static_cast<float>(lb / w);
        p.far_end = std::abs(a.v - c.v) / la > 0.7; // (the one whose picture lies as the slabs' there, as at a hip's far end)
        if (slant != BuildingRole::roof_hip) p.far_end = false;
        p.sawn = PiecePlace::Sawn{c.u, c.v, (a.u - c.u) / la, (a.v - c.v) / la};
        add(p);
    };
    // Any triangle: two right ones, parted at the height on its longest side.
    const auto triangle = [&](At a, At b, At c) {
        const auto far = [](const At& p, const At& q) { return std::hypot(q.u - p.u, q.v - p.v); };
        for (int i = 0; i < 2 && (far(a, b) < far(b, c) || far(a, b) < far(c, a)); ++i) {
            const At first = a;
            a = b;
            b = c;
            c = first;
        }
        const double n = far(a, b);
        if (n < 5e-3) return;
        const double t = ((c.u - a.u) * (b.u - a.u) + (c.v - a.v) * (b.v - a.v)) / (n * n);
        const At foot{a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t};
        right(foot, a, c);
        right(foot, c, b);
    };
    const auto begins = [&](double at) {
        const i32 module = static_cast<i32>(std::lround(w * 1000.0)), mm = static_cast<i32>(std::lround((at - w * std::floor(at / w)) * 1000.0));
        return mm <= 1 || mm + 1 >= module ? 0 : mm;
    };
    struct Side {
        double mid = 0.0, low = 0.0, high = 0.0; // where it crosses the row: its middle, its two edges
        int way = 0;                             // up or down
    };
    std::vector<Side> sides;
    // (The tiles of one row of the module, in its parts: those one over the other are one tile again, whole where no corner or
    // slant is. Parted at every corner of the outline, a house had no whole tile left for its stairs.)
    struct Slab {
        double u0 = 0.0, u1 = 0.0, v0 = 0.0, v1 = 0.0;
    };
    std::vector<Slab> slabs;
    const auto lay = [&] {
        std::stable_sort(slabs.begin(), slabs.end(), [](const Slab& a, const Slab& b) { return a.u0 < b.u0; });
        for (usize i = 0; i < slabs.size(); ++i) {
            Slab t = slabs[i];
            if (t.u1 <= t.u0) continue; // (taken into one before)
            for (usize k = i + 1; k < slabs.size() && slabs[k].u0 < t.u0 + 1e-6; ++k) {
                if (slabs[k].u1 <= slabs[k].u0 || std::abs(slabs[k].u1 - t.u1) > 1e-6 || std::abs(slabs[k].v0 - t.v1) > 1e-6) continue;
                t.v1 = slabs[k].v1;
                slabs[k].u1 = slabs[k].u0;
            }
            const auto of_module = [&](double size) { return std::abs(size - w) < 1e-5 ? 1.0f : static_cast<float>(size / w); };
            PiecePlace p{role, place({t.u0, t.v0}), yaw, of_module(t.u1 - t.u0), {}};
            p.stretch_z = of_module(t.v1 - t.v0);
            // (Where in its tile it begins: its picture carries on from the tiles beside it. One a whole tile long that begins
            // off the line is a millimetre longer: a picture is moved along only with a stretch.)
            p.from_x = begins(t.u0);
            p.from_z = begins(t.v0);
            if (p.from_x != 0 && std::abs(p.stretch - 1.0f) < 3e-4f) p.stretch = 1.0003f;
            if (p.from_z != 0 && std::abs(p.stretch_z - 1.0f) < 3e-4f) p.stretch_z = 1.0003f;
            add(p);
        }
        slabs.clear();
    };
    const usize at_once = std::min(most, enough * 8);
    const auto row = [&](double v0, double v1, auto&& self, int deeper) -> bool {
        sides.clear();
        const double v = (v0 + v1) * 0.5;
        for (usize i = 0, k = poly.size() - 1; i < poly.size(); k = i++) {
            const At &a = poly[i], &b = poly[k];
            if ((a.v > v) == (b.v > v)) continue;
            const auto at = [&](double y) { return a.u + (b.u - a.u) * std::clamp((y - a.v) / (b.v - a.v), 0.0, 1.0); };
            sides.push_back({at(v), at(v0), at(v1), a.v > b.v ? 1 : -1});
        }
        // (A long flat slant in several rows: no triangle much longer than the module.)
        if (deeper < 3 && v1 - v0 > w * 0.125 && std::any_of(sides.begin(), sides.end(), [&](const Side& s) { return std::abs(s.high - s.low) > w * 1.5; })) {
            return self(v0, v, self, deeper + 1) && self(v, v1, self, deeper + 1);
        }
        std::sort(sides.begin(), sides.end(), [](const Side& a, const Side& b) { return a.mid < b.mid; });
        for (usize c = 0; c + 1 < sides.size(); ++c) {
            // (On to where as many have gone up as down: sides moved out may pass each other, and what lies between is roof.)
            const Side l = sides[c];
            for (int round = l.way; c + 1 < sides.size() && round != 0;) round += sides[++c].way;
            Side r = sides[c];
            r.low = std::max(r.low, l.low);
            r.high = std::max(r.high, l.high);
            const double from = std::max(l.low, l.high), to = std::min(r.low, r.high);
            if (to < from - 5e-3) { // (they pass each other in this row: no tile between them)
                if (out.size() + 4 > enough) return false;
                triangle({l.low, v0}, {r.low, v0}, {r.high, v1});
                triangle({l.low, v0}, {r.high, v1}, {l.high, v1});
                continue;
            }
            if (out.size() + 2 > enough) return false;
            right({from, l.low > l.high ? v1 : v0}, {from, l.low > l.high ? v0 : v1}, {std::min(l.low, l.high), l.low > l.high ? v1 : v0});
            right({to, r.low < r.high ? v1 : v0}, {to, r.low < r.high ? v0 : v1}, {std::max(r.low, r.high), r.low < r.high ? v1 : v0});
            if (to - from < 5e-3) continue;
            for (double u = from; u < to;) {
                double next = (std::floor(u / w + least(out_by)) + 1.0) * w;
                if (to - next < w * least(out_by)) next = to;
                if (out.size() + slabs.size() >= at_once) return false;
                slabs.push_back({u, next, v0, v1});
                u = next;
            }
        }
        return true;
    };
    double from = corners.front(), module = -1e300;
    usize rows = 0;
    for (const double to : corners) {
        if (to - from < 5e-3) continue;
        // (On the module's lines too, so that the tiles of every part lie on one grid.)
        for (double v = from; v < to;) {
            double next = (std::floor(v / w + least(out_by)) + 1.0) * w;
            if (to - next < w * least(out_by)) next = to;
            // (One that ends a hand short of a line, or begins there, counts to the next module's.)
            if (const double of = std::floor(v / w + least(out_by)); of != module) {
                lay();
                module = of;
            }
            const bool laid = ++rows <= most && row(v, next, row, 0) && out.size() <= enough;
            if (!laid) {
                if (!square) return plan_floor(set, points, role, 0.0, most, over);
                *over = true;
                return out;
            }
            v = next;
        }
        from = to;
    }
    lay();
    if (out.size() > enough) {
        if (!square) return plan_floor(set, points, role, 0.0, most, over);
        *over = true;
    }
    return out;
}

} // namespace

namespace {

// A roof_edge piece's box as its kit has it, whatever its shape; none (`why`) when it cannot be had.
std::optional<RoofEdgePiece> roof_edge_box(const EditorState& state, const BuildingPiece& p, bool read, std::string& why) {
    RoofEdgePiece piece;
    double body = 0.0; // where its middle lies across from its own origin
    if (!p.mesh.empty()) {
        if (state.meshes == nullptr) return std::nullopt;
        const MeshLibrary::Mesh* mesh = nullptr;
        if (read) {
            const MeshLibrary::Loaded loaded = state.meshes->load(p.mesh);
            mesh = loaded.mesh;
            if (mesh == nullptr) why = stem_of(p.mesh) + ": " + loaded.error;
        } else {
            mesh = state.meshes->find(p.mesh);
            if (mesh == nullptr) why = stem_of(p.mesh) + " is not in memory (it is read while editing, not while playing)";
        }
        if (mesh == nullptr || mesh->box_min.x > mesh->box_max.x) return std::nullopt;
        const world::Transform fit = fit_building_piece(BuildingRole::roof_edge, mesh->box_min, mesh->box_max);
        const WorldBox box = world_box(fit.position, fit.rotation, Vec3{1.0f, 1.0f, 1.0f}, mesh->box_min, mesh->box_max);
        piece.lo = box.lo;
        piece.hi = box.hi;
        body = -fit.position.z;
    } else {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = p.kit;
        if (state.scene.find_kit(p.kit) == nullptr) {
            why = "the scene has no kit \"" + p.kit + "\"";
            return std::nullopt;
        }
        const std::optional<WorldBox> box = entity_box(state.scene, state.meshes, e);
        if (!box) return std::nullopt;
        piece.lo = box->lo;
        piece.hi = box->hi;
        body = (box->lo.z + box->hi.z) * 0.5;
    }
    piece.turned = body < -0.1 * (piece.hi.z - piece.lo.z);
    return piece;
}

// Whether one of the words in `of` ("SM_GutterEnd_L": sm, gutter, end, l) is among `words`.
bool named(const std::string& of, std::initializer_list<const char*> words) {
    std::string word;
    const std::string name = of + " ";
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (!word.empty() && (std::isalpha(u) == 0 || (std::isupper(u) != 0 && std::islower(static_cast<unsigned char>(word.back())) != 0))) {
            std::transform(word.begin(), word.end(), word.begin(), [](char w) { return static_cast<char>(std::tolower(static_cast<unsigned char>(w))); });
            if (std::any_of(words.begin(), words.end(), [&](const char* w) { return word == w; })) return true;
            word.clear();
        }
        if (std::isalpha(u) != 0) word.push_back(c);
    }
    return false;
}

// Whether the file's name says it ends or turns a run ("Gutter_End_L", "FasciaCorner"): not one for its middle.
bool named_an_end(const std::string& mesh) {
    return named(stem_of(mesh), {"end", "endcap", "cap", "corner", "inner", "outer", "downspout", "downpipe"});
}

} // namespace

std::vector<RoofEdgePiece> roof_edge_pieces(const EditorState& state, const BuildingSet& set, bool read, std::string* why, RoofEdgeOn on) {
    std::vector<RoofEdgePiece> out;
    const std::vector<const BuildingPiece*> all = world::pieces_of(set, BuildingRole::roof_edge);
    const double w = static_cast<double>(set.width);
    const double h = static_cast<double>(set.height);
    const bool weighed = std::any_of(all.begin(), all.end(), [](const BuildingPiece* p) { return p->weight > 0.0f; });
    std::string missing; // the first one that could not be read
    bool no_board = false; // one that is no gutter was passed over
    const auto is_gutter = [](const BuildingPiece& p) { return named(p.mesh.empty() ? p.kit : stem_of(p.mesh), {"gutter", "gutters", "guttering"}); };
    for (usize i = 0; i < all.size(); ++i) {
        const BuildingPiece& p = *all[i];
        if (weighed && !(p.weight > 0.0f)) continue;
        std::string error;
        std::optional<RoofEdgePiece> piece = roof_edge_box(state, p, read, error);
        if (!piece) {
            if (missing.empty()) missing = error;
            no_board |= !is_gutter(p) && !named_an_end(p.mesh);
            continue;
        }
        const double run = piece->hi.x - piece->lo.x, high = piece->hi.y - piece->lo.y, deep = piece->hi.z - piece->lo.z;
        if (!(run >= w * 0.25 && run <= w * 4.0 && run >= 2.0 * std::max(high, deep) && high <= h * 0.25 && deep <= w * 0.35)) {
            no_board |= !is_gutter(p) && !named_an_end(p.mesh);
            continue;
        }
        piece->variant = i;
        piece->gutter = is_gutter(p);
        out.push_back(*piece);
    }
    const auto say_why = [&] {
        if (why != nullptr && !all.empty()) {
            *why = !missing.empty() ? missing
                                    : "none of the set's roof_edge pieces can run along an eave (one is a strip along x, a file's along x or z, a quarter of the "
                                      "module long or more, at most a quarter of a storey high and a third of a module deep)";
        }
    };
    if (out.empty()) {
        say_why();
        return out;
    }
    // Ends and corners by name only when there is nothing else.
    const auto an_end = [&](const RoofEdgePiece& p) { return named_an_end(all[p.variant]->mesh); };
    if (!std::all_of(out.begin(), out.end(), an_end)) std::erase_if(out, an_end);
    // A gutter carries water along the eaves: first there, never up a slope.
    const bool gutters = std::any_of(out.begin(), out.end(), [](const RoofEdgePiece& p) { return p.gutter; });
    if (gutters) std::erase_if(out, [&](const RoofEdgePiece& p) { return p.gutter != (on == RoofEdgeOn::eaves); });
    if (out.empty()) {
        if (no_board) say_why(); // (a set with gutters only lacks nothing)
        return out;
    }
    // Laid mixed they must be alike: as the one nearest the module long (the first of such).
    const auto off = [&](const RoofEdgePiece& p) { return std::abs(std::log((p.hi.x - p.lo.x) / w)); };
    const RoofEdgePiece like = *std::min_element(out.begin(), out.end(), [&](const RoofEdgePiece& a, const RoofEdgePiece& b) { return off(a) < off(b) - 1e-3; });
    const auto differs = [](double a, double b, double by) { return std::abs(a - b) > by * std::max(a, b); };
    std::erase_if(out, [&](const RoofEdgePiece& p) {
        return differs(p.hi.x - p.lo.x, like.hi.x - like.lo.x, 0.05) || differs(p.hi.y - p.lo.y, like.hi.y - like.lo.y, 0.25) ||
               differs(p.hi.z - p.lo.z, like.hi.z - like.lo.z, 0.25);
    });
    return out;
}

namespace {
constexpr usize k_most_section_triangles = 600'000; // of a section of roof tiles

BuildingPlan plan_all(const BuildingSet& set, std::span<const DVec3> points, usize storeys, bool floors, RoofKind roof, float pitch,
                      usize most, double gable_height, usize window_every, bool door, bool stairs, bool landings,
                      double roof_thickness, double overhang, std::span<const RoofEdgePiece> edges, std::span<const RoofEdgePiece> slopes, const RoofTile* tile);
} // namespace

BuildingPlan plan_building(const BuildingSet& set, std::span<const DVec3> points, usize storeys, bool floors, RoofKind roof, float pitch,
                           usize most, double gable_height, usize window_every, bool door, bool stairs, bool landings,
                           double roof_thickness, double overhang, std::span<const RoofEdgePiece> edges, std::span<const RoofEdgePiece> slopes, const RoofTile* tile) {
    BuildingPlan plan = plan_all(set, points, storeys, floors, roof, pitch, most, gable_height, window_every, door, stairs, landings, roof_thickness, overhang, edges, slopes, tile);
    if (plan.frame.there()) {
        for (usize i = plan.roof_from; i < plan.places.size(); ++i) plan.places[i].on_roof = true;
    }
    return plan;
}

namespace {
BuildingPlan plan_all(const BuildingSet& set, std::span<const DVec3> points, usize storeys, bool floors, RoofKind roof, float pitch,
                      usize most, double gable_height, usize window_every, bool door, bool stairs, bool landings,
                      double roof_thickness, double overhang, std::span<const RoofEdgePiece> edges, std::span<const RoofEdgePiece> slopes, const RoofTile* tile) {
    if (tile != nullptr && k_most_section_triangles / tile->triangles < 4) {
        BuildingPlan bare = plan_all(set, points, storeys, floors, roof, pitch, most, gable_height, window_every, door, stairs, landings, roof_thickness, overhang, edges, slopes, nullptr);
        bare.no_room_for_tiles = bare.problem.empty();
        return bare;
    }
    BuildingPlan plan;
    const double h = static_cast<double>(set.height);
    const double w = static_cast<double>(set.width);
    const auto room_left = [&] { return most - std::min(most, plan.places.size()); };
    // Cut sizes in sixteenths of the module (so buildings of any size share a few cut kits, not one each):
    // rounded up where the piece may reach past (a roof's eave and gable end overhang a little).
    const auto sixteenths_up = [](double f) { return static_cast<float>(std::max(1.0, std::ceil(f * 16.0 - 1e-6)) / 16.0); };
    const auto too_many = [&] {
        if (!edges.empty() || !slopes.empty() || tile != nullptr) { // (rather bare than not at all)
            BuildingPlan bare = plan_building(set, points, storeys, floors, roof, pitch, most, gable_height, window_every, door, stairs, landings,
                                              roof_thickness, overhang);
            bare.no_room_for_edges = bare.problem.empty() && (!edges.empty() || !slopes.empty());
            bare.no_room_for_tiles = bare.problem.empty() && tile != nullptr;
            return bare;
        }
        plan.problem = "more than " + std::to_string(most) + " pieces: build it in parts";
        return plan;
    };
    if (floors && !has_role(set, BuildingRole::floor)) {
        plan.problem = "the set has no floor piece (floors: false)";
        return plan;
    }
    // One storey planned, then laid again a storey up each time.
    std::vector<DVec3> level(points.begin(), points.end());
    usize cut = 0;
    std::vector<PiecePlace> storey = plan_walls(set, level, true, true, &cut);
    if (floors) {
        bool over = false;
        // (Sides of no whole number of modules, all at right angles: cut to end at the walls, not out through them.)
        const std::vector<PiecePlace> tiles_of = floor_fits(set, level) ? plan_floor(set, level, BuildingRole::floor, 0.0, most, &over)
                                                                        : plan_flat_roof(set, level, BuildingRole::floor, 0.0, most, &over);
        storey.insert(storey.end(), tiles_of.begin(), tiles_of.end());
        if (over) return too_many();
    }
    if (storey.size() * storeys > most) return too_many();
    // Windows on every storey, the door on the ground one.
    std::vector<PiecePlace> ground = storey;
    add_openings(set, storey, window_every, false);
    add_openings(set, ground, window_every, door);
    // The stairwell: a floor tile and which way its flights climb (a quarter turn of the tiles' own frame),
    // chosen so each flight's top tread steps straight off onto floor: a tile ahead of the even flights' tops
    // (they climb along u) and behind the odd ones' (they climb back), both where there is a storey between;
    // of those, the farthest from the door (else from the first point).
    usize well = storey.size();
    int well_turn = 0;
    int best_score_found = -1;
    if (stairs && floors && storeys > 1 && has_role(set, BuildingRole::stairs)) {
        DVec3 from = points[0];
        for (const PiecePlace& p : ground) {
            if (p.role != BuildingRole::door) continue;
            const double r = static_cast<double>(p.yaw) * 3.14159265358979323846 / 180.0;
            from = p.at + DVec3{std::cos(r), 0.0, -std::sin(r)} * (w * 0.5); // (its middle: yaw 90 runs along -z)
        }
        // The tiles on their grid (all laid in one frame, from the first tile).
        const PiecePlace* first = nullptr;
        for (const PiecePlace& p : storey) {
            if (p.role == BuildingRole::floor && !p.sawn && p.stretch >= 0.995f && p.stretch_z >= 0.995f) {
                first = &p;
                break;
            }
        }
        if (first != nullptr) {
            const double r = static_cast<double>(first->yaw) * 3.14159265358979323846 / 180.0;
            const DVec3 x{std::cos(r), 0.0, -std::sin(r)};
            const DVec3 z{std::sin(r), 0.0, std::cos(r)};
            // (By a tile's middle: one cut at its start begins nearer the next cell's line.)
            const auto cell = [&](const PiecePlace& p) {
                const DVec3 d = p.at + x * (w * 0.5 * static_cast<double>(p.stretch)) + z * (w * 0.5 * static_cast<double>(p.stretch_z)) - first->at;
                return std::pair<long long, long long>{std::llround(std::floor((d.x * x.x + d.z * x.z) / w)), std::llround(std::floor((d.x * z.x + d.z * z.z) / w))};
            };
            std::set<std::pair<long long, long long>> tiles;
            for (const PiecePlace& p : storey) {
                // (A narrow strip left over at a wall is nothing to step onto.)
                if (p.role == BuildingRole::floor && !p.sawn && p.stretch >= 0.25f && p.stretch_z >= 0.25f) tiles.insert(cell(p));
            }
            const bool top_even = (storeys - 2) % 2 == 0; // (the last flight's)
            // u for each quarter turn, in tile steps: yaw + 90 runs along -z.
            constexpr std::array<std::pair<int, int>, 4> along = {{{1, 0}, {0, -1}, {-1, 0}, {0, 1}}};
            int best_score = -1;
            double farthest = -1.0;
            for (usize i = 0; i < storey.size(); ++i) {
                const PiecePlace& p = storey[i];
                if (p.role != BuildingRole::floor || p.sawn || p.stretch < 0.995f || p.stretch_z < 0.995f) continue; // (stairs take a whole tile)
                const auto [ci, cj] = cell(p);
                const DVec3 d = p.at + (x + z) * (w * 0.5) - from;
                const double far = d.x * d.x + d.z * d.z;
                for (int q = 0; q < 4; ++q) {
                    const auto [ui, uj] = along[static_cast<usize>(q)];
                    const bool ahead = tiles.contains({ci + ui, cj + uj});
                    const bool behind = tiles.contains({ci - ui, cj - uj});
                    // Both ends open onto floor; else at least the last flight's; else (nothing fits) the farthest.
                    // (With landings a flight comes back to the side it left: that side alone.)
                    const int score = landings ? (behind ? 2 : 0) : ahead && (behind || storeys == 2) ? 2 : (top_even ? ahead : behind) ? 1 : 0;
                    if (score > best_score || (score == best_score && far > farthest + 1e-9)) {
                        best_score = score;
                        best_score_found = score;
                        farthest = far;
                        well = i;
                        well_turn = q;
                    }
                }
            }
        }
    }
    // (With landings and no floor beside any tile, a one-tile house: no stairs, and said.)
    if (landings && well < storey.size() && best_score_found == 0) {
        well = storey.size();
        plan.no_stair_side = true;
    }
    if (stairs && floors && storeys > 1 && has_role(set, BuildingRole::stairs) && well == storey.size()) plan.no_stair_side = true;
    const bool flights = well < storey.size();
    // (A tile longer than the module, a leftover under it taken in: what the stairs leave of it stays.)
    std::vector<PiecePlace> beside;
    if (flights && (storey[well].stretch > 1.005f || storey[well].stretch_z > 1.005f)) {
        const PiecePlace& t = storey[well];
        const double r = static_cast<double>(t.yaw) * 3.14159265358979323846 / 180.0;
        const auto strip = [&](double along, double down, float wide, float deep) {
            PiecePlace p = t;
            p.at = p.at + DVec3{std::cos(r), 0.0, -std::sin(r)} * along + DVec3{std::sin(r), 0.0, std::cos(r)} * down;
            p.stretch = wide;
            p.stretch_z = deep;
            beside.push_back(p);
        };
        if (t.stretch > 1.005f) strip(w, 0.0, t.stretch - 1.0f, t.stretch_z);
        if (t.stretch_z > 1.005f) strip(0.0, w, 1.0f, t.stretch_z - 1.0f);
    }
    plan.places.reserve(storey.size() * storeys);
    for (usize k = 0; k < storeys; ++k) {
        const std::vector<PiecePlace>& laid = k == 0 ? ground : storey;
        for (usize i = 0; i < laid.size(); ++i) {
            if (flights && k > 0 && i == well) { // (the stairs come up through it)
                for (PiecePlace p : beside) {
                    p.at.y += h * static_cast<double>(k);
                    plan.places.push_back(p);
                }
                continue;
            }
            PiecePlace p = laid[i];
            p.at.y += h * static_cast<double>(k);
            plan.places.push_back(p);
        }
        if (flights && k + 1 < storeys) {
            // Switching back each storey: an odd one turned half round from the tile's far corner, so it climbs the
            // other half of the well back the way the last one came (a flight half a module wide, as the
            // grey box's, does not stand in the one under or over it).
            PiecePlace flight = storey[well];
            flight.role = BuildingRole::stairs;
            flight.stretch = flight.stretch_z = 1.0f;
            flight.from_x = flight.from_z = 0;
            flight.side = PiecePlace::k_no_side;
            // Turned a quarter turn at a time about the tile: from the corner its turned box starts at.
            const auto turn = [&](float by) {
                const double r = static_cast<double>(flight.yaw) * 3.14159265358979323846 / 180.0;
                const DVec3 x{std::cos(r), 0.0, -std::sin(r)};
                const DVec3 z{std::sin(r), 0.0, std::cos(r)};
                if (by == 90.0f) flight.at = flight.at + z * w; // (x then runs along the tile's -z)
                else flight.at = flight.at + (x + z) * w;      // 180
                flight.yaw += by;
            };
            if (well_turn == 1) turn(90.0f);
            else if (well_turn == 2) turn(180.0f);
            else if (well_turn == 3) {
                turn(180.0f);
                turn(90.0f);
            }
            if (k % 2 == 1 && !landings) turn(180.0f); // (with landings every storey's stand alike)
            flight.at.y += h * static_cast<double>(k);
            plan.places.push_back(flight);
        }
        plan.cut += cut;
    }
    const double top = points[0].y + h * static_cast<double>(storeys);
    plan.roof_from = plan.places.size();
    if (roof == RoofKind::automatic) roof = rectangle(points) ? RoofKind::gable : RoofKind::flat;
    if (roof == RoofKind::gable && !rectangle(points)) {
        plan.problem = "a gable roof takes a four-sided outline with right angles (roof: flat for others)";
        return plan;
    }
    if (roof == RoofKind::hip && !has_role(set, BuildingRole::roof_hip)) {
        // (Said first, before the outline is whole: the Build tool shows it from the first points.)
        plan.problem = is_grey_box_set(set)
                           ? "this grey box was made before hip roofs: make_grey_box_set with its name and replace: true adds its "
                             "hip piece (its module is kept), or roof: gable"
                           : "the set has no roof_hip piece: a flat triangle of roof, its right angle at its low corner, a module "
                             "along x and along z (set a file's role to roof_hip by hand), or roof: gable";
        return plan;
    }
    if (roof == RoofKind::hip && !rectangle(points)) {
        plan.problem = "a hip roof takes a four-sided outline with right angles (roof: flat for others)";
        return plan;
    }
    const BuildingRole slab = has_role(set, BuildingRole::roof) ? BuildingRole::roof : BuildingRole::floor;
    if (roof != RoofKind::none && !has_role(set, slab)) {
        plan.problem = "the set has no roof or floor piece for a roof (roof: none)";
        return plan;
    }
    plan.roof = roof;
    // What runs along the roof: each list's pieces in the set, and how deep they are at most.
    const double wall_face = std::max(0.0, static_cast<double>(set.thickness)) * 0.5;
    const double asked = std::isfinite(overhang) ? std::clamp(overhang, 0.0, w * 0.5) : 0.0;
    struct Strips {
        std::span<const RoofEdgePiece> of;
        std::vector<const BuildingPiece*> in_set;
        double deep = 0.0, shallow = 0.0; // the deepest's and the least deep's depth
        double high = 0.0;                // the highest's height
    };
    const auto strips_of = [&](std::span<const RoofEdgePiece> of) {
        Strips out{of, {}, 0.0, 0.0, 0.0};
        const std::vector<const BuildingPiece*> all = world::pieces_of(set, BuildingRole::roof_edge);
        for (const RoofEdgePiece& p : of) {
            if (p.variant >= all.size()) {
                plan.problem = "a roof edge the set has not";
                return out;
            }
            out.in_set.push_back(all[p.variant]);
            const double deep = p.hi.z - p.lo.z;
            out.shallow = out.in_set.size() == 1 ? deep : std::min(out.shallow, deep);
            out.deep = std::max(out.deep, deep);
            out.high = std::max(out.high, p.hi.y - p.lo.y);
        }
        return out;
    };
    const Strips along_eaves = strips_of(edges), up_ends = strips_of(slopes);
    if (!plan.problem.empty()) return plan;
    // A run of them: its back's top line from `from` along e (flat) for `long_`, climbing at `climb` (radians, down: under
    // 0), its outer side to d, a quarter turn from e: whole pieces end to end and the last cut to end there (one under a
    // sixteenth of a piece is none: the one before reaches on). `from_end`: laid from the far end, the cut one first.
    const auto lay_run = [&](const Strips& strips, const DVec3& from, const DVec3& e, const DVec3& d, double long_, double climb = 0.0, bool from_end = false) {
        if (strips.of.empty()) return true;
        const double own = strips.of[0].hi.x - strips.of[0].lo.x;
        const double step = std::abs(own - w) <= w * 0.05 ? w : own;
        const auto n = std::max<usize>(1, static_cast<usize>(std::ceil(long_ / step - 1.0 / 16.0)));
        if (plan.places.size() + n > most) return false;
        const DVec3 x{e.x * std::cos(climb), std::sin(climb), e.z * std::cos(climb)};
        const DVec3 up{-e.x * std::sin(climb), std::cos(climb), -e.z * std::sin(climb)};
        const float yaw = yaw_along(e.x, e.z);
        for (usize i = 0; i < n; ++i) {
            const double size = i + 1 == n ? long_ - step * static_cast<double>(i) : step;
            const double at = from_end ? long_ - step * static_cast<double>(i) - size : step * static_cast<double>(i);
            const BuildingPiece* const picked = pick_variant(strips.in_set, from + x * at, static_cast<u64>(BuildingRole::roof_edge));
            const RoofEdgePiece& piece = strips.of[static_cast<usize>(std::find(strips.in_set.begin(), strips.in_set.end(), picked) - strips.in_set.begin())];
            const double by = size / (piece.hi.x - piece.lo.x);
            PiecePlace p;
            p.role = BuildingRole::roof_edge;
            p.variant = piece.variant;
            p.stretch = std::abs(size - (piece.hi.x - piece.lo.x)) < 2e-3 ? 1.0f : static_cast<float>(by);
            const double first = piece.lo.x * static_cast<double>(p.stretch);
            p.at = (piece.turned ? from + x * (at + size + first) + d * piece.hi.z : from + x * (at - first) - d * piece.lo.z) - up * piece.hi.y;
            p.yaw = yaw + (piece.turned ? 180.0f : 0.0f);
            if (climb != 0.0) {
                p.turn = normalize(quat_from_euler({0.0f, yaw, static_cast<float>(climb * 180.0 / 3.14159265358979323846)}) *
                                   quat_from_euler({0.0f, piece.turned ? 180.0f : 0.0f, 0.0f}));
            }
            plan.places.push_back(p);
        }
        return true;
    };
    if (roof == RoofKind::flat) {
        const auto length_of = [](const DVec3& d) { return std::sqrt(d.x * d.x + d.z * d.z); };
        const Strips& border = up_ends.of.empty() ? along_eaves : up_ends;
        const bool bordered = !border.of.empty() && asked > 0.0;
        // Its tiles: to the outline, the walls' middle; with an edge round it over the walls' tops, to just within its
        // back. Three millimetres over the walls' tops, which else lie in the tiles' own plane.
        for (DVec3& p : level) p.y = top + 0.003;
        bool over = false;
        for (const PiecePlace& p : plan_flat_roof(set, level, slab, bordered ? std::max(0.0, wall_face - 0.005) : 0.0, room_left(), &over)) plan.places.push_back(p);
        if (over) return too_many();
        if (!bordered) return plan;
        // Its edge: round the walls' faces, a centimetre in and a centimetre over their top.
        // The outline so that a side's outside is a quarter turn from it, without points on a straight line.
        std::vector<DVec3> line;
        double area = 0.0;
        for (usize i = 0; i < level.size(); ++i) {
            const DVec3 a = level[i] - level[0], b = level[(i + 1) % level.size()] - level[0];
            area += a.x * b.z - b.x * a.z;
            if (line.empty() || length_of(level[i] - line.back()) > 1e-3) line.push_back(level[i]);
        }
        while (line.size() > 1 && length_of(line.front() - line.back()) <= 1e-3) line.pop_back();
        if (area > 0.0) std::reverse(line.begin(), line.end());
        const auto way = [&](const DVec3& a, const DVec3& b) {
            const DVec3 d = b - a;
            return DVec3{d.x, 0.0, d.z} * (1.0 / length_of(d));
        };
        for (usize i = 0; i < line.size() && line.size() > 3;) {
            const DVec3 a = way(line[(i + line.size() - 1) % line.size()], line[i]), b = way(line[i], line[(i + 1) % line.size()]);
            if (a.x * b.x + a.z * b.z > 0.0 && std::abs(a.x * b.z - a.z * b.x) < 1e-3) line.erase(line.begin() + static_cast<std::ptrdiff_t>(i));
            else ++i;
        }
        const usize count = line.size();
        if (count < 3) return plan;
        struct Side {
            DVec3 e, d;
            double back = 0.0;            // its back's line, out of the outline
            double before = 0.0, on = 0.0; // how far it runs past its first and its last point
        };
        std::vector<Side> sides(count);
        for (usize i = 0; i < count; ++i) {
            Side& s = sides[i];
            s.e = way(line[i], line[(i + 1) % count]);
            s.d = {-s.e.z, 0.0, s.e.x};
            s.back = std::max(0.0, wall_face - 0.01);
        }
        // (Where two cross or lie in one another they are a little apart in height.)
        bool aslant = border.deep - border.shallow > 1e-4;
        for (usize i = 0; i < count; ++i) {
            Side& a = sides[i];
            Side& b = sides[(i + 1) % count];
            const double with = a.e.x * b.e.x + a.e.z * b.e.z;
            const bool outward = a.e.x * b.e.z - a.e.z * b.e.x < 0.0;
            if (std::abs(with) < 0.02) {
                // A right angle: one runs on over the other's end, which butts against its back (or, in a notch, its front).
                a.on = outward ? b.back + border.deep : -b.back;
                b.before = outward ? a.back : -(a.back + border.shallow);
                continue;
            }
            // Any other: both to where their fronts meet (backs, in a notch), but at a sharp corner only until the end's
            // inner corner comes through the other's front, or the two would end in a fork.
            aslant = true;
            const double half_turn = std::tan(std::acos(std::clamp(with, -1.0, 1.0)) * 0.5);
            const double front = std::max(a.back, b.back) + border.deep;
            const double through = (front - std::min(a.back, b.back) * with) / std::max(1e-6, std::sqrt(std::max(0.0, 1.0 - with * with)));
            a.on = b.before = outward ? std::min({front * half_turn, through, 4.0 * front}) : -std::min(std::min(a.back, b.back) * half_turn, 4.0 * front);
        }
        for (usize i = 0; i < count; ++i) {
            const Side& s = sides[i];
            const double long_ = length_of(line[(i + 1) % count] - line[i]) + s.before + s.on;
            if (long_ < 0.05) continue;
            DVec3 from = line[i] - s.e * s.before + s.d * s.back;
            from.y = top + 0.01 - (!aslant ? 0.0 : i + 1 == count && count % 2 == 1 ? 0.006 : i % 2 == 1 ? 0.003 : 0.0);
            if (!lay_run(border, from, s.e, s.d, long_)) return too_many();
        }
        return plan;
    }
    if (roof != RoofKind::gable && roof != RoofKind::hip) return plan;

    // The gable: the ridge along the middle of the long sides, from q0 along u for `length`, the slopes
    // down to the long sides `span` apart.
    const auto flat = [](DVec3 v) {
        v.y = 0.0;
        return v;
    };
    const DVec3 a = flat(points[1] - points[0]);
    const DVec3 b = flat(points[2] - points[1]);
    const double la = std::sqrt(a.x * a.x + a.z * a.z);
    const double lb = std::sqrt(b.x * b.x + b.z * b.z);
    const bool along_a = la >= lb;
    const DVec3 q0 = along_a ? points[0] : points[1];
    const DVec3 u = along_a ? a * (1.0 / la) : b * (1.0 / lb);
    const DVec3 v = along_a ? b * (1.0 / lb) : a * (-1.0 / la); // from q0's long side across to the other
    const double length = along_a ? la : lb;
    const double span = along_a ? lb : la;
    // (A hip's pieces are cut to its pitch: to half a degree, so roofs of nearly one pitch share them.)
    const float pitch_used = roof == RoofKind::hip ? std::round(std::clamp(pitch, 5.0f, 75.0f) * 2.0f) * 0.5f : std::clamp(pitch, 5.0f, 75.0f);
    const double slope = static_cast<double>(pitch_used) * 3.14159265358979323846 / 180.0;
    const double half = span * 0.5;
    const double rise = half * std::tan(slope);
    // How far past the outline (the walls' middle) it reaches along the ground: past their outer faces as asked, at
    // most half a module.
    const double past = asked > 0.0 ? asked + wall_face : 0.0;
    const double slab_thick = roof_thickness > 1e-4 ? roof_thickness : static_cast<double>(set.thickness);
    double run = half / std::cos(slope);
    // Reaching past them it lies as high as covers their outer top edges (a roof ending over the walls leaves those
    // at its edge; one running on would have them stick up through it), but still down onto the outline.
    double lift = 0.0;
    if (past > 0.0) {
        lift = std::min(wall_face * std::tan(slope) + 0.01, 0.9 * slab_thick / std::cos(slope));
        // The eaves, in whole sixteenths of a module down the slope: no lower than a fifth of a storey under the
        // walls' top, or a steep roof would hang over the windows (but past the walls' faces all the same).
        const double lowest = wall_face + 0.2 * h / std::tan(slope);
        const double sixteenth = w / 16.0;
        double steps = std::ceil((half + std::min(past, lowest)) / std::cos(slope) / sixteenth - 1e-6);
        const double most_steps = std::floor((half + lowest) / std::cos(slope) / sixteenth + 1e-6);
        if (most_steps < steps && most_steps * sixteenth * std::cos(slope) >= half + wall_face) steps = most_steps;
        run = steps * sixteenth;
    }
    const DVec3 r0{q0.x + v.x * half, top + rise + lift, q0.z + v.z * half};
    const DVec3 r1 = r0 + u * length;
    // (A leftover under a sixteenth of the module is no piece: the one before reaches over it.)
    const auto count = [&](double d) { return std::max<usize>(1, static_cast<usize>(std::ceil(d / w - 1.0 / 16.0))); };
    const double roofed = roof == RoofKind::gable ? length + 2.0 * past : length;
    const usize along = count(roofed);
    const usize down = count(run);
    // The slopes' whole length as laid (the last row cut up to a sixteenth), and what runs along their low ends:
    // its back a centimetre into the slabs' top edge (no slit between), out past the walls' faces at least.
    const double laid = w * (static_cast<double>(down - 1) + static_cast<double>(sixteenths_up((run - w * static_cast<double>(down - 1)) / w)));
    const double eave = std::max(laid * std::cos(slope), half + wall_face) - 0.01;
    plan.frame = {q0, u, v, length, span, roof == RoofKind::gable ? past : std::max(0.0, laid * std::cos(slope) - half), std::max(0.0, laid * std::cos(slope) - half), top, lift, std::tan(slope), h, roof == RoofKind::hip};
    // Its tiles, when it has separate ones. A section is as many of them as come nearest a module each way (an even number of
    // rows, so that all begin alike); equal ones are one kit, whichever roof they are on.
    struct Cover {
        i32 cover = 0, exposure = 0, lap = 0, across = 1, rows = 2, all_rows = 1;
        double thick = 0.0;
    } tiles;
    const auto tenths = [](double m) { return static_cast<i32>(std::lround(m * 10000.0)); };
    constexpr double k_past_eave = 0.045; // the lowest row's tails, over the gutter
    if (tile != nullptr) {
        const double cover = w / std::max(1.0, std::round(w / std::clamp(tile->cover, w / static_cast<double>(k_most_tiles_across), w)));
        const double length_down = laid + k_past_eave;
        const double asked_rows = std::max(1.0, std::round(length_down / std::max(tile->exposure, 0.02)));
        tiles.cover = tenths(cover);
        tiles.exposure = tenths(length_down / asked_rows);
        tiles.lap = std::min(tenths(tile->lap * (length_down / asked_rows) / std::max(tile->exposure, 0.02)), tiles.exposure);
        tiles.across = std::clamp(static_cast<i32>(std::lround(w / cover)), 1, k_most_tiles_across);
        tiles.all_rows = static_cast<i32>(asked_rows);
        tiles.rows = std::clamp(2 * static_cast<i32>(std::lround(w * asked_rows / length_down * 0.5)), 2, k_most_tiles_across);
        tiles.thick = tile->thick_at(cover);
        // (A tile with many triangles: fewer of them a section, or none at all where even the smallest section is too much.)
        const usize many = k_most_section_triangles / tile->triangles;
        while (static_cast<usize>(tiles.across) * static_cast<usize>(tiles.rows) * 3 / 2 > many && (tiles.across > 1 || tiles.rows > 2)) {
            if (tiles.across > 1 && (tiles.across >= tiles.rows || tiles.rows == 2)) tiles.across = (tiles.across + 1) / 2;
            else tiles.rows = std::max(2, tiles.rows / 4 * 2);
        }
    }
    // A slope's tiles: from `start` (on the ridge's line at its height) along e and down the slope, lying as `lies` turns
    // them, between the lines x = left + left_by z and x = right + right_by z.
    const auto lay_tiles_on = [&](const DVec3& start, const DVec3& e, const DVec3& down_slope, const Quat& lies, double left, double left_by, double right, double right_by) {
        if (tile == nullptr) return true;
        const double wide = static_cast<double>(tiles.cover) * 1e-4 * static_cast<double>(tiles.across), deep = static_cast<double>(tiles.exposure) * 1e-4;
        const double end = deep * static_cast<double>(tiles.all_rows);
        const double least = std::min(left, left + left_by * end), greatest = std::max(right, right + right_by * end);
        // The tiles a row needs (every other row stands half a tile back), in sections of a module; a few left over at either
        // end go with the section beside them.
        const double one = static_cast<double>(tiles.cover) * 1e-4;
        const auto first_tile = static_cast<i32>(std::floor(least / one + 1e-4)), end_tile = static_cast<i32>(std::ceil(greatest / one + 0.5 - 1e-4));
        const auto section_of = [&](i32 n) { return n >= 0 ? n / tiles.across : -((-n + tiles.across - 1) / tiles.across); };
        i32 from = section_of(first_tile), to = section_of(end_tile - 1);
        const i32 few = tiles.across / 2;
        if (from < to && (from + 1) * tiles.across - first_tile <= few && (from + 2) * tiles.across - first_tile <= k_most_tiles_across) ++from;
        if (from < to && end_tile - to * tiles.across <= few && end_tile - (to == from + 1 ? first_tile : (to - 1) * tiles.across) <= k_most_tiles_across) --to;
        for (i32 row = 0; row < tiles.all_rows; row += tiles.rows) {
            for (i32 i = from; i <= to; ++i) {
                const i32 begin = i == from ? first_tile - i * tiles.across : 0, past_last = i == to ? end_tile - i * tiles.across : tiles.across;
                LaidTiles t;
                t.cover = tiles.cover;
                t.exposure = tiles.exposure;
                t.lap = tiles.lap;
                t.first = begin;
                t.across = past_last - begin;
                t.rows = std::min(tiles.rows, tiles.all_rows - row);
                t.least_z = row == 0 ? 0 : -tiles.lap;
                const double z0 = deep * static_cast<double>(row), x0 = wide * static_cast<double>(i);
                t.cut = true;
                t.left = tenths(left + left_by * z0 - x0);
                t.right = tenths(right + right_by * z0 - x0);
                t.left_slope = static_cast<i32>(std::lround(left_by * 1e5));
                t.right_slope = static_cast<i32>(std::lround(right_by * 1e5));
                // (Its sides far enough off cut nothing: it is any section.)
                const double here = deep * static_cast<double>(t.rows), lap = static_cast<double>(t.lap) * 1e-4;
                const auto side_at = [&](double side, double by, double z) { return side + by * (z0 + z) - x0; };
                const double in = std::max(side_at(left, left_by, -lap), side_at(left, left_by, here)), out = std::min(side_at(right, right_by, -lap), side_at(right, right_by, here));
                if (in <= (static_cast<double>(begin) - 0.5) * one + 1e-4 && out >= static_cast<double>(past_last) * one - 1e-4) {
                    t.cut = false;
                    t.left = t.right = t.left_slope = t.right_slope = 0;
                }
                if (!laid_tiles_ok(t) || laid_count(t) == 0) continue;
                if (plan.places.size() + 1 > most) return false;
                PiecePlace p;
                p.role = BuildingRole::roof_tile;
                p.at = start + e * x0 + down_slope * z0;
                p.turn = lies;
                p.yaw = yaw_along(e.x, e.z);
                p.laid = t;
                plan.places.push_back(p);
            }
        }
        return true;
    };
    // A single row over where two slopes meet: along `way` (in the slope's own x and z) from `from` for `long_`, each tile's
    // length down into the slope. Two such rows meet over the line, their tops' edges touching.
    const auto cap_along = [&](const DVec3& from, const Quat& lies, double way_x, double way_z, double long_, double fold) {
        if (tile == nullptr || long_ < 0.05) return true;
        const Quat turned = normalize(lies * quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(std::atan2(-way_z, way_x))));
        const Vec3 x = rotate(turned, Vec3{1.0f, 0.0f, 0.0f}), y = rotate(turned, Vec3{0.0f, 1.0f, 0.0f}), z = rotate(turned, Vec3{0.0f, 0.0f, 1.0f});
        const auto on = [](const Vec3& d, double by) { return DVec3{static_cast<double>(d.x) * by, static_cast<double>(d.y) * by, static_cast<double>(d.z) * by}; };
        LaidTiles t;
        t.cover = tiles.cover;
        t.lap = t.least_z = 0;
        const double high = static_cast<double>(laid_height(LaidTiles{tiles.cover, tiles.exposure, tiles.lap, 0, 1, 0, 1, 0, 0, 0, false, 0, 0, 0, 0}, static_cast<float>(tiles.thick)));
        // (A row's head lies flat, its tail a tile higher.)
        const double back = (high + tiles.thick) * std::tan(fold);
        // (Long enough to lie on the tiles on its side of the line, however steep.)
        t.exposure = tenths(std::max(std::clamp(static_cast<double>(tiles.exposure) * 1e-4 * 0.6, 0.08, 0.3), back + 0.08));
        const double wide = static_cast<double>(tiles.cover) * 1e-4;
        const i32 n = std::max(1, static_cast<i32>(std::ceil(long_ / wide - 1e-3)));
        for (i32 i = 0; i < n; i += tiles.across) {
            t.across = std::min(tiles.across, n - i);
            t.cut = i + t.across == n;
            t.left = 0;
            t.right = t.cut ? tenths(long_ - wide * static_cast<double>(i)) : 0;
            if (!laid_tiles_ok(t) || laid_count(t) == 0) continue;
            if (plan.places.size() + 1 > most) return false;
            PiecePlace p;
            p.role = BuildingRole::roof_tile;
            p.at = from + on(x, wide * static_cast<double>(i)) + on(y, high - tiles.thick * 0.5) - on(z, back);
            p.turn = turned;
            p.yaw = yaw_along(static_cast<double>(x.x), static_cast<double>(x.z));
            p.laid = t;
            plan.places.push_back(p);
        }
        return true;
    };
    const double tiled_by = tile != nullptr ? tiles.thick * 2.3 / std::cos(slope) : 0.0; // how much higher a ridge piece lies on them
    // Along e from `from` (on the ridge's line, at its height) for `long_`, on the slope down d.
    const auto lay_edge = [&](const DVec3& from, const DVec3& e, const DVec3& d, double long_) {
        return lay_run(along_eaves, {from.x + d.x * eave, r0.y - std::sin(slope) * laid, from.z + d.z * eave}, e, d, long_);
    };
    if (roof == RoofKind::hip) {
        // The hip: four slopes at one pitch, so in plan each hip runs at 45 degrees from a corner to the ridge,
        // which is the span shorter than the house at each end (a square's is a point: a pyramid). Each slope
        // is laid in rows a module deep from the ridge down (the last cut to sixteenths, a little eave all
        // round): slabs along the row's middle, the last cut to end at the hip, and at each end a triangle
        // (the set's roof_hip piece) whose slanting side is the hip, turned in the slope's plane and cut to
        // the row's depth and the pitch.
        const double c = std::cos(slope);
        const double ridge = std::max(0.0, length - span);
        const DVec3 h0 = r0 + u * half;
        const DVec3 h1 = h0 + u * ridge;
        const float pitch_degrees = static_cast<float>(slope * 180.0 / 3.14159265358979323846);
        struct Face {
            DVec3 d;      // down the slope, flat
            double along; // its ridge's length
        };
        const Face faces[4] = {{v * -1.0, ridge}, {v, ridge}, {u * -1.0, 0.0}, {u, 0.0}};
        for (const Face& face : faces) {
            const DVec3 d = face.d;
            const DVec3 e{d.z, 0.0, -d.x};
            // (Its ridge end to lay from: the one its rows run on from, along e; an end's own.)
            const bool long_side = &face < &faces[2];
            const double toward = long_side ? e.x * u.x + e.z * u.z : -(d.x * u.x + d.z * u.z);
            const DVec3 start = toward > 0.0 ? h0 : h1;
            const DVec3 down_slope{d.x * c, -std::sin(slope), d.z * c};
            const float yaw = yaw_along(e.x, e.z);
            const Quat lies = normalize(quat_from_euler({pitch_degrees, yaw, 0.0f}));
            for (usize k = 0; k < down; ++k) {
                const double s0 = w * static_cast<double>(k);
                const double deep = k + 1 == down ? static_cast<double>(sixteenths_up((run - s0) / w)) * w : w;
                const double left = -s0 * c;
                const double across = face.along + 2.0 * s0 * c;
                if (across > w * 2e-3) { // (a ridge of a few millimetres: the triangles meet near enough)
                    // (A leftover under a sixteenth of the module is no piece of its own: the one before reaches over it.)
                    const usize n = count(across);
                    if (plan.places.size() + n + 2 > most) return too_many();
                    for (usize i = 0; i < n; ++i) {
                        PiecePlace p;
                        p.role = slab;
                        p.at = start + e * (left + w * static_cast<double>(i)) + down_slope * s0;
                        p.yaw = yaw;
                        p.pitch = pitch_degrees;
                        if (i + 1 == n) p.stretch = static_cast<float>((across - w * static_cast<double>(n - 1)) / w);
                        p.stretch_z = static_cast<float>(deep / w);
                        plan.places.push_back(p);
                    }
                }
                if (plan.places.size() + 2 > most) return too_many();
                // The triangles: their right angle at the row's low edge, where the slabs end; one side up the
                // slope (the row's depth), one along the eave outwards (the depth times the pitch's cosine).
                PiecePlace low;
                low.role = BuildingRole::roof_hip;
                low.at = start + e * left + down_slope * (s0 + deep);
                low.turn = normalize(lies * quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 3.14159265358979323846f)); // x back along the eave, z up the slope
                low.stretch = static_cast<float>(deep * c / w);
                low.stretch_z = static_cast<float>(deep / w);
                plan.places.push_back(low);
                PiecePlace high = low;
                high.at = start + e * (left + across) + down_slope * (s0 + deep);
                high.turn = normalize(lies * quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 1.57079632679489661923f)); // x up the slope, z on along the eave
                high.stretch = static_cast<float>(deep / w);
                high.stretch_z = static_cast<float>(deep * c / w);
                high.far_end = true;
                plan.places.push_back(high);
            }
            if (!lay_tiles_on(start, e, down_slope, lies, 0.0, -c, face.along, c)) return too_many();
            // (Over both its hips, and its ridge where the set has no ridge piece. A hip's two slopes meet flatter than the ridge's.)
            const double n = std::sqrt(1.0 + c * c), low = laid + k_past_eave;
            const double fold = std::atan(std::sin(slope) / std::sqrt(1.0 + c * c));
            if (!cap_along(start - e * (low * c) + down_slope * low, lies, c / n, -1.0 / n, low * n, fold)) return too_many();
            if (!cap_along(start + e * face.along, lies, c / n, 1.0 / n, low * n, fold)) return too_many();
            if (long_side && !has_role(set, BuildingRole::roof_ridge) && !cap_along(start, lies, 1.0, 0.0, face.along, slope)) return too_many();
        }
        // Its edges: the long sides' run on past the corners by their depth, the ends' butt between them.
        for (const Face& face : faces) {
            const DVec3 e{face.d.z, 0.0, -face.d.x};
            const bool long_side = &face < &faces[2];
            const double toward = long_side ? e.x * u.x + e.z * u.z : -(face.d.x * u.x + face.d.z * u.z);
            const double on = eave + (long_side ? along_eaves.deep : 0.0);
            if (!lay_edge((toward > 0.0 ? h0 : h1) - e * on, e, face.d, face.along + 2.0 * on)) return too_many();
        }
        if (has_role(set, BuildingRole::roof_ridge) && ridge > 1e-3) {
            // (To the ridge's end exactly: past it is air over the end's slope.)
            const usize n = count(ridge);
            if (plan.places.size() + n > most) return too_many();
            for (usize i = 0; i < n; ++i) {
                PiecePlace p{BuildingRole::roof_ridge, h0 + u * (w * static_cast<double>(i)) + DVec3{0.0, tiled_by, 0.0}, yaw_along(u.x, u.z), 1.0f, {}};
                if (i + 1 == n) p.stretch = static_cast<float>((ridge - w * static_cast<double>(n - 1)) / w);
                plan.places.push_back(p);
            }
        }
        return plan;
    }
    if (along * down * 2 + plan.places.size() > most) return too_many();
    // The last column is cut up to sixteenths; what that is over is shared by both ends of a roof that reaches past them.
    const float last = sixteenths_up((roofed - w * static_cast<double>(along - 1)) / w);
    const double before = past > 0.0 ? (w * (static_cast<double>(along - 1) + static_cast<double>(last)) - length) * 0.5 : 0.0;
    // (Not for houses built wall to wall: what hangs on an end would stand in the next one's roof.)
    const bool raked = past > 0.0 && !up_ends.of.empty();
    constexpr double k_apart = 0.004;
    for (const double side : {-1.0, 1.0}) {
        const DVec3 d = v * side; // down the slope, flat
        const DVec3 e{d.z, 0.0, -d.x};
        const DVec3 start = (e.x * u.x + e.z * u.z > 0.0 ? r0 : r1) - e * before;
        const DVec3 down_slope{d.x * std::cos(slope), -std::sin(slope), d.z * std::cos(slope)};
        for (usize k = 0; k < down; ++k) {
            for (usize i = 0; i < along; ++i) {
                PiecePlace p;
                p.role = slab;
                p.at = start + e * (w * static_cast<double>(i)) + down_slope * (w * static_cast<double>(k));
                p.yaw = yaw_along(e.x, e.z);
                p.pitch = static_cast<float>(slope * 180.0 / 3.14159265358979323846);
                if (i + 1 == along) p.stretch = last;
                if (k + 1 == down) p.stretch_z = sixteenths_up((run - w * static_cast<double>(down - 1)) / w);
                plan.places.push_back(p);
            }
        }
        // (On past what runs up the ends, whose low ends butt against it, and past their fronts by a few millimetres.)
        const double on = raked ? up_ends.deep + 2.0 * k_apart - 0.01 : 0.0;
        if (!lay_edge(start - e * on, e, d, w * (static_cast<double>(along - 1) + static_cast<double>(last)) + 2.0 * on)) return too_many();
        // (Its tiles on over what runs up the ends, and a finger past.)
        const double wide = w * (static_cast<double>(along - 1) + static_cast<double>(last)), side_out = (raked ? up_ends.deep : 0.0) + 0.02;
        const Quat lies = normalize(quat_from_euler({static_cast<float>(slope * 180.0 / 3.14159265358979323846), yaw_along(e.x, e.z), 0.0f}));
        if (!lay_tiles_on(start, e, down_slope, lies, -side_out, 0.0, wide + side_out, 0.0)) return too_many();
        if (!has_role(set, BuildingRole::roof_ridge) && !cap_along(start - e * side_out, lies, 1.0, 0.0, wide + 2.0 * side_out, slope)) return too_many();
    }
    if (raked) {
        // Up each end and down again: on the slabs' ends, a centimetre in, flush with their top, meeting at the ridge, where
        // they cross (one a little further out than the other). Their rows are the slabs', the cut ones at the eaves.
        // (Cut square, over 45 degrees each one's lower corner would stand up through the other: they stop short of the
        // ridge by what keeps it in, under the ridge's own piece.)
        const double reach = (eave + 0.01) / std::cos(slope);
        const double short_by = std::min(reach * 0.5, std::max(0.0, -up_ends.high / std::tan(2.0 * slope)));
        for (const double side : {-1.0, 1.0}) {
            const DVec3 d = u * side;
            const DVec3 e{d.z, 0.0, -d.x};
            const DVec3 peak = (side < 0.0 ? r0 : r1) + d * (before - 0.01);
            const DVec3 low = peak - e * (reach * std::cos(slope)) - DVec3{0.0, reach * std::sin(slope), 0.0} + d * k_apart;
            const DVec3 from = peak + e * (short_by * std::cos(slope)) - DVec3{0.0, short_by * std::sin(slope), 0.0};
            if (!lay_run(up_ends, low, e, d, reach - short_by, slope, true) || !lay_run(up_ends, from, e, d, reach - short_by, -slope)) return too_many();
        }
    }
    if (has_role(set, BuildingRole::roof_ridge)) {
        // (Over the boards on the ends too.)
        const double over = raked ? up_ends.deep + 2.0 * k_apart : 0.0;
        for (usize i = 0; i < along; ++i) {
            PiecePlace p{BuildingRole::roof_ridge, r0 + u * (w * static_cast<double>(i) - before - over) + DVec3{0.0, tiled_by, 0.0}, yaw_along(u.x, u.z), 1.0f, {}};
            if (i + 1 == along) p.stretch = last + static_cast<float>(2.0 * over / w);
            plan.places.push_back(p);
        }
    }
    // The two ends: from one long side across to the other, at the top of the walls.
    // (Each the way the walls under it run, so a piece's outer face stays outside.)
    const DVec3 ends[2][2] = {{q0 + v * span, q0}, {q0 + u * length, q0 + u * length + v * span}};
    for (const auto& end : ends) {
        const DVec3 from{end[0].x, top, end[0].z};
        const DVec3 dir = flat(end[1] - end[0]) * (1.0 / span);
        const float yaw = yaw_along(dir.x, dir.z);
        if (has_role(set, BuildingRole::gable)) {
            // Across the span, and as high as the roof rises when its height is known.
            // (A grey box's rises to the roof's underside in the middle, so its top lies inside the roof's
            // slabs from eave to ridge: no gap under them, and no face in a slab's own.)
            PiecePlace p{BuildingRole::gable, from, yaw, static_cast<float>(span / w), {}};
            // Its top anywhere in the slab's depth will do, so it is raised in steps (a 32nd of its height: a town
            // of roofs of any pitch shares a bounded set of gable cuts a span), to the step nearest the slab's
            // middle; a slab thinner than a step takes the exact height.
            const bool made = made_gable(set);
            const double peak = made ? rise + lift : rise;
            const double under = made ? std::min(slab_thick / std::cos(slope), rise * 0.5) : 0.0;
            if (gable_height > 1e-3) {
                const double step = gable_height / 32.0;
                double high = peak - under;
                if (under > step) high = std::max(1.0, std::round((peak - under * 0.5) / step)) * step;
                if (high > peak || high < peak - under) high = peak - under;
                p.stretch_y = static_cast<float>(high / gable_height);
            }
            plan.places.push_back(p);
            continue;
        }
        // Rows of wall an eighth of a storey high, each as wide as the triangle at its top in whole
        // sixteenths of the module (under the slope, and the same few cut kits for every building).
        const double row = h / 8.0;
        const auto rows = static_cast<usize>(std::floor(rise / row + 1e-6));
        for (usize r = 0; r < rows; ++r) {
            const double exact = span * (1.0 - (static_cast<double>(r + 1) * row) / rise);
            const double sixteenths = std::floor(exact / w * 16.0 + 1e-6);
            if (sixteenths < 1.0) break;
            const double wide = sixteenths / 16.0 * w;
            PiecePlace p{BuildingRole::wall, from + dir * ((span - wide) * 0.5) + DVec3{0.0, row * static_cast<double>(r), 0.0}, yaw,
                         static_cast<float>(sixteenths / 16.0), {}};
            p.stretch_y = 0.125f;
            plan.places.push_back(p);
        }
    }
    if (plan.places.size() > most) return too_many();
    return plan;
}
} // namespace

DVec3 build_point(const DVec3& ground, double step, bool free, std::span<const DVec3> points, bool closable, bool* closing,
                  bool angled) {
    DVec3 at = ground;
    if (angled && !points.empty()) {
        // From the last point at a whole eighth of a turn, whole modules long (free: any length).
        const DVec3 last = points.back();
        const double dx = at.x - last.x;
        const double dz = at.z - last.z;
        const double eighth = 3.14159265358979323846 / 4.0;
        const double angle = std::round(std::atan2(dz, dx) / eighth) * eighth;
        const double ux = std::cos(angle);
        const double uz = std::sin(angle);
        double length = dx * ux + dz * uz;
        if (!free) length = to_step(length, step);
        at.x = last.x + ux * length;
        at.z = last.z + uz * length;
        // (Along the axes, on the grid exactly: cos 90 degrees is not 0 in doubles.)
        if (std::abs(ux) < 1e-9) at.x = last.x;
        if (std::abs(uz) < 1e-9) at.z = last.z;
    } else if (!free) {
        at.x = to_step(at.x, step);
        at.z = to_step(at.z, step);
    }
    if (!points.empty()) at.y = points.front().y;
    bool close = false;
    if (closable && points.size() >= 3) {
        const DVec3 d = at - points.front();
        close = d.x * d.x + d.z * d.z < step * step * 0.25;
    }
    if (closing != nullptr) *closing = close;
    return close ? points.front() : at;
}

std::vector<PiecePlace> plan_floor(const BuildingSet& set, std::span<const DVec3> points, BuildingRole role, double rise, usize most,
                                   bool* over) {
    std::vector<PiecePlace> out;
    if (over != nullptr) *over = false;
    if (points.size() < 3) return out;
    const DVec3 o = points[0];
    // The frame of the first side with a length: x along it, z the way a yaw's z points (yaw 0: +z).
    double dx = 0.0, dz = 0.0;
    for (usize i = 1; i < points.size(); ++i) {
        dx = points[i].x - points[i - 1].x;
        dz = points[i].z - points[i - 1].z;
        if (dx * dx + dz * dz > 1e-12) break;
    }
    const double length = std::sqrt(dx * dx + dz * dz);
    if (length < 1e-6) return out;
    dx /= length;
    dz /= length;
    const float yaw = yaw_along(dx, dz);
    const DVec3 xs{dx, 0.0, dz};
    const DVec3 zs{-dz, 0.0, dx};
    std::vector<std::pair<double, double>> poly;
    poly.reserve(points.size());
    double lo_v = 1e300, hi_v = -1e300;
    for (const DVec3& p : points) {
        const DVec3 d = p - o;
        const double v = d.x * zs.x + d.z * zs.z;
        poly.emplace_back(d.x * xs.x + d.z * xs.z, v);
        lo_v = std::min(lo_v, v);
        hi_v = std::max(hi_v, v);
    }
    // Row by row (a row of tiles' middles): where the outline crosses it, sorted, tiles between pairs.
    // The work is the rows times the sides plus the tiles, however thin or turned the outline.
    const double w = static_cast<double>(set.width);
    std::vector<double> crossings;
    const auto first_row = static_cast<long long>(std::floor(lo_v / w + 1e-6));
    const auto end_row = static_cast<long long>(std::ceil(hi_v / w - 1e-6));
    for (long long j = first_row; j < end_row; ++j) {
        const double v = (static_cast<double>(j) + 0.5) * w;
        crossings.clear();
        for (usize i = 0, k = poly.size() - 1; i < poly.size(); k = i++) {
            const auto [ui, vi] = poly[i];
            const auto [uk, vk] = poly[k];
            if ((vi > v) != (vk > v)) crossings.push_back((uk - ui) * (v - vi) / (vk - vi) + ui);
        }
        std::sort(crossings.begin(), crossings.end());
        for (usize c = 0; c + 1 < crossings.size(); c += 2) {
            // Tiles whose middle u lies between the two crossings.
            const auto from = static_cast<long long>(std::ceil(crossings[c] / w - 0.5));
            const auto to = static_cast<long long>(std::floor(crossings[c + 1] / w - 0.5));
            for (long long i = from; i <= to; ++i) {
                const double u = (static_cast<double>(i) + 0.5) * w;
                if (u <= crossings[c] || u >= crossings[c + 1]) continue;
                if (out.size() >= most) {
                    if (over != nullptr) *over = true;
                    return out;
                }
                const DVec3 at = o + xs * (static_cast<double>(i) * w) + zs * (static_cast<double>(j) * w) + DVec3{0.0, rise, 0.0};
                out.push_back({role, at, yaw, 1.0f, {}});
            }
        }
    }
    return out;
}

// In how many ways the files of building sets are cut to break: each way is a dozen meshes to keep in memory, so
// all of a scene's sets together get so much for the ways after each file's first (k_most_ways_mb). Up to half of
// it a file has as many as suit a kit of its pieces (world::default_kit_cuts), then two, then its one.
class WaysPlan {
public:
    // (What the scene's kits have now counts, however they came to it.)
    WaysPlan(const world::Scene& scene, const MeshLibrary& meshes) {
        for (const world::Kit& k : scene.kits) {
            if (k.other_cuts.empty() || !k.pieces.front().whole || k.pieces.front().shape != world::Shape::mesh) continue;
            const std::optional<MeshLibrary::CutAsk> ask = k.pieces.size() > 1 ? MeshLibrary::cut_ask(k.pieces[1].mesh) : std::nullopt;
            if (!ask) continue;
            const MeshLibrary::Mesh* const mesh = meshes.find_normalized(ask->file);
            const u32 ways = static_cast<u32>(k.other_cuts.size()) + 1;
            // (Kits of one file cut alike, another role's or one cut to a length, share their pieces' meshes.)
            if (u32& had = m_seen[{ask->file, ask->pieces, ask->under, ask->seed}]; had < ways) {
                m_used += (ways - std::max(had, 1u)) * way_megabytes(mesh != nullptr ? mesh->triangles : 0);
                had = ways;
            }
            if (mesh == nullptr) continue;
            MeshLibrary::CutAsk as_ours = building_piece_cut(*mesh);
            as_ours.stamp = ask->stamp;
            if (*ask == as_ours) m_ways[ask->file] = std::max(m_ways[ask->file], ways);
        }
    }
    // As many as `mesh` has already, or is to have, counted from now on.
    u32 ways_of(const MeshLibrary::Mesh& mesh) {
        if (const auto known = m_ways.find(mesh.path); known != m_ways.end()) return known->second;
        const double each = way_megabytes(mesh.triangles);
        const u32 most = world::default_kit_cuts(building_piece_cut(mesh).pieces + 1);
        u32 ways = 1;
        if (m_used + (most - 1) * each <= k_most_ways_mb * 0.5) ways = most;
        else if (m_used + each <= k_most_ways_mb) ways = 2;
        m_used += (ways - 1) * each;
        return m_ways[mesh.path] = ways;
    }
    double used() const { return m_used; }

private:
    double m_used = 0.0;
    std::map<std::tuple<std::string, u32, u32, u32>, u32> m_seen;
    std::unordered_map<std::string, u32> m_ways; // by file: cut as building_piece_cut says
};

namespace {

BuildingLoads& loads_of(EditorState& state) {
    if (state.building_loads == nullptr) state.building_loads = std::make_shared<BuildingLoads>();
    return *state.building_loads;
}

// Whether `piece` may be laid: it weighs something, or nothing of its role does (each alike then, pick_variant).
bool may_be_laid(const BuildingSet& set, const BuildingPiece& piece) {
    return piece.weight > 0.0f || std::none_of(set.pieces.begin(), set.pieces.end(), [&](const BuildingPiece& p) { return p.role == piece.role && p.weight > 0.0f; });
}

// The files a command needs: read where they are asked for, or (`later`, a command's `background`) on their way
// in the background, noted in `waiting`, and the command, having asked for all it can, answers that it waits.
struct Fetch {
    EditorState& state;
    bool later = false;
    std::vector<std::string> waiting;
    std::unordered_set<std::string> failed; // told of to who waits: kept while it does, so none is read again and again
    bool on_hold = false;
    std::optional<WaysPlan> ways; // made when first asked (ways_of)
    bool file_missing = false; // one before those asked for now is on its way: how many ways are left for them is not known
    u32 ways_of(const MeshLibrary::Mesh& mesh) {
        if (!ways) ways.emplace(state.scene, *state.meshes);
        return ways->ways_of(mesh);
    }
    Fetch(EditorState& s, const Json& args) : state(s), later(args.value("background", false) && s.meshes != nullptr && (s.play == nullptr || !s.play->playing())) {}
    Fetch(const Fetch&) = delete;
    Fetch& operator=(const Fetch&) = delete;
    ~Fetch() {
        // (Done with: a file made good is read when next asked for.)
        if (on_hold) return;
        for (const std::string& path : failed) state.meshes->forget_loading(path);
    }
    void wait_for(const std::string& path) {
        if (std::find(waiting.begin(), waiting.end(), path) == waiting.end()) waiting.push_back(path);
    }
    // (On its way: no mesh and no error.)
    MeshLibrary::Loaded load(const std::string& path) {
        if (!later) return state.meshes->load(path);
        const MeshLibrary::Loading l = state.meshes->load_later(path);
        if (!l.done) wait_for(MeshLibrary::normalize(path));
        else if (l.loaded.mesh == nullptr) failed.insert(path);
        return l.done ? l.loaded : MeshLibrary::Loaded{};
    }
    // Whether the command waits; `answer` then says so.
    bool holds(CommandResult& answer) {
        if (waiting.empty()) return false;
        on_hold = true;
        Json meshes = Json::array();
        const auto on_the_way = state.meshes->loading();
        for (const std::string& path : waiting) {
            const auto at = std::find_if(on_the_way.begin(), on_the_way.end(), [&](const auto& l) { return l.first == path; });
            meshes.push_back(at != on_the_way.end() ? loading_json(path, at->second) : Json{{"path", path}});
        }
        answer = CommandResult::success({{"loading", true}, {"meshes", std::move(meshes)}});
        return true;
    }
    // Every file of a set; `measured`: those a building is planned by (its stairs, gable, roof and what runs along it).
    void load_all(const BuildingSet& set, bool measured) {
        if (!later) return;
        for (const BuildingPiece& p : set.pieces) {
            const bool by = p.role == BuildingRole::stairs || p.role == BuildingRole::gable || p.role == BuildingRole::roof ||
                            (p.role == BuildingRole::roof_edge && may_be_laid(set, p));
            if (!p.mesh.empty() && (!measured || by)) (void)load(p.mesh);
        }
    }
};

// (Below, with what makes a set's missing pieces.)
void map_wedges(world::Kit& kit, const PictureMap& map, bool flat);
std::optional<PictureMap> kept_picture_map(Fetch& fetch, const MeshLibrary::Mesh& mesh, BuildingRole role, const world::Transform& fit, bool& waits);

// Kits for a building set's pieces (place_pieces, swap_building_pieces): the set's kit, or one made now
// for a mesh file (once a file), and kits cut to a size. What it makes is in `made` (not yet in the scene).
struct KitMaker {
    EditorState& state;
    const BuildingSet& set;
    std::vector<world::Kit> made;
    std::unordered_map<const BuildingPiece*, std::string> kit_of;
    std::unordered_map<std::string, std::string> cuts_done; // cut kits checked or made in this step: the kit by the cut's name
    bool any_cut = false; // a file was cut to break in this step (its cuts are let go with the maker)
    Fetch* fetch = nullptr; // where its files come from (none: read here). One on its way: its kit's name is ""
    std::unordered_set<std::string> cuts_waiting{};
    std::vector<std::string> to_make{}; // meshes of no file its kits are drawn with: made together at the end
    ~KitMaker() {
        // (Not from under those being cut in the background: MeshLibrary::poll lets go of them all when it is done.)
        if (any_cut && (fetch == nullptr || !fetch->later || state.meshes->loading().empty())) MeshLibrary::forget_cuts();
    }

    std::optional<std::string> kit_for(const BuildingPiece& piece, std::string& why) {
        if (const auto k = kit_of.find(&piece); k != kit_of.end()) return k->second;
        if (!piece.kit.empty()) {
            if (state.scene.find_kit(piece.kit) == nullptr) {
                why = "the set's kit \"" + piece.kit + "\" is not in the scene";
                return std::nullopt;
            }
            return kit_of[&piece] = piece.kit;
        }
        if (state.meshes == nullptr) {
            why = "meshes cannot be imported in this editor";
            return std::nullopt;
        }
        if (state.play != nullptr && state.play->playing()) {
            why = "playing: a file is imported while editing (play off first)";
            return std::nullopt;
        }
        const bool later = fetch != nullptr && fetch->later;
        const MeshLibrary::Loaded m = later ? fetch->load(piece.mesh) : state.meshes->load(piece.mesh);
        if (m.mesh == nullptr && later && m.error.empty()) {
            fetch->file_missing = true;
            return kit_of[&piece] = std::string();
        }
        if (m.mesh == nullptr) {
            why = piece.mesh + ": " + m.error;
            return std::nullopt;
        }
        if (m.mesh->box_min.x > m.mesh->box_max.x) {
            why = piece.mesh + ": no vertices";
            return std::nullopt;
        }
        // (A kit of this file fitted the same and breaking the same, made before or in this
        // step, is shared: another role's fit or another breakable is another kit.)
        const world::Transform fit = fit_building_piece(piece.role, m.mesh->box_min, m.mesh->box_max);
        const std::string role_stem = clipped(kit_name(set.name, std::string(world::to_string(piece.role)) + " " + stem_of(piece.mesh)),
                                              world::k_max_name_bytes - 4);
        const auto same = [&](const world::Kit& k) {
            // (Of this set, solid or open as its role is: a wall and a window of one file are two.)
            // (Cut to break, it is solid by its pieces' own shapes: one kit a role and file, named for both.)
            return k.name.starts_with(kit_name(set.name, "")) && !k.pieces.empty() && k.pieces[0].mesh == piece.mesh &&
                   k.breakable == set.breakable && k.pieces[0].transform == fit &&
                   (k.pieces.size() > 1 ? k.pieces[0].whole && k.name.starts_with(role_stem) : k.pieces[0].hull.empty() == holed(piece.role));
        };
        for (const std::vector<world::Kit>* list : {&made, &state.scene.kits}) {
            const auto had = std::find_if(list->begin(), list->end(), same);
            if (had != list->end()) return kit_of[&piece] = had->name;
        }
        // A new name: "<set>: <role> <file>", numbered on where taken.
        const std::string base = kit_name(set.name, std::string(world::to_string(piece.role)) + " " + stem_of(piece.mesh));
        const auto taken = [&](const std::string& n) {
            return state.scene.find_kit(n) != nullptr ||
                   std::any_of(made.begin(), made.end(), [&](const world::Kit& k) { return k.name == n; });
        };
        std::string name = base;
        for (usize n = 2; taken(name); ++n) {
            const std::string number = " " + std::to_string(n);
            name = clipped(base, world::k_max_name_bytes - number.size()) + number;
        }
        world::Kit kit;
        kit.name = name;
        kit.breakable = set.breakable;
        // Breakable: cut as what it is made of, so it breaks in pieces of its own shape and a window or a door
        // is solid round its hole. (What cannot be cut is placed as one piece, as below.)
        if (set.breakable) {
            std::string not_cut;
            // (In more than one way, so walls of it side by side do not break alike.)
            const u32 planned = fetch != nullptr && !fetch->file_missing ? fetch->ways_of(*m.mesh) : 1;
            u32 ways = planned;
            if (later) {
                bool all_there = true;
                for (u32 way = 0; way < ways; ++way) {
                    const MeshLibrary::Cutting cutting = state.meshes->cut_later(building_piece_cut(*m.mesh, way));
                    if (!cutting.done) {
                        fetch->wait_for(cutting.path);
                        all_there = false;
                    } else if (cutting.made == nullptr) {
                        fetch->failed.insert(cutting.path);
                        if (way == 0) not_cut = cutting.error;
                        ways = way; // (not cut that way: it breaks in those before it)
                    }
                }
                if (!all_there) return kit_of[&piece] = std::string();
            }
            // (The files as they are now, not as a step before read them.)
            if (!any_cut && !later) MeshLibrary::forget_cuts();
            any_cut = true;
            if (std::optional<std::vector<world::KitPiece>> pieces = not_cut.empty() ? cut_building_piece(*state.meshes, piece.mesh, fit, not_cut) : std::nullopt) {
                kit.pieces = std::move(*pieces);
                if (planned > 1) {
                    kit.in_turn = true;
                    // (Fewer than suit it: said, so that it is not cut in more when its file changes.)
                    if (planned < world::default_kit_cuts(kit.pieces.size())) kit.cuts = planned;
                    cut_other_ways(kit, [&](u32 way) {
                        std::string not_so;
                        return way < ways ? cut_building_piece(*state.meshes, piece.mesh, fit, not_so, way) : std::nullopt;
                    });
                }
                made.push_back(std::move(kit));
                return kit_of[&piece] = name;
            }
            log_warning("editor", "building piece " + piece.mesh + " is not cut, it breaks whole" +
                                      (holed(piece.role) ? " and is not solid" : "") + ": " + not_cut);
        }
        world::KitPiece p;
        p.name = clipped(stem_of(piece.mesh), world::k_max_name_bytes);
        p.shape = world::Shape::mesh;
        p.mesh = piece.mesh;
        p.transform = fit;
        take_file_look(*m.mesh, p.material, Json::object());
        if (!holed(piece.role)) {
            std::vector<Vec3> points = m.mesh->pick_triangles;
            if (points.size() < 4) {
                const Vec3 lo = m.mesh->box_min;
                const Vec3 hi = m.mesh->box_max;
                points = {{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z},
                          {lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {lo.x, hi.y, hi.z}, {hi.x, hi.y, hi.z}};
            }
            p.hull = geometry::hull_points(points);
            if (p.hull.size() < 4) p.hull.clear();
        }
        kit.pieces.push_back(std::move(p));
        made.push_back(std::move(kit));
        return kit_of[&piece] = name;
    }

    // Each of a piece's own axes takes the factor of the kit's axis it lies most along (exact for pieces turned by
    // quarter turns).
    static void scale_along(world::Transform& t, const Vec3& by) {
        const Vec3 axes[3] = {rotate(t.rotation, Vec3{1.0f, 0.0f, 0.0f}), rotate(t.rotation, Vec3{0.0f, 1.0f, 0.0f}), rotate(t.rotation, Vec3{0.0f, 0.0f, 1.0f})};
        float* sizes[3] = {&t.scale.x, &t.scale.y, &t.scale.z};
        for (usize a = 0; a < 3; ++a) {
            const float ax = std::abs(axes[a].x), ay = std::abs(axes[a].y), az = std::abs(axes[a].z);
            *sizes[a] *= ax >= ay && ax >= az ? by.x : ay >= az ? by.y : by.z;
        }
    }
    // A kit without the shards shatter_glass_by_default gave its panes, and so without the other ways they are cut in.
    static world::Kit without_shards(const world::Kit& kit) {
        world::Kit out = kit;
        if (out.pieces.empty() || out.pieces.front().whole) return out;
        usize own = out.pieces.size(); // (they come after all of its own)
        while (own > 0) {
            const world::KitPiece& p = out.pieces[own - 1];
            if (p.parent >= own || out.pieces[p.parent].shape != world::Shape::cube || p.shape != world::Shape::mesh || p.mesh.find(world::k_cut_mesh_marker) == std::string::npos) break;
            --own;
        }
        if (own == out.pieces.size()) return out;
        out.pieces.resize(own);
        out.other_cuts = {};
        return out;
    }

    // A kit cut to `by` of it along its own x, y and z (a wall filling a gap, a gable's row, a roof's
    // last row): each piece's place, and its size along whichever of its own axes lies along each, so a
    // turned wall is shortened, not thinned (a placement's scale would be taken in each piece's own
    // frame). Made once a size.
    // `far_end`: a hip triangle's for its row's far end, " far" after its name (its made wedges' picture turned).
    // A section of a roof's tiles: one mesh while it is whole, broken a handful of tiles at a time. `piece`: the set's
    // tile (none: a made one).
    std::optional<std::string> tiles_kit_for(const BuildingPiece* piece, const LaidTiles& laid, const RoofTile& tile, std::string& why) {
        std::string base = kit_name(set.name, "tiles");
        world::KitPiece look;
        look.shape = world::Shape::mesh;
        std::string mesh = made_tile_mesh(tile);
        const float thick = static_cast<float>(tile.thick_at(static_cast<double>(laid.cover) * 1e-4));
        if (piece != nullptr) {
            const std::optional<std::string> kit = kit_for(*piece, why);
            if (!kit) return std::nullopt;
            if (kit->empty()) return kit;
            const world::Kit* of = state.scene.find_kit(*kit);
            if (of == nullptr) {
                const auto m = std::find_if(made.begin(), made.end(), [&](const world::Kit& k) { return k.name == *kit; });
                if (m != made.end()) of = &*m;
            }
            if (of == nullptr || of->pieces.empty()) {
                why = "no kit \"" + *kit + "\"";
                return std::nullopt;
            }
            base = *kit;
            look.material = of->pieces[0].material;
            if (!piece->mesh.empty()) mesh = piece->mesh;
        } else {
            look.material.surface = world::Surface::stone;
            look.material.base_color = {0.33f, 0.17f, 0.12f};
            look.material.roughness = 0.85f;
        }
        const std::string suffix = laid_suffix(laid);
        const std::string plain = numbered_by(base, " laid ", mesh + suffix);
        if (const auto done = cuts_done.find(plain); done != cuts_done.end()) return done->second;
        if ((mesh + suffix).size() > world::k_max_mesh_path_bytes) {
            why = "its tile's file has too long a name";
            return std::nullopt;
        }
        world::Kit kit;
        kit.name = plain;
        kit.breakable = set.breakable;
        world::KitPiece whole = look;
        whole.name = "tiles";
        whole.mesh = mesh + suffix;
        whole.whole = set.breakable;
        kit.pieces.push_back(whole);
        // (Handfuls of four by four or so, sixteen a section, each about its own middle: equal ones are one mesh.)
        const i32 wide = std::max(1, (laid.across + 3) / 4), deep = std::max(laid.rows > 1 ? 2 : 1, ((laid.rows + 3) / 4 + 1) / 2 * 2);
        for (i32 row = 0; row < laid.rows && set.breakable; row += deep) {
            for (i32 i = 0; i < laid.across; i += wide) {
                LaidTiles part = laid;
                part.first = laid.first + i;
                part.across = std::min(wide, laid.across - i);
                part.top = laid.top + row;
                part.rows = std::min(deep, laid.rows - row);
                if (laid_count(part) == 0) continue;
                part.from_x = (2 * part.first + part.across) * laid.cover / 2;
                part.from_z = (2 * part.top + part.rows) * laid.exposure / 2;
                world::KitPiece p = look;
                p.name = "tiles " + std::to_string(kit.pieces.size());
                p.mesh = mesh + laid_suffix(part);
                p.transform.position = {static_cast<double>(part.from_x - laid.from_x) * 1e-4, 0.0, static_cast<double>(part.from_z - laid.from_z) * 1e-4};
                Vec3 lo{}, hi{};
                laid_box(part, thick, lo, hi);
                for (int c = 0; c < 8; ++c) p.hull.push_back({(c & 1) != 0 ? hi.x : lo.x, (c & 2) != 0 ? hi.y : lo.y, (c & 4) != 0 ? hi.z : lo.z});
                kit.pieces.push_back(std::move(p));
            }
        }
        // (One there already is this one, unless what it is made of has changed since: another then, by another number.)
        for (usize number = 2;; ++number) {
            const world::Kit* had = state.scene.find_kit(kit.name);
            if (had == nullptr) {
                const auto m = std::find_if(made.begin(), made.end(), [&](const world::Kit& k) { return k.name == kit.name; });
                if (m != made.end()) had = &*m;
            }
            if (had == nullptr) break;
            // (A made tile's kit is a person's to change. One of the set's own: what it is made of goes by that.)
            if (piece == nullptr || (had->breakable == kit.breakable && !had->pieces.empty() && had->pieces[0].material == look.material)) {
                cuts_done.emplace(plain, kit.name);
                return kit.name;
            }
            kit.name = numbered_by(base, " laid ", mesh + suffix + "#" + std::to_string(number));
        }
        // (Read now, playing too when no file is: nothing else would make it.)
        bool all_there = true;
        for (const world::KitPiece& p : kit.pieces) {
            if (state.meshes == nullptr) break;
            if (p.mesh.starts_with('@')) {
                to_make.push_back(p.mesh);
                continue;
            }
            if (fetch != nullptr && fetch->later) {
                const MeshLibrary::Loaded l = fetch->load(p.mesh);
                all_there = all_there && (l.mesh != nullptr || !l.error.empty());
            } else if (const MeshLibrary::Loaded l = state.meshes->load_made(p.mesh); l.mesh == nullptr) {
                why = l.error;
                return std::nullopt;
            }
        }
        if (!all_there) return std::string();
        const std::string name = kit.name;
        made.push_back(std::move(kit));
        cuts_done.emplace(plain, name);
        return name;
    }

    // A right triangle sawn from `piece` (a floor tile's or a flat roof's), `along` metres along x and `down` along z, its
    // picture as the tiles' beside it. "": waits for a file. None, `why` empty: it is no file's picture to carry and `only_pictured`.
    std::optional<std::string> sawn_kit_for(const BuildingPiece& piece, const PiecePlace::Sawn& sawn, double along, double down, bool only_pictured, std::string& why) {
        const std::optional<std::string> of = kit_for(piece, why);
        if (!of || of->empty()) return of;
        const world::Kit* source = state.scene.find_kit(*of);
        if (source == nullptr) {
            const auto m = std::find_if(made.begin(), made.end(), [&](const world::Kit& k) { return k.name == *of; });
            if (m != made.end()) source = &*m;
        }
        if (source == nullptr || source->pieces.empty()) {
            why = "no kit \"" + *of + "\"";
            return std::nullopt;
        }
        const world::Material look = source->pieces[0].material;
        double lowest = 0.0; // (its top lies at 0)
        for (const world::KitPiece& p : source->pieces) {
            Vec3 lo{-0.5f, -0.5f, -0.5f}, hi{0.5f, 0.5f, 0.5f};
            if (p.shape == world::Shape::mesh) {
                const MeshLibrary::Mesh* mesh = state.meshes != nullptr ? state.meshes->find(p.mesh) : nullptr;
                if (mesh == nullptr || mesh->box_min.x > mesh->box_max.x) continue;
                lo = mesh->box_min, hi = mesh->box_max;
            }
            lowest = std::min(lowest, world_box(p.transform.position, p.transform.rotation, p.transform.scale, lo, hi).lo.y);
        }
        double thick = -lowest;
        std::optional<PictureMap> map;
        if (!piece.mesh.empty() && state.meshes != nullptr) {
            const bool reads = state.play == nullptr || !state.play->playing();
            const MeshLibrary::Mesh* mesh = state.meshes->find(piece.mesh);
            if (mesh != nullptr && mesh->box_min.x <= mesh->box_max.x) {
                const world::Transform fit = fit_building_piece(piece.role, mesh->box_min, mesh->box_max);
                if (reads && fetch != nullptr && mesh->has_uvs) {
                    bool waits = false;
                    map = kept_picture_map(*fetch, *mesh, piece.role, fit, waits);
                    if (waits) {
                        fetch->wait_for(piece.mesh + " (its picture)");
                        return std::string();
                    }
                }
            }
        }
        if (only_pictured && !map) return std::nullopt;
        if (!(thick > 0.0)) thick = static_cast<double>(set.thickness);
        world::Kit kit = *source; // (as strong, as well joined)
        kit.pieces.clear();
        kit.other_cuts = {};
        kit.cuts = 0;
        kit.in_turn = false;
        flat_triangle(kit, along, down, std::max(thick, 0.01), "sawn ", look);
        if (map) {
            // (The triangle's own x and z in the tiles' frame: its x along `sawn.x`, its z a quarter turn on.)
            const double c = sawn.x, t = sawn.z;
            const double w = static_cast<double>(set.width), u = sawn.u - w * std::floor(sawn.u / w + 1e-6), v = sawn.v - w * std::floor(sawn.v / w + 1e-6);
            map_wedges(kit, {map->a * c + map->b * t, map->b * c - map->a * t, map->a * u + map->b * v + map->c, map->d * c + map->e * t, map->e * c - map->d * t,
                             map->d * u + map->e * v + map->f},
                       true);
        }
        std::string is = *of + "|";
        for (world::KitPiece& p : kit.pieces) {
            // (Let go of with its kit, as what is bent: a slanting side dragged saws new ones each step.)
            if (std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh)) {
                wedge->sawn = true;
                p.mesh = MeshLibrary::wedge_path(*wedge);
            }
            is += p.mesh + "|";
        }
        for (usize number = 1; number < 100; ++number) {
            kit.name = numbered_by(*of, " sawn ", number == 1 ? is : is + "#" + std::to_string(number));
            if (const auto done = cuts_done.find(kit.name); done != cuts_done.end()) return done->second;
            const world::Kit* had = state.scene.find_kit(kit.name);
            if (had != nullptr && !made_alike(*had, kit)) continue; // (its tile's look was changed since)
            const std::string name = kit.name;
            if (had == nullptr) {
                for (const world::KitPiece& p : kit.pieces) to_make.push_back(p.mesh);
                made.push_back(std::move(kit));
            }
            cuts_done.emplace(name, name);
            return name;
        }
        why = "too many kits named \"" + *of + " sawn\"";
        return std::nullopt;
    }

    std::optional<std::string> stretched_kit_for(const std::string& name, Vec3 by, std::string& why, bool far_end = false, i32 from_x = 0, i32 from_z = 0) {
        // (To a ten-thousandth: sixteenths stay exact, a 4 m wall's cut within half a millimetre.)
        const auto rounded = [](float v) { return std::round(v * 10000.0f) / 10000.0f; };
        by = {rounded(by.x), rounded(by.y), rounded(by.z)};
        if (by.x <= 0.0f || by.y <= 0.0f || by.z <= 0.0f) {
            why = "a piece cut to nothing";
            return std::nullopt;
        }
        char tail[64];
        const char* const end_of_row = far_end ? " far" : "";
        if (by.y == 1.0f && by.z == 1.0f) std::snprintf(tail, sizeof tail, " cut %.4f%s", static_cast<double>(by.x), end_of_row);
        else std::snprintf(tail, sizeof tail, " cut %.4f %.4f %.4f%s", static_cast<double>(by.x), static_cast<double>(by.y), static_cast<double>(by.z), end_of_row);
        // (Where in its tile it begins, millimetres: PiecePlace::from_x.)
        if (from_x != 0 || from_z != 0) std::snprintf(tail, sizeof tail, " cut %.4f %.4f %.4f at %d %d", static_cast<double>(by.x), static_cast<double>(by.y), static_cast<double>(by.z), from_x, from_z);
        const std::string cut_name = clipped(name, world::k_max_name_bytes - std::strlen(tail)) + tail;
        if (const auto done = cuts_done.find(cut_name); done != cuts_done.end()) return done->second;
        if (name.empty() || cuts_waiting.contains(cut_name)) return std::string(); // (its files are on their way)
        const world::Kit* source = state.scene.find_kit(name);
        if (source == nullptr) {
            const auto m = std::find_if(made.begin(), made.end(), [&](const world::Kit& k) { return k.name == name; });
            if (m != made.end()) source = &*m;
        }
        if (source == nullptr) {
            why = "no kit \"" + name + "\"";
            return std::nullopt;
        }
        // (The shards its windows were given, shatter_glass_by_default, are of its own size: the cut one gets its own.)
        // While the game runs nothing cuts them (shatter_glass_by_default), so it takes these, as long as it is.
        const bool running = (state.play != nullptr && state.play->playing()) || (state.physics != nullptr && state.physics->simulating());
        const world::Kit plain = running ? *source : without_shards(*source);
        source = &plain;
        world::Kit cut = plain;
        cut.name = cut_name;
        // (Pieces drawn by a mesh stretched with its picture kept, in place of the scaled ones in `cut`.)
        std::vector<std::pair<usize, world::KitPiece>> with_picture;
        for (world::KitPiece& p : cut.pieces) {
            p.transform.position = {p.transform.position.x * static_cast<double>(by.x), p.transform.position.y * static_cast<double>(by.y),
                                    p.transform.position.z * static_cast<double>(by.z)};
            const Vec3 axes[3] = {rotate(p.transform.rotation, Vec3{1.0f, 0.0f, 0.0f}), rotate(p.transform.rotation, Vec3{0.0f, 1.0f, 0.0f}),
                                  rotate(p.transform.rotation, Vec3{0.0f, 0.0f, 1.0f})};
            scale_along(p.transform, by);
            const DVec3 was = source->pieces[static_cast<usize>(&p - cut.pieces.data())].transform.position;
            // A file's mesh that carries a picture is stretched with the picture kept its size (a mesh of its
            // own, not a scale, which would squeeze the picture with it): the whole look of a piece, what is
            // drawn of it until it breaks. (Its pieces cut to break are scaled as before: MeshLibrary stretches
            // no cut piece.)
            const world::KitPiece& before = source->pieces[static_cast<usize>(&p - cut.pieces.data())];
            const Vec3 factors{p.transform.scale.x / before.transform.scale.x, p.transform.scale.y / before.transform.scale.y, p.transform.scale.z / before.transform.scale.z};
            const auto in_range = [](float f) { return std::isfinite(f) && f >= 0.0001f && f <= 10000.0f; };
            const bool of_file = p.shape == world::Shape::mesh && !p.mesh.empty() && p.mesh[0] != '@' && p.mesh.find('#') == std::string::npos && !MeshLibrary::is_assembly_file(p.mesh);
            if (of_file && state.meshes != nullptr && in_range(factors.x) && in_range(factors.y) && in_range(factors.z) &&
                (std::abs(factors.x - 1.0f) > 1e-4f || std::abs(factors.y - 1.0f) > 1e-4f || std::abs(factors.z - 1.0f) > 1e-4f)) {
                const MeshLibrary::Mesh* file = state.meshes->find(p.mesh);
                if (file != nullptr && file->has_uvs && file->skinned == nullptr) {
                    // (What the kit's own origin shows stays: the point of the mesh that lies there.)
                    const Vec3 to_origin = rotate(conjugate(before.transform.rotation), Vec3{static_cast<float>(-before.transform.position.x), static_cast<float>(-before.transform.position.y),
                                                                                           static_cast<float>(-before.transform.position.z)});
                    Vec3 about{to_origin.x / before.transform.scale.x, to_origin.y / before.transform.scale.y, to_origin.z / before.transform.scale.z};
                    if (from_x != 0 || from_z != 0) {
                        // (What is shown moved along by `on`: stretched by f about a, a point shows what lay a (1 - f) + f p from the
                        // mesh's origin, so a moves by on / (1 - f).)
                        const Vec3 on = rotate(conjugate(before.transform.rotation), Vec3{static_cast<float>(from_x) * 0.001f, 0.0f, static_cast<float>(from_z) * 0.001f});
                        const auto moved = [](float a, float by_this, float scale, float f) { return std::abs(f - 1.0f) > 1e-4f ? a + by_this / scale / (1.0f - f) : a; };
                        about = {moved(about.x, on.x, before.transform.scale.x, factors.x), moved(about.y, on.y, before.transform.scale.y, factors.y),
                                 moved(about.z, on.z, before.transform.scale.z, factors.z)};
                    }
                    const std::optional<std::string> stretched = MeshLibrary::stretched_path(p.mesh, factors, about);
                    if (stretched && stretched->size() <= world::k_max_mesh_path_bytes) {
                        world::KitPiece kept = p;
                        kept.mesh = *stretched;
                        for (Vec3& point : kept.hull) point = {point.x * factors.x, point.y * factors.y, point.z * factors.z};
                        kept.transform.scale = before.transform.scale;
                        with_picture.emplace_back(static_cast<usize>(&p - cut.pieces.data()), std::move(kept));
                    }
                }
                continue;
            }
            // A wedge that maps its picture by the metre is made at its new size, not scaled to it (scaled, its
            // picture would stretch with it): the same picture a metre, starting where its new place in the kit
            // puts it (the kit's picture stays where it was at the kit's origin).
            std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh);
            if (!wedge || !wedge->mapped) continue;
            const Vec3 scale = p.transform.scale;
            // (Its place as its own x and y count it, before and now: quarter turns, so each is one of the kit's axes.)
            const auto own = [&](const DVec3& at, const Vec3& axis) {
                return at.x * static_cast<double>(axis.x) + at.y * static_cast<double>(axis.y) + at.z * static_cast<double>(axis.z);
            };
            const double dx = own(p.transform.position, axes[0]) - own(was, axes[0]);
            const double dy = own(p.transform.position, axes[1]) - own(was, axes[1]);
            wedge->uv[2] += wedge->uv[0] * dx + wedge->uv[1] * dy;
            wedge->uv[5] += wedge->uv[3] * dx + wedge->uv[4] * dy;
            if (far_end) {
                // The picture as it lies over the kit's x and z, turned a quarter and moved a module: what the
                // near end shows at (x, z) the far end shows at (-z - width, x), so both lie as the slabs between.
                const double j[2][2] = {{static_cast<double>(axes[0].x), static_cast<double>(axes[1].x)}, {static_cast<double>(axes[0].z), static_cast<double>(axes[1].z)}};
                if (std::abs(std::abs(j[0][0] * j[1][1] - j[0][1] * j[1][0]) - 1.0) < 1e-3) {
                    const double x0 = p.transform.position.x, z0 = p.transform.position.z;
                    for (const usize row : {usize{0}, usize{3}}) {
                        const double l0 = wedge->uv[row], l1 = wedge->uv[row + 1];
                        const double a0 = l0 * j[0][0] + l1 * j[0][1], a1 = l0 * j[1][0] + l1 * j[1][1]; // over the kit's x and z
                        const double b0 = a1, b1 = -a0;                                                 // turned
                        const double at_origin = wedge->uv[row + 2] - (a0 * x0 + a1 * z0);
                        wedge->uv[row] = b0 * j[0][0] + b1 * j[1][0];
                        wedge->uv[row + 1] = b0 * j[0][1] + b1 * j[1][1];
                        wedge->uv[row + 2] = b0 * x0 + b1 * z0 - a0 * static_cast<double>(set.width) + at_origin;
                    }
                }
            }
            // (Its width never short of its place: a millimetre's rounding overlaps the next, it leaves no gap.)
            wedge->width = std::ceil(wedge->width * scale.x * 1000.0f - 0.01f) * 0.001f;
            wedge->from *= scale.y;
            wedge->to *= scale.y;
            wedge->depth *= scale.z;
            p.mesh = MeshLibrary::wedge_path(*wedge);
            for (Vec3& point : p.hull) point = {point.x * scale.x, point.y * scale.y, point.z * scale.z};
            p.transform.scale = {1.0f, 1.0f, 1.0f};
            // (Made now, playing too: no file is read for it, and nothing else would make it.)
            if (state.meshes != nullptr) (void)state.meshes->load(p.mesh);
        }
        // The kit both ways: its file pieces scaled to the cut (as every cut was made before pictures were kept,
        // and is still while playing, when no mesh is made), and with those pieces stretched by name.
        const world::Kit scaled = cut;
        for (auto& [index, piece] : with_picture) cut.pieces[index] = piece;
        // The other ways it breaks (Kit::other_cuts), cut to the same length.
        if (!plain.other_cuts.empty()) {
            std::vector<world::Kit> ways(plain.other_cuts.begin(), plain.other_cuts.end());
            for (world::Kit& way : ways) {
                for (usize i = 0; i < way.pieces.size(); ++i) {
                    world::KitPiece& p = way.pieces[i];
                    if (i < plain.pieces.size() && p == plain.pieces[i]) { // (what they share, the whole look)
                        p = cut.pieces[i];
                        continue;
                    }
                    p.transform.position = {p.transform.position.x * static_cast<double>(by.x), p.transform.position.y * static_cast<double>(by.y),
                                            p.transform.position.z * static_cast<double>(by.z)};
                    scale_along(p.transform, by);
                }
            }
            cut.other_cuts.set(std::move(ways));
            world::match_cuts(cut);
        }
        const auto same = [](const world::Kit& there, world::Kit like) {
            // (By its own pieces: how its windows shatter and in what other ways it breaks is made from them.)
            world::Kit had = without_shards(there);
            like = without_shards(like);
            had.other_cuts = like.other_cuts = {};
            had.in_turn = like.in_turn;
            had.cuts = like.cuts;
            // (Its pieces' places to a tenth of a millimetre: a kit cut again from its file anew was placed
            // by another sum.)
            if (like.pieces.size() == had.pieces.size()) {
                for (usize i = 0; i < like.pieces.size(); ++i) {
                    const DVec3 off = like.pieces[i].transform.position - had.pieces[i].transform.position;
                    if (std::abs(off.x) < 1e-4 && std::abs(off.y) < 1e-4 && std::abs(off.z) < 1e-4) {
                        like.pieces[i].transform.position = had.pieces[i].transform.position;
                    }
                }
            }
            return had == like;
        };
        // (One a scene made before holds its pieces scaled: it stands as it is, its buildings with it. One cut from the kit
        // as it was before, its set's module since changed, stays what stands with it: this one is numbered "(2)" up.)
        const world::Kit* had = nullptr;
        for (usize number = 1;; ++number) {
            if (number > 99) {
                why = "a kit named \"" + cut_name + "\" is something else: rename it";
                return std::nullopt;
            }
            if (number > 1) {
                const std::string digits = " (" + std::to_string(number) + ")";
                cut.name = clipped(name, world::k_max_name_bytes - std::strlen(tail) - digits.size()) + tail + digits;
            }
            had = state.scene.find_kit(cut.name);
            if (had == nullptr) {
                const auto m = std::find_if(made.begin(), made.end(), [&](const world::Kit& k) { return k.name == cut.name; });
                if (m != made.end()) had = &*m;
            }
            if (had == nullptr) break;
            world::Kit like = cut, like_scaled = scaled;
            like_scaled.name = cut.name;
            if (same(*had, like) || same(*had, like_scaled)) break;
        }
        const std::string kit_name = cut.name;
        if (had == nullptr) {
            // The stretched meshes now, while editing (a file is read for them); playing, or where one cannot
            // be made, the piece is scaled.
            const bool editing = state.meshes != nullptr && (state.play == nullptr || !state.play->playing());
            const bool later = fetch != nullptr && fetch->later;
            bool all_there = true;
            for (const auto& [index, piece] : with_picture) {
                if (!later) break;
                const MeshLibrary::Loaded l = fetch->load(piece.mesh);
                all_there = all_there && (l.mesh != nullptr || !l.error.empty());
            }
            if (!all_there) {
                cuts_waiting.insert(cut_name);
                return std::string();
            }
            for (const auto& [index, piece] : with_picture) {
                MeshLibrary::Loaded made_mesh;
                if (later) {
                    made_mesh = fetch->load(piece.mesh);
                } else if (editing) {
                    made_mesh = state.meshes->load(piece.mesh);
                    any_cut = true; // (the file's kept copy is let go with the maker)
                } else if (state.meshes != nullptr) {
                    made_mesh.mesh = state.meshes->find(piece.mesh);
                }
                if (made_mesh.mesh == nullptr) {
                    if (editing) log_warning("editor", "building piece " + scaled.pieces[index].mesh + " is scaled to its cut, its picture with it: " + made_mesh.error);
                    cut.pieces[index] = scaled.pieces[index];
                }
            }
            made.push_back(std::move(cut));
        }
        cuts_done.emplace(cut_name, kit_name);
        return kit_name;
    }
};

// The size of the tile the set's roofs are laid with: its own (its box: x across, z down the slope, a quarter of it under
// the next row), else a made one.
RoofTile tile_of(EditorState& state, const BuildingSet& set, Fetch& fetch) {
    RoofTile out;
    for (const BuildingPiece& p : set.pieces) {
        if (p.role != BuildingRole::roof_tile || p.mesh.empty() || state.meshes == nullptr) continue;
        const MeshLibrary::Loaded m = fetch.load(p.mesh);
        if (m.mesh == nullptr) break;
        const Vec3 size = m.mesh->box_max - m.mesh->box_min;
        if (size.x < 0.01f || size.z < 0.01f) break;
        out.cover = static_cast<double>(size.x);
        out.exposure = static_cast<double>(size.z) * 0.76;
        out.lap = static_cast<double>(size.z) * 0.24;
        out.thick = static_cast<double>(std::max(size.y, 0.002f));
        out.triangles = std::max<usize>(1, m.mesh->triangles);
        out.of_file = true;
        break;
    }
    return out;
}

// Puts down `places` from the set named `set_name` as one undo step (place_building_pieces).
// The pieces' entities and the kits made for them, not in the scene yet (ok with nothing to say; or why not, or what
// they wait for).
CommandResult make_pieces(EditorState& state, const std::string& set_name, std::span<const PiecePlace> places, Fetch& fetch,
                          std::vector<world::Entity>& placed, std::vector<world::Kit>& kits) {
         const auto found = std::find_if(state.scene.building_sets.begin(), state.scene.building_sets.end(),
                                         [&](const BuildingSet& s) { return s.name == set_name; });
         if (found == state.scene.building_sets.end()) return CommandResult::failure("no building set named \"" + set_name + "\"");
         const BuildingSet set = *found;
         std::array<std::vector<const BuildingPiece*>, world::k_building_role_count> of;
         for (usize r = 0; r < of.size(); ++r) of[r] = world::pieces_of(set, static_cast<BuildingRole>(r));
         KitMaker maker{state, set, {}, {}, {}};
         maker.fetch = &fetch;
         const auto kit_for = [&](const BuildingPiece& piece, std::string& why) { return maker.kit_for(piece, why); };
         placed.clear();
         placed.reserve(places.size());
         for (usize index = 0; index < places.size(); ++index) {
             const PiecePlace& place = places[index];
             const auto at_index = [index] { return "pieces[" + std::to_string(index) + "]: "; };
             const BuildingRole role = place.role;
             const std::vector<const BuildingPiece*>& choices = of[static_cast<usize>(role)];
             if (place.laid) {
                 std::string why;
                 const BuildingPiece* const own = choices.empty() ? nullptr : choices[std::min(place.variant.value_or(0), choices.size() - 1)];
                 const std::optional<std::string> kit = maker.tiles_kit_for(own, *place.laid, tile_of(state, set, fetch), why);
                 if (!kit) return CommandResult::failure(at_index() + why);
                 world::Entity e;
                 e.name = std::string(world::to_string(role));
                 e.shape = world::Shape::kit;
                 e.kit = *kit;
                 e.transform.position = place.at;
                 e.transform.rotation = place.turn.value_or(Quat{});
                 placed.push_back(std::move(e));
                 continue;
             }
             if (choices.empty()) {
                 return CommandResult::failure(at_index() + "the set has no " + world::to_string(role) + " piece");
             }
             const DVec3 at = place.at;
             if (place.sawn) {
                 // (A flat roof's: its roof_hip piece, unless its tiles are of a file with a picture: that carries on over it.)
                 const std::vector<const BuildingPiece*>& tiles = of[static_cast<usize>(role == BuildingRole::roof_hip ? BuildingRole::roof : role)];
                 const BuildingPiece* const tile = role == BuildingRole::roof_hip && (tiles.empty() || tiles[0]->mesh.empty()) ? nullptr : pick_variant(tiles, at, static_cast<u64>(role));
                 if (tile != nullptr) {
                     std::string why;
                     const double w = static_cast<double>(set.width);
                     const std::optional<std::string> kit =
                         maker.sawn_kit_for(*tile, *place.sawn, static_cast<double>(place.stretch) * w, static_cast<double>(place.stretch_z) * w, role == BuildingRole::roof_hip, why);
                     if (!kit && !why.empty()) return CommandResult::failure(at_index() + why);
                     if (kit) {
                         world::Entity e;
                         e.name = std::string(world::to_string(role));
                         e.shape = world::Shape::kit;
                         e.kit = *kit;
                         e.transform.position = at;
                         e.transform.rotation = normalize(quat_from_euler({0.0f, place.yaw, 0.0f}));
                         placed.push_back(std::move(e));
                         continue;
                     }
                 }
             }
             const BuildingPiece* piece = nullptr;
             if (place.variant) {
                 const usize v = *place.variant;
                 if (v >= choices.size()) {
                     return CommandResult::failure(at_index() + "the set has " + std::to_string(choices.size()) + " " +
                                                   world::to_string(role) + " pieces (variant 0 to " +
                                                   std::to_string(choices.size() - 1) + ")");
                 }
                 piece = choices[v];
             } else {
                 piece = pick_variant(choices, at, static_cast<u64>(role));
             }
             std::string why;
             const std::optional<std::string> kit = kit_for(*piece, why);
             if (!kit) return CommandResult::failure(at_index() + why);
             world::Entity e;
             e.name = std::string(world::to_string(role));
             e.shape = world::Shape::kit;
             e.kit = *kit;
             e.transform.position = at;
             e.transform.rotation = place.turn ? *place.turn : normalize(quat_from_euler({place.pitch, place.yaw, 0.0f}));
             const Vec3 by{place.stretch, place.stretch_y, place.stretch_z};
             // (A made hip triangle's far end is a kit of its own at any size: its picture lies another way.)
             const bool far_end = place.far_end && role == BuildingRole::roof_hip && piece->mesh.empty();
             if (far_end || std::abs(by.x - 1.0f) > 1e-4f || std::abs(by.y - 1.0f) > 1e-4f || std::abs(by.z - 1.0f) > 1e-4f) {
                 const bool of_file = !piece->mesh.empty();
                 const std::optional<std::string> cut = maker.stretched_kit_for(*kit, by, why, far_end, of_file ? place.from_x : 0, of_file ? place.from_z : 0);
                 if (!cut) return CommandResult::failure(at_index() + why);
                 e.kit = *cut;
             }
             placed.push_back(std::move(e));
         }
         if (CommandResult waits; fetch.holds(waits)) return waits;
         if (state.meshes != nullptr && !maker.to_make.empty()) {
             state.meshes->load_made_all(maker.to_make, edit_jobs(state));
             for (const std::string& mesh : maker.to_make) {
                 if (state.meshes->find(mesh) == nullptr) return CommandResult::failure(state.meshes->load_made(mesh).error);
             }
         }
         kits = std::move(maker.made);
         return CommandResult::success(Json::object());
}

CommandResult place_pieces(EditorState& state, CommandContext& context, const std::string& set_name,
                           std::span<const PiecePlace> places, Fetch& fetch) {
         std::vector<world::Entity> placed;
         std::vector<world::Kit> made;
         if (CommandResult r = make_pieces(state, set_name, places, fetch, placed, made); !r.ok || r.value.contains("loading")) return r;
         Json kits_made = Json::array();
         for (const world::Kit& k : made) {
             kits_made.push_back(k.name);
             state.scene.kits.push_back(k);
         }
         auto ids = std::make_shared<std::vector<world::EntityId>>();
         ids->reserve(placed.size());
         Json ids_json = Json::array();
         for (world::Entity& e : placed) {
             const world::EntityId id = state.scene.add(std::move(e));
             if (id == 0) {
                 state.scene.remove_many(*ids);
                 state.scene.kits.resize(state.scene.kits.size() - made.size());
                 return CommandResult::failure("no entity ids left");
             }
             ids->push_back(id);
             ids_json.push_back(id);
         }
         // (Undo keeps what it takes away, for redo; nothing is copied while the step stands.)
         auto removed = std::make_shared<std::vector<world::Scene::Removed>>();
         auto kits = std::make_shared<std::vector<world::Kit>>(std::move(made));
         context.record(scene_change(
             state,
             [&state, ids, kits, removed] {
                 *removed = state.scene.remove_many(*ids);
                 for (const world::Kit& k : *kits) {
                     const auto at = std::find_if(state.scene.kits.begin(), state.scene.kits.end(),
                                                  [&](const world::Kit& had) { return had.name == k.name; });
                     if (at != state.scene.kits.end()) state.scene.kits.erase(at);
                 }
                 if (state.scene.find(state.selected) == nullptr) state.selected = 0;
             },
             [&state, kits, removed] {
                 for (const world::Kit& k : *kits) {
                     if (state.scene.find_kit(k.name) == nullptr) state.scene.kits.push_back(k);
                 }
                 state.scene.restore_many(std::move(*removed));
                 removed->clear();
             }));
         return CommandResult::success({{"ids", std::move(ids_json)}, {"kits_made", std::move(kits_made)}});
}

} // namespace

const std::vector<const BuildingPiece*>& PieceLookup::pieces_for(const BuildingSet& set, BuildingRole role) {
    const auto key = std::make_pair(&set, role);
    auto at = m_pieces.find(key);
    if (at == m_pieces.end()) at = m_pieces.emplace(key, world::pieces_of(set, role)).first;
    return at->second;
}

namespace {

// The set piece whose kit is `base`: a set's own kit by name, a mesh piece's by its file and the name placing
// gives it ("<set>: <role> <file>", maybe numbered). Several (one kit for two roles): the one whose role the
// thing is named after, else the first.
std::optional<PlacedPiece> find_piece(const world::Scene& scene, PieceLookup& lookup, const std::string& base, const std::string& mesh,
                                      const std::string& named) {
    std::optional<PlacedPiece> first;
    for (const BuildingSet& set : scene.building_sets) {
        for (usize r = 0; r < world::k_building_role_count; ++r) {
            const auto role = static_cast<BuildingRole>(r);
            const std::vector<const BuildingPiece*>& choices = lookup.pieces_for(set, role);
            for (usize v = 0; v < choices.size(); ++v) {
                const BuildingPiece& p = *choices[v];
                // (After a file's name only a number: with " cut ..." it is a cut of that kit, not the piece whole.)
                const auto named_for = [&](const std::string& name) {
                    if (!base.starts_with(name)) return false;
                    const std::string_view rest = std::string_view(base).substr(name.size());
                    return rest.empty() || (rest.size() > 1 && rest[0] == ' ' && rest.find_first_not_of("0123456789", 1) == std::string_view::npos);
                };
                const bool same = !p.kit.empty() ? p.kit == base
                                                 : !mesh.empty() && p.mesh == mesh &&
                                                       named_for(kit_name(set.name, std::string(world::to_string(role)) + " " + stem_of(p.mesh)));
                if (!same) continue;
                const PlacedPiece of{&set, role, v, {1.0f, 1.0f, 1.0f}};
                if (named == world::to_string(role)) return of;
                if (!first) first = of;
            }
        }
    }
    return first;
}

} // namespace

bool stairs_have_landings(const world::Scene& scene, const BuildingSet& set) {
    const std::string name = kit_name(set.name, world::to_string(BuildingRole::stairs));
    const bool own = std::any_of(set.pieces.begin(), set.pieces.end(), [&](const BuildingPiece& p) {
        return p.role == BuildingRole::stairs && p.mesh.empty() && p.kit == name;
    });
    // (Every stairs piece of the set: a flight of another kind among them would stand wrong.)
    const bool only = std::all_of(set.pieces.begin(), set.pieces.end(), [&](const BuildingPiece& p) {
        return p.role != BuildingRole::stairs || (p.mesh.empty() && p.kit == name);
    });
    const world::Kit* kit = own && only ? scene.find_kit(name) : nullptr;
    return kit != nullptr && std::any_of(kit->pieces.begin(), kit->pieces.end(), [](const world::KitPiece& p) { return p.name == k_landing; });
}

namespace {
// A cut of a piece's kit, read back from its name only when that names itself again.
std::optional<PlacedPiece> cut_piece_of(const world::Scene& scene, PieceLookup& l, const world::Entity& e, const std::string& mesh) {
    std::optional<PlacedPiece> of;
    const usize at = e.kit.rfind(" cut ");
    if (at == std::string::npos) return std::nullopt;
    const std::string base = e.kit.substr(0, at);
    // (Less the number of one cut beside an older kit's: "... cut 0.5000 (2)".)
    std::string cut_kit = e.kit;
    if (const usize open = cut_kit.rfind(" ("); open != std::string::npos && open > at && cut_kit.back() == ')' && open + 3 < cut_kit.size() &&
                                                std::all_of(cut_kit.begin() + static_cast<std::ptrdiff_t>(open) + 2, cut_kit.end() - 1, [](char c) { return c >= '0' && c <= '9'; })) {
        cut_kit.resize(open);
    }
    const char* tail = cut_kit.c_str() + at + 5;
    // One factor or three, spaced, and nothing after but a hip's " far" (the round trip below checks the spelling).
    float x = 0.0f, y = 1.0f, z = 1.0f;
    const bool far_end = cut_kit.ends_with(" far");
    const char* end = cut_kit.c_str() + cut_kit.size() - (far_end ? 4 : 0);
    // (And where in its tile it begins, " at 1250 0", each under a module's millimetres.)
    i32 from[2] = {0, 0};
    if (const usize begins = cut_kit.rfind(" at "); begins != std::string::npos && begins > at && !far_end) {
        const char* number = cut_kit.c_str() + begins + 4;
        for (i32& v : from) {
            const auto [next, error] = std::from_chars(number, end, v);
            if (error != std::errc() || v < 0) return std::nullopt;
            number = next < end && *next == ' ' ? next + 1 : next;
        }
        if (cut_kit.substr(begins) != " at " + std::to_string(from[0]) + " " + std::to_string(from[1])) return std::nullopt;
        end = cut_kit.c_str() + begins;
    }
    int n = 0;
    const char* at_number = tail;
    for (float* v : {&x, &y, &z}) {
        if (at_number >= end) break;
        const auto [next, error] = std::from_chars(at_number, end, *v);
        if (error != std::errc()) return std::nullopt;
        ++n;
        at_number = next < end && *next == ' ' ? next + 1 : next;
        if (next == end) break;
    }
    if (at_number != end || (n != 1 && n != 3)) return std::nullopt;
    // (Three decimals: a scene saved before cuts had four.)
    const auto spelled = [&](int decimals) {
        char again[64];
        if (n == 1) std::snprintf(again, sizeof again, " cut %.*f", decimals, static_cast<double>(x));
        else std::snprintf(again, sizeof again, " cut %.*f %.*f %.*f", decimals, static_cast<double>(x), decimals, static_cast<double>(y), decimals, static_cast<double>(z));
        return std::string_view(tail - 5, static_cast<usize>(end - (tail - 5))) == again;
    };
    if (!spelled(4) && !spelled(3)) return std::nullopt;
    of = find_piece(scene, l, base, mesh, e.name);
    if (of) of->by = {x, y, z}, of->far_end = far_end, of->from_x = from[0], of->from_z = from[1];
    return of;
}
} // namespace

std::optional<PlacedPiece> building_piece_of(const world::Scene& scene, const world::Entity& e, PieceLookup* lookup) {
    if (e.shape != world::Shape::kit || scene.building_sets.empty()) return std::nullopt;
    if (sawn_kit(e.kit)) return std::nullopt; // (a tile's triangle: no whole piece takes its place)
    PieceLookup own;
    PieceLookup& l = lookup != nullptr ? *lookup : own;
    const world::Kit* kit = scene.find_kit(e.kit);
    // (A cut kit is a copy: its mesh is the piece's. One cut to break names the file in its whole piece.)
    std::string mesh = kit != nullptr && !kit->pieces.empty() && (kit->pieces.size() == 1 || kit->pieces[0].whole) ? kit->pieces[0].mesh : std::string();
    // (A cut piece's whole look stretched with its picture kept is the piece's file.)
    if (const std::optional<MeshLibrary::Stretched> stretched = MeshLibrary::stretched_name(mesh)) mesh = stretched->mesh;
    // The whole name first; else a cut of a piece's kit.
    std::optional<PlacedPiece> of = find_piece(scene, l, e.kit, mesh, e.name);
    if (of) return of;
    // (Bent to its roof, or a section of tiles: what it was made of.)
    if (std::string base; made_for_a_roof(e.kit, &base)) {
        if ((of = find_piece(scene, l, base, mesh, e.name))) return of;
        if (base.find(" cut ") == std::string::npos) return std::nullopt;
        world::Entity cut = e;
        cut.kit = base;
        if (kit == nullptr || scene.find_kit(base) != nullptr) return building_piece_of(scene, cut, lookup);
        // (The cut it was bent from is not in the scene: read by its name and the bent one's mesh.)
        return cut_piece_of(scene, l, cut, mesh);
    }
    return cut_piece_of(scene, l, e, mesh);
}

namespace {

// A piece of a building set, or a section of the tiles made for one without a tile of its own (a grey box).
bool of_a_set(const world::Scene& scene, const world::Entity& e, PieceLookup& lookup) {
    if (building_piece_of(scene, e, &lookup)) return true;
    std::string base;
    return e.shape == world::Shape::kit && made_for_a_roof(e.kit, &base) &&
           std::any_of(scene.building_sets.begin(), scene.building_sets.end(), [&](const BuildingSet& s) {
               return kit_name(s.name, "tiles") == base || base.starts_with(kit_name(s.name, "floor")) || base.starts_with(kit_name(s.name, "roof")) ||
                      std::any_of(s.pieces.begin(), s.pieces.end(), [&](const BuildingPiece& p) { return !p.kit.empty() && p.kit == base; });
           });
}

// Every piece of a building set that touches `first`, or one that does, and so on: the building it is part of (`first` too).
// (By their boxes, turned as they stand, a hand's width apart at most: what a set snaps together touches.)
// `unseen`: how many of the scene's have no box yet, their mesh files still on their way: they may be of it.
std::vector<world::EntityId> touching_pieces(const EditorState& state, const world::Entity& first, PieceLookup& lookup, usize& unseen) {
    constexpr double k_cell = 8.0, k_near = 0.1;
    struct Piece {
        world::EntityId id;
        WorldBox box;
        DVec3 middle;
        Vec3 axes[3]; // its own box's, each half as long as it is
        bool taken = false;
    };
    std::vector<Piece> pieces;
    KitBoxes kits;
    std::unordered_map<std::string, bool> known; // (thousands of placements share a few kits)
    usize start = 0;
    for (const world::Entity& e : state.scene.entities()) {
        if (e.shape != world::Shape::kit) continue;
        const auto [is, added] = known.try_emplace(e.kit + '\n' + e.name, false);
        if (added) is->second = of_a_set(state.scene, e, lookup);
        if (!is->second && e.id != first.id) continue;
        const std::optional<WorldBox> box = entity_box(state.scene, state.meshes, e, &kits);
        if (!box) {
            ++unseen;
            continue;
        }
        if (e.id == first.id) start = pieces.size();
        Piece piece{e.id, *box, (box->lo + box->hi) * 0.5, {}};
        if (const auto own = kits.find(e.kit); own != kits.end() && own->second) {
            const Vec3 lo = own->second->first, hi = own->second->second;
            const Vec3 half = (hi - lo) * 0.5f, mid = (hi + lo) * 0.5f, s = e.transform.scale;
            const Vec3 off = rotate(e.transform.rotation, Vec3{mid.x * s.x, mid.y * s.y, mid.z * s.z});
            piece.middle = e.transform.position + DVec3{off.x, off.y, off.z};
            piece.axes[0] = rotate(e.transform.rotation, Vec3{half.x * s.x, 0.0f, 0.0f});
            piece.axes[1] = rotate(e.transform.rotation, Vec3{0.0f, half.y * s.y, 0.0f});
            piece.axes[2] = rotate(e.transform.rotation, Vec3{0.0f, 0.0f, half.z * s.z});
        }
        pieces.push_back(piece);
    }
    if (pieces.empty() || pieces[start].id != first.id) return {first.id}; // (its mesh is not here: no box)
    const auto cells_of = [&](const WorldBox& b, auto&& each) {
        const auto at = [](double v) { return static_cast<i64>(std::floor(v / k_cell)); };
        for (i64 x = at(b.lo.x - k_near); x <= at(b.hi.x + k_near); ++x) {
            for (i64 z = at(b.lo.z - k_near); z <= at(b.hi.z + k_near); ++z) each(std::pair(x, z));
        }
    };
    std::map<std::pair<i64, i64>, std::vector<usize>> grid;
    for (usize i = 0; i < pieces.size(); ++i) cells_of(pieces[i].box, [&](const std::pair<i64, i64>& c) { grid[c].push_back(i); });
    // Apart along one of the first's own ways (seen along each, the other's box is as wide as its three sides are together).
    const auto beyond = [](const Piece& a, const Piece& b) {
        const DVec3 to = b.middle - a.middle;
        for (const Vec3& axis : a.axes) {
            const float half = length(axis);
            if (half < 1e-6f) continue;
            const Vec3 way = axis * (1.0f / half);
            const double gap = std::abs(to.x * double{way.x} + to.y * double{way.y} + to.z * double{way.z});
            double reach = half;
            for (const Vec3& other : b.axes) reach += std::abs(dot(other, way));
            if (gap - reach > k_near) return true;
        }
        return false;
    };
    std::vector<usize> found{start};
    pieces[start].taken = true;
    for (usize next = 0; next < found.size(); ++next) {
        const Piece from = pieces[found[next]];
        const WorldBox& a = from.box;
        cells_of(a, [&](const std::pair<i64, i64>& c) {
            for (const usize k : grid[c]) {
                Piece& p = pieces[k];
                const auto apart = [](double alo, double ahi, double blo, double bhi) { return std::max(blo - ahi, alo - bhi) > k_near; };
                if (p.taken || apart(a.lo.x, a.hi.x, p.box.lo.x, p.box.hi.x) || apart(a.lo.y, a.hi.y, p.box.lo.y, p.box.hi.y) ||
                    apart(a.lo.z, a.hi.z, p.box.lo.z, p.box.hi.z) || beyond(from, p) || beyond(p, from)) {
                    continue;
                }
                p.taken = true;
                found.push_back(k);
            }
        });
    }
    std::vector<world::EntityId> ids;
    ids.reserve(found.size());
    for (const usize k : found) ids.push_back(pieces[k].id);
    return ids;
}

// The map of `file`'s face as its role fits it, by least squares over that face's corners (exact for a picture
// laid flat on it, as modular pieces' are): the face of its busiest material (the look the made pieces take) that
// looks one way, the side with more of it (a wall's two sides are often mapped apart, the far one mirrored). None
// for a file without uvs, one piece of a file ("file|node": its frame is its own), a face with no picture to
// speak of, or one the picture does not lie flat on (the fit would be a picture of no size the file shows).
std::optional<PictureMap> picture_map_of(const std::string& file, BuildingRole role, const world::Transform& fit) {
    if (file.find('|') != std::string::npos) return std::nullopt;
    const std::filesystem::path path = path_from_utf8(file);
    const geometry::ImportResult read = geometry::is_fbx_path(path) ? geometry::import_fbx_file(path) : geometry::import_gltf_file(path);
    if (!read.ok() || !read.has_uvs) return std::nullopt;
    const bool flat = role == BuildingRole::roof || role == BuildingRole::floor; // (its face looks up; a wall's along its thickness, z as fitted)
    const usize triangles = read.mesh.indices.size() / 3;
    std::vector<usize> of_material;
    for (usize t = 0; t < triangles; ++t) {
        const usize m = t < read.triangle_materials.size() ? read.triangle_materials[t] : 0;
        if (m >= of_material.size()) of_material.resize(m + 1, 0);
        ++of_material[m];
    }
    if (of_material.empty()) return std::nullopt;
    const usize busiest = static_cast<usize>(std::max_element(of_material.begin(), of_material.end()) - of_material.begin());
    struct Corner {
        double p, q, u, v;
    };
    // Its corners by the way their triangle looks: [0] along the face's normal, [1] against it, [2] any other way.
    std::vector<Corner> corners[3];
    double area[3] = {};
    for (usize t = 0; t < triangles; ++t) {
        if ((t < read.triangle_materials.size() ? read.triangle_materials[t] : 0) != busiest) continue;
        Vec3 at[3];
        bool whole = true;
        for (usize k = 0; k < 3; ++k) {
            const u32 index = read.mesh.indices[t * 3 + k];
            if (index >= read.mesh.vertices.size()) {
                whole = false;
                break;
            }
            at[k] = rotate(fit.rotation, read.mesh.vertices[index].position);
        }
        if (!whole) continue;
        const Vec3 across = cross(at[1] - at[0], at[2] - at[0]);
        const float size = length(across);
        if (!(size > 1e-12f)) continue;
        const float facing = (flat ? across.y : across.z) / size;
        const usize side = facing > 0.9f ? 0 : facing < -0.9f ? 1 : 2;
        area[side] += static_cast<double>(size);
        for (usize k = 0; k < 3; ++k) {
            const geometry::Vertex& v = read.mesh.vertices[read.mesh.indices[t * 3 + k]];
            const double p = static_cast<double>(at[k].x) + fit.position.x;
            const double q = flat ? static_cast<double>(at[k].z) + fit.position.z : static_cast<double>(at[k].y) + fit.position.y;
            corners[side].push_back({p, q, static_cast<double>(v.uv.u), static_cast<double>(v.uv.v)});
        }
    }
    const std::vector<Corner>& face = area[0] <= 0.0 && area[1] <= 0.0 ? corners[2] : area[0] >= area[1] ? corners[0] : corners[1];
    if (face.size() < 3) return std::nullopt;
    // (Normal equations of u and v = [p q 1] . x.)
    double sums[6] = {}, us[3] = {}, vs[3] = {};
    for (const Corner& c : face) {
        sums[0] += c.p * c.p, sums[1] += c.p * c.q, sums[2] += c.p, sums[3] += c.q * c.q, sums[4] += c.q, sums[5] += 1.0;
        us[0] += c.p * c.u, us[1] += c.q * c.u, us[2] += c.u;
        vs[0] += c.p * c.v, vs[1] += c.q * c.v, vs[2] += c.v;
    }
    const std::array<std::array<double, 3>, 3> m{{{sums[0], sums[1], sums[2]}, {sums[1], sums[3], sums[4]}, {sums[2], sums[4], sums[5]}}};
    const auto det3 = [](const std::array<std::array<double, 3>, 3>& x) {
        return x[0][0] * (x[1][1] * x[2][2] - x[1][2] * x[2][1]) - x[0][1] * (x[1][0] * x[2][2] - x[1][2] * x[2][0]) +
               x[0][2] * (x[1][0] * x[2][1] - x[1][1] * x[2][0]);
    };
    const double det = det3(m);
    if (!(std::abs(det) > 1e-9)) return std::nullopt; // (its corners in a line)
    const auto solve = [&](const double rhs[3], double out[3]) {
        for (usize col = 0; col < 3; ++col) {
            std::array<std::array<double, 3>, 3> with = m;
            for (usize i = 0; i < 3; ++i) with[i][col] = rhs[i];
            out[col] = det3(with) / det;
        }
    };
    double u[3], v[3];
    solve(us, u);
    solve(vs, v);
    for (usize i = 0; i < 3; ++i) {
        if (!std::isfinite(u[i]) || !std::isfinite(v[i])) return std::nullopt;
    }
    // (A picture that does not change across the face is no map: every corner one spot of it.)
    if (std::abs(u[0] * v[1] - u[1] * v[0]) < 1e-8) return std::nullopt;
    // (Not laid flat, an atlas or a face unwrapped in parts: off by more than a hundredth of a repeat.)
    double off = 0.0;
    for (const Corner& c : face) {
        const double du = u[0] * c.p + u[1] * c.q + u[2] - c.u, dv = v[0] * c.p + v[1] * c.q + v[2] - c.v;
        off += du * du + dv * dv;
    }
    if (!(std::sqrt(off / static_cast<double>(face.size())) < 0.01)) return std::nullopt;
    return PictureMap{u[0], u[1], u[2], v[0], v[1], v[2]};
}

// Gives a made kit's wedges the picture `map` lays over the kit's own plane (a gable's: x along and y up; a hip
// triangle's: x and z), so they show it at its size and carry on from one another.
void map_wedges(world::Kit& kit, const PictureMap& map, bool flat) {
    for (world::KitPiece& p : kit.pieces) {
        std::optional<MeshLibrary::Wedge> wedge = MeshLibrary::wedge_size(p.mesh);
        if (!wedge) continue;
        // The kit's plane coordinates of the wedge's origin and of a metre along its own x and y.
        const auto plane = [&](const Vec3& local) {
            const Vec3 at = rotate(p.transform.rotation, Vec3{local.x * p.transform.scale.x, local.y * p.transform.scale.y, local.z * p.transform.scale.z});
            const double x = p.transform.position.x + static_cast<double>(at.x);
            const double y = (flat ? p.transform.position.z : p.transform.position.y) + static_cast<double>(flat ? at.z : at.y);
            return std::pair<double, double>{x, y};
        };
        const auto [x0, y0] = plane({0.0f, 0.0f, 0.0f});
        const auto [x1, y1] = plane({1.0f, 0.0f, 0.0f});
        const auto [x2, y2] = plane({0.0f, 1.0f, 0.0f});
        const auto u = [&](double x, double y) { return map.a * x + map.b * y + map.c; };
        const auto v = [&](double x, double y) { return map.d * x + map.e * y + map.f; };
        wedge->mapped = true;
        wedge->uv = {u(x1, y1) - u(x0, y0), u(x2, y2) - u(x0, y0), u(x0, y0), v(x1, y1) - v(x0, y0), v(x2, y2) - v(x0, y0), v(x0, y0)};
        p.mesh = MeshLibrary::wedge_path(*wedge);
    }
}

// The pieces made for a set from files: their kits, what the scene had under those names, and what to say.
struct MadePieces {
    std::vector<world::Kit> kits;
    KitsBefore before;
    Json made = Json::array();
    Json not_made = Json::array();
};

bool made_role(BuildingRole role) { return role == BuildingRole::gable || role == BuildingRole::roof_hip; }

// picture_map_of, kept while the file's mesh is the one it was read for. `fetch.later`: read on a thread; not
// there yet, `waits` is set.
std::optional<PictureMap> kept_picture_map(Fetch& fetch, const MeshLibrary::Mesh& mesh, BuildingRole role, const world::Transform& fit, bool& waits) {
    BuildingLoads::Picture& kept = loads_of(fetch.state).pictures[{mesh.path, role}];
    if (kept.serial != mesh.serial) {
        kept = {}; // (one still being read is waited for: rare, and a moment)
        kept.serial = mesh.serial;
        try {
            if (fetch.later) kept.reading = std::async(std::launch::async, [path = mesh.path, role, fit] {
                    defer_this_thread();
                    try {
                        return picture_map_of(path, role, fit);
                    } catch (const std::exception&) {
                        return std::optional<PictureMap>(); // (no memory for it: none)
                    }
                });
        } catch (const std::system_error&) {
            kept.reading = {}; // (no thread to be had: read here)
        }
        if (!kept.reading.valid()) kept.map = picture_map_of(mesh.path, role, fit);
    }
    if (kept.reading.valid()) {
        if (fetch.later && kept.reading.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            waits = true;
            return std::nullopt;
        }
        kept.map = kept.reading.get();
    }
    return kept.map;
}

// Whether `piece` is one made for `set` (make_missing_pieces), not a file's and not a kit given by hand.
bool made_piece(const BuildingSet& set, const BuildingPiece& piece) {
    return made_role(piece.role) && piece.mesh.empty() && piece.kit.starts_with(kit_name(set.name, std::string(world::to_string(piece.role))));
}

// Gives `set` what a roof needs and its files lack: a gable (a true triangle under the slope, where rows of
// wall would leave steps and gaps) and a hip's flat triangle, each the grey box's made kit at the set's module
// and breaking as it does, in the look of its first wall or roof file (its pictures too, at the size and place
// they have on that file where the file maps them flat: picture_map_of). The set's made pieces now (and `existing`'s, the set under the name
// before) are made anew: a kit in use by what stands, or another's under the name, is left as it is and the new
// one numbered on beside it, so nothing placed changes shape and its cut kits stay its own.
void make_missing_pieces(EditorState& state, BuildingSet& set, const BuildingSet* existing, const std::vector<BuildingSet>& sets, MadePieces& out, Fetch& fetch) {
    const bool editing = state.meshes != nullptr && (state.play == nullptr || !state.play->playing());
    struct Was {
        std::string kit;
        float weight = 1.0f;
    };
    std::unordered_map<int, Was> was;
    for (const BuildingSet* from : {existing, static_cast<const BuildingSet*>(&set)}) {
        if (from == nullptr) continue;
        for (const BuildingPiece& p : from->pieces) {
            if (made_piece(*from, p)) was[static_cast<int>(p.role)] = {p.kit, p.weight};
        }
    }
    std::erase_if(set.pieces, [&](const BuildingPiece& p) { return made_piece(set, p); });
    // The hip triangle as thick as the slabs it lies among: the thinnest of the roof files that are laid (without
    // roof pieces of the floor files, which roofs are then laid with). Thicker, its underside would hang below
    // theirs and its side show as a strip along the hips from inside. None of them a file (kits by hand), or
    // taller than half a module (no slab): the walls' thickness.
    double hip_thickness = 0.0;
    if (state.meshes != nullptr) {
        const BuildingRole slab = has_role(set, BuildingRole::roof) ? BuildingRole::roof : BuildingRole::floor;
        const bool weighed = std::any_of(set.pieces.begin(), set.pieces.end(), [&](const BuildingPiece& p) { return p.role == slab && p.weight > 0.0f; });
        for (const BuildingPiece& p : set.pieces) {
            if (p.role != slab || p.mesh.empty() || (weighed && !(p.weight > 0.0f))) continue; // (weighed 0: never laid)
            // (While a game plays no file is read: those in memory.)
            const MeshLibrary::Mesh* mesh = editing ? fetch.load(p.mesh).mesh : state.meshes->find(p.mesh);
            if (mesh == nullptr || !(mesh->box_max.y >= mesh->box_min.y)) continue;
            // (To the wedges' whole millimetres, a sheet with no thickness a centimetre.)
            const double thick = std::max(std::round(static_cast<double>(mesh->box_max.y - mesh->box_min.y) * 1000.0) * 0.001, 0.01);
            if (thick >= static_cast<double>(set.width) * 0.5) continue;
            hip_thickness = hip_thickness > 0.0 ? std::min(hip_thickness, thick) : thick;
        }
    }
    for (auto& [role, kit] : grey_box_kits(set.name, set.width, set.height, set.thickness, false, hip_thickness)) {
        if (!made_role(role) || has_role(set, role)) continue;
        const std::string role_name(world::to_string(role));
        const auto refuse = [&](const std::string& why) { out.not_made.push_back({{"role", role_name}, {"why", why}}); };
        if (set.pieces.size() >= world::k_max_building_pieces) {
            refuse("the set has 512 pieces already");
            continue;
        }
        if (kit.pieces.empty() || kit.pieces.size() > world::k_max_kit_pieces) {
            refuse("the module is too big for a kit's blocks");
            continue;
        }
        kit.breakable = set.breakable;
        const bool roofing = role == BuildingRole::roof_hip;
        std::string failed;
        if (editing) {
            for (const BuildingPiece& p : set.pieces) {
                if (p.mesh.empty() || (roofing ? p.role != BuildingRole::roof : p.role != BuildingRole::wall)) continue;
                const MeshLibrary::Loaded m = fetch.load(p.mesh);
                if (m.mesh == nullptr) continue; // (the next file of the kind)
                const world::Material look = m.mesh->material.value_or(world::Material{});
                for (world::KitPiece& k : kit.pieces) k.material = look;
                // Its picture as the file's lies on it: a gable's carries on up from the wall under it (a
                // storey up the wall's own), a hip triangle's lies as a roof slab's from its low corner.
                if (m.mesh->box_min.x <= m.mesh->box_max.x) {
                    const world::Transform fit = fit_building_piece(p.role, m.mesh->box_min, m.mesh->box_max);
                    bool waits = false;
                    std::optional<PictureMap> map = kept_picture_map(fetch, *m.mesh, p.role, fit, waits);
                    if (waits) fetch.wait_for(p.mesh + " (its picture)");
                    if (map) {
                        if (roofing) {
                            // (The triangle at a row's near end lies half a turn round from the slabs, its
                            // corner on their low edge: what a slab shows at (x, z) it shows at (-x, width - z).)
                            const double w = static_cast<double>(set.width);
                            *map = {-map->a, -map->b, map->c + map->b * w, -map->d, -map->e, map->f + map->e * w};
                        } else {
                            const double h = static_cast<double>(set.height);
                            map->c += map->b * h;
                            map->f += map->e * h;
                        }
                        map_wedges(kit, *map, roofing);
                    }
                }
                break;
            }
            // (Its made meshes now: their boxes are known to snapping and picking at once.)
            for (const world::KitPiece& k : kit.pieces) {
                if (k.mesh.empty() || !failed.empty()) continue;
                if (const MeshLibrary::Loaded m = state.meshes->load(k.mesh); m.mesh == nullptr) failed = k.mesh + ": " + m.error;
            }
        }
        if (!failed.empty()) {
            refuse(failed);
            continue;
        }
        const std::string base = kit_name(set.name, role_name);
        const auto found = was.find(static_cast<int>(role));
        const std::string own = found != was.end() ? found->second.kit : std::string();
        std::string name = own.empty() ? base : own;
        bool write = true;
        for (usize n = 2; n < 100000; ++n) {
            const world::Kit* had = state.scene.find_kit(name);
            if (had == nullptr) break;
            kit.name = name;
            if (*had == kit && name == own) {
                write = false; // (as it was)
                break;
            }
            // Its own to change: the set's under this name, or one left by a set of this name (wedges only, in
            // no other set), and nothing placed from it or cut from it.
            const bool left = std::all_of(had->pieces.begin(), had->pieces.end(), [](const world::KitPiece& k) { return k.mesh.starts_with(MeshLibrary::k_wedge_prefix); }) &&
                              std::none_of(sets.begin(), sets.end(), [&](const BuildingSet& b) {
                                  return b.name != set.name && std::any_of(b.pieces.begin(), b.pieces.end(), [&](const BuildingPiece& p) { return p.kit == name; });
                              });
            // (A cut kit's name is its kit's, clipped to leave room, then " cut " and how: of a long name the
            // start only.)
            const auto cut_of_it = [&](const std::string& cut_name) {
                const usize cut = cut_name.rfind(" cut ");
                if (cut == std::string::npos || !name.starts_with(std::string_view(cut_name).substr(0, cut))) return false;
                return cut == name.size() || cut_name.size() + 8 >= world::k_max_name_bytes;
            };
            const bool used = std::any_of(state.scene.entities().begin(), state.scene.entities().end(), [&](const world::Entity& e) {
                                  return e.shape == world::Shape::kit && (e.kit == name || cut_of_it(e.kit));
                              }) ||
                              std::any_of(state.scene.kits.begin(), state.scene.kits.end(), [&](const world::Kit& k) { return cut_of_it(k.name); });
            if ((name == own || left) && !used) break;
            const std::string number = " " + std::to_string(n);
            name = clipped(base, world::k_max_name_bytes - number.size()) + number;
        }
        kit.name = name;
        set.pieces.push_back({role, std::string(), name, found != was.end() ? found->second.weight : 1.0f});
        out.made.push_back(role_name);
        if (!write) continue;
        const world::Kit* had = state.scene.find_kit(name);
        out.before.kits.emplace_back(name, had != nullptr ? std::optional<world::Kit>(*had) : std::nullopt);
        out.kits.push_back(std::move(kit));
    }
}

// The sets as `to` and the made kits with them, in one undo step.
void put_sets_and_kits(EditorState& state, CommandContext& context, std::vector<BuildingSet> to, const MadePieces& made) {
    if (made.kits.empty()) {
        put_sets(state, context, std::move(to));
        return;
    }
    auto kits = std::make_shared<std::vector<world::Kit>>(made.kits);
    auto before = std::make_shared<KitsBefore>(made.before);
    auto sets_before = std::make_shared<std::vector<BuildingSet>>(state.scene.building_sets);
    auto sets_after = std::make_shared<std::vector<BuildingSet>>(std::move(to));
    put_kits(state.scene, *kits);
    state.scene.building_sets = *sets_after;
    context.record(scene_change(
        state,
        [&state, before, sets_before] {
            before->put_back(state.scene);
            state.scene.building_sets = *sets_before;
        },
        [&state, kits, sets_after] {
            put_kits(state.scene, *kits);
            state.scene.building_sets = *sets_after;
        }));
}

} // namespace

namespace {

std::vector<DVec3> outline_points(const Json& list) {
    std::vector<DVec3> points;
    points.reserve(list.size());
    for (const Json& p : list) points.push_back({p[0].get<double>(), p[1].get<double>(), p[2].get<double>()});
    return points;
}

// (Too many walls said before planning them: a 100 km line would be 25 million. Floors are held by
// plan_floor's own count, row by row, so a long thin outline costs its rows, not its box.)
bool too_long(const BuildingSet& set, const std::vector<DVec3>& points, bool closed) {
    double length = 0.0;
    const usize sides = closed ? points.size() : points.size() - 1;
    for (usize i = 0; i < sides; ++i) {
        const DVec3 d = points[(i + 1) % points.size()] - points[i];
        length += std::sqrt(d.x * d.x + d.z * d.z);
    }
    return length / static_cast<double>(set.width) + static_cast<double>(points.size()) * 2.0 > static_cast<double>(k_max_placed);
}

// What build_building's arguments make: its plan, and what there is to say of it. Ok with nothing to say, a failure,
// or what it waits for.
CommandResult plan_from(EditorState& state, const Json& args, Fetch& fetch, BuildingPlan& plan, Json& notes) {
    const BuildingSet* set = find_set(state.scene.building_sets, args["set"].get<std::string>());
    if (set == nullptr) return CommandResult::failure("no building set named \"" + args["set"].get<std::string>() + "\"");
    const std::vector<DVec3> points = outline_points(args["points"]);
    if (args.contains("storeys") && args.contains("height")) return CommandResult::failure("give storeys or height, not both");
    // As many storeys as fit in `height` (at least one).
    const usize storeys = args.contains("height")
                              ? std::clamp<usize>(static_cast<usize>(std::floor(args["height"].get<double>() / static_cast<double>(set->height) + 1e-6)), 1, 50)
                              : args.value("storeys", usize{1});
    if (too_long(*set, points, true)) {
        return CommandResult::failure("more than 20,000 pieces: build it in parts");
    }
    const std::string roof_name = args.value("roof", std::string("auto"));
    const RoofKind roof = roof_name == "none" ? RoofKind::none : roof_name == "flat" ? RoofKind::flat
                          : roof_name == "gable"                       ? RoofKind::gable
                          : roof_name == "hip"                         ? RoofKind::hip
                                                                       : RoofKind::automatic;
    fetch.load_all(*set, true);
    if (CommandResult waits; fetch.holds(waits)) return waits;
    // A gable piece's own height (the first one's, when it is a mesh file), to raise it to the roof.
    double gable_height = 0.0;
    for (const BuildingPiece& p : set->pieces) {
        if (p.role != BuildingRole::gable) continue;
        // (A grey box's gable is a storey high as made.)
        if (p.mesh.empty() && made_gable(*set)) gable_height = static_cast<double>(set->height);
        if (p.mesh.empty() || state.meshes == nullptr) continue;
        if (const MeshLibrary::Loaded m = fetch.load(p.mesh); m.mesh != nullptr && m.mesh->box_max.y > m.mesh->box_min.y) {
            gable_height = static_cast<double>(m.mesh->box_max.y - m.mesh->box_min.y);
        }
        break;
    }
    // Stairs switch back in a well of one tile, so a set's stairs must climb along x within a module and
    // take at most half of it across: a mesh flight that does not is left out (said).
    bool stairs = args.value("stairs", true);
    std::string no_stairs;
    for (const BuildingPiece& p : set->pieces) {
        if (!stairs || p.role != BuildingRole::stairs || p.mesh.empty() || state.meshes == nullptr) continue;
        const MeshLibrary::Loaded m = fetch.load(p.mesh);
        if (m.mesh == nullptr) continue; // (placing says why)
        const float along = m.mesh->box_max.x - m.mesh->box_min.x;
        const float across = m.mesh->box_max.z - m.mesh->box_min.z;
        if (along > set->width * 1.05f || across > set->width * 0.55f) {
            stairs = false;
            no_stairs = stem_of(p.mesh) + " is not a flight half a module wide climbing along x within one module";
        }
    }
    // A roof file's own thickness (the thinnest's: a made gable's top must lie inside every slab over it).
    double roof_thickness = 0.0;
    for (const BuildingPiece& p : set->pieces) {
        if (p.role != BuildingRole::roof || p.mesh.empty() || state.meshes == nullptr) continue;
        const MeshLibrary::Loaded m = fetch.load(p.mesh);
        if (m.mesh == nullptr || m.mesh->box_max.y <= m.mesh->box_min.y) continue;
        const double thick = static_cast<double>(m.mesh->box_max.y - m.mesh->box_min.y);
        roof_thickness = roof_thickness > 0.0 ? std::min(roof_thickness, thick) : thick;
    }
    const bool landings = stairs_have_landings(state.scene, *set);
    // (Stairs with a landing fill their tile and stand every storey alike: not among flights that switch back.)
    if (stairs && !landings) {
        const world::Kit* own = state.scene.find_kit(kit_name(set->name, world::to_string(BuildingRole::stairs)));
        const bool in_set = std::any_of(set->pieces.begin(), set->pieces.end(), [&](const BuildingPiece& p) {
            return p.role == BuildingRole::stairs && own != nullptr && p.kit == own->name;
        });
        if (in_set && std::any_of(own->pieces.begin(), own->pieces.end(), [](const world::KitPiece& p) { return p.name == k_landing; })) {
            stairs = false;
            no_stairs = "the set has stairs with a landing and other stairs beside them: they cannot share a stairwell";
        }
    }
    // What runs along the roof's edges, when the set has it.
    std::string no_edges, no_slopes;
    bool level_only = false; // (its gutters run, nothing else)
    std::vector<RoofEdgePiece> edges, slopes;
    // (No file read for a house without a roof, nor for a flat one wall to wall, nor while playing.)
    const double overhang = args.value("overhang", static_cast<double>(k_default_roof_overhang));
    const bool eaves = roof == RoofKind::gable || roof == RoofKind::hip || (roof == RoofKind::automatic && rectangle(points)) ||
                       (roof != RoofKind::none && overhang > 0.0);
    const bool reads = !fetch.later && (state.play == nullptr || !state.play->playing());
    if (eaves && args.value("roof_edges", true)) {
        edges = roof_edge_pieces(state, *set, reads, &no_edges);
        if (overhang > 0.0 && roof != RoofKind::hip) slopes = roof_edge_pieces(state, *set, reads, &no_slopes, RoofEdgeOn::slopes);
        if (no_edges.empty() && !no_slopes.empty()) {
            no_edges = no_slopes;
            level_only = true;
        }
    }
    if (fetch.later && !no_edges.empty()) {
        // (Read in the background: what was wrong with the first that could not be.)
        for (const BuildingPiece& p : set->pieces) {
            if (p.role != BuildingRole::roof_edge || p.mesh.empty() || !may_be_laid(*set, p)) continue;
            if (const std::string error = fetch.load(p.mesh).error; !error.empty()) {
                no_edges = stem_of(p.mesh) + ": " + error;
                break;
            }
        }
    }
    // Separate tiles: asked for, of a tile the set has or for a grey box of a made one (another's roof pieces show their own).
    const bool own_tile = has_role(*set, BuildingRole::roof_tile);
    std::optional<RoofTile> tile;
    if (args.value("roof_tiles", false) && (own_tile || is_grey_box_set(*set))) {
        if (own_tile) {
            for (const BuildingPiece& p : set->pieces) {
                if (p.role == BuildingRole::roof_tile && !p.mesh.empty()) (void)fetch.load(p.mesh);
            }
            if (CommandResult waits; fetch.holds(waits)) return waits;
        }
        tile = tile_of(state, *set, fetch);
    }
    plan = plan_building(*set, points, storeys, args.value("floors", true), roof,
                                            args.value("pitch", k_default_roof_pitch), k_max_placed, gable_height,
                                            args.value("windows", usize{2}), args.value("door", true), stairs, landings, roof_thickness,
                                            overhang, edges, slopes, tile ? &*tile : nullptr);
    if (!plan.problem.empty()) return CommandResult::failure(plan.problem);
    if (plan.places.empty()) return CommandResult::failure("the outline makes nothing (too small, or all in one place)");
    notes = {{"walls_cut", plan.cut}};
    {
        notes["roof"] = plan.roof == RoofKind::gable ? "gable" : plan.roof == RoofKind::hip ? "hip" : plan.roof == RoofKind::flat ? "flat" : "none";
        notes["storeys"] = storeys;
        if (plan.no_stair_side) no_stairs = "no floor beside a stairwell to step onto the stairs from, or no whole tile of floor for them (a small building)";
        if (!no_stairs.empty()) notes["no_stairs"] = no_stairs;
        if (level_only) no_edges = "only its gutter: " + no_edges;
        if (plan.no_room_for_edges) no_edges = "with them it would be more than " + std::to_string(k_max_placed) + " pieces";
        if (plan.roof != RoofKind::none && !no_edges.empty()) notes["no_roof_edges"] = no_edges;
        if (plan.no_room_for_tiles) notes["no_roof_tiles"] = "with them it would be more than " + std::to_string(k_max_placed) + " pieces, or its tile's file has too many triangles to lay a roof with";
    }
    return CommandResult::success(Json::object());
}

} // namespace

CommandResult prepare_building(EditorState& state, const Json& args, const std::function<void(const BuildingSet&, std::vector<PiecePlace>&)>& arrange,
                               PreparedBuilding& out) {
    Fetch fetch(state, args);
    BuildingPlan plan;
    Json notes;
    if (CommandResult r = plan_from(state, args, fetch, plan, notes); !r.ok || r.value.contains("loading")) return r;
    const std::string name = args["set"].get<std::string>();
    arrange(*find_set(state.scene.building_sets, name), plan.places);
    out.frame = plan.frame;
    if (CommandResult r = make_pieces(state, name, plan.places, fetch, out.pieces, out.kits); !r.ok || r.value.contains("loading")) return r;
    out.places = std::move(plan.places);
    return CommandResult::success(std::move(notes));
}

RoofFrame plan_roof_frame(const EditorState& state, const std::string& name, std::span<const DVec3> points, usize storeys, const std::string& roof, float pitch,
                          double overhang) {
    const auto set = std::find_if(state.scene.building_sets.begin(), state.scene.building_sets.end(), [&](const BuildingSet& s) { return s.name == name; });
    if (set == state.scene.building_sets.end() || !gable_fits(points) || (roof != "gable" && roof != "hip" && roof != "auto")) return {};
    // (The roof files' thickness, as plan_from finds it, of those read already: all are once the building stands.)
    double thickness = 0.0;
    for (const BuildingPiece& p : set->pieces) {
        if (p.role != BuildingRole::roof || p.mesh.empty() || state.meshes == nullptr) continue;
        const MeshLibrary::Mesh* m = state.meshes->find(p.mesh);
        if (m == nullptr || m->box_max.y <= m->box_min.y) continue;
        const double thick = static_cast<double>(m->box_max.y - m->box_min.y);
        thickness = thickness > 0.0 ? std::min(thickness, thick) : thick;
    }
    return plan_building(*set, points, storeys, false, roof == "hip" ? RoofKind::hip : RoofKind::gable, pitch, k_max_placed, 0.0, 0, false, false, false, thickness, overhang).frame;
}

usize seeded_variant(const BuildingSet& set, BuildingRole role, u64 key, u32 seed) {
    const std::vector<const BuildingPiece*> of = world::pieces_of(set, role);
    if (of.size() < 2) return 0;
    const BuildingPiece* picked = pick_variant(of, {static_cast<double>(key & 0xffffffu), static_cast<double>(key >> 24), static_cast<double>(seed)}, static_cast<u64>(role));
    return static_cast<usize>(std::find(of.begin(), of.end(), picked) - of.begin());
}

void register_building_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"make_building_set",
         "Makes a building set (as Unreal's modular kits and Bethesda's kit workflow: pieces made to a module that "
         "snap together) from a `folder` of mesh files (.glb .gltf .fbx .obj, not its subfolders) or a list of "
         "`files`. Each file's role is guessed from its name's words (SM_Wall_Window_01 a window, InnerCorner an "
         "inner_corner, Floor/Tile/Foundation a floor, Roof_Edge/Gutter/Fascia a roof_edge, Stairs, Pillar/Column, Door, Gable, "
         "Ridge, Trim/Beam/Cornice, Half/Short wall; roof_hip, a hip roof's flat triangle, only by hand); `roles` {file name: role} sets any by hand. Files no word "
         "places are left out and listed as `unsorted`; a file named as a wall, window, door or half wall but not the module's size "
         "(three or more wall files measured; over 15% off the module's width or a storey's height) is left out and listed as `misfits`, but a wall half "
         "as wide is a half_wall and a half wall a module wide a wall, and the set's last walls are never left out; a folder's files whose names cannot be kept (not UTF-8, with a "
         "|, too long) as `skipped`. The module (`width` of a wall piece, `height` of a storey, "
         "`thickness` of a wall, metres) is measured from the wall pieces' boxes (the middle of them) unless given; "
         "measuring imports them. `breakable` (default true): pieces placed from it are breakable kits. `replace` "
         "true changes a set of this name. `fill` (default true): a gable and a hip roof's triangle are made for a set "
         "whose files have none (kits \"<set>: gable\", \"<set>: roof_hip\" at its module, coloured as its first wall or "
         "roof file, the triangle as thick as its thinnest roof file; numbered on beside one that buildings stand with), so its gable ends are true triangles and it can have a hip roof; returned as "
         "`made`, and `not_made` with why. set_building_set makes them anew when the module or breakable changes. At most 256 sets, 512 pieces each. Saved with the scene or world. "
         "Undoable. Returns the set as get_building_sets shows it, with `unsorted`. `background`: as place_building_pieces.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"folder", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}},
                {"files",
                 {{"type", "array"},
                  {"minItems", 1},
                  {"maxItems", world::k_max_building_pieces},
                  {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}}}},
                {"roles", {{"type", "object"}, {"additionalProperties", role_schema()}}},
                {"width", number_schema(0.1, 100)},
                {"height", number_schema(0.1, 100)},
                {"thickness", number_schema(0, 10)},
                {"breakable", {{"type", "boolean"}}},
                {"fill", {{"type", "boolean"}}},
                {"background", {{"type", "boolean"}}},
                {"replace", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             std::vector<BuildingSet> to = state.scene.building_sets;
             BuildingSet* existing = find_set(to, name);
             if (existing != nullptr && !args.value("replace", false)) {
                 return CommandResult::failure("a building set named \"" + name + "\" exists; give replace: true to change it");
             }
             if (existing == nullptr && to.size() >= world::k_max_building_sets) {
                 return CommandResult::failure("there are 256 building sets already (the most): remove one");
             }
             if (args.contains("folder") == args.contains("files")) return CommandResult::failure("give a folder or files, one of them");
             std::vector<std::string> files;
             Json skipped = Json::array();
             if (args.contains("folder")) {
                 namespace fs = std::filesystem;
                 const std::string folder = args["folder"].get<std::string>();
                 std::error_code error;
                 fs::directory_iterator it(path_from_utf8(folder), fs::directory_options::skip_permission_denied, error);
                 if (error) return CommandResult::failure(folder + ": " + error.message());
                 for (; it != fs::directory_iterator{}; it.increment(error)) {
                     if (error) return CommandResult::failure(folder + ": " + error.message());
                     if (!it->is_regular_file(error) || !is_mesh_file(it->path())) continue;
                     if (files.size() >= k_max_set_files) break;
                     std::string file = MeshLibrary::normalize(path_to_utf8(it->path()));
                     if (const std::string why = file_problem(file); !why.empty()) {
                         skipped.push_back({{"file", is_utf8(file) ? file : path_to_utf8(it->path().filename())}, {"why", why}});
                         continue;
                     }
                     files.push_back(std::move(file));
                 }
                 std::sort(files.begin(), files.end());
                 if (files.empty()) return CommandResult::failure(folder + ": no mesh files (.glb .gltf .fbx .obj) in it");
             } else {
                 for (const Json& f : args["files"]) {
                     std::string file = MeshLibrary::normalize(f.get<std::string>());
                     if (const std::string why = file_problem(file); !why.empty()) return CommandResult::failure(file + ": " + why);
                     files.push_back(std::move(file));
                 }
             }
             const Json roles = args.value("roles", Json::object());
             BuildingSet set;
             set.name = name;
             if (existing != nullptr) {
                 set.width = existing->width;
                 set.height = existing->height;
                 set.thickness = existing->thickness;
                 set.breakable = existing->breakable;
             }
             set.breakable = args.value("breakable", set.breakable);
             Json unsorted = Json::array();
             std::vector<std::string> named_by_hand;
             for (const std::string& file : files) {
                 const std::string file_name = path_to_utf8(path_from_utf8(file).filename());
                 std::optional<BuildingRole> role;
                 if (roles.contains(file_name)) {
                     role = world::building_role_from_string(roles[file_name].get<std::string>());
                     named_by_hand.push_back(file_name);
                 } else {
                     role = world::role_from_file_name(file_name);
                 }
                 if (!role) {
                     unsorted.push_back(file);
                     continue;
                 }
                 if (set.pieces.size() >= world::k_max_building_pieces) {
                     return CommandResult::failure("more than 512 pieces: make several sets");
                 }
                 set.pieces.push_back({*role, file, std::string(), 1.0f});
             }
             for (auto it = roles.begin(); it != roles.end(); ++it) {
                 if (std::find(named_by_hand.begin(), named_by_hand.end(), it.key()) == named_by_hand.end()) {
                     return CommandResult::failure("roles: no file named \"" + it.key() + "\" among them");
                 }
             }
             if (set.pieces.empty()) return CommandResult::failure("no file's name says what it is for: give `roles`");
             // (In the background: every file first, the walls to measure and the rest to build with.)
             Fetch fetch(state, args);
             fetch.load_all(set, false);
             if (CommandResult waits; fetch.holds(waits)) return waits;
             // The module from the walls: the middle of their sizes (one odd piece changes nothing).
             Json measured = Json::object();
             Json misfits = Json::array();
             const bool all_given = args.contains("width") && args.contains("height") && args.contains("thickness");
             const bool playing = state.play != nullptr && state.play->playing();
             if (!all_given && state.meshes != nullptr && playing) {
                 return CommandResult::failure("playing: a file is imported while editing (play off first)");
             }
             struct Sized {
                 std::string file;
                 Vec3 size;
             };
             std::vector<Sized> sizes; // (each wall, window, door and half wall file's box size)
             usize measured_walls = 0;
             if (state.meshes != nullptr && !playing) {
                 std::vector<float> widths, heights, thicks, wall_widths, wall_heights, wall_thicks;
                 for (const BuildingPiece& p : set.pieces) {
                     const bool half = p.role == BuildingRole::half_wall;
                     if (p.role != BuildingRole::wall && p.role != BuildingRole::window && p.role != BuildingRole::door && !half) continue;
                     const MeshLibrary::Loaded m = fetch.load(p.mesh);
                     if (m.mesh == nullptr || m.mesh->box_min.x > m.mesh->box_max.x) continue;
                     const Vec3 size = m.mesh->box_max - m.mesh->box_min;
                     sizes.push_back({p.mesh, size});
                     if (half) continue;
                     ++measured_walls;
                     widths.push_back(std::max(size.x, size.z));
                     heights.push_back(size.y);
                     thicks.push_back(std::min(size.x, size.z));
                     if (p.role != BuildingRole::wall) continue;
                     wall_widths.push_back(widths.back());
                     wall_heights.push_back(heights.back());
                     wall_thicks.push_back(thicks.back());
                 }
                 const auto middle = [](std::vector<float>& v) {
                     std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
                     return v[v.size() / 2];
                 };
                 // (From the whole walls alone where there are any: a pack's windows and doors may be narrower
                 // and more than its walls.)
                 if (!wall_widths.empty()) {
                     widths = std::move(wall_widths);
                     heights = std::move(wall_heights);
                     thicks = std::move(wall_thicks);
                 }
                 if (!all_given && !widths.empty()) {
                     set.width = std::clamp(middle(widths), 0.1f, 100.0f);
                     set.height = std::clamp(middle(heights), 0.1f, 100.0f);
                     set.thickness = std::clamp(middle(thicks), 0.0f, 10.0f);
                     measured = {{"from_walls", measured_walls}};
                 }
             }
             if (args.contains("width")) set.width = args["width"].get<float>();
             if (args.contains("height")) set.height = args["height"].get<float>();
             if (args.contains("thickness")) set.thickness = args["thickness"].get<float>();
             // A file whose name made it a wall, a window, a door or a half wall and whose size is not the
             // module's as it now is, given or measured (a crate named Panel, a parapet named Wall_Low, a wall
             // of two modules) would stand in a wall as a hole or through its neighbour, for pieces are placed
             // at their own size: a wall half as wide is a half wall, a half wall a module wide a wall, the
             // rest are left out and said (`roles` puts one back). Only with three wall files or more measured:
             // of two, neither is the odd one. And never down to no wall at all: then the names are trusted.
             if (measured_walls >= 3) {
                 std::vector<BuildingPiece> kept = set.pieces;
                 Json out_of = Json::array();
                 for (const Sized& sized : sizes) {
                     const std::string file_name = path_to_utf8(path_from_utf8(sized.file).filename());
                     if (std::find(named_by_hand.begin(), named_by_hand.end(), file_name) != named_by_hand.end()) continue;
                     const auto at = std::find_if(kept.begin(), kept.end(), [&](const BuildingPiece& p) { return p.mesh == sized.file; });
                     if (at == kept.end()) continue;
                     const float wide = std::max(sized.size.x, sized.size.z) / set.width;
                     const float high = sized.size.y / set.height;
                     const bool storey = std::abs(high - 1.0f) <= 0.15f;
                     const bool whole = storey && std::abs(wide - 1.0f) <= 0.15f;
                     const bool half = storey && std::abs(wide - 0.5f) <= 0.075f;
                     const BuildingRole named = at->role;
                     if (named == BuildingRole::half_wall ? half : whole) continue;
                     if (named == BuildingRole::wall && half) {
                         at->role = BuildingRole::half_wall;
                         continue;
                     }
                     if (named == BuildingRole::half_wall && whole) {
                         at->role = BuildingRole::wall;
                         continue;
                     }
                     kept.erase(at);
                     out_of.push_back({{"file", sized.file},
                                       {"why", "a " + std::string(named == BuildingRole::half_wall ? "half wall" : world::to_string(named)) +
                                                   " by its name, but " + std::to_string(std::lround(wide * 100.0f)) + "% of the module wide and " +
                                                   std::to_string(std::lround(high * 100.0f)) + "% of a storey high"}});
                 }
                 const auto walls = [](const std::vector<BuildingPiece>& pieces) {
                     return std::any_of(pieces.begin(), pieces.end(), [](const BuildingPiece& p) { return p.role == BuildingRole::wall; });
                 };
                 if (walls(kept) || !walls(set.pieces)) {
                     set.pieces = std::move(kept);
                     misfits = std::move(out_of);
                 }
             }
             if (const std::string problem = world::building_set_problem(set); !problem.empty()) {
                 return CommandResult::failure(problem);
             }
             // What a roof needs and the files lack is made (make_missing_pieces); `fill` false leaves them out.
             MadePieces made_pieces;
             if (args.value("fill", true)) make_missing_pieces(state, set, existing, to, made_pieces, fetch);
             if (CommandResult waits; fetch.holds(waits)) return waits;
             if (existing != nullptr) *existing = set;
             else to.push_back(set);
             put_sets_and_kits(state, context, std::move(to), made_pieces);
             Json out = set_json(set);
             out["made"] = std::move(made_pieces.made);
             if (!made_pieces.not_made.empty()) out["not_made"] = std::move(made_pieces.not_made);
             out["unsorted"] = std::move(unsorted);
             if (!skipped.empty()) out["skipped"] = std::move(skipped);
             if (!misfits.empty()) {
                 // (Said in the log too: the Assets panel's "Make a building set" shows no result.)
                 std::string names;
                 for (const Json& m : misfits) names += (names.empty() ? "" : ", ") + path_to_utf8(path_from_utf8(m["file"].get<std::string>()).filename());
                 log_warning("editor", "building set " + set.name + ": left out, not the size of its walls: " + names);
                 out["misfits"] = std::move(misfits);
             }
             if (!measured.empty()) out["measured"] = std::move(measured);
             return CommandResult::success(std::move(out));
         }});

    const std::function<CommandResult(const Json&, CommandContext&)> grey_box_run =
[&state](const Json& args, CommandContext& context) {
        BuildingSet set;
        set.name = args.value("name", std::string("grey box"));
        std::vector<BuildingSet> sets = state.scene.building_sets;
        BuildingSet* existing = find_set(sets, set.name);
        // (Made anew, a set keeps its module unless told another: an older grey box gets its new pieces, a
        // gable, a hip's triangle, at the size its buildings stand at.)
        set.width = args.value("width", existing != nullptr ? existing->width : 4.0f);
        set.height = args.value("height", existing != nullptr ? existing->height : 3.0f);
        set.thickness = args.value("thickness", existing != nullptr ? existing->thickness : 0.2f);
        if (existing == nullptr && sets.size() >= world::k_max_building_sets) {
            return CommandResult::failure("there are 256 building sets already (the most): remove one");
        }
        if (existing != nullptr && !args.value("replace", false)) {
            return CommandResult::failure("a building set named \"" + set.name + "\" exists; give replace: true to make it anew");
        }
        auto kits = std::make_shared<std::vector<world::Kit>>();
        auto before = std::make_shared<KitsBefore>();
        // Stairs with a half landing, unless the set's stairs now are one straight flight that buildings stand
        // with (made before landings were: those switch back storey by storey, as landings must not), or
        // `stairs` says which.
        bool straight = false;
        if (const world::Kit* was = state.scene.find_kit(kit_name(set.name, world::to_string(BuildingRole::stairs))); was != nullptr && existing != nullptr) {
            const bool landing = std::any_of(was->pieces.begin(), was->pieces.end(), [](const world::KitPiece& p) { return p.name == k_landing; });
            const std::string cuts = was->name + " cut ";
            straight = !landing && std::any_of(state.scene.entities().begin(), state.scene.entities().end(), [&](const world::Entity& e) {
                return e.shape == world::Shape::kit && (e.kit == was->name || e.kit.starts_with(cuts));
            });
        }
        if (args.contains("stairs")) straight = args["stairs"].get<std::string>() == "straight";
        for (auto& [role, kit] : grey_box_kits(set.name, set.width, set.height, set.thickness, straight)) {
            kit.name = kit_name(set.name, world::to_string(role));
            if (kit.pieces.size() > world::k_max_kit_pieces) {
                return CommandResult::failure("the module is too big for a kit's blocks: make it smaller");
            }
            // (Made anew, a set keeps its pieces' weights.)
            float weight = 1.0f;
            if (existing != nullptr) {
                for (const BuildingPiece& p : existing->pieces) {
                    if (p.kit == kit.name) weight = p.weight;
                }
            }
            set.pieces.push_back({role, std::string(), kit.name, weight});
            const world::Kit* had = state.scene.find_kit(kit.name);
            // Its own: the set's kit, or one left behind by a removed grey box of the name (blocks only, in no
            // other set), so a removed grey box can be made again.
            const bool kept = existing != nullptr && std::any_of(existing->pieces.begin(), existing->pieces.end(),
                                                                 [&](const BuildingPiece& p) { return p.kit == kit.name; });
            const bool left = had != nullptr && existing == nullptr &&
                              std::all_of(had->pieces.begin(), had->pieces.end(), [](const world::KitPiece& k) { return k.mesh.empty() || k.mesh.starts_with(MeshLibrary::k_wedge_prefix); }) &&
                              std::none_of(sets.begin(), sets.end(), [&](const BuildingSet& b) {
                                  return std::any_of(b.pieces.begin(), b.pieces.end(), [&](const BuildingPiece& p) { return p.kit == kit.name; });
                              });
            const bool own = kept || left;
            if (had != nullptr && !own) {
                return CommandResult::failure("a kit named \"" + kit.name + "\" is already something else: give the set another name");
            }
            // (Its made meshes, a gable's wedges, now: their boxes are known to snapping and picking at once.)
            if (state.meshes != nullptr && (state.play == nullptr || !state.play->playing())) {
                for (const world::KitPiece& p : kit.pieces) {
                    if (p.mesh.empty()) continue;
                    if (const MeshLibrary::Loaded m = state.meshes->load(p.mesh); m.mesh == nullptr) {
                        return CommandResult::failure(p.mesh + ": " + m.error);
                    }
                }
            }
            before->kits.emplace_back(kit.name, had != nullptr ? std::optional<world::Kit>(*had) : std::nullopt);
            kits->push_back(std::move(kit));
        }
        if (existing != nullptr) {
            set.breakable = existing->breakable;
            *existing = set;
        } else {
            sets.push_back(set);
        }
        // (Only its own kits are kept for undo, not every kit of the scene.)
        auto sets_before = std::make_shared<std::vector<BuildingSet>>(state.scene.building_sets);
        auto sets_after = std::make_shared<std::vector<BuildingSet>>(std::move(sets));
        put_kits(state.scene, *kits);
        state.scene.building_sets = *sets_after;
        context.record(scene_change(
            state,
            [&state, before, sets_before] {
                before->put_back(state.scene);
                state.scene.building_sets = *sets_before;
            },
            [&state, kits, sets_after] {
                put_kits(state.scene, *kits);
                state.scene.building_sets = *sets_after;
            }));
        Json made = set_json(set);
        made["stairs"] = straight ? "straight" : "landing";
        return CommandResult::success(std::move(made));
    };
    add(registry,
        {"make_grey_box_set",
         "Makes a grey-box building set to block out buildings before any art exists: breakable kits of concrete "
         "blocks about a metre each (they break in blocks), named \"<name>: <role>\": wall, window (a 1.2 m hole, "
         "sill 0.9 m), door (1 m x 2.1 m), half_wall, corner (a post the wall's thickness), pillar, floor (a slab "
         "under its place), stairs (two flights and a half landing within one module, up a storey and back over "
         "where they began; `stairs` \"straight\" for one flight across the module instead, which is also kept when a "
         "set made before landings is made anew while buildings stand with its stairs: said in `stairs`) and gable (a triangle under a roof's end, in "
         "columns). `name` (default \"grey box\"), `width` "
         "(default 4), `height` (default 3), `thickness` (default 0.2) metres. Each block kit draws as a few whole "
         "boxes until it breaks. A set of this name needs `replace` true; its kits are then made anew (to change "
         "the module, make it again). Undoable. Returns the set.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", name_schema()},
                {"width", number_schema(0.5, 100)},
                {"height", number_schema(0.5, 100)},
                {"thickness", number_schema(0.05, 10)},
                {"stairs", {{"type", "string"}, {"enum", {"landing", "straight"}}}},
                {"replace", {{"type", "boolean"}}}}}},
         false,
         grey_box_run});

    add(registry,
        {"set_building_set",
         "Changes a building set: only the fields given change. `width`, `height`, `thickness` its module (metres); "
         "`breakable`; `pieces` the whole list anew, each {role, mesh or kit, weight (0 to 100, default 1: how often "
         "it is picked among its role's variants)}. Undoable. Returns the set.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"width", number_schema(0.1, 100)},
                {"height", number_schema(0.1, 100)},
                {"thickness", number_schema(0, 10)},
                {"breakable", {{"type", "boolean"}}},
                {"pieces",
                 {{"type", "array"},
                  {"maxItems", world::k_max_building_pieces},
                  {"items",
                   {{"type", "object"},
                    {"additionalProperties", false},
                    {"required", {"role"}},
                    {"properties",
                     {{"role", role_schema()},
                      {"mesh", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}},
                      {"kit", name_schema()},
                      {"weight", number_schema(0, 100)}}}}}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<BuildingSet> to = state.scene.building_sets;
             BuildingSet* set = find_set(to, args["name"].get<std::string>());
             if (set == nullptr) return CommandResult::failure("no building set named \"" + args["name"].get<std::string>() + "\"");
             if (args.contains("width")) set->width = args["width"].get<float>();
             if (args.contains("height")) set->height = args["height"].get<float>();
             if (args.contains("thickness")) set->thickness = args["thickness"].get<float>();
             if (args.contains("breakable")) set->breakable = args["breakable"].get<bool>();
             if (args.contains("pieces")) {
                 set->pieces.clear();
                 for (const Json& p : args["pieces"]) {
                     BuildingPiece piece;
                     piece.role = *world::building_role_from_string(p["role"].get<std::string>());
                     if (p.contains("mesh")) piece.mesh = MeshLibrary::normalize(p["mesh"].get<std::string>());
                     piece.kit = p.value("kit", std::string());
                     piece.weight = p.value("weight", 1.0f);
                     set->pieces.push_back(std::move(piece));
                 }
             }
             // (A grey-box set's kits are cut to its module: a new module is a new grey box.)
             if (is_grey_box_set(*set) && (args.contains("width") || args.contains("height") || args.contains("thickness"))) {
                 return CommandResult::failure("a grey-box set's kits are made to its module: make_grey_box_set with replace: "
                                               "true and the new size");
             }
             if (const std::string problem = world::building_set_problem(*set); !problem.empty()) {
                 return CommandResult::failure(problem);
             }
             // (A set from files keeps its made gable and hip piece at its module and breaking as it does.)
             MadePieces made_pieces;
             const bool has_made = !is_grey_box_set(*set) && std::any_of(set->pieces.begin(), set->pieces.end(), [&](const BuildingPiece& p) { return made_piece(*set, p); });
             if (has_made && (args.contains("width") || args.contains("height") || args.contains("thickness") || args.contains("breakable"))) {
                 Fetch fetch(state, args);
                 make_missing_pieces(state, *set, nullptr, to, made_pieces, fetch);
             }
             Json out = set_json(*set);
             put_sets_and_kits(state, context, std::move(to), made_pieces);
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"get_building_sets",
         "Lists the building sets (make_building_set, make_grey_box_set): each one's module, pieces and how many of "
         "each role. `name`: that one only.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"name", name_schema()}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             Json sets = Json::array();
             const std::string only = args.value("name", std::string());
             for (const BuildingSet& s : state.scene.building_sets) {
                 if (only.empty() || s.name == only) sets.push_back(set_json(s));
             }
             return CommandResult::success({{"sets", std::move(sets)}, {"count", state.scene.building_sets.size()},
                                            {"most", world::k_max_building_sets}});
         }});

    add(registry,
        {"remove_building_set",
         "Removes a building set. Its kits and the pieces placed from it stay. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"name"}}, {"properties", {{"name", name_schema()}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<BuildingSet> to = state.scene.building_sets;
             const std::string name = args["name"].get<std::string>();
             const auto at = std::find_if(to.begin(), to.end(), [&](const BuildingSet& s) { return s.name == name; });
             if (at == to.end()) return CommandResult::failure("no building set named \"" + name + "\"");
             to.erase(at);
             put_sets(state, context, std::move(to));
             return CommandResult::success({{"removed", name}});
         }});

    add(registry,
        {"place_building_pieces",
         "Puts down a building set's pieces by role in one step (one undo): `pieces` [{role, at [x, y, z] metres, "
         "yaw degrees (default 0), variant (an index among the role's pieces; default: picked by weight, the same "
         "for the same place)}]. A wall's kind (wall, window, door, half_wall, gable, trim, roof_edge, roof_ridge) "
         "runs from `at` along its yaw's x (yaw 90: along -z), its bottom at at's height and its thickness centred "
         "on the line; a floor or ceiling lies from `at` along x and z with its top at it; a corner, inner_corner or "
         "pillar stands centred on `at`; the rest stand on `at` from their low corner. A mesh piece is made once "
         "into a kit of its own, \"<set>: <role> <file>\", fitted that way (a wall made along z turned) and breakable as "
         "the set says; every placement shares it. In a breakable set the file is cut once as what it is made of, "
         "so it breaks in pieces of its own shape and a window or doorway is solid round its hole and open through "
         "it; what cannot be cut, or does not break, is one piece, solid by the hull round its shape (a window, "
         "door or gable then not solid). At most 20,000 a step. Returns the new entities' ids in order and the "
         "kits made. `background` true: files not read yet are read on other threads while the editor goes on, and it returns {loading: true, meshes}, changing nothing: ask the same again until it does not.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"set", "pieces"}},
              {"properties",
               {{"set", name_schema()},
                {"background", {{"type", "boolean"}}},
                {"pieces",
                 {{"type", "array"},
                  {"minItems", 1},
                  {"maxItems", k_max_placed},
                  {"items",
                   {{"type", "object"},
                    {"additionalProperties", false},
                    {"required", {"role", "at"}},
                    {"properties",
                     {{"role", role_schema()},
                      {"at", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number_schema(-1e8, 1e8)}}},
                      {"yaw", number_schema(-3600, 3600)},
                      {"variant", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_building_pieces}}}}}}}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<PiecePlace> places;
             places.reserve(args["pieces"].size());
             for (const Json& item : args["pieces"]) {
                 const Json& a = item["at"];
                 PiecePlace place;
                 place.role = *world::building_role_from_string(item["role"].get<std::string>());
                 place.at = {a[0].get<double>(), a[1].get<double>(), a[2].get<double>()};
                 place.yaw = item.value("yaw", 0.0f);
                 if (item.contains("variant")) place.variant = item["variant"].get<usize>();
                 places.push_back(place);
             }
             Fetch fetch(state, args);
             return place_pieces(state, context, args["set"].get<std::string>(), places, fetch);
         }});

    const Json point_list = {{"type", "array"},
                             {"minItems", 2},
                             {"maxItems", 1024},
                             {"items", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number_schema(-1e8, 1e8)}}}};
    const auto result = [](CommandResult r, usize cut) {
        if (r.ok && !r.value.contains("loading")) r.value["walls_cut"] = cut;
        return r;
    };

    add(registry,
        {"build_walls",
         "Builds walls from a building set along `points` [[x, y, z], ...] (2 to 1024; `closed` true: back to the "
         "first too), in one undo step: each stretch filled with the set's wall pieces end to end from its first "
         "point (variants picked by weight), a leftover about half the module a half_wall, else a wall cut to fit "
         "(stretched along its run: `walls_cut` counts them), and with `corners` (default true) a corner piece on "
         "every point (a pillar if the set has no corner). Points on the module's grid (Snap) leave nothing cut. "
         "Walls stand at their stretch's first point's height, their thickness centred on the line. Returns what "
         "place_building_pieces does, with walls_cut (`background` too).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"set", "points"}},
              {"properties",
               {{"set", name_schema()}, {"points", point_list}, {"closed", {{"type", "boolean"}}}, {"corners", {{"type", "boolean"}}}, {"background", {{"type", "boolean"}}}}}},
         false,
         [&state, result](const Json& args, CommandContext& context) {
             const BuildingSet* set = find_set(state.scene.building_sets, args["set"].get<std::string>());
             if (set == nullptr) return CommandResult::failure("no building set named \"" + args["set"].get<std::string>() + "\"");
             const std::vector<DVec3> points = outline_points(args["points"]);
             const bool closed = args.value("closed", false);
             if (too_long(*set, points, closed)) return CommandResult::failure("more than 20,000 pieces: build it in parts");
             usize cut = 0;
             const std::vector<PiecePlace> places =
                 plan_walls(*set, points, closed, args.value("corners", true), &cut);
             if (std::none_of(places.begin(), places.end(), [](const PiecePlace& p) { return p.role != BuildingRole::corner && p.role != BuildingRole::pillar; })) {
                 return CommandResult::failure("the points make no wall (they are all in one place)");
             }
             Fetch fetch(state, args);
             return result(place_pieces(state, context, set->name, places, fetch), cut);
         }});

    Json room_points = point_list;
    room_points["minItems"] = 3;
    add(registry,
        {"build_room",
         "Builds a room from a building set round the outline `points` [[x, y, z], ...] (3 to 1024, closed) in one "
         "undo step: walls on it as build_walls does (closed, corners on), a `floor` (default true) of the set's "
         "floor pieces laid on the module's grid from the first point along the first side, each tile whose middle "
         "is inside, its top at the first point's height, and a `ceiling` (default false) the same a storey up "
         "(the set's ceiling pieces, else its floors). `walls` false: only the floor and ceiling. A door or window "
         "goes in by placing it over a wall (place_building_pieces) or swapping one (later). Returns what "
         "place_building_pieces does, with walls_cut (`background` too).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"set", "points"}},
              {"properties",
               {{"set", name_schema()},
                {"points", room_points},
                {"walls", {{"type", "boolean"}}},
                {"floor", {{"type", "boolean"}}},
                {"ceiling", {{"type", "boolean"}}},
                {"background", {{"type", "boolean"}}}}}},
         false,
         [&state, result](const Json& args, CommandContext& context) {
             const BuildingSet* set = find_set(state.scene.building_sets, args["set"].get<std::string>());
             if (set == nullptr) return CommandResult::failure("no building set named \"" + args["set"].get<std::string>() + "\"");
             const std::vector<DVec3> points = outline_points(args["points"]);
             if (too_long(*set, points, true)) {
                 return CommandResult::failure("more than 20,000 pieces: build it in parts");
             }
             usize cut = 0;
             std::vector<PiecePlace> places;
             if (args.value("walls", true)) places = plan_walls(*set, points, true, true, &cut);
             if (args.value("floor", true)) {
                 if (!has_role(*set, BuildingRole::floor)) return CommandResult::failure("the set has no floor piece (floor: false)");
                 bool over = false;
                 for (const PiecePlace& p : plan_floor(*set, points, BuildingRole::floor, 0.0, k_max_placed - std::min(places.size(), k_max_placed), &over)) {
                     places.push_back(p);
                 }
                 if (over) return CommandResult::failure("more than 20,000 pieces: build it in parts");
             }
             if (args.value("ceiling", false)) {
                 const BuildingRole role = has_role(*set, BuildingRole::ceiling) ? BuildingRole::ceiling : BuildingRole::floor;
                 if (!has_role(*set, role)) return CommandResult::failure("the set has no ceiling or floor piece");
                 bool over = false;
                 for (const PiecePlace& p : plan_floor(*set, points, role, static_cast<double>(set->height), k_max_placed - std::min(places.size(), k_max_placed), &over)) {
                     places.push_back(p);
                 }
                 if (over) return CommandResult::failure("more than 20,000 pieces: build it in parts");
             }
             if (places.empty()) return CommandResult::failure("the outline makes nothing (too small, or all in one place)");
             if (places.size() > k_max_placed) return CommandResult::failure("more than 20,000 pieces: build it in parts");
             Fetch fetch(state, args);
             return result(place_pieces(state, context, set->name, places, fetch), cut);
         }});

    Json building_points = point_list;
    building_points["minItems"] = 3;
    const auto build_building_run = [&state](const Json& args, CommandContext& context) {
        Fetch fetch(state, args);
        BuildingPlan plan;
        Json notes;
        if (CommandResult r = plan_from(state, args, fetch, plan, notes); !r.ok || r.value.contains("loading")) return r;
        CommandResult r = place_pieces(state, context, args["set"].get<std::string>(), plan.places, fetch);
        if (r.ok && !r.value.contains("loading")) r.value.update(notes);
        return r;
    };
    add(registry,
        {"build_building",
         "Builds a whole building from a building set round the outline `points` [[x, y, z], ...] (3 to 1024, "
         "closed) in one undo step: `storeys` (1 to 50, default 1) of walls as build_walls does, each a storey "
         "(the set's height) over the last, a floor on each (`floors`, default true), and a `roof`: auto (default: "
         "a gable roof on a four-sided outline with right angles, else flat), gable (two slopes at `pitch` degrees, "
         "5 to 75, default 35, rising from the long sides to a ridge along the middle, a ridge piece along it if "
         "the set has one, the short ends closed by its gable pieces or by rows of wall cut to a stepped "
         "triangle), hip (four slopes at `pitch` on a four-sided outline with right angles, meeting along hips "
         "from the corners to a ridge the span shorter than the house, a square's a pyramid; rows of roof pieces "
         "with the set's roof_hip triangle at each end, which the grey box has; a mesh one is a flat triangle, its right "
         "angle at its low corner, a module along x and z, laid a quarter turn round at each row's far end; the pitch "
         "to half a degree and rows' ends cut exactly, so hip roofs share cut pieces by footprint and pitch), flat (the set's roof pieces, else its floors, on top, cut to end on any outline; along slanting sides with the roof_hip piece, else triangles sawn from a tile; its cuts exact) or none. A gable roof's last row and column are "
         "cut up to whole sixteenths of the module, so buildings share their cut "
         "pieces; walls cut to fit are counted in walls_cut. `overhang`: how far a gable or hip roof reaches past the walls' faces, "
         "at the eaves and a gable's ends (metres, 0 to 2, default 0.4, and up to a sixteenth of the module more; at most half a module, and less at a steep roof's eaves, "
         "which hang about a fifth of a storey under the walls' top at most; 0 for houses built wall to wall, on sides in whole sixteenths of the module). "
         "`roof_edges` (default true): the set's roof_edge pieces (a trim, fascia or gutter file) run along a gable or hip roof's eaves, their tops level with the tiles, "
         "up a gable's slanting ends (never one named a gutter, which comes first at the eaves) and round a flat roof, along the walls whatever the outline (these two not with `overhang` 0), "
         "the last on each side cut to fit; a file's outer side is the one its body lies on from its own origin, +z when made round it; pieces unlike in size are not mixed (those as the one nearest the module long are laid); when none can run along an eave (corners, caps, panels, a file that cannot be read), or the building would have too many pieces with them, `no_roof_edges` says why. Windows and a door by rule (when the set has them): "
         "on each side, from its middle wall out, every `windows`th wall a window (default 2, 0 none; a side's end "
         "walls kept solid when it has three or more), and with `door` (default true) the middle wall of the longest "
         "side on the ground storey a door. With `stairs` (default true; with floors, two storeys or more and a set "
         "with stairs) a stairwell on one floor tile, open on every storey over the ground, its flights switching "
         "back, placed so every storey's floor is stepped onto at a flight's top, else as near as can be, the "
         "farthest from the door; a set's stairs must climb along x within a module, half a module wide (else "
         "left out, said in `no_stairs`). A grey box's stairs turn back at a half landing within their tile, so "
         "each storey's stand as the one under and are stepped onto and off from one side, which has floor. `height` (metres of walls; a gable rises over it) instead of storeys: as "
         "many storeys as fit (at least 1, at most 50), as Building Generator fits a footprint to a height. Returns "
         "what place_building_pieces does, with walls_cut, the roof it got and its `storeys` (`background` too).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"set", "points"}},
              {"properties",
               {{"set", name_schema()},
                {"points", building_points},
                {"storeys", {{"type", "integer"}, {"minimum", 1}, {"maximum", 50}}},
                {"floors", {{"type", "boolean"}}},
                {"roof", {{"type", "string"}, {"enum", {"auto", "none", "flat", "gable", "hip"}}}},
                {"pitch", number_schema(5, 75)},
                {"overhang", number_schema(0, 2)},
                {"roof_edges", {{"type", "boolean"}}},
                {"roof_tiles", {{"type", "boolean"}}},
                {"background", {{"type", "boolean"}}},
                {"windows", {{"type", "integer"}, {"minimum", 0}, {"maximum", 16}}},
                {"door", {{"type", "boolean"}}},
                {"stairs", {{"type", "boolean"}}},
                {"height", number_schema(0.1, 1000)}}}},
         false,
         build_building_run});

    add(registry,
        {"swap_building_pieces",
         "Swaps placed building pieces (`ids`, 1 to 20,000, things placed from a building set) for other pieces of "
         "their set where they stand, in one undo step (as Unreal's modular kit tools swap a piece in place): to "
         "`role` (a wall for a window or a door, ...; default its own) and `variant` (its number among the set's "
         "pieces of that role; default the next one when the role is kept, else picked by place as placing does). "
         "A piece cut to fit is cut the same. Things not from a set are refused. Returns each swapped id's new kit, "
         "the kits made and how many were `swapped` (already that piece: left, no undo step). `background`: as place_building_pieces.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"ids"}},
              {"properties",
               {{"ids",
                 {{"type", "array"}, {"minItems", 1}, {"maxItems", k_max_placed}, {"items", {{"type", "integer"}, {"minimum", 1}}}}},
                {"role", role_schema()},
                {"variant", {{"type", "integer"}, {"minimum", 0}}},
                {"background", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             using Of = PlacedPiece;
             Fetch fetch(state, args);
             PieceLookup lookup;
             const auto pieces_for = [&](const BuildingSet& set, BuildingRole role) -> const std::vector<const BuildingPiece*>& {
                 return lookup.pieces_for(set, role);
             };
             std::unordered_map<std::string, std::optional<Of>> known;
             const auto piece_of = [&](const world::Entity& e) -> std::optional<Of> {
                 const std::string key = e.kit + '\n' + e.name;
                 if (const auto k = known.find(key); k != known.end()) return k->second;
                 return known[key] = building_piece_of(state.scene, e, &lookup);
             };
             const std::vector<world::EntityId> ids = args["ids"].get<std::vector<world::EntityId>>();
             std::optional<BuildingRole> to_role;
             if (args.contains("role")) to_role = world::building_role_from_string(args["role"].get<std::string>());
             // (A flag and a number, not an optional: GCC at -O1 takes the optional for unset.)
             const bool by_variant = args.contains("variant");
             const usize to_variant = by_variant ? args["variant"].get<usize>() : 0;
             // One maker a set (its kits made once).
             std::vector<std::unique_ptr<KitMaker>> makers;
             const auto maker_of = [&](const BuildingSet& set) -> KitMaker& {
                 for (auto& m : makers) {
                     if (&m->set == &set) return *m;
                 }
                 makers.push_back(std::unique_ptr<KitMaker>(new KitMaker{state, set, {}, {}, {}}));
                 makers.back()->fetch = &fetch;
                 return *makers.back();
             };
             struct Swap {
                 world::EntityId id;
                 std::string kit_was, kit;
                 std::string name_was, name;
                 world::Transform at_was, at;
             };
             auto swaps = std::make_shared<std::vector<Swap>>();
             swaps->reserve(ids.size());
             std::unordered_set<world::EntityId> seen;
             usize left_sawn = 0;
             for (usize i = 0; i < ids.size(); ++i) {
                 const auto at_index = [i] { return "ids[" + std::to_string(i) + "]: "; };
                 const world::EntityId id = ids[i];
                 if (!seen.insert(id).second) continue;
                 const world::Entity* e = state.scene.find(id);
                 if (e == nullptr) return CommandResult::failure(at_index() + "no thing " + std::to_string(id));
                 const std::optional<Of> of = e->shape == world::Shape::kit ? piece_of(*e) : std::nullopt;
                 if (!of && e->shape == world::Shape::kit && sawn_kit(e->kit)) {
                     ++left_sawn; // (a tile's triangle at a slanting wall: building again saws it from another tile)
                     continue;
                 }
                 if (!of) return CommandResult::failure(at_index() + "\"" + e->name + "\" was not placed from a building set");
                 const BuildingRole role = to_role.value_or(of->role);
                 const std::vector<const BuildingPiece*>& choices = pieces_for(*of->set, role);
                 if (choices.empty()) {
                     return CommandResult::failure(at_index() + "the set \"" + of->set->name + "\" has no " + world::to_string(role) + " piece");
                 }
                 const BuildingPiece* piece = nullptr;
                 if (by_variant) {
                     if (to_variant >= choices.size()) {
                         return CommandResult::failure(at_index() + "the set has " + std::to_string(choices.size()) + " " +
                                                       world::to_string(role) + " pieces (variant 0 to " +
                                                       std::to_string(choices.size() - 1) + ")");
                     }
                     piece = choices[to_variant];
                 } else if (role == of->role) {
                     piece = choices[(of->variant + 1) % choices.size()];
                 } else {
                     piece = pick_variant(choices, e->transform.position, static_cast<u64>(role));
                 }
                 KitMaker& maker = maker_of(*of->set);
                 std::string why;
                 std::optional<std::string> kit = maker.kit_for(*piece, why);
                 const bool far_end = of->far_end && piece->mesh.empty();
                 Vec3 by = of->by;
                 world::Transform stands = e->transform;
                 // One edge of a roof for another: as long as the one it replaces, its back and top where that one's were, its outer side out.
                 if (kit && !kit->empty() && role == BuildingRole::roof_edge && of->role == role) {
                     if (!choices[of->variant]->mesh.empty()) (void)(fetch.later ? fetch.load(choices[of->variant]->mesh) : MeshLibrary::Loaded{});
                     const bool reads = !fetch.later && (state.play == nullptr || !state.play->playing());
                     std::string unread;
                     const std::optional<RoofEdgePiece> was = roof_edge_box(state, *choices[of->variant], reads, unread);
                     const std::optional<RoofEdgePiece> now = roof_edge_box(state, *piece, reads, unread);
                     if (was && now && was->hi.x - was->lo.x > 1e-3 && now->hi.x - now->lo.x > 1e-3) {
                         by.x = static_cast<float>(static_cast<double>(by.x) * (was->hi.x - was->lo.x) / (now->hi.x - now->lo.x));
                         if (std::abs(by.x - 1.0f) < 1e-4f) by.x = 1.0f;
                         if (was->turned != now->turned) stands.rotation = normalize(stands.rotation * quat_from_euler({0.0f, 180.0f, 0.0f}));
                         const auto held = [&](const RoofEdgePiece& q, const Vec3& cut, const Quat& turn) {
                             const Vec3 p{static_cast<float>((q.lo.x + q.hi.x) * 0.5) * cut.x, static_cast<float>(q.hi.y) * cut.y, static_cast<float>(q.turned ? q.hi.z : q.lo.z) * cut.z};
                             const Vec3 r = rotate(turn, Vec3{p.x * stands.scale.x, p.y * stands.scale.y, p.z * stands.scale.z});
                             return DVec3{r.x, r.y, r.z};
                         };
                         stands.position = stands.position + held(*was, of->by, e->transform.rotation) - held(*now, by, stands.rotation);
                     }
                 }
                 if (kit && (far_end || by.x != 1.0f || by.y != 1.0f || by.z != 1.0f)) kit = maker.stretched_kit_for(*kit, by, why, far_end, piece->mesh.empty() ? 0 : of->from_x, piece->mesh.empty() ? 0 : of->from_z);
                 if (!kit) return CommandResult::failure(at_index() + why);
                 const std::string name = e->name == world::to_string(of->role) ? std::string(world::to_string(role)) : e->name;
                 // (Already that piece: nothing to do, no undo step for it.)
                 if (*kit != e->kit || name != e->name) swaps->push_back({id, e->kit, *kit, e->name, name, e->transform, *kit != e->kit ? stands : e->transform});
             }
             if (CommandResult waits; fetch.holds(waits)) return waits;
             auto kits = std::make_shared<std::vector<world::Kit>>();
             Json kits_made = Json::array();
             for (auto& m : makers) {
                 for (world::Kit& k : m->made) {
                     kits_made.push_back(k.name);
                     kits->push_back(std::move(k));
                 }
             }
             const auto apply = [&state, swaps, kits](bool forward) {
                 if (forward) {
                     for (const world::Kit& k : *kits) {
                         if (state.scene.find_kit(k.name) == nullptr) state.scene.kits.push_back(k);
                     }
                 }
                 for (const Swap& s : *swaps) {
                     if (world::Entity* e = state.scene.modify(s.id)) {
                         e->kit = forward ? s.kit : s.kit_was;
                         e->name = forward ? s.name : s.name_was;
                         e->transform = forward ? s.at : s.at_was;
                     }
                 }
                 if (!forward) {
                     for (const world::Kit& k : *kits) {
                         const auto at = std::find_if(state.scene.kits.begin(), state.scene.kits.end(),
                                                      [&](const world::Kit& had) { return had.name == k.name; });
                         if (at != state.scene.kits.end()) state.scene.kits.erase(at);
                     }
                 }
             };
             if (swaps->empty()) {
                 return CommandResult::success({{"kits", Json::object()}, {"kits_made", Json::array()}, {"swapped", 0}, {"left_sawn", left_sawn}});
             }
             apply(true);
             context.record(scene_change(state, [apply] { apply(false); }, [apply] { apply(true); }));
             Json kit_of = Json::object();
             for (const Swap& s : *swaps) kit_of[std::to_string(s.id)] = s.kit;
             return CommandResult::success({{"kits", std::move(kit_of)}, {"kits_made", std::move(kits_made)}, {"swapped", swaps->size()}, {"left_sawn", left_sawn}});
         }});

    add(registry,
        {"set_building_abandoned",
         "Sets how abandoned a whole building is (`abandoned`, 0 to 1: dust on its floors, stained inside walls, earth in from "
         "its doorways, dirty glass; 0 clean, null as its pieces say), in one undo step: the thing `id` and, when it was placed from a "
         "building set, every other piece of a set that touches it or touches one that does (walls, floors, stairs, roof). "
         "Anything else (a kit that is a whole house, a mesh) is set alone. Each piece can then be given its own with "
         "set_entity's `grime`. Only what is loaded is reached (a `warning` says when not all is). Returns how many were in the `building` and the ids `changed`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id", "abandoned"}},
              {"properties",
               {{"id", {{"type", "integer"}, {"minimum", 1}}},
                {"abandoned", {{"type", {"number", "null"}}, {"minimum", 0}, {"maximum", 1}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const world::EntityId id = args["id"].get<world::EntityId>();
             const world::Entity* first = state.scene.find(id);
             if (first == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             if (first->person != 0) return CommandResult::failure("entity " + std::to_string(id) + " stands for a person: no building");
             const std::optional<float> amount = args["abandoned"].is_null() ? std::nullopt : std::optional(args["abandoned"].get<float>());
             std::vector<world::EntityId> building{id};
             PieceLookup lookup;
             usize unseen = 0;
             if (of_a_set(state.scene, *first, lookup)) building = touching_pieces(state, *first, lookup, unseen);
             struct Was {
                 world::EntityId id;
                 std::optional<float> abandoned;
             };
             auto was = std::make_shared<std::vector<Was>>();
             Json changed = Json::array();
             for (const world::EntityId one : building) {
                 const std::optional<float> had = state.scene.find(one)->material.grime.abandoned;
                 if (had == amount) continue;
                 was->push_back({one, had});
                 changed.push_back(one);
             }
             if (!was->empty()) {
                 const auto apply = [&state, was, amount](bool forward) {
                     for (const Was& w : *was) {
                         if (world::Entity* e = state.scene.modify(w.id)) e->material.grime.abandoned = forward ? amount : w.abandoned;
                     }
                 };
                 apply(true);
                 context.record(scene_change(state, [apply] { apply(false); }, [apply] { apply(true); }));
             }
             Json out = {{"building", building.size()}, {"changed", std::move(changed)}};
             if (state.world != nullptr && state.world->active(state.scene_generation) && !state.world->all_loaded()) {
                 out["warning"] = "cells of the open world not loaded now may hold more of the building: they stay as they were (set_world_streaming load_radius loads more)";
             } else if (unseen > 0) {
                 out["warning"] = std::to_string(unseen) + " building pieces have no mesh loaded and may be part of it: they stay as they were (ask again once their files are read)";
             }
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"add_grey_box_building",
         "Puts a grey-box house at `position` [x, y, z] (the Add menu's Buildings > Grey-box building): the grey-box "
         "set made first if the scene has none (make_grey_box_set), then build_building round a 12 x 8 m outline on "
         "its grid centred there and dropped onto the ground or whatever stands under it, 2 storeys with windows, a "
         "door, stairs and a gable roof that reaches past the walls (build_building with `overhang` 0 for houses wall to wall). One undo step. Returns what build_building does, and `id` its first piece "
         "(what the Add menu selects).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"position"}},
              {"properties", {{"position", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}}}}}}}},
         false,
         [&state, grey_box_run, build_building_run](const Json& args, CommandContext& context) {
             const std::string name = "grey box";
             if (find_set(state.scene.building_sets, name) == nullptr) {
                 const CommandResult made = grey_box_run(Json{{"name", name}}, context);
                 if (!made.ok) return made;
             }
             const BuildingSet* set = find_set(state.scene.building_sets, name);
             const double w = static_cast<double>(set->width);
             auto p = args["position"].get<std::vector<double>>();
             // On the ground (or what stands) under the point, its corner on the set's grid, the house round it.
             const DropHit below = drop_point(state.scene, state.meshes,
                                              Ray{DVec3{p[0], p[1] + 0.5, p[2]}, Vec3{0.0f, -1.0f, 0.0f}});
             if (!below.in_air) p[1] = below.point.y;
             const double x = std::round((p[0] - 1.5 * w) / w) * w;
             const double z = std::round((p[2] - w) / w) * w;
             const Json points = Json::array({Json::array({x, p[1], z}), Json::array({x + 3 * w, p[1], z}),
                                              Json::array({x + 3 * w, p[1], z + 2 * w}), Json::array({x, p[1], z + 2 * w})});
             CommandResult r = build_building_run(Json{{"set", name}, {"points", points}, {"storeys", 2}}, context);
             if (r.ok && !r.value["ids"].empty()) r.value["id"] = r.value["ids"][0];
             return r;
         }});
}

bool is_grey_box_set(const BuildingSet& set) {
    return !set.pieces.empty() && std::all_of(set.pieces.begin(), set.pieces.end(), [&](const BuildingPiece& p) {
        return p.mesh.empty() && p.kit == kit_name(set.name, world::to_string(p.role));
    });
}

std::string building_set_name_for(const std::vector<BuildingSet>& sets, const std::string& folder, bool* replace) {
    std::string trimmed = folder;
    while (trimmed.size() > 1 && (trimmed.back() == '/' || trimmed.back() == '\\')) trimmed.pop_back();
    const std::string dir = MeshLibrary::normalize(trimmed);
    std::string base = path_to_utf8(path_from_utf8(dir).filename());
    if (base.empty() || base == "." || base == "..") base = "building set";
    const auto from_here = [&](const BuildingSet& s) {
        return std::any_of(s.pieces.begin(), s.pieces.end(), [&](const BuildingPiece& p) {
            return !p.mesh.empty() && path_to_utf8(path_from_utf8(p.mesh).parent_path()) == dir;
        });
    };
    for (usize n = 1;; ++n) {
        const std::string name = n == 1 ? base : base + " " + std::to_string(n);
        const auto s = std::find_if(sets.begin(), sets.end(), [&](const BuildingSet& b) { return b.name == name; });
        if (s == sets.end() || from_here(*s)) {
            if (replace != nullptr) *replace = s != sets.end();
            return name;
        }
    }
}

std::string building_set_name_for(const EditorState& state, const std::string& folder, bool* replace) {
    std::vector<BuildingSet> sets = state.scene.building_sets;
    if (state.building_loads != nullptr) {
        for (const BuildingLoads::Ask& ask : state.building_loads->asks) {
            if (ask.command != "make_building_set" || !ask.args.contains("folder") || ask.scene != state.scene_generation) continue;
            std::string dir = ask.args["folder"].get<std::string>();
            while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
            BuildingSet& set = sets.emplace_back();
            set.name = ask.args["name"].get<std::string>();
            set.pieces.push_back({BuildingRole::wall, MeshLibrary::normalize(dir + "/piece.glb"), std::string(), 1.0f});
        }
    }
    return building_set_name_for(sets, folder, replace);
}

namespace {

// Rounds of loading an ask may take (files, their cuts, their stretches, and what a change to the set adds)
// before it is run without waiting.
constexpr u32 k_most_rounds = 32;

bool pictures_reading(const BuildingLoads& loads) {
    return std::any_of(loads.pictures.begin(), loads.pictures.end(), [](const auto& p) {
        return p.second.reading.valid() && p.second.reading.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
    });
}

// Whether the result says the command waits for files; which, into `ask`.
bool waits(const CommandResult& result, BuildingLoads::Ask& ask) {
    if (!result.ok || !result.value.is_object() || !result.value.value("loading", false)) return false;
    ask.waiting.clear();
    ask.next = 0;
    for (const Json& mesh : result.value["meshes"]) ask.waiting.push_back(mesh["path"].get<std::string>());
    return true;
}

void tell(const BuildingLoads::Ask& ask, const CommandResult& result) {
    if (ask.then) ask.then(result);
}
// Given up before it could run.
void tell_dropped(EditorState& state, const BuildingLoads::Ask& ask, const char* why) {
    const std::shared_ptr<BuildingLoads> loads = state.building_loads;
    loads->dropping = true;
    tell(ask, CommandResult::failure(why));
    loads->dropping = false;
}

// No more of a set's files are cut before they are built with (each way of each is a dozen meshes to keep).
constexpr usize k_warm_cuts = 64;

// Reads and cuts the Build tool's set ahead (files first: how one is cut depends on its size), each role's first
// file in all its ways to break, then each one's second and so on, those in their other ways last.
void warm_up(EditorState& state, BuildingLoads& loads) {
    const std::vector<BuildingSet>& sets = state.scene.building_sets;
    const auto stop = [&] {
        state.meshes->forget_ahead();
        // (What was not made after all does not count as made.)
        for (const std::string& file : loads.warm_files) {
            const auto made = loads.warm_made.find(file);
            if (made == loads.warm_made.end()) continue;
            const MeshLibrary::Mesh* const mesh = state.meshes->find_normalized(file);
            if (mesh != nullptr && state.meshes->ready_cut(building_piece_cut(*mesh, 1)) != nullptr) continue;
            loads.warm_mb -= made->second;
            loads.warm_made.erase(made);
        }
        loads.warm = {};
        loads.warm_files.clear();
        loads.warm_next = loads.warm_ways = loads.warm_first = 0;
        loads.warm_plan.reset();
    };
    if (state.tool.kind != ViewportTool::Kind::build || sets.empty()) {
        if (!loads.warm_files.empty()) stop();
        return;
    }
    const auto at = std::find_if(sets.begin(), sets.end(), [&](const BuildingSet& s) { return s.name == state.tool.build_set; });
    const BuildingSet& set = at != sets.end() ? *at : sets.front(); // (as the tool takes)
    if (loads.warm_scene != state.scene_generation || !(loads.warm == set)) {
        stop();
        loads.warm = set;
        loads.warm_scene = state.scene_generation;
        std::map<BuildingRole, usize> count;
        std::vector<std::pair<usize, std::string>> files;
        for (const BuildingPiece& p : set.pieces) {
            if (!p.mesh.empty() && may_be_laid(set, p)) files.emplace_back(count[p.role]++, p.mesh);
        }
        std::stable_sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::unordered_set<std::string> seen;
        for (auto& [turn, file] : files) {
            if (!seen.insert(file).second) continue;
            if (state.meshes->find_normalized(file) == nullptr) (void)state.meshes->load_later(file, false, true);
            loads.warm_files.push_back(std::move(file));
            loads.warm_first += turn == 0 ? 1u : 0u;
        }
    }
    const auto has_kit = [&](const std::string& file) {
        return std::any_of(state.scene.kits.begin(), state.scene.kits.end(), [&](const world::Kit& k) {
            return !k.pieces.empty() && k.pieces[0].whole && k.pieces[0].mesh == file;
        });
    };
    // A file's other ways, until half of what those may take (past it, how many a file gets depends on what is built
    // first) and of all that was made ahead so since the editor started, which stays in memory.
    const auto cut_ways = [&](const MeshLibrary::Mesh& mesh) {
        if (!loads.warm_plan) loads.warm_plan = std::make_shared<WaysPlan>(state.scene, *state.meshes);
        const u32 ways = loads.warm_plan->ways_of(mesh);
        if (ways < 2 || loads.warm_plan->used() > k_most_ways_mb * 0.5) return;
        if (!loads.warm_made.contains(mesh.path)) {
            const double more = (ways - 1) * way_megabytes(mesh.triangles);
            if (loads.warm_mb + more > k_most_ways_mb) return;
            loads.warm_mb += more;
            loads.warm_made.emplace(mesh.path, more);
        }
        for (u32 way = 1; way < ways; ++way) (void)state.meshes->cut_later(building_piece_cut(mesh, way), true);
    };
    // (Several a frame: those ready together go into the library, and so into the scene's lists, in one.)
    constexpr int k_a_frame = 16;
    int done = 0;
    for (; done < k_a_frame && loads.warm_next < loads.warm_files.size(); ++done) {
        const usize index = loads.warm_next;
        const std::string& file = loads.warm_files[index];
        const MeshLibrary::Mesh* const mesh = state.meshes->find_normalized(file);
        if (mesh == nullptr && state.meshes->is_loading(file)) return;
        ++loads.warm_next;
        // (One that cannot be read is said when it is built with, read anew then.)
        if (mesh == nullptr) state.meshes->forget_loading(file);
        if (mesh == nullptr || !set.breakable || index >= k_warm_cuts || mesh->box_min.x > mesh->box_max.x || has_kit(file)) continue;
        (void)state.meshes->cut_later(building_piece_cut(*mesh), true);
        if (index < loads.warm_first) cut_ways(*mesh);
    }
    if (!set.breakable || loads.warm_next < loads.warm_files.size()) return;
    loads.warm_ways = std::max(loads.warm_ways, loads.warm_first);
    for (; done < k_a_frame && loads.warm_ways < std::min(loads.warm_files.size(), k_warm_cuts); ++done) {
        const std::string& file = loads.warm_files[loads.warm_ways++];
        const MeshLibrary::Mesh* const mesh = state.meshes->find_normalized(file);
        if (mesh != nullptr && mesh->box_min.x <= mesh->box_max.x && !has_kit(file)) cut_ways(*mesh);
    }
}

// Not to be built after all: what of it could not be read is read anew when next asked for.
void let_go_of(EditorState& state, const BuildingLoads::Ask& ask) {
    for (const std::string& path : ask.waiting) state.meshes->forget_loading(path);
}

} // namespace

CommandResult build_when_ready(ai::CommandRegistry& registry, EditorState& state, const std::string& command, Json args,
                               std::function<void(const CommandResult&)> then, u64 merge_group) {
    if (state.play != nullptr && state.play->playing()) {
        // (No file is read then, and nothing waits for one.)
        const CommandResult result = registry.execute(command, args, {.merge_group = merge_group});
        if (then) then(result);
        return result;
    }
    args["background"] = true;
    BuildingLoads& loads = loads_of(state);
    BuildingLoads::Ask ask{command, std::move(args), state.scene_generation, std::chrono::steady_clock::now(), registry.undo_step(), {}, 0, 0, std::move(then), merge_group};
    if (loads.asks.empty()) {
        const CommandResult result = registry.execute(ask.command, ask.args, {.merge_group = ask.merge_group});
        if (!waits(result, ask)) {
            tell(ask, result);
            return result;
        }
        loads.asks.push_back(std::move(ask));
        return result;
    }
    loads.asks.push_back(std::move(ask));
    return CommandResult::success({{"loading", true}, {"meshes", Json::array()}});
}

void build_next_frame(ai::CommandRegistry& registry, EditorState& state, const std::string& command, Json args) {
    args["background"] = true;
    loads_of(state).asks.push_back({command, std::move(args), state.scene_generation, std::chrono::steady_clock::now(), registry.undo_step(), {}, 0, 0, {}, 0});
}

bool undo_can_drop(const EditorState& state) { return state.building_loads != nullptr && !state.building_loads->asks.empty(); }

bool drop_waiting_build(EditorState& state) {
    if (state.building_loads == nullptr) return false;
    std::vector<BuildingLoads::Ask>& asks = state.building_loads->asks;
    const auto last = std::find_if(asks.rbegin(), asks.rend(), [](const BuildingLoads::Ask& ask) { return ask.args.contains("points"); });
    if (last == asks.rend()) return false;
    const BuildingLoads::Ask ask = std::move(*last);
    asks.erase(std::next(last).base());
    let_go_of(state, ask);
    log_info("editor", ask.command + ": not built, it was still loading");
    return true;
}

std::optional<std::string> undo_waiting_build(ai::CommandRegistry& registry, EditorState& state, std::chrono::steady_clock::time_point since) {
    if (state.building_loads == nullptr || state.building_loads->asks.empty()) return std::nullopt;
    std::vector<BuildingLoads::Ask>& asks = state.building_loads->asks;
    if (asks.back().scene != state.scene_generation || registry.undo_step() > asks.back().undo_step || asks.back().asked < since) return std::nullopt;
    const BuildingLoads::Ask ask = std::move(asks.back());
    asks.pop_back();
    let_go_of(state, ask);
    tell_dropped(state, ask, "undone while its files were read");
    return ask.command;
}

void building_frame(ai::CommandRegistry& registry, EditorState& state) {
    if (state.meshes == nullptr || (state.play != nullptr && state.play->playing())) return;
    if (state.building_loads == nullptr && (state.tool.kind != ViewportTool::Kind::build || state.scene.building_sets.empty())) return;
    BuildingLoads& loads = loads_of(state);
    warm_up(state, loads);
    // (Another scene was opened while they waited.)
    std::vector<BuildingLoads::Ask> dropped;
    for (BuildingLoads::Ask& ask : loads.asks) {
        if (ask.scene != state.scene_generation) dropped.push_back(std::move(ask));
    }
    if (!dropped.empty()) {
        std::erase_if(loads.asks, [&](const BuildingLoads::Ask& ask) { return ask.scene != state.scene_generation; });
        for (const BuildingLoads::Ask& ask : dropped) {
            let_go_of(state, ask);
            tell_dropped(state, ask, "another scene was opened while its files were read");
        }
    }
    if (loads.asks.empty() || pictures_reading(loads)) return;
    BuildingLoads::Ask& front = loads.asks.front();
    while (front.next < front.waiting.size() && !state.meshes->is_loading(front.waiting[front.next])) ++front.next;
    if (front.next < front.waiting.size()) return;
    // (Out of the list while it runs: what it calls may ask for more.)
    BuildingLoads::Ask ask = std::move(front);
    loads.asks.erase(loads.asks.begin());
    if (++ask.rounds > k_most_rounds) ask.args.erase("background");
    const u64 step = registry.undo_step();
    const CommandResult result = registry.execute(ask.command, ask.args, {.merge_group = ask.merge_group});
    // (Those asked after it are still the last thing done, if they were.)
    for (BuildingLoads::Ask& later : loads.asks) {
        if (later.undo_step >= step) later.undo_step = registry.undo_step();
    }
    if (waits(result, ask)) {
        loads.asks.insert(loads.asks.begin(), std::move(ask));
        return;
    }
    if (!result.ok && !ask.then) log_warning("editor", ask.command + ": " + result.error);
    tell(ask, result);
}

} // namespace giant::editor
