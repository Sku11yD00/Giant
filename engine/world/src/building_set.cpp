#include "giant/world/building_set.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

namespace giant::world {

namespace {

constexpr std::array<const char*, k_building_role_count> k_role_names = {
    "wall",  "window",  "door",      "corner",     "inner_corner", "half_wall", "floor", "ceiling",
    "roof",  "roof_edge", "roof_ridge", "gable",   "stairs",       "pillar",    "trim",
    "roof_hip", "roof_tile"};

// A file name's words, lower case: split at anything not a letter or digit, and where a capital follows a small
// letter ("InnerCorner": inner, corner) or digits meet letters. The ending (".glb") is not a word.
std::vector<std::string> words_of(std::string_view name) {
    if (const usize dot = name.find_last_of('.'); dot != std::string_view::npos && dot > 0) name = name.substr(0, dot);
    std::vector<std::string> words;
    std::string word;
    char before = 0;
    for (usize i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool letter = std::isalnum(static_cast<unsigned char>(c)) != 0;
        const auto uc = static_cast<unsigned char>(c);
        const auto ub = static_cast<unsigned char>(before);
        // (A capital after a small letter, and a digit next to a letter, start a word: "WallWindow01"; so
        // does the last of a run of capitals before a small letter: "SMWall" is SM, Wall.)
        // (Two small letters after it, so a plural "WALLs" stays one word.)
        const auto un = static_cast<unsigned char>(i + 2 < name.size() && std::islower(static_cast<unsigned char>(name[i + 2])) ? name[i + 1] : '\0');
        const bool split = !letter || (std::isupper(uc) && std::islower(ub)) || (std::isdigit(uc) && std::isalpha(ub)) ||
                           (std::isalpha(uc) && std::isdigit(ub)) || (std::isupper(uc) && std::isupper(ub) && std::islower(un));
        if (split && !word.empty()) {
            words.push_back(word);
            word.clear();
        }
        if (letter) word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        before = c;
    }
    if (!word.empty()) words.push_back(word);
    return words;
}

} // namespace

const char* to_string(BuildingRole role) { return k_role_names[static_cast<usize>(role)]; }

std::optional<BuildingRole> building_role_from_string(std::string_view name) {
    for (usize i = 0; i < k_role_names.size(); ++i) {
        if (name == k_role_names[i]) return static_cast<BuildingRole>(i);
    }
    return std::nullopt;
}

std::optional<BuildingRole> role_from_file_name(std::string_view file_name) {
    // (Only the last path part.)
    if (const usize slash = file_name.find_last_of("/\\"); slash != std::string_view::npos) file_name = file_name.substr(slash + 1);
    const std::vector<std::string> words = words_of(file_name);
    const std::set<std::string> has(words.begin(), words.end());
    const auto any = [&](std::initializer_list<const char*> list) {
        return std::any_of(list.begin(), list.end(), [&](const char* w) { return has.contains(w); });
    };
    // The most telling first: a stair wall is stairs, a window wall a window, a roof's edge a roof edge.
    // A railing or banister is trim whatever it stands on ("Stair_Railing").
    if (any({"railing", "banister", "balustrade", "handrail"})) return BuildingRole::trim;
    if (any({"stair", "stairs", "staircase", "steps", "stairway"})) return BuildingRole::stairs;
    if (any({"gable"})) return BuildingRole::gable;
    if (any({"ridge"})) return BuildingRole::roof_ridge;
    // (A "Roof_Hip" file is a roof piece by its name: packs' hips are corner pieces of their own pitch, not
    // the flat triangle the roof_hip role lays. That role is set by hand.)
    // (One of many that cover a roof: "Shingle_01", "RoofTile", "Pantile". With "roof" a word of its own ("Roof_Slate_4x4") it
    // may be a whole piece of covered roof, so it is one: its role is set by hand.)
    if (any({"shingle", "shingles", "slate", "slates", "rooftile", "rooftiles", "pantile", "pantiles"}) &&
        !any({"roof", "roofing", "wall", "walls", "floor", "panel", "edge", "corner", "door", "doors", "window", "windows"})) return BuildingRole::roof_tile;
    const bool guttered = any({"gutter", "gutters", "guttering", "fascia", "fascias", "facia", "facias"});
    if (any({"roof", "roofing", "rooftop"})) {
        return any({"edge", "eave", "eaves", "trim", "end", "side", "corner"}) || guttered ? BuildingRole::roof_edge : BuildingRole::roof;
    }
    // (An opening wins over what it is in: a skylight's ceiling is a window, a hatch's floor a door.)
    if (any({"door", "doors", "doorway", "doorframe", "entrance", "entry", "gate", "gateway", "archway"})) return BuildingRole::door;
    if (any({"window", "windows", "win", "wnd", "glass", "glazed"})) return BuildingRole::window;
    const bool walled = any({"wall", "walls", "facade"});
    // (Along a roof's eaves: "Gutter_A", "Fascia_Board", "Eaves_Corner"; not a wall's, nor a street's gutter.)
    if ((guttered || any({"eave", "eaves"})) && !walled &&
        !any({"street", "road", "sidewalk", "pavement", "curb", "kerb", "floor"})) return BuildingRole::roof_edge;
    // (A floor's or ceiling's corner piece is a floor or ceiling, not a post; a foundation wall a wall.)
    if (!walled && any({"ceiling", "ceil"})) return BuildingRole::ceiling;
    if (!walled && any({"floor", "flooring", "foundation", "slab", "deck"})) return BuildingRole::floor;
    if (any({"corner", "crn", "angle"})) {
        return any({"in", "inner", "inside", "interior", "concave", "int"}) ? BuildingRole::inner_corner : BuildingRole::corner;
    }
    // ("Tile" alone is a floor tile; with "wall" a wall's.)
    if (!walled && any({"tile", "tiles"})) return BuildingRole::floor;
    if (any({"pillar", "column", "post", "pole"})) return BuildingRole::pillar;
    if (any({"trim", "cornice", "molding", "moulding", "beam", "frieze", "plinth", "skirting"})) return BuildingRole::trim;
    if (walled || any({"panel", "plank", "planks", "fence"})) {
        return any({"half", "short", "small", "narrow", "mini", "filler"}) ? BuildingRole::half_wall : BuildingRole::wall;
    }
    return std::nullopt;
}

std::string building_set_problem(const BuildingSet& set) {
    if (set.name.empty()) return "a building set needs a name";
    const auto good = [](float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    if (!good(set.width, 0.1f, 100.0f)) return "width must be 0.1 to 100 metres";
    if (!good(set.height, 0.1f, 100.0f)) return "height must be 0.1 to 100 metres";
    if (!good(set.thickness, 0.0f, 10.0f)) return "thickness must be 0 to 10 metres";
    if (set.pieces.size() > k_max_building_pieces) return "at most " + std::to_string(k_max_building_pieces) + " pieces";
    for (usize i = 0; i < set.pieces.size(); ++i) {
        const BuildingPiece& p = set.pieces[i];
        const std::string at = "piece " + std::to_string(i) + ": ";
        if (p.mesh.empty() == p.kit.empty()) return at + "give a mesh file or a kit, one of them";
        if (!good(p.weight, 0.0f, 100.0f)) return at + "weight must be 0 to 100";
    }
    return {};
}

std::vector<const BuildingPiece*> pieces_of(const BuildingSet& set, BuildingRole role) {
    std::vector<const BuildingPiece*> out;
    for (const BuildingPiece& p : set.pieces) {
        if (p.role == role) out.push_back(&p);
    }
    return out;
}

} // namespace giant::world
