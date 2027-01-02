#include "giant/world/scene.h"
#include "giant/world/clock.h"
#include "giant/world/far_ground.h"
#include "giant/world/mods.h"
#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/people.h"
#include "giant/world/routes.h"
#include "giant/world/water.h"

#include "giant/core/assert.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <limits>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace giant::world {

namespace {

// Numbers as one line of text, each as the shortest decimal that reads back as it ("0.6" for
// 0.6f, not every digit of its double): a baked decal or thing a short line in the scene's text.
void put_number(std::string& out, double v) {
    char text[32];
    const auto [end, ec] = std::to_chars(text, text + sizeof text, v);
    if (!out.empty()) out += ' ';
    out.append(text, ec == std::errc{} ? end : text);
}
void put_number(std::string& out, float v) {
    char text[32];
    const auto [end, ec] = std::to_chars(text, text + sizeof text, v);
    if (!out.empty()) out += ' ';
    out.append(text, ec == std::errc{} ? end : text);
}
void put_number(std::string& out, u32 v) {
    char text[16];
    const auto [end, ec] = std::to_chars(text, text + sizeof text, v);
    if (!out.empty()) out += ' ';
    out.append(text, ec == std::errc{} ? end : text);
}
// Reads `n` numbers from such a line (finite, within a float's range), or none.
bool read_numbers(const std::string& line, double* out, usize n) {
    const char* at = line.data();
    const char* const end = line.data() + line.size();
    for (usize k = 0; k < n; ++k) {
        while (at < end && *at == ' ') ++at;
        const auto [next, ec] = std::from_chars(at, end, out[k]);
        if (ec != std::errc{} || next == at || !std::isfinite(out[k]) || std::abs(out[k]) > 1.0e30) return false;
        at = next;
    }
    while (at < end && *at == ' ') ++at;
    return at == end;
}
bool whole_u32(double v) { return v >= 0.0 && v <= 4294967295.0 && v == std::floor(v); }

} // namespace

namespace {

using Json = nlohmann::ordered_json;

constexpr const char* k_format = "giant-scene";
constexpr int k_version = 1;

} // namespace

float surface_density(Surface s) {
    switch (s) {
    case Surface::concrete: return 2400.0f;
    case Surface::brick: return 1900.0f;
    case Surface::stone: return 2600.0f;
    case Surface::wood: return 600.0f;
    case Surface::plaster: return 1200.0f;
    case Surface::drywall: return 700.0f;
    case Surface::glass: return 2500.0f;
    case Surface::metal: return 7850.0f;
    case Surface::dirt: return 1500.0f;
    case Surface::standard:
    case Surface::flesh:
    case Surface::foliage: return 1000.0f;
    }
    return 1000.0f;
}

usize KitCuts::size() const { return m_kits != nullptr ? m_kits->size() : 0; }
const Kit& KitCuts::operator[](usize i) const { return (*m_kits)[i]; }
const Kit* KitCuts::begin() const { return m_kits != nullptr ? m_kits->data() : nullptr; }
const Kit* KitCuts::end() const { return m_kits != nullptr ? m_kits->data() + m_kits->size() : nullptr; }
void KitCuts::set(std::vector<Kit> kits) {
    m_kits = kits.empty() ? nullptr : std::make_shared<const std::vector<Kit>>(std::move(kits));
}
bool KitCuts::operator==(const KitCuts& other) const {
    return m_kits == other.m_kits || (m_kits != nullptr && other.m_kits != nullptr && *m_kits == *other.m_kits);
}

namespace {
constexpr char k_cut_name = '\x1f'; // between a kit's name and which of its other cuts it is
}

u32 default_kit_cuts(usize pieces) { return static_cast<u32>(std::clamp<usize>(1000 / std::max<usize>(pieces, 1), 2, 4)); }

namespace {
u64 scattered(u64 id) {
    u64 h = id * 0x9E3779B97F4A7C15ull;
    h ^= h >> 32;
    h *= 0xD6E8FEB86659FD93ull;
    h ^= h >> 32;
    return h;
}
} // namespace

const Kit& cut_for(const Kit& kit, u64 id) {
    if (kit.other_cuts.empty()) return kit;
    const u64 ways = kit.other_cuts.size() + 1;
    u64 n = 0;
    if (!kit.in_turn && (kit.pieces.empty() || kit.pieces.front().whole)) {
        n = scattered(id) % ways; // (any of them: what games have saved of such kits goes by it)
    } else {
        // Walls placed one after another stand side by side: each run of `ways` ids goes through all of them, from
        // any one, up or down, so no more than two in a row are alike.
        const u64 h = scattered(id / ways);
        const u64 along = id % ways;
        n = (h % ways + ((h >> 32) % 2 == 0 ? along : ways - along)) % ways;
    }
    return n == 0 ? kit : kit.other_cuts[n - 1];
}

void match_cuts(Kit& kit) {
    if (kit.other_cuts.empty()) return;
    std::vector<Kit> cuts(kit.other_cuts.begin(), kit.other_cuts.end());
    for (usize n = 0; n < cuts.size(); ++n) {
        std::vector<KitPiece> pieces = std::move(cuts[n].pieces);
        Kit& cut = cuts[n];
        cut = Kit{};
        cut.name = kit.name + k_cut_name + std::to_string(n + 2);
        cut.pieces = std::move(pieces);
        cut.breakable = kit.breakable;
        cut.strength = kit.strength;
        cut.hold = kit.hold;
        cut.break_effects = kit.break_effects;
        cut.bend = kit.bend;
        cut.burns = kit.burns;
        cut.joins = kit.joins;
        cut.own_look = kit.own_look;
        cut.in_turn = kit.in_turn;
        cut.cuts = 1;
    }
    kit.other_cuts.set(std::move(cuts));
}

bool same_pieces(const Kit& a, const Kit& b) {
    if (!(a.pieces == b.pieces)) return false;
    return a.other_cuts == b.other_cuts || std::equal(a.other_cuts.begin(), a.other_cuts.end(), b.other_cuts.begin(), b.other_cuts.end(),
                                                      [](const Kit& x, const Kit& y) { return x.pieces == y.pieces; });
}

bool kit_name_ok(std::string_view name) {
    return std::none_of(name.begin(), name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; });
}

std::string_view name_of_kit(std::string_view cut) { return cut.substr(0, cut.rfind(k_cut_name)); }

bool has_whole(const Kit& kit) {
    return std::any_of(kit.pieces.begin(), kit.pieces.end(), [](const KitPiece& p) { return p.whole; });
}

bool piece_drawn(const KitPiece& p, bool kit_has_whole, bool broken, bool loose, bool split) {
    if (p.whole) return !broken;
    if (split) return false;
    if (loose) return true; // (a cut piece comes loose only once its parent split)
    if (p.parent != k_no_parent) return false; // stands for nothing while its parent holds
    return broken || !kit_has_whole;
}

const char* to_string(Shape shape) {
    switch (shape) {
    case Shape::cube: return "cube";
    case Shape::sphere: return "sphere";
    case Shape::plane: return "plane";
    case Shape::mesh: return "mesh";
    case Shape::kit: return "kit";
    case Shape::decal: return "decal";
    case Shape::cloth: return "cloth";
    case Shape::rope: return "rope";
    }
    return "cube";
}

std::optional<Shape> shape_from_string(std::string_view name) {
    for (const Shape s : {Shape::cube, Shape::sphere, Shape::plane, Shape::mesh, Shape::kit, Shape::decal,
                          Shape::cloth, Shape::rope}) {
        if (name == to_string(s)) {
            return s;
        }
    }
    return std::nullopt;
}

const char* to_string(ClothPin pin) {
    switch (pin) {
    case ClothPin::top: return "top";
    case ClothPin::corners: return "corners";
    case ClothPin::left: return "left";
    }
    return "top";
}

std::optional<ClothPin> cloth_pin_from_string(std::string_view name) {
    for (const ClothPin p : {ClothPin::top, ClothPin::corners, ClothPin::left}) {
        if (name == to_string(p)) {
            return p;
        }
    }
    return std::nullopt;
}

const char* to_string(RopeLook look) {
    switch (look) {
    case RopeLook::rope: return "rope";
    case RopeLook::chain: return "chain";
    case RopeLook::cable: return "cable";
    }
    return "rope";
}

std::optional<RopeLook> rope_look_from_string(std::string_view name) {
    for (const RopeLook l : {RopeLook::rope, RopeLook::chain, RopeLook::cable}) {
        if (name == to_string(l)) {
            return l;
        }
    }
    return std::nullopt;
}

std::string rope_problem(const RopeSettings& rope) {
    const auto in = [](float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    if (!std::isfinite(rope.end.x) || !std::isfinite(rope.end.y) || !std::isfinite(rope.end.z)) return "rope: end must be three numbers";
    const double span = std::sqrt(static_cast<double>(rope.end.x) * rope.end.x + static_cast<double>(rope.end.y) * rope.end.y +
                                  static_cast<double>(rope.end.z) * rope.end.z);
    if (span < 0.05 || span > static_cast<double>(k_max_rope_span)) return "rope: end must be 0.05 to 100 metres from the origin";
    if (!in(rope.slack, 1.0f, 3.0f)) return "rope: slack must be 1 to 3";
    if (!in(rope.thickness, 0.005f, 0.5f)) return "rope: thickness must be 0.005 to 0.5";
    if (!in(rope.weight, 0.01f, 50.0f)) return "rope: weight must be 0.01 to 50";
    if (rope.look != RopeLook::rope && rope.look != RopeLook::chain && rope.look != RopeLook::cable) return "rope: look must be rope, chain or cable";
    for (const RopeTie* tie : {&rope.tie_start, &rope.tie_end}) {
        if (tie->to != 0 && tie->part != 0) return "rope: an end is tied to an entity or to a part, not both";
        if (!in(tie->at.x, -k_max_rope_tie_at, k_max_rope_tie_at) || !in(tie->at.y, -k_max_rope_tie_at, k_max_rope_tie_at) ||
            !in(tie->at.z, -k_max_rope_tie_at, k_max_rope_tie_at)) {
            return "rope: where an end is tied must be within 1000 of the thing's origin, in its own space";
        }
    }
    return {};
}

const char* to_string(SwingHinge hinge) {
    switch (hinge) {
    case SwingHinge::free: return "free";
    case SwingHinge::x: return "x";
    }
    return "free";
}

std::optional<SwingHinge> swing_hinge_from_string(std::string_view name) {
    for (const SwingHinge h : {SwingHinge::free, SwingHinge::x}) {
        if (name == to_string(h)) {
            return h;
        }
    }
    return std::nullopt;
}

const char* to_string(LampKind kind) {
    switch (kind) {
    case LampKind::point: return "point";
    case LampKind::spot: return "spot";
    case LampKind::rect: return "rect";
    }
    return "point";
}

const char* to_string(HairAxes axes) {
    switch (axes) {
    case HairAxes::y_up: return "y_up";
    case HairAxes::z_up: return "z_up";
    case HairAxes::z_up_left: return "z_up_left";
    }
    return "y_up";
}

std::optional<HairAxes> hair_axes_from_string(std::string_view name) {
    for (const HairAxes a : {HairAxes::y_up, HairAxes::z_up, HairAxes::z_up_left}) {
        if (name == to_string(a)) {
            return a;
        }
    }
    return std::nullopt;
}

const char* to_string(MirrorFacing facing) {
    switch (facing) {
    case MirrorFacing::front: return "front";
    case MirrorFacing::up: return "up";
    }
    return "front";
}

std::optional<MirrorFacing> mirror_facing_from_string(std::string_view name) {
    for (const MirrorFacing f : {MirrorFacing::front, MirrorFacing::up}) {
        if (name == to_string(f)) return f;
    }
    return std::nullopt;
}

std::optional<LampKind> lamp_kind_from_string(std::string_view name) {
    for (const LampKind k : {LampKind::point, LampKind::spot, LampKind::rect}) {
        if (name == to_string(k)) {
            return k;
        }
    }
    return std::nullopt;
}

const char* to_string(Collision collision) {
    switch (collision) {
    case Collision::automatic: return "automatic";
    case Collision::exact: return "exact";
    case Collision::hulls: return "hulls";
    case Collision::hull: return "hull";
    case Collision::box: return "box";
    }
    return "automatic";
}

const char* to_string(BodyKind body) {
    switch (body) {
    case BodyKind::fixed: return "fixed";
    case BodyKind::dynamic: return "dynamic";
    case BodyKind::none: return "none";
    }
    return "fixed";
}

GrimeValues grime_of(const Material& m, std::optional<float> placement) {
    GrimeValues g;
    const auto given = [](const std::optional<float>& v, float automatic, float lo, float hi) {
        return v && std::isfinite(*v) ? std::clamp(*v, lo, hi) : automatic;
    };
    if (m.skin || m.eye || m.hair_cards) return g; // (shaded by their own looks)
    g.abandoned = given(m.grime.abandoned, given(placement, 0.0f, 0.0f, 1.0f), 0.0f, 1.0f);
    if (m.glass) { // (its own wear alone)
        // (Years of nobody wiping it.)
        const auto left = [&](float automatic, float most) { return automatic + (most - automatic) * g.abandoned; };
        g.smudges = given(m.grime.smudges, left(k_glass_smudges, 0.5f), 0.0f, 1.0f);
        g.prints = given(m.grime.prints, k_glass_prints, 0.0f, 1.0f);
        g.dust = given(m.grime.dust, left(k_glass_dust, 0.85f), 0.0f, 1.0f);
        g.spots = given(m.grime.spots, left(k_glass_spots, 0.6f), 0.0f, 1.0f);
        return g;
    }
    // Each surface's: loose things (wood, dirt) vary most from copy to copy; what is laid edge to edge
    // (brick walls, concrete slabs, plaster) hardly, or each joint shows as a step, their dirt in the blotches instead.
    // Concrete and dirt take the most blotches, foliage the fewest.
    float tone = 0.1f;
    float noise = 0.2f;
    float size = 3.0f;
    float ground = 0.0f;
    float up = 0.6f;
    float seam = 0.0f;
    float streaks = 0.0f;
    float algae = 0.0f;
    switch (m.surface) {
    case Surface::standard: tone = 0.1f; noise = 0.2f; size = 3.0f; ground = 0.3f; up = 0.6f; seam = 0.18f; break;
    case Surface::flesh: tone = 0.0f; noise = 0.0f; break;
    case Surface::wood: tone = 0.14f; noise = 0.15f; size = 1.5f; ground = 0.4f; up = 0.6f; seam = 0.18f; streaks = 0.2f; algae = 0.3f; break;
    case Surface::glass: tone = 0.0f; noise = 0.0f; break;
    case Surface::dirt: tone = 0.22f; noise = 0.3f; size = 4.0f; seam = 0.25f; break;
    case Surface::foliage: tone = 0.16f; noise = 0.1f; size = 2.0f; break;
    case Surface::brick: tone = 0.03f; noise = 0.25f; size = 3.0f; ground = 0.5f; up = 0.8f; seam = 0.22f; streaks = 0.35f; algae = 0.35f; break;
    case Surface::concrete: tone = 0.03f; noise = 0.25f; size = 4.0f; ground = 0.5f; up = 0.8f; seam = 0.22f; streaks = 0.5f; algae = 0.35f; break;
    case Surface::metal: tone = 0.08f; noise = 0.2f; size = 2.0f; ground = 0.25f; up = 0.4f; seam = 0.12f; streaks = 0.3f; break;
    case Surface::stone: tone = 0.1f; noise = 0.3f; size = 4.0f; ground = 0.5f; up = 0.8f; seam = 0.22f; streaks = 0.35f; algae = 0.5f; break;
    case Surface::plaster: tone = 0.02f; noise = 0.2f; size = 4.0f; ground = 0.4f; up = 0.8f; seam = 0.22f; streaks = 0.5f; algae = 0.3f; break;
    case Surface::drywall: tone = 0.02f; noise = 0.08f; size = 3.0f; break;
    }
    g.copy_tone = given(m.grime.copy_tone, tone, 0.0f, 1.0f);
    g.noise = given(m.grime.noise, noise, 0.0f, 1.0f);
    g.ground = given(m.grime.ground, ground, 0.0f, 1.0f);
    g.ground_height = given(m.grime.ground_height, up, k_grime_ground_height_min, k_grime_ground_height_max);
    g.seam = given(m.grime.seam, seam, 0.0f, k_grime_seam_max);
    g.streaks = given(m.grime.streaks, streaks, 0.0f, 1.0f);
    g.algae = given(m.grime.algae, algae, 0.0f, 1.0f);
    g.noise_size = given(m.grime.noise_size, size, k_grime_noise_size_min, k_grime_noise_size_max);
    return g;
}

float piece_strength(const Kit& kit, usize piece) {
    const float strength = kit.strength > 0.0f ? kit.strength : k_default_kit_strength;
    if (piece < kit.pieces.size()) {
        if (kit.pieces[piece].strength > 0.0f) return kit.pieces[piece].strength;
        const Material& m = kit.pieces[piece].material;
        if (m.glass || m.surface == Surface::glass) return strength * k_glass_strength_share;
    }
    return strength;
}

const char* to_string(Surface surface) {
    switch (surface) {
    case Surface::standard: return "standard";
    case Surface::flesh: return "flesh";
    case Surface::wood: return "wood";
    case Surface::glass: return "glass";
    case Surface::dirt: return "dirt";
    case Surface::foliage: return "foliage";
    case Surface::brick: return "brick";
    case Surface::concrete: return "concrete";
    case Surface::metal: return "metal";
    case Surface::stone: return "stone";
    case Surface::plaster: return "plaster";
    case Surface::drywall: return "drywall";
    }
    return "standard";
}

std::optional<Surface> surface_from_string(std::string_view name) {
    for (usize i = 0; i < k_surface_count; ++i) {
        const Surface s = static_cast<Surface>(i);
        if (name == to_string(s)) return s;
    }
    return std::nullopt;
}

namespace {

// Words that say what a thing is made of, and how surely: what it is (3: leaves, on whatever
// tree), what it is built of (2), and what only hints at it (1: what lies on it, a kind of tree,
// a window, whose frame is no glass). The surest word in a name wins, the first of those as sure:
// "Mossy_Rock" is stone, "Window_Frame_Wood" wood, "Maple_Leaf" foliage.
struct SurfaceWord {
    std::string_view word;
    Surface surface;
    u8 sure = 2;
};
constexpr SurfaceWord k_surface_words[] = {
    {"leaf", Surface::foliage, 3}, {"leaves", Surface::foliage, 3}, {"foliage", Surface::foliage, 3}, {"needles", Surface::foliage, 3},
    {"fern", Surface::foliage, 3}, {"shrub", Surface::foliage, 3}, {"hedge", Surface::foliage, 3}, {"bush", Surface::foliage, 3},
    {"drywall", Surface::drywall}, {"plasterboard", Surface::drywall}, {"gypsum", Surface::drywall}, {"sheetrock", Surface::drywall},
    {"plaster", Surface::plaster}, {"stucco", Surface::plaster},
    {"brick", Surface::brick}, {"brickwork", Surface::brick}, {"masonry", Surface::brick},
    {"concrete", Surface::concrete}, {"cement", Surface::concrete}, {"asphalt", Surface::concrete}, {"tarmac", Surface::concrete},
    {"cinder", Surface::concrete}, {"cinderblock", Surface::concrete}, {"pavement", Surface::concrete},
    {"stone", Surface::stone}, {"rock", Surface::stone}, {"rocky", Surface::stone}, {"marble", Surface::stone}, {"granite", Surface::stone},
    {"cobble", Surface::stone}, {"slate", Surface::stone}, {"basalt", Surface::stone}, {"boulder", Surface::stone}, {"cliff", Surface::stone},
    {"travertine", Surface::stone}, {"terrazzo", Surface::stone},
    {"glass", Surface::glass}, {"glazing", Surface::glass},
    {"metal", Surface::metal}, {"metallic", Surface::metal}, {"steel", Surface::metal}, {"iron", Surface::metal}, {"chrome", Surface::metal},
    {"aluminium", Surface::metal}, {"aluminum", Surface::metal}, {"copper", Surface::metal}, {"brass", Surface::metal}, {"bronze", Surface::metal},
    {"rebar", Surface::metal}, {"girder", Surface::metal}, {"stainless", Surface::metal}, {"galvanized", Surface::metal}, {"galvanised", Surface::metal},
    {"corrugated", Surface::metal},
    {"wood", Surface::wood}, {"wooden", Surface::wood}, {"timber", Surface::wood}, {"plank", Surface::wood}, {"lumber", Surface::wood},
    {"bark", Surface::wood}, {"parquet", Surface::wood},
    {"skin", Surface::flesh}, {"flesh", Surface::flesh},
    {"rust", Surface::metal, 1}, {"rusty", Surface::metal, 1}, {"rusted", Surface::metal, 1},
    {"window", Surface::glass, 1}, {"windshield", Surface::glass, 1}, {"windscreen", Surface::glass, 1}, {"mirror", Surface::glass, 1},
    {"oak", Surface::wood, 1}, {"pine", Surface::wood, 1}, {"birch", Surface::wood, 1}, {"maple", Surface::wood, 1}, {"walnut", Surface::wood, 1},
    {"cedar", Surface::wood, 1}, {"spruce", Surface::wood, 1}, {"mahogany", Surface::wood, 1}, {"tree", Surface::wood, 1}, {"branch", Surface::wood, 1},
    {"log", Surface::wood, 1},
    {"grass", Surface::foliage, 1}, {"ivy", Surface::foliage, 1}, {"moss", Surface::foliage, 1},
    {"dirt", Surface::dirt, 1}, {"mud", Surface::dirt, 1}, {"soil", Surface::dirt, 1}, {"sand", Surface::dirt, 1}, {"gravel", Surface::dirt, 1},
};
// Words a longer one may end in ("limestone", "driftwood", "redbrick"): not "glass" (fibreglass is none).
constexpr std::string_view k_surface_ends[] = {"stone", "wood", "brick", "concrete", "steel", "leaf", "leaves"};
// What a word may run on into ("stonewall", "woodfloor", "metalroof").
constexpr std::string_view k_built[] = {"wall", "walls", "floor", "floors", "flooring", "roof", "roofing", "plank", "planks", "panel", "panels", "beam", "beams",
                                        "door", "doors", "tile", "tiles", "block", "blocks", "fence", "grain", "trim", "ceiling", "path", "pillar",
                                        "column", "frame", "sheet", "plate", "work", "siding", "pane", "board", "boards"};
// Beside "window" these say it is what goes round the glass.
constexpr std::string_view k_round_glass[] = {"frame", "trim", "sill", "ledge", "shutter", "shutters", "casing", "molding", "moulding"};

// The words of a name, in small letters: runs of letters, parted where a capital starts a word
// ("M_RedBrick_01": m, red, brick; "PBRStone": pbr, stone).
std::vector<std::string> words_of(std::string_view text) {
    const auto letter = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; };
    const auto big = [](char c) { return std::isupper(static_cast<unsigned char>(c)) != 0; };
    std::vector<std::string> words;
    std::string word;
    const auto end = [&] {
        if (!word.empty()) words.push_back(std::move(word));
        word.clear();
    };
    for (usize i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (!letter(c)) {
            end();
            continue;
        }
        if (big(c) && !word.empty() && (!big(text[i - 1]) || (i + 1 < text.size() && letter(text[i + 1]) && !big(text[i + 1])))) end();
        word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    end();
    return words;
}

std::optional<Surface> surface_in(std::string_view text) {
    const std::vector<std::string> words = words_of(text);
    const bool round_glass = std::any_of(words.begin(), words.end(), [](const std::string& w) {
        return std::find(std::begin(k_round_glass), std::end(k_round_glass), w) != std::end(k_round_glass);
    });
    std::optional<Surface> best;
    u8 sure = 0;
    for (const std::string_view word : words) {
        for (const SurfaceWord& w : k_surface_words) {
            if (w.sure <= sure || !word.starts_with(w.word)) continue;
            if (round_glass && w.surface == Surface::glass && w.sure == 1) continue;
            const std::string_view rest = word.substr(w.word.size());
            const bool whole = rest.empty() || rest == "s" || rest == "es";
            const bool runs_on = w.sure == 2 && std::find(std::begin(k_built), std::end(k_built), rest) != std::end(k_built);
            if (whole || runs_on) best = w.surface, sure = w.sure;
        }
        for (const std::string_view ending : k_surface_ends) {
            const std::string_view one = word.ends_with('s') && !ending.ends_with('s') ? word.substr(0, word.size() - 1) : word;
            if (!one.ends_with(ending) || one.size() == ending.size()) continue;
            for (const SurfaceWord& w : k_surface_words)
                if (w.word == ending && w.sure > sure) best = w.surface, sure = w.sure;
        }
    }
    return best;
}

} // namespace

Surface guess_surface(std::string_view material_name, std::span<const std::string_view> image_names, float metallic, bool glass) {
    if (const auto s = surface_in(material_name)) return *s;
    for (const std::string_view image : image_names) {
        // (An image's own name, not its folders': "Textures/Wood/..." says less than the file's.)
        const usize slash = image.find_last_of("/\\");
        if (const auto s = surface_in(slash == std::string_view::npos ? image : image.substr(slash + 1))) return *s;
    }
    if (glass) return Surface::glass;
    if (metallic >= 0.5f) return Surface::metal;
    return Surface::standard;
}

const char* to_string(SeasonTurn turn) {
    switch (turn) {
    case SeasonTurn::automatic: return "automatic";
    case SeasonTurn::evergreen: return "evergreen";
    case SeasonTurn::leaves: return "leaves";
    case SeasonTurn::grass: return "grass";
    }
    return "automatic";
}

const char* to_string(GlowMotion motion) {
    switch (motion) {
    case GlowMotion::steady: return "steady";
    case GlowMotion::flicker: return "flicker";
    case GlowMotion::pulse: return "pulse";
    case GlowMotion::blink: return "blink";
    }
    return "steady";
}

std::optional<GlowMotion> glow_motion_from_string(std::string_view name) {
    for (const GlowMotion m : {GlowMotion::steady, GlowMotion::flicker, GlowMotion::pulse, GlowMotion::blink}) {
        if (name == to_string(m)) return m;
    }
    return std::nullopt;
}

float glow_share(GlowMotion motion, float dip, float speed, double seconds, u64 seed) {
    dip = std::isfinite(dip) ? std::clamp(dip, 0.0f, 1.0f) : 0.0f;
    speed = std::isfinite(speed) ? std::clamp(speed, k_least_glow_speed, k_most_glow_speed) : 1.0f;
    const double t = std::isfinite(seconds) ? seconds * static_cast<double>(speed) : 0.0;
    if (motion == GlowMotion::flicker) return effect_flicker(dip, t, seed);
    if (motion == GlowMotion::pulse) {
        const double turn = t * 0.5 - std::floor(t * 0.5);
        return 1.0f - dip * static_cast<float>(0.5 - 0.5 * std::cos(6.283185307179586 * turn));
    }
    if (motion == GlowMotion::blink) {
        // On for half of it, a twentieth of it to come and to go.
        const double turn = t - std::floor(t);
        const double off = std::clamp((turn - 0.45) / 0.05, 0.0, 1.0) - std::clamp((turn - 0.95) / 0.05, 0.0, 1.0);
        return 1.0f - dip * static_cast<float>(off);
    }
    return 1.0f;
}

std::optional<SeasonTurn> season_turn_from_string(std::string_view name) {
    for (const SeasonTurn t : {SeasonTurn::automatic, SeasonTurn::evergreen, SeasonTurn::leaves, SeasonTurn::grass}) {
        if (name == to_string(t)) return t;
    }
    return std::nullopt;
}

namespace {

// Whether one of `words` is in a file's name, as a word: "Scots_Pine2", "ScotsPine", "SMPine", "pines", "pinetree"; not "spine".
bool names_one(std::string_view name, std::span<const std::string_view> words) {
    static constexpr std::string_view k_after[] = {"tree", "needle", "bush", "leaf", "leaves", "branch", "forest", "grove", "bark", "frond"};
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    const auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
    const auto low = [&](char c) { return upper(c) ? static_cast<char>(c - 'A' + 'a') : c; };
    const auto starts = [&](usize at, std::string_view word) {
        if (name.size() - at < word.size()) return false;
        for (usize i = 0; i < word.size(); ++i) {
            if (low(name[at + i]) != word[i]) return false;
        }
        return true;
    };
    for (usize at = 0; at < name.size(); ++at) {
        // A word begins: after what is no letter, at a capital after a small letter ("ScotsPine"), or at the last of
        // several capitals ("SMPine").
        if (!upper(name[at]) && !lower(name[at])) continue;
        if (at > 0 && lower(name[at - 1]) && !upper(name[at])) continue;
        if (at > 0 && upper(name[at - 1]) && !(upper(name[at]) && at + 1 < name.size() && lower(name[at + 1]))) continue;
        for (const std::string_view word : words) {
            if (!starts(at, word)) continue;
            // And ends: at no letter, a capital after a small one, a plural's s, or "tree" and the like after it.
            const usize end = at + word.size();
            const auto ends = [&](usize e) {
                return e >= name.size() || !(upper(name[e]) || lower(name[e])) || (upper(name[e]) && lower(name[e - 1]));
            };
            if (ends(end) || (low(name[end]) == 's' && ends(end + 1))) return true;
            for (const std::string_view more : k_after) {
                if (starts(end, more)) return true;
            }
        }
    }
    return false;
}

} // namespace

bool looks_evergreen(std::string_view name) {
    static constexpr std::string_view k_stay[] = {
        "conifer",  "evergreen", "pine",     "spruce",  "fir",     "cedar",   "juniper",    "cypress",   "hemlock",  "redwood",
        "sequoia",  "yew",       "holly",    "ivy",     "palm",    "bamboo",  "laurel",     "boxwood",   "eucalyptus", "cactus",
        "agave",    "aloe",      "pinus",    "picea",   "abies",   "thuja",   "coconut",    "olive",     "mangrove", "magnolia",
        "banana",   "yucca",     "succulent", "christmas", "seaweed", "kelp", "rhododendron", "heather", "gorse",    "jungle"};
    static constexpr std::string_view k_turn[] = {
        "oak",   "birch",    "maple",    "beech", "ash",    "elm",    "willow", "poplar", "aspen",     "alder",
        "chestnut", "linden", "sycamore", "hornbeam", "larch", "cherry", "apple", "walnut", "hazel", "broadleaf", "deciduous"};
    // (The file's own name first: an oak in a folder "Pine Valley" is an oak.)
    const usize slash = name.find_last_of("/\\");
    const std::string_view own = slash == std::string_view::npos ? name : name.substr(slash + 1);
    if (names_one(own, k_stay)) return true;
    return own.size() != name.size() && !names_one(own, k_turn) && names_one(name, k_stay);
}

SeasonTurn turns_as(const Material& m, std::string_view mesh) {
    if (m.glass) return SeasonTurn::evergreen;
    if (m.season != SeasonTurn::automatic) return m.season;
    const auto some = [](float v) { return v > 0.0f && std::isfinite(v); };
    const bool leaves = m.two_sided && some(m.canopy);
    if (!leaves && !(m.two_sided && some(m.alpha_cutoff) && some(m.translucency))) return SeasonTurn::evergreen;
    if (looks_evergreen(mesh) || looks_evergreen(m.maps.base_color)) return SeasonTurn::evergreen;
    return leaves ? SeasonTurn::leaves : SeasonTurn::grass;
}

std::optional<Collision> collision_from_string(std::string_view name) {
    for (const Collision c : {Collision::automatic, Collision::exact, Collision::hulls, Collision::hull, Collision::box}) {
        if (name == to_string(c)) return c;
    }
    return std::nullopt;
}

std::optional<BodyKind> body_from_string(std::string_view name) {
    for (const BodyKind b : {BodyKind::fixed, BodyKind::dynamic, BodyKind::none}) {
        if (name == to_string(b)) {
            return b;
        }
    }
    return std::nullopt;
}

const char* to_string(DecalShape shape) {
    switch (shape) {
    case DecalShape::disc: return "disc";
    case DecalShape::rectangle: return "rectangle";
    case DecalShape::ring: return "ring";
    case DecalShape::splat: return "splat";
    case DecalShape::cracks: return "cracks";
    case DecalShape::image: return "image";
    }
    return "disc";
}

std::optional<DecalShape> decal_shape_from_string(std::string_view name) {
    for (const DecalShape s : {DecalShape::disc, DecalShape::rectangle, DecalShape::ring, DecalShape::splat,
                               DecalShape::cracks, DecalShape::image}) {
        if (name == to_string(s)) {
            return s;
        }
    }
    return std::nullopt;
}

const Kit* Scene::find_kit(std::string_view name) const {
    for (const Kit& k : kits) {
        if (k.name == name) {
            return &k;
        }
    }
    return nullptr;
}

const Kit* Scene::kit_of(const Entity& placement) const {
    const Kit* kit = placement.shape == Shape::kit ? find_kit(placement.kit) : nullptr;
    return kit != nullptr ? &cut_for(*kit, placement.id) : nullptr;
}

Kit* Scene::find_kit(std::string_view name) {
    return const_cast<Kit*>(static_cast<const Scene*>(this)->find_kit(name));
}

const Prefab* Scene::find_prefab(std::string_view name) const {
    for (const Prefab& p : prefabs) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

Prefab* Scene::find_prefab(std::string_view name) {
    return const_cast<Prefab*>(static_cast<const Scene*>(this)->find_prefab(name));
}

Vec3 sun_direction(const Lighting& lighting) {
    const float elevation = degrees_to_radians(lighting.sun_elevation_degrees);
    const float azimuth = degrees_to_radians(lighting.sun_azimuth_degrees);
    const float flat = std::cos(elevation);
    return {flat * std::sin(azimuth), std::sin(elevation), -flat * std::cos(azimuth)};
}

// --- Cells ----------------------------------------------------------------------

usize CellCoordHash::operator()(const CellCoord& c) const {
    const u64 key = (static_cast<u64>(static_cast<u32>(c.x)) << 32) | static_cast<u32>(c.z);
    return static_cast<usize>(key * 0x9E3779B97F4A7C15ull ^ (key >> 29));
}

CellCoord cell_of(const DVec3& position) {
    const auto axis = [](double v) {
        const double cell = std::floor(v / k_cell_size);
        if (!(cell >= -2147483648.0)) {
            return std::numeric_limits<i32>::min(); // also NaN
        }
        return cell >= 2147483647.0 ? std::numeric_limits<i32>::max() : static_cast<i32>(cell);
    };
    return {axis(position.x), axis(position.z)};
}

// --- Scene ----------------------------------------------------------------------

Scene::Identity::Identity() {
    static std::atomic<u64> next{1};
    value = next.fetch_add(1, std::memory_order_relaxed);
}

Scene::Identity& Scene::Identity::operator=(const Identity&) {
    value = Identity().value;
    return *this;
}

Scene::Scene(const Scene& other)
    : lighting(other.lighting), kits(other.kits), prefabs(other.prefabs), terrain(other.terrain), scatter(other.scatter), scatter_graphs(other.scatter_graphs),
      recipe(other.recipe),
      weather(other.weather), clock(other.clock), player_start(other.player_start), fall_limit(other.fall_limit), destruction(other.destruction), run(other.run), game_rules(other.game_rules), camera_rigs(other.camera_rigs), key_binds(other.key_binds),
      languages(other.languages), languages_revision(other.languages_revision), ui_fonts(other.ui_fonts), ui_fonts_revision(other.ui_fonts_revision), triggers(other.triggers), uses(other.uses), nav_links(other.nav_links),
      water(other.water), places(other.places),
      person_looks(other.person_looks), people(other.people), next_person_id(other.next_person_id),
      routines(other.routines), behaviours(other.behaviours), routes(other.routes),
      particle_looks(other.particle_looks), effects(other.effects), cutscenes(other.cutscenes),
      sound_emitters(other.sound_emitters), reverb_zones(other.reverb_zones), look_zones(other.look_zones), building_sets(other.building_sets), buildings(other.buildings), models(other.models), weather_zones(other.weather_zones), weather_everywhere(other.weather_everywhere), weather_on_lens(other.weather_on_lens), icicles(other.icicles),
      m_character_animations(other.m_character_animations),
      m_character_animations_stamp(other.m_character_animations_stamp), m_entities(other.m_entities),
      m_index(other.m_index),
      m_next_id(other.m_next_id), m_damage(other.m_damage), m_kept_kits(other.m_kept_kits),
      m_game(other.m_game), m_game_kits(other.m_game_kits), m_damage_edits(other.m_damage_edits) {}

Scene::Scene(Scene&& other) noexcept
    : lighting(other.lighting), kits(std::move(other.kits)), prefabs(std::move(other.prefabs)), terrain(std::move(other.terrain)),
      scatter(std::move(other.scatter)), scatter_graphs(std::move(other.scatter_graphs)), recipe(std::move(other.recipe)), weather(other.weather), clock(other.clock), player_start(other.player_start), fall_limit(other.fall_limit), destruction(other.destruction), run(other.run), game_rules(std::move(other.game_rules)),
      camera_rigs(std::move(other.camera_rigs)), key_binds(std::move(other.key_binds)), languages(std::move(other.languages)), languages_revision(other.languages_revision), ui_fonts(std::move(other.ui_fonts)), ui_fonts_revision(other.ui_fonts_revision), triggers(std::move(other.triggers)), uses(std::move(other.uses)), nav_links(std::move(other.nav_links)),
      water(std::move(other.water)), places(std::move(other.places)), person_looks(std::move(other.person_looks)),
      people(std::move(other.people)), next_person_id(other.next_person_id),
      routines(std::move(other.routines)), behaviours(std::move(other.behaviours)), routes(std::move(other.routes)),
      particle_looks(std::move(other.particle_looks)),
      effects(std::move(other.effects)), cutscenes(std::move(other.cutscenes)),
      sound_emitters(std::move(other.sound_emitters)), reverb_zones(std::move(other.reverb_zones)), look_zones(std::move(other.look_zones)), building_sets(std::move(other.building_sets)), buildings(std::move(other.buildings)), models(std::move(other.models)), weather_zones(std::move(other.weather_zones)), weather_everywhere(other.weather_everywhere), weather_on_lens(other.weather_on_lens), icicles(other.icicles), m_character_animations(std::move(other.m_character_animations)),
      m_character_animations_stamp(other.m_character_animations_stamp), m_entities(std::move(other.m_entities)),
      m_index(std::move(other.m_index)), m_next_id(other.m_next_id), m_damage(std::move(other.m_damage)),
      m_kept_kits(std::move(other.m_kept_kits)), m_game(std::move(other.m_game)),
      m_game_kits(std::move(other.m_game_kits)), m_damage_edits(other.m_damage_edits) {
    other.clear();
    other.m_damage.clear();
    other.m_kept_kits.clear();
    other.m_game.clear();
    other.m_game_kits.clear();
    other.m_character_animations.clear();
    other.m_character_animations_stamp = 0;
}

void Scene::set_character_animations(std::vector<CharacterAnimations> list) {
    // (Scenes are loaded on other threads too: one count for them all.)
    static std::atomic<u64> stamps{0};
    m_character_animations = std::move(list);
    m_character_animations_stamp = stamps.fetch_add(1, std::memory_order_relaxed) + 1;
}

Scene& Scene::operator=(const Scene& other) {
    if (this != &other) {
        *this = Scene(other);
    }
    return *this;
}

Scene& Scene::operator=(Scene&& other) noexcept {
    if (this != &other) {
        m_guests.clear(); // (what stood in the scene there was is none of this one's)
        forget_entities();
        lighting = other.lighting;
        kits = std::move(other.kits);
        prefabs = std::move(other.prefabs);
        terrain = std::move(other.terrain);
        scatter = std::move(other.scatter);
        scatter_graphs = std::move(other.scatter_graphs);
        recipe = std::move(other.recipe);
        weather = other.weather;
        clock = other.clock;
        player_start = other.player_start;
        fall_limit = other.fall_limit;
        destruction = other.destruction;
        run = other.run;
        game_rules = std::move(other.game_rules);
        camera_rigs = std::move(other.camera_rigs);
        key_binds = std::move(other.key_binds);
        languages = std::move(other.languages);
        languages_revision = other.languages_revision;
        ui_fonts = std::move(other.ui_fonts);
        ui_fonts_revision = other.ui_fonts_revision;
        triggers = std::move(other.triggers);
        uses = std::move(other.uses);
        nav_links = std::move(other.nav_links);
        m_character_animations = std::move(other.m_character_animations);
        m_character_animations_stamp = other.m_character_animations_stamp;
        other.m_character_animations.clear();
        other.m_character_animations_stamp = 0;
        water = std::move(other.water);
        places = std::move(other.places);
        person_looks = std::move(other.person_looks);
        people = std::move(other.people);
        next_person_id = other.next_person_id;
        routines = std::move(other.routines);
        behaviours = std::move(other.behaviours);
        routes = std::move(other.routes);
        particle_looks = std::move(other.particle_looks);
        effects = std::move(other.effects);
        cutscenes = std::move(other.cutscenes);
        sound_emitters = std::move(other.sound_emitters);
        reverb_zones = std::move(other.reverb_zones);
        look_zones = std::move(other.look_zones);
        building_sets = std::move(other.building_sets);
        buildings = std::move(other.buildings);
        models = std::move(other.models);
        weather_zones = std::move(other.weather_zones);
        weather_everywhere = other.weather_everywhere;
        weather_on_lens = other.weather_on_lens;
        icicles = other.icicles;
        m_entities = std::move(other.m_entities);
        m_index = std::move(other.m_index);
        m_next_id = other.m_next_id;
        m_damage = std::move(other.m_damage);
        m_kept_kits = std::move(other.m_kept_kits);
        m_game = std::move(other.m_game);
        m_game_kits = std::move(other.m_game_kits);
        m_damage_edits = other.m_damage_edits + 1;
        other.m_damage.clear();
        other.m_kept_kits.clear();
        other.m_game.clear();
        other.m_game_kits.clear();
        m_changes = {{}, true};
        m_identity = Identity();
        other.clear();
    }
    return *this;
}

void Scene::changed(EntityId id) {
    if (m_changes.all) {
        return;
    }
    // Nobody may be taking them (tests, a scene being built): past a
    // point, "everything" says it as well in less memory.
    if (m_changes.ids.size() >= 4096 + m_entities.size()) {
        m_changes.ids.clear();
        m_changes.ids.shrink_to_fit();
        m_changes.all = true;
        return;
    }
    m_changes.ids.push_back(id);
}

SceneChanges Scene::take_changes() {
    SceneChanges out = std::move(m_changes);
    m_changes = {};
    return out;
}

// Where the entities standing for people begin (they are kept last).
usize Scene::authored() const {
    return static_cast<usize>(std::partition_point(m_entities.begin(), m_entities.end(),
                                                   [](const Entity& e) { return e.person == 0; }) -
                              m_entities.begin());
}

EntityId Scene::add(Entity entity, std::optional<usize> at) {
    if (entity.person != 0) {
        // Its person's own id, outside the ids the scene hands out (and saves the next of).
        entity.id = person_entity_id(entity.person);
        if (m_index.contains(entity.id)) return 0;
        const EntityId id = entity.id;
        m_entities.push_back(std::move(entity));
        ++m_list_edits;
        m_index[id] = m_entities.size() - 1;
        changed(id);
        return id;
    }
    if (entity.id == 0) {
        EntityId& next = m_keeping && m_keeping_games ? m_next_made : m_next_id;
        while (next <= k_max_entity_id && next >= k_made_entity_base && m_index.contains(next)) ++next;
        if (next > k_max_entity_id) {
            return 0; // every id has been used; callers report it
        }
        entity.id = next;
    }
    GIANT_ASSERT(entity.id <= k_max_entity_id, "a scene's own entity ids are at most 2^52 - 1");
    GIANT_ASSERT(!m_index.contains(entity.id), "entity id already in use");
    used(entity.id);
    keep(entity.id);
    const usize last = authored();
    const usize index = std::min(at.value_or(last), last);
    if (index == last && last < m_entities.size()) {
        // At the end of the scene's own, with people's entities after: the
        // first of those goes last and this takes its place (nothing else
        // moves, however many stand there).
        const EntityId id = entity.id;
        m_entities.push_back(std::move(m_entities[last]));
        ++m_list_edits;
        m_index[m_entities.back().id] = m_entities.size() - 1;
        m_entities[last] = std::move(entity);
        m_index[id] = last;
        changed(id);
        return id;
    }
    const EntityId id = entity.id;
    m_entities.insert(m_entities.begin() + static_cast<std::ptrdiff_t>(index), std::move(entity));
    ++m_list_edits;
    reindex(index);
    changed(id);
    return id;
}

std::optional<Scene::Removed> Scene::remove(EntityId id) {
    const auto it = m_index.find(id);
    if (it == m_index.end()) {
        return std::nullopt;
    }
    const usize index = it->second;
    keep(id);
    keep_taken(id);
    Removed removed{std::move(m_entities[index]), index};
    m_entities.erase(m_entities.begin() + static_cast<std::ptrdiff_t>(index));
    ++m_list_edits;
    m_index.erase(it);
    reindex(index);
    changed(id);
    return removed;
}

std::vector<Scene::Removed> Scene::remove_many(std::span<const EntityId> ids) {
    std::unordered_map<EntityId, bool> doomed;
    for (const EntityId id : ids) {
        if (m_index.contains(id) && !doomed.contains(id)) {
            keep(id);
            keep_taken(id);
            doomed[id] = true;
        }
    }
    std::vector<Removed> removed;
    if (doomed.empty()) {
        return removed;
    }
    removed.reserve(doomed.size());
    // Compacted in place (keeping the capacity, so adding after a removal
    // does not grow the list again); only what moved is reindexed.
    usize first = m_entities.size();
    usize kept = 0;
    for (usize i = 0; i < m_entities.size(); ++i) {
        if (doomed.contains(m_entities[i].id)) {
            m_index.erase(m_entities[i].id);
            changed(m_entities[i].id);
            removed.push_back({std::move(m_entities[i]), i});
            first = std::min(first, i);
        } else {
            if (kept != i) {
                m_entities[kept] = std::move(m_entities[i]);
            }
            ++kept;
        }
    }
    m_entities.erase(m_entities.begin() + static_cast<std::ptrdiff_t>(kept), m_entities.end());
    ++m_list_edits;
    reindex(first);
    return removed;
}

void Scene::restore_many(std::vector<Removed> removed) {
    if (removed.empty()) {
        return;
    }
    std::sort(removed.begin(), removed.end(),
              [](const Removed& a, const Removed& b) { return a.index < b.index; });
    // Indices are places in the list as it was before removal, so merging in
    // ascending order lands each one exactly where it was.
    std::vector<Entity> merged;
    merged.reserve(m_entities.size() + removed.size());
    usize next = 0;
    for (Removed& r : removed) {
        GIANT_ASSERT(!m_index.contains(r.entity.id), "entity id already in use");
        while (merged.size() < r.index && next < m_entities.size()) {
            merged.push_back(std::move(m_entities[next++]));
        }
        if (r.entity.person == 0) used(r.entity.id);
        keep(r.entity.id);
        changed(r.entity.id);
        merged.push_back(std::move(r.entity));
    }
    while (next < m_entities.size()) {
        merged.push_back(std::move(m_entities[next++]));
    }
    // Those standing for people stay last (one put back may have landed among the others).
    std::stable_partition(merged.begin(), merged.end(), [](const Entity& e) { return e.person == 0; });
    m_entities = std::move(merged);
    ++m_list_edits;
    reindex(0);
}

const Entity* Scene::find_here(EntityId id) const {
    if (!is_guest(id)) return find(id);
    const auto guest = m_guests.find(id);
    return guest == m_guests.end() ? nullptr : &guest->second;
}

const Entity* Scene::find(EntityId id) const {
    const auto it = m_index.find(id);
    return it == m_index.end() ? nullptr : &m_entities[it->second];
}

void Scene::put_guest(Entity guest) {
    GIANT_ASSERT(is_guest(guest.id), "a guest's id is one of theirs");
    changed(guest.id);
    m_guests.insert_or_assign(guest.id, std::move(guest));
}

bool Scene::remove_guest(EntityId id) {
    if (m_guests.erase(id) == 0) return false;
    changed(id);
    return true;
}

Entity* Scene::modify(EntityId id) {
    const auto it = m_index.find(id);
    if (it == m_index.end()) {
        return nullptr;
    }
    keep(id);
    changed(id);
    return &m_entities[it->second];
}

void Scene::keep(EntityId id) {
    if (!m_keeping || id == 0 || id > k_max_entity_id) return;
    const auto [at, first] = m_kept.try_emplace(id);
    at->second.taken = false; // (one put back since is here)
    m_game_touched |= m_keeping_games;
    if (m_keeping_games && !at->second.by_game) {
        at->second.by_game = true;
        ++m_kept_by_game;
    }
    if (!first) return;
    if (const auto it = m_index.find(id); it != m_index.end()) at->second.before = m_entities[it->second];
}

void Scene::keep_taken(EntityId id) {
    if (!m_keeping || id == 0 || id > k_max_entity_id) return;
    const auto at = m_kept.find(id);
    if (at == m_kept.end()) return; // (keep comes first)
    if (!at->second.before) {
        // Made since and gone again: as if it had never been (a game's shots, hour after hour).
        if (at->second.by_game) --m_kept_by_game;
        m_kept.erase(at);
        return;
    }
    at->second.taken = true;
    if (!m_kept_order.empty()) return;
    m_kept_order.reserve(m_entities.size());
    for (const Entity& e : m_entities) m_kept_order.push_back(e.id);
}

namespace {
// A path in the working folder and nowhere else: a world made by another is opened, and looks at no other
// place of the machine (or, by "//server/...", of another).
bool in_working_folder(std::string_view path) {
    if (path.find_first_of(":\\") != std::string_view::npos || path.starts_with('/')) return false;
    bool in = path.empty(); // (none named)
    for (usize at = 0; at <= path.size();) {
        const usize end = std::min(path.find('/', at), path.size());
        const std::string_view part = path.substr(at, end - at);
        if (part == "..") return false;
        in |= !part.empty() && part != "."; // (the folder itself is no file in it)
        at = end + 1;
    }
    return in;
}
} // namespace

std::optional<std::string> game_rules_problem(const GameRules& g) {
    const auto long_or_bad = [](const std::string& text, usize most) {
        return text.size() > most || std::any_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 32; });
    };
    if (long_or_bad(g.name, 64)) return "the game's name is at most 64 bytes, on one line";
    if (long_or_bad(g.version, 32)) return "the game's version is at most 32 bytes, on one line";
    if (long_or_bad(g.scripts, k_max_game_path)) return "the scripts' path is at most 1024 bytes, on one line";
    constexpr const char* k_outside = "a game's files are named from the working folder, and lie in it (no drive, no leading /, no ..): ";
    if (!in_working_folder(g.scripts)) return k_outside + g.scripts;
    if (g.include.size() > k_max_game_includes) return "at most 256 paths are included";
    for (const std::string& path : g.include)
        if (path.empty() || long_or_bad(path, k_max_game_path)) return "an included path is 1 to 1024 bytes, on one line";
    for (const std::string& path : g.include)
        if (!in_working_folder(path)) return k_outside + path;
    if (g.sounds.size() > k_max_game_sounds) return "at most 256 sounds";
    for (usize i = 0; i < g.sounds.size(); ++i) {
        const GameRules::Sound& sound = g.sounds[i];
        if (sound.name.empty() || long_or_bad(sound.name, 64)) return "a sound's name is 1 to 64 bytes, on one line";
        if (sound.path.empty() || long_or_bad(sound.path, k_max_game_path)) return "a sound's path is 1 to 1024 bytes, on one line";
        if (!in_working_folder(sound.path)) return k_outside + sound.path;
        for (usize k = 0; k < i; ++k)
            if (g.sounds[k].name == sound.name) return "two sounds are called " + sound.name;
    }
    const auto within = [](double v, double most) { return std::isfinite(v) && v >= 0.0 && v <= most; };
    if (!within(g.walk_speed, k_max_player_speed) || !within(g.run_speed, k_max_player_speed)) return "the player's speeds are 0 to 50 metres a second";
    if (!within(g.jump_height, k_max_jump_height)) return "the player jumps 0 to 50 metres high";
    return std::nullopt;
}

bool Scene::made_by_game(EntityId id) const {
    const auto it = m_kept.find(id);
    return it != m_kept.end() && it->second.by_game && !it->second.before;
}

std::vector<EntityId> Scene::ids_by_game() const {
    std::vector<EntityId> out;
    out.reserve(m_kept_by_game);
    for (const auto& [id, k] : m_kept) {
        // (One it changed that streamed out since was put back as it was first: cells changed stay in.)
        if (k.by_game && (k.taken || m_index.contains(id))) out.push_back(id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

void Scene::forget_entities() {
    m_keeping = false;
    m_game_touched = false;
    m_kept_by_game = 0;
    m_kept.clear();
    m_kept_order.clear();
}

void Scene::take_back_entities() { put_back(take_journal()); }

Scene::Journal Scene::take_journal() {
    Journal out{std::move(m_kept), std::move(m_kept_order)};
    forget_entities();
    return out;
}

void Scene::put_back(Journal journal) {
    auto& [kept, order] = journal;
    // What the game added goes, what it changed is as it was, and what it took away comes back.
    std::vector<EntityId> added;
    std::vector<Removed> back;
    for (auto& [id, k] : kept) {
        const auto it = m_index.find(id);
        if (!k.before) {
            if (it != m_index.end()) added.push_back(id);
        } else if (it != m_index.end()) {
            changed(id);
            m_entities[it->second] = std::move(*k.before);
        } else if (k.taken) {
            back.push_back({std::move(*k.before), authored()});
        }
    }
    (void)remove_many(added);
    restore_many(std::move(back));
    if (order.empty()) return;
    // The list in the order it was; one not in it then (streamed in or made by a person since) stays
    // behind the one it follows.
    std::unordered_map<EntityId, usize> rank;
    rank.reserve(order.size());
    for (usize i = 0; i < order.size(); ++i) rank[order[i]] = i + 1;
    std::vector<std::pair<usize, usize>> order_now; // (rank, where it is now)
    order_now.reserve(m_entities.size());
    usize last = 0;
    for (usize i = 0, n = authored(); i < n; ++i) {
        if (const auto r = rank.find(m_entities[i].id); r != rank.end()) last = r->second;
        order_now.emplace_back(last, i);
    }
    std::sort(order_now.begin(), order_now.end());
    std::vector<Entity> sorted;
    sorted.reserve(m_entities.size());
    for (const auto& [_, i] : order_now) sorted.push_back(std::move(m_entities[i]));
    for (usize i = order_now.size(); i < m_entities.size(); ++i) sorted.push_back(std::move(m_entities[i])); // (people's, last)
    m_entities = std::move(sorted);
    ++m_list_edits;
    reindex(0);
}

void Scene::clear() {
    forget_entities();
    m_entities.clear();
    m_guests.clear();
    ++m_list_edits;
    m_index.clear();
    m_changes = {{}, true};
    // Ids are never reused within a session, so an undo history that
    // mentions an old id cannot reach a new entity by mistake.
}

void sort_damage(CellDamage& damage) {
    std::sort(damage.kits.begin(), damage.kits.end(), [](const KeptKit& a, const KeptKit& b) { return a.entity < b.entity; });
    for (KeptKit& k : damage.kits) {
        std::sort(k.pieces.begin(), k.pieces.end(), [](const KeptPiece& a, const KeptPiece& b) { return a.piece < b.piece; });
    }
    std::sort(damage.trees.begin(), damage.trees.end(),
              [](const KeptTree& a, const KeptTree& b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
}

const CellDamage* Scene::damage_in(CellCoord cell) const {
    const auto it = m_damage.find(cell);
    return it == m_damage.end() ? nullptr : &it->second;
}

void Scene::set_damage(CellCoord cell, CellDamage damage, bool hold_empty) {
    set_layer(m_damage, m_kept_kits, cell, std::move(damage), hold_empty);
}

void Scene::set_game_damage(CellCoord cell, CellDamage damage) {
    const u64 edits = m_damage_edits;
    const auto named = [](const CellDamage* d, EntityId id) {
        if (d == nullptr) return false;
        const auto it = std::lower_bound(d->kits.begin(), d->kits.end(), id,
                                         [](const KeptKit& k, EntityId v) { return k.entity < v; });
        return it != d->kits.end() && it->entity == id;
    };
    const CellDamage* had = game_damage_in(cell);
    std::vector<EntityId> was;
    if (had != nullptr)
        for (const KeptKit& k : had->kits) was.push_back(k.entity);
    set_layer(m_game, m_game_kits, cell, std::move(damage), false);
    // The kept records of the cell are hidden or shown by it: their placements changed too (once each).
    if (m_damage_edits != edits) {
        if (const CellDamage* kept = damage_in(cell)) {
            const CellDamage* now = game_damage_in(cell);
            for (const KeptKit& k : kept->kits) {
                if (!named(now, k.entity) && !std::binary_search(was.begin(), was.end(), k.entity)) changed(k.entity);
            }
        }
    }
}

void Scene::clear_game_damage() {
    std::vector<CellCoord> cells;
    cells.reserve(m_game.size());
    for (const auto& [c, d] : m_game) cells.push_back(c);
    for (const CellCoord c : cells) set_game_damage(c, {});
}

const CellDamage* Scene::game_damage_in(CellCoord cell) const {
    const auto it = m_game.find(cell);
    return it == m_game.end() ? nullptr : &it->second;
}

const CellDamage* Scene::shown_damage_in(CellCoord cell) const {
    const CellDamage* game = game_damage_in(cell);
    return game != nullptr ? game : damage_in(cell);
}

void Scene::set_layer(Damage& layer, std::unordered_multimap<EntityId, CellCoord>& index, CellCoord cell,
                      CellDamage damage, bool hold_empty) {
    sort_damage(damage);
    const auto it = layer.find(cell);
    if (it == layer.end() ? damage.empty() : it->second == damage) {
        // (Nothing to see changes: only whether "none here" is held.)
        if (it == layer.end() && hold_empty) layer[cell];
        if (it != layer.end() && damage.empty() && !hold_empty) layer.erase(it);
        return;
    }
    ++m_damage_edits;
    if (it != layer.end()) {
        for (const KeptKit& k : it->second.kits) {
            const auto [from, to] = index.equal_range(k.entity);
            for (auto at = from; at != to; ++at) {
                if (at->second == cell) {
                    index.erase(at);
                    break;
                }
            }
            changed(k.entity);
        }
    }
    for (const KeptKit& k : damage.kits) {
        index.emplace(k.entity, cell);
        changed(k.entity);
    }
    if (damage.empty() && !hold_empty) {
        layer.erase(cell);
    } else {
        layer[cell] = std::move(damage);
    }
}

u32 kit_cut(const Kit& kit) {
    // (The file uncut first, then the pieces, all of one cut; or a wall's own pieces first, then its windows' shards.)
    for (usize i = 0; i < kit.pieces.size(); ++i) {
        const std::string& mesh = kit.pieces[i].mesh;
        const usize from = mesh.rfind(k_cut_mesh_marker);
        const usize to = mesh.rfind('/');
        if (from == std::string::npos || kit.pieces[i].shape != Shape::mesh || to <= from) continue;
        u32 h = 2166136261u;
        for (usize c = from; c < to; ++c) h = (h ^ static_cast<unsigned char>(mesh[c])) * 16777619u;
        return h == 0 ? 1 : h;
    }
    return 0;
}

bool Scene::cut_as(const KeptKit& kept) const {
    const Kit* kit = find_kit(kept.kit);
    if (kit == nullptr) return true;
    const Kit& way = cut_for(*kit, kept.entity);
    // (Not said: a kit of plain pieces has no number to say; else from before kits had other ways to break, so the first.)
    return kit_cut(way) == kept.cut || (kept.cut == 0 && &way == kit);
}

const KeptKit* Scene::kept_kit(EntityId id, const Transform* placed) const {
    // The game's records first; the kept ones only of cells the game holds nothing of.
    for (const bool game : {true, false}) {
        const auto& index = game ? m_game_kits : m_kept_kits;
        const Damage& layer = game ? m_game : m_damage;
        const auto [from, to] = index.equal_range(id);
        for (auto at = from; at != to; ++at) {
            if (!game && m_game.count(at->second) != 0) continue;
            const auto cell = layer.find(at->second);
            if (cell == layer.end()) continue;
            const std::vector<KeptKit>& records = cell->second.kits;
            const auto it = std::lower_bound(records.begin(), records.end(), id,
                                             [](const KeptKit& k, EntityId v) { return k.entity < v; });
            if (it == records.end() || it->entity != id) continue;
            if (!cut_as(*it)) continue;
            if (placed == nullptr) return &*it;
            if (it->position == placed->position && it->rotation == placed->rotation && it->scale == placed->scale)
                return &*it;
        }
    }
    return nullptr;
}

void Scene::reindex(usize from) {
    for (usize i = from; i < m_entities.size(); ++i) {
        m_index[m_entities[i].id] = i;
    }
}

// --- Saving -----------------------------------------------------------------------

namespace {

Json vec3_json(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }
Json dvec3_json(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }

// A material's image files (written only when it has some).
void write_maps(Json& material, const MaterialMaps& maps) {
    if (maps.empty() && !maps.normal_green_down) return;
    Json out = Json::object();
    if (!maps.base_color.empty()) out["base_color"] = maps.base_color;
    if (!maps.normal.empty()) out["normal"] = maps.normal;
    if (!maps.roughness_metal.empty()) out["roughness_metal"] = maps.roughness_metal;
    if (!maps.occlusion.empty()) out["occlusion"] = maps.occlusion;
    if (!maps.roughness.empty()) out["roughness"] = maps.roughness;
    if (!maps.metallic.empty()) out["metallic"] = maps.metallic;
    if (!maps.opacity.empty()) out["opacity"] = maps.opacity;
    if (!maps.emissive.empty()) out["emissive"] = maps.emissive;
    if (!maps.through.empty()) out["through"] = maps.through;
    if (maps.normal_green_down) out["normal_green_down"] = true;
    if (const ColourShade& s = maps.shade; s.kept()) {
        // (Every number, whether or not its image is named: read back, it is the same shade.)
        Json shade = Json::object();
        if (!s.gradient.empty()) shade["gradient"] = s.gradient;
        shade["gradient_channel"] = s.gradient_channel;
        shade["front"] = s.front;
        shade["back"] = s.back;
        if (!s.kinds.empty()) shade["kinds"] = s.kinds;
        shade["brightness"] = s.brightness[0];
        shade["saturation"] = s.saturation[0];
        shade["second_brightness"] = s.brightness[1];
        shade["second_saturation"] = s.saturation[1];
        if (!s.hollows.empty()) shade["hollows"] = s.hollows;
        shade["hollow_power"] = Json::array({s.hollow_power[0], s.hollow_power[1], s.hollow_power[2]});
        if (!s.overlay.empty()) shade["overlay"] = s.overlay;
        shade["overlay_strength"] = s.overlay_strength;
        if (s.overlay_multiplies) shade["overlay_multiplies"] = true;
        out["shade"] = std::move(shade);
    }
    if (!maps.normal_second.empty()) out["normal_second"] = maps.normal_second;
    if (!maps.normal_second.empty() || maps.normal_second_strength != 1.0f) out["normal_second_strength"] = maps.normal_second_strength;
    material["maps"] = std::move(out);
}

// A material's wind (written only when it moves) and image files.
void write_wind(Json& material, const Material& m) {
    if (m.sway != 0.0f) material["sway"] = m.sway;
    if (m.flutter != 0.0f) material["flutter"] = m.flutter;
    if (m.two_sided) material["two_sided"] = true;
    if (!m.casts_shadow) material["casts_shadow"] = false;
    if (!m.glow_light) material["glow_light"] = false;
    if (m.glow_motion != GlowMotion::steady) material["glow_motion"] = to_string(m.glow_motion);
    if (m.glow_dip != 1.0f) material["glow_dip"] = m.glow_dip;
    if (m.glow_speed != 1.0f) material["glow_speed"] = m.glow_speed;
    if (m.glow_at_night) material["glow_at_night"] = true;
    if (m.translucency != 0.0f) material["translucency"] = m.translucency;
    if (m.through_color) material["through_color"] = vec3_json(*m.through_color);
    if (m.glass) material["glass"] = true;
    if (m.refraction != 0.05f) material["refraction"] = m.refraction;
    if (m.alpha_cutoff != 0.0f) material["alpha_cutoff"] = m.alpha_cutoff;
    if (m.canopy != 0.0f) material["canopy"] = m.canopy;
    if (m.season != SeasonTurn::automatic) material["season"] = to_string(m.season);
    if (m.grime != Grime{}) { // (only values given: the rest stay automatic)
        Json grime = Json::object();
        if (m.grime.copy_tone) grime["copy_tone"] = *m.grime.copy_tone;
        if (m.grime.noise) grime["noise"] = *m.grime.noise;
        if (m.grime.noise_size) grime["noise_size"] = *m.grime.noise_size;
        if (m.grime.ground) grime["ground"] = *m.grime.ground;
        if (m.grime.ground_height) grime["ground_height"] = *m.grime.ground_height;
        if (m.grime.seam) grime["seam"] = *m.grime.seam;
        if (m.grime.streaks) grime["streaks"] = *m.grime.streaks;
        if (m.grime.algae) grime["algae"] = *m.grime.algae;
        if (m.grime.abandoned) grime["abandoned"] = *m.grime.abandoned;
        if (m.grime.smudges) grime["smudges"] = *m.grime.smudges;
        if (m.grime.prints) grime["prints"] = *m.grime.prints;
        if (m.grime.dust) grime["dust"] = *m.grime.dust;
        if (m.grime.spots) grime["spots"] = *m.grime.spots;
        material["grime"] = std::move(grime);
    }
    write_maps(material, m.maps);
    // An eye is never skin too (a file with both is refused), so the eye alone is kept.
    if (m.skin && !m.eye) {
        const SkinLook& s = *m.skin;
        Json skin = Json::object();
        skin["scatter"] = s.scatter;
        skin["strength"] = s.strength;
        skin["lobe_roughness"] = Json::array({s.lobe_roughness[0], s.lobe_roughness[1]});
        skin["lobe_mix"] = s.lobe_mix;
        skin["transmission"] = s.transmission;
        if (!s.transmission_map.empty()) skin["transmission_map"] = s.transmission_map;
        if (!s.detail_mask.empty()) skin["detail_mask"] = s.detail_mask;
        if (!s.spread_mask.empty()) skin["spread_mask"] = s.spread_mask;
        if (!s.detail_normal.empty()) skin["detail_normal"] = s.detail_normal;
        skin["detail_tiling"] = s.detail_tiling;
        if (s.detail_strength != 1.0f) skin["detail_strength"] = s.detail_strength;
        if (s.gloss != 1.0f) skin["gloss"] = s.gloss;
        if (s.detail_green_down) skin["detail_green_down"] = true;
        if (!s.displacement.empty()) skin["displacement"] = s.displacement;
        if (s.displacement_depth != 0.0f) skin["displacement_depth"] = s.displacement_depth;
        if (s.relief_levels != 5) skin["relief_levels"] = s.relief_levels;
        if (!s.shine.empty()) {
            Json shine = Json::object();
            if (!s.shine.mask.empty()) shine["mask"] = s.shine.mask;
            if (!s.shine.cavity_map.empty()) shine["cavity_map"] = s.shine.cavity_map;
            shine["cavity"] = s.shine.cavity;
            if (!s.shine.areas.empty()) {
                Json areas = Json::array();
                for (const SkinShineArea& a : s.shine.areas) {
                    areas.push_back({{"mask", a.mask}, {"gloss", Json::array({a.gloss[0], a.gloss[1], a.gloss[2], a.gloss[3]})}});
                }
                shine["areas"] = std::move(areas);
            }
            if (!s.shine.wet_spots.empty()) {
                Json spots = Json::array();
                for (const std::array<float, 4>& w : s.shine.wet_spots) spots.push_back(Json::array({w[0], w[1], w[2], w[3]}));
                shine["wet_spots"] = std::move(spots);
                shine["wet"] = s.shine.wet;
            }
            skin["shine"] = std::move(shine);
        }
        material["skin"] = std::move(skin);
    }
    if (m.eye) {
        const EyeLook& e = *m.eye;
        Json eye = Json::object();
        eye["iris_radius"] = e.iris_radius;
        eye["pupil_radius"] = e.pupil_radius;
        eye["iris_depth"] = e.iris_depth;
        eye["limbal"] = e.limbal;
        eye["limbal_darkness"] = e.limbal_darkness;
        eye["iris_color"] = vec3_json(e.iris_color);
        if (e.painted) eye["painted"] = true;
        eye["cornea_roughness"] = e.cornea_roughness;
        eye["bulge"] = e.bulge;
        eye["shade"] = e.shade;
        if (e.shade_color != Vec3{0.0f, 0.0f, 0.0f}) eye["shade_color"] = vec3_json(e.shade_color);
        if (e.white_brightness != 1.0f) eye["white_brightness"] = e.white_brightness;
        if (e.iris_brightness != 1.0f) eye["iris_brightness"] = e.iris_brightness;
        if (e.limbal_to != 0.0f) {
            eye["limbal_from"] = e.limbal_from;
            eye["limbal_to"] = e.limbal_to;
        }
        if (e.white_to != 0.0f) {
            eye["white_from"] = e.white_from;
            eye["white_to"] = e.white_to;
            eye["white_color"] = vec3_json(e.white_color);
        }
        if (e.shade_to != 0.0f) {
            eye["shade_from"] = e.shade_from;
            eye["shade_to"] = e.shade_to;
        }
        // (Any of them set, all: set while its shade is off, they keep for when it is on.)
        const EyeLook plain;
        if (e.lid_shade != plain.lid_shade || e.lid_color != plain.lid_color || e.lid_from != plain.lid_from ||
            e.lid_to != plain.lid_to || e.lid_angle != plain.lid_angle) {
            eye["lid_shade"] = e.lid_shade;
            eye["lid_color"] = vec3_json(e.lid_color);
            eye["lid_from"] = e.lid_from;
            eye["lid_to"] = e.lid_to;
            eye["lid_angle"] = e.lid_angle;
        }
        if (e.tear_line != plain.tear_line || e.tear_width != plain.tear_width) {
            eye["tear_line"] = e.tear_line;
            eye["tear_width"] = e.tear_width;
        }
        material["eye"] = std::move(eye);
    }
    // (Nor hair cards with either: the other alone is kept.)
    if (m.hair_cards && !m.skin && !m.eye) {
        const HairCardLook& h = *m.hair_cards;
        Json hair = Json::object();
        hair["shine"] = h.shine;
        hair["second_shine"] = h.second_shine;
        hair["shift"] = h.shift;
        hair["backlight"] = h.backlight;
        hair["root_darkness"] = h.root_darkness;
        hair["strands"] = h.strands;
        hair["variation"] = h.variation;
        hair["depth_shade"] = h.depth_shade;
        if (h.along_u) hair["along_u"] = true;
        if (h.flip) hair["flip"] = true;
        // (Character Creator's maps and colours: only when set, so other hair saves as before.)
        const HairCardLook d;
        if (!h.flow_map.empty()) hair["flow_map"] = h.flow_map;
        if (h.flow_green_down) hair["flow_green_down"] = true;
        if (!h.root_map.empty()) hair["root_map"] = h.root_map;
        if (!h.id_map.empty()) hair["id_map"] = h.id_map;
        if (!h.shine_mask.empty()) hair["shine_mask"] = h.shine_mask;
        if (h.id_shift_dark != d.id_shift_dark) hair["id_shift_dark"] = h.id_shift_dark;
        if (h.id_shift_light != d.id_shift_light) hair["id_shift_light"] = h.id_shift_light;
        if (h.recolor != d.recolor) hair["recolor"] = h.recolor;
        if (h.root_tip != d.root_tip) hair["root_tip"] = h.root_tip;
        if (h.root_color != d.root_color) hair["root_color"] = vec3_json(h.root_color);
        if (h.tip_color != d.tip_color) hair["tip_color"] = vec3_json(h.tip_color);
        if (h.painted != d.painted) hair["painted"] = h.painted;
        if (h.painted_color != d.painted_color) hair["painted_color"] = vec3_json(h.painted_color);
        if (h.dyes[0] != d.dyes[0] || h.dyes[1] != d.dyes[1]) {
            Json dyes = Json::array();
            for (const HairDye& dye : h.dyes) {
                dyes.push_back({{"color", vec3_json(dye.color)},
                                {"strength", dye.strength},
                                {"from", dye.from},
                                {"peak", dye.peak},
                                {"to", dye.to},
                                {"root_mask", dye.root_mask},
                                {"root_mask_invert", dye.root_mask_invert}});
            }
            hair["dyes"] = std::move(dyes);
        }
        material["hair_cards"] = std::move(hair);
    }
}

} // namespace

namespace {

// A material as entities, kit pieces and entities' parts save it.
Json material_json(const Material& m) {
    Json material = {
        {"base_color", vec3_json(m.base_color)},
        {"roughness", m.roughness},
        {"metallic", m.metallic},
        {"emissive", vec3_json(m.emissive)},
    };
    if (m.surface != Surface::standard) material["surface"] = to_string(m.surface);
    write_wind(material, m);
    return material;
}

// What entities and kit pieces share: shape, files, transform, material.
void write_look(Json& out, Shape shape, const std::string& mesh, const std::string& kit,
                const Transform& t, const Material& m, const DecalSettings& d) {
    const Quat& q = t.rotation;
    out["shape"] = to_string(shape);
    out["position"] = dvec3_json(t.position);
    out["rotation"] = Json::array({q.x, q.y, q.z, q.w});
    out["scale"] = vec3_json(t.scale);
    out["material"] = material_json(m);
    if (!mesh.empty()) {
        out["mesh"] = mesh;
    }
    if (!kit.empty()) {
        out["kit"] = kit;
    }
    // Kept when the shape changes (as mesh and kit are), so written whenever set.
    const DecalSettings none;
    if (shape == Shape::decal || d.shape != none.shape || d.opacity != none.opacity ||
        d.softness != none.softness || d.seed != none.seed || d.depth != none.depth || d.height_map != none.height_map ||
        d.height_surface != none.height_surface || d.reach != none.reach) {
        out["decal"] = {{"shape", to_string(d.shape)}, {"opacity", d.opacity}, {"softness", d.softness},
                        {"seed", d.seed}};
        if (d.depth != none.depth) out["decal"]["depth"] = d.depth;
        if (!d.height_map.empty()) out["decal"]["height_map"] = d.height_map;
        if (d.height_surface != none.height_surface) out["decal"]["height_surface"] = d.height_surface;
        if (d.reach != none.reach) out["decal"]["reach"] = d.reach;
    }
}

Json lamp_json(const Lamp& l) {
    Json out = {{"on", l.on},
                {"kind", to_string(l.kind)},
                {"color", vec3_json(l.color)},
                {"intensity", l.intensity},
                {"range", l.range},
                {"offset", vec3_json(l.offset)},
                {"inner_degrees", l.inner_degrees},
                {"outer_degrees", l.outer_degrees},
                {"source_radius", l.source_radius},
                {"shadows", l.shadows},
                {"shadow_near", l.shadow_near}};
    if (l.at_night) out["at_night"] = true;
    if (l.kind == LampKind::rect || l.width != Lamp{}.width || l.height != Lamp{}.height) {
        out["width"] = l.width; // (left out where unused: older scenes read the same)
        out["height"] = l.height;
    }
    return out;
}

Json mirror_json(const Mirror& m) {
    Json out = {{"on", m.on},
                {"facing", to_string(m.facing)},
                {"width", m.width},
                {"height", m.height},
                {"offset", vec3_json(m.offset)}};
    if (!m.glass) out["glass"] = false; // (left out where unused: older scenes read the same)
    return out;
}

Json hair_json(const Hair& h) {
    return {{"on", h.on},
            {"strands", h.strands},
            {"guides", h.guides},
            {"top", h.top},
            {"joint", h.joint},
            {"from_file", h.from_file},
            {"file", h.file},
            {"file_scale", h.file_scale},
            {"file_axes", to_string(h.file_axes)},
            {"length", h.length},
            {"length_variation", h.length_variation},
            {"droop", h.droop},
            {"curl_radius", h.curl_radius},
            {"curl_turns", h.curl_turns},
            {"frizz", h.frizz},
            {"clump", h.clump},
            {"seed", h.seed},
            {"melanin", h.melanin},
            {"redness", h.redness},
            {"tint", vec3_json(h.tint)},
            {"roughness", h.roughness},
            {"width", h.width},
            {"tip_width", h.tip_width},
            {"variation", h.variation},
            {"moves", h.moves},
            {"stiffness", h.stiffness},
            {"damping", h.damping}};
}

Json weather_json(const Weather& w) {
    return {
        {"cloud_cover", w.cloud_cover},
        {"cloud_density", w.cloud_density},
        {"high_clouds", w.high_clouds},
        {"rainbow", w.rainbow},
        {"aurora", w.aurora},
        {"cloud_base", w.cloud_base},
        {"cloud_thickness", w.cloud_thickness},
        {"cloud_scale", w.cloud_scale},
        {"wind_direction_degrees", w.wind_direction_degrees},
        {"wind_speed", w.wind_speed},
        {"fog_density", w.fog_density},
        {"fog_height", w.fog_height},
        {"haze", w.haze},
        {"dust", w.dust},
        {"precipitation", w.precipitation},
        {"temperature", w.temperature},
        {"storms", w.storms},
        {"changes", w.changes},
        {"wetness", w.wetness},
        {"snow_cover", w.snow_cover},
        {"ice", w.ice},
        {"sea_ice", w.sea_ice},
        {"extreme_cold", w.extreme_cold},
        {"dust_color", vec3_json(w.dust_color)},
        {"ground_level", w.ground_level},
    };
}

Json water_json(std::span<const Water> waters) {
    Json list = Json::array();
    for (const Water& w : waters) {
        Json o = {{"name", w.name},
                  {"kind", std::string(water_kind_name(w.kind))},
                  {"color", Json::array({w.color.x, w.color.y, w.color.z})},
                  {"absorption", Json::array({w.absorption.x, w.absorption.y, w.absorption.z})},
                  {"turbidity", w.turbidity},
                  {"waves", w.waves},
                  {"litter", w.litter}};
        o["level"] = w.level; // (both always: what a body of another kind kept comes back too)
        o["flow"] = w.flow;
        if (!w.outline.empty()) {
            Json points = Json::array();
            for (const WaterPoint& p : w.outline) points.push_back(Json::array({p.x, p.z}));
            o["outline"] = std::move(points);
        }
        if (!w.path.empty()) {
            Json points = Json::array();
            for (const RiverPoint& p : w.path) {
                points.push_back({{"x", p.x}, {"z", p.z}, {"width", p.width}, {"level", p.level}});
            }
            o["path"] = std::move(points);
        }
        if (!w.visible) o["visible"] = false;
        if (w.from_recipe) o["from_recipe"] = true;
        if (w.bed_depth > 0.0f) o["bed_depth"] = w.bed_depth;
        list.push_back(std::move(o));
    }
    return list;
}

Json particle_looks_json(std::span<const ParticleLook> looks) {
    Json list = Json::array();
    for (const ParticleLook& l : looks) {
        list.push_back({{"name", l.name},
                        {"life_min", l.life_min},
                        {"life_max", l.life_max},
                        {"size_start", l.size_start},
                        {"size_end", l.size_end},
                        {"color_start", vec3_json(l.color_start)},
                        {"color_end", vec3_json(l.color_end)},
                        {"opacity_start", l.opacity_start},
                        {"opacity_end", l.opacity_end},
                        {"emissive", vec3_json(l.emissive)},
                        {"emissive_end", l.emissive_end},
                        {"gravity", l.gravity},
                        {"buoyancy", l.buoyancy},
                        {"drag", l.drag},
                        {"wind", l.wind},
                        {"wobble", l.wobble},
                        {"form", to_string(l.form)},
                        {"lit", l.lit},
                        {"soft", l.soft},
                        {"collide", to_string(l.collide)},
                        {"bounce", l.bounce},
                        {"friction", l.friction},
                        {"bounces", l.bounces}});
    }
    return list;
}

Json effect_light_json(const EffectLight& l) {
    return {{"on", l.on},
            {"color", vec3_json(l.color)},
            {"intensity", l.intensity},
            {"range", l.range},
            {"offset", vec3_json(l.offset)},
            {"flicker", l.flicker},
            {"source_radius", l.source_radius},
            {"shadows", l.shadows},
            {"shadow_near", l.shadow_near}};
}

Json effects_json(std::span<const Effect> effects) {
    Json list = Json::array();
    for (const Effect& f : effects) {
        Json emitters = Json::array();
        for (const Emitter& e : f.emitters) {
            emitters.push_back({{"look", e.look},
                                {"rate", e.rate},
                                {"burst", e.burst},
                                {"shape", to_string(e.shape)},
                                {"size", vec3_json(e.size)},
                                {"offset", vec3_json(e.offset)},
                                {"direction", vec3_json(e.direction)},
                                {"cone_degrees", e.cone_degrees},
                                {"speed_min", e.speed_min},
                                {"speed_max", e.speed_max},
                                {"size_scale", e.size_scale},
                                {"ground", e.ground}});
        }
        Json effect = {{"name", f.name}, {"duration", f.duration}, {"emitters", std::move(emitters)}};
        if (!(f.light == EffectLight{})) effect["light"] = effect_light_json(f.light);
        list.push_back(std::move(effect));
    }
    return list;
}

// A look_at: an entity's id (with an offset: {entity, offset}), a point [x, y, z], or "own".
Json camera_look_json(const CameraLook& l) {
    if (l.kind == CameraLook::Kind::own) return "own";
    if (l.kind == CameraLook::Kind::entity) {
        if (l.offset) return Json{{"entity", l.entity}, {"offset", dvec3_json(*l.offset)}};
        return l.entity;
    }
    return dvec3_json(l.point);
}

Json cutscene_json(const Cutscene& c) {
    Json camera = Json::array();
    for (const CameraKey& k : c.camera) {
        Json key = {{"t", k.t}, {"position", dvec3_json(k.position)}, {"yaw", k.yaw_degrees}, {"pitch", k.pitch_degrees}};
        if (k.fov_degrees != 0.0f) key["vertical_fov_degrees"] = k.fov_degrees;
        if (k.focus != 0.0f) {
            key["focus"] = k.focus;
            key["focus_blur"] = k.focus_blur;
        }
        key["ease"] = to_string(k.ease);
        if (k.look_at.on()) key["look_at"] = camera_look_json(k.look_at);
        camera.push_back(std::move(key));
    }
    Json tracks = Json::array();
    for (const EntityTrack& tr : c.tracks) {
        Json keys = Json::array();
        for (const EntityKey& k : tr.keys) {
            Json key = {{"t", k.t}, {"position", dvec3_json(k.position)}};
            if (tr.turns) key["rotation"] = Json::array({k.rotation.x, k.rotation.y, k.rotation.z, k.rotation.w});
            if (tr.scales) key["scale"] = vec3_json(k.scale);
            key["ease"] = to_string(k.ease);
            keys.push_back(std::move(key));
        }
        tracks.push_back({{"entity", tr.entity}, {"keys", std::move(keys)}});
    }
    Json clips = Json::array();
    for (const ClipEvent& e : c.clips) {
        clips.push_back({{"t", e.t},
                         {"entity", e.entity},
                         {"clip", e.clip},
                         {"blend_seconds", e.blend_seconds},
                         {"loop", e.loop},
                         {"speed", e.speed}});
    }
    Json sounds = Json::array();
    for (const SoundEvent& e : c.sounds) {
        Json one = {{"t", e.t}, {"sound", e.sound}};
        if (e.entity != 0) {
            one["entity"] = e.entity;
        } else {
            one["at"] = dvec3_json(e.at);
        }
        one["loudness"] = e.loudness;
        if (e.rate != 0.0f) one["rate"] = e.rate;
        sounds.push_back(std::move(one));
    }
    Json out = {{"name", c.name},
                {"seconds", c.seconds},
                {"end", to_string(c.end)},
                {"camera", std::move(camera)},
                {"tracks", std::move(tracks)},
                {"clips", std::move(clips)},
                {"sounds", std::move(sounds)}};
    if (c.look_at.on()) out["look_at"] = camera_look_json(c.look_at);
    return out;
}

Json cutscenes_json(std::span<const Cutscene> cutscenes) {
    Json list = Json::array();
    for (const Cutscene& c : cutscenes) list.push_back(cutscene_json(c));
    return list;
}

Json sound_emitters_json(std::span<const SoundEmitter> emitters) {
    Json list = Json::array();
    const SoundEmitter d;
    for (const SoundEmitter& e : emitters) {
        Json one{{"name", e.name}, {"sound", e.sound}, {"position", dvec3_json(e.position)}};
        if (e.entity != 0) one["entity"] = e.entity;
        if (e.loudness != d.loudness) one["loudness"] = e.loudness;
        if (e.reach != d.reach) one["reach"] = e.reach;
        if (e.size != d.size) one["size"] = e.size;
        if (e.occlude != d.occlude) one["occlude"] = e.occlude;
        if (e.through != d.through) one["through"] = e.through;
        if (e.playing != d.playing) one["playing"] = e.playing;
        list.push_back(std::move(one));
    }
    return list;
}

Json reverb_zones_json(std::span<const ReverbZone> zones) {
    Json list = Json::array();
    const ReverbZone d;
    for (const ReverbZone& z : zones) {
        Json one{{"name", z.name},
                 {"shape", to_string(z.shape)},
                 {"position", dvec3_json(z.position)},
                 {"size", Json::array({z.size.x, z.size.y, z.size.z})},
                 {"seconds", z.seconds},
                 {"wet", z.wet}};
        if (z.yaw_degrees != 0.0f) one["yaw"] = z.yaw_degrees;
        if (z.blend != d.blend) one["blend"] = z.blend;
        if (!z.enabled) one["enabled"] = false;
        list.push_back(std::move(one));
    }
    return list;
}

// (Only what is not its default is written: a zone that warms a room is a few words.)
Json look_zones_json(std::span<const LookZone> zones) {
    Json list = Json::array();
    const LookZone d;
    const auto triple = [](const Vec3& v) { return Json::array({v.x, v.y, v.z}); };
    for (const LookZone& z : zones) {
        Json one{{"name", z.name},
                 {"shape", to_string(z.shape)},
                 {"position", dvec3_json(z.position)},
                 {"size", triple(z.size)}};
        if (z.yaw_degrees != 0.0f) one["yaw"] = z.yaw_degrees;
        if (z.blend != d.blend) one["blend"] = z.blend;
        if (z.strength != d.strength) one["strength"] = z.strength;
        if (!z.enabled) one["enabled"] = false;
        const ZoneLook& l = z.look;
        if (l.temperature != 0.0f) one["temperature"] = l.temperature;
        if (l.tint != 0.0f) one["tint"] = l.tint;
        if (l.lift != d.look.lift) one["lift"] = triple(l.lift);
        if (l.gamma != d.look.gamma) one["gamma"] = triple(l.gamma);
        if (l.gain != d.look.gain) one["gain"] = triple(l.gain);
        if (l.vignette != 0.0f) one["vignette"] = l.vignette;
        if (l.vignette_start != d.look.vignette_start) one["vignette_start"] = l.vignette_start;
        if (l.film_grain != 0.0f) one["film_grain"] = l.film_grain;
        if (l.exposure != 0.0f) one["exposure"] = l.exposure;
        if (l.saturation != 1.0f) one["saturation"] = l.saturation;
        if (l.contrast != 1.0f) one["contrast"] = l.contrast;
        list.push_back(std::move(one));
    }
    return list;
}

Json buildings_json(std::span<const Building> buildings) {
    Json list = Json::array();
    const Building d;
    for (const Building& b : buildings) {
        Json one{{"id", b.id}, {"name", b.name}, {"position", dvec3_json(b.position)}, {"set", b.look.set}, {"roof", b.look.roof}, {"storeys", b.storeys}, {"pieces", b.pieces}};
        if (b.yaw != 0.0f) one["yaw"] = b.yaw;
        if (b.look.pitch != d.look.pitch) one["pitch"] = b.look.pitch;
        if (b.look.overhang != d.look.overhang) one["overhang"] = b.look.overhang;
        if (b.look.roof_edges != d.look.roof_edges) one["roof_edges"] = b.look.roof_edges;
        if (b.look.floors != d.look.floors) one["floors"] = b.look.floors;
        if (b.look.door != d.look.door) one["door"] = b.look.door;
        if (b.look.stairs != d.look.stairs) one["stairs"] = b.look.stairs;
        if (b.look.windows != d.look.windows) one["windows"] = b.look.windows;
        if (b.seed != 0) one["seed"] = b.seed;
        Json points = Json::array();
        for (const BuildingPoint& p : b.points) points.push_back(Json::array({p.x, p.z, p.side}));
        one["points"] = std::move(points);
        if (!b.gone.empty()) one["gone"] = b.gone;
        list.push_back(std::move(one));
    }
    return list;
}

// (The module always written, so a set reads plainly; the rest only where not its default.)
Json building_sets_json(std::span<const BuildingSet> sets) {
    Json list = Json::array();
    const BuildingSet d;
    for (const BuildingSet& b : sets) {
        Json one{{"name", b.name}, {"width", b.width}, {"height", b.height}, {"thickness", b.thickness}};
        if (b.breakable != d.breakable) one["breakable"] = b.breakable;
        Json pieces = Json::array();
        for (const BuildingPiece& p : b.pieces) {
            Json piece{{"role", to_string(p.role)}};
            if (!p.mesh.empty()) piece["mesh"] = p.mesh;
            if (!p.kit.empty()) piece["kit"] = p.kit;
            if (p.weight != 1.0f) piece["weight"] = p.weight;
            pieces.push_back(std::move(piece));
        }
        one["pieces"] = std::move(pieces);
        list.push_back(std::move(one));
    }
    return list;
}

// A model plainly: its points as one flat list of numbers (x y z, millimetre-rounded where that is exact
// enough), each face its corners, and its colour only where a model has more than one.
Json models_json(std::span<const Model> models) {
    Json list = Json::array();
    for (const Model& m : models) {
        Json points = Json::array();
        for (const Vec3& p : m.points) {
            for (const float v : {p.x, p.y, p.z}) points.push_back(v);
        }
        Json faces = Json::array();
        for (const ModelFace& f : m.faces) faces.push_back(f.corners);
        Json one{{"name", m.name}, {"points", std::move(points)}, {"faces", std::move(faces)}};
        Json colours = Json::array();
        for (const Vec3& c : m.colours) colours.push_back({c.x, c.y, c.z});
        one["colours"] = std::move(colours);
        if (std::any_of(m.faces.begin(), m.faces.end(), [](const ModelFace& f) { return f.colour != 0; })) {
            Json face_colours = Json::array();
            for (const ModelFace& f : m.faces) face_colours.push_back(f.colour);
            one["face_colours"] = std::move(face_colours);
        }
        list.push_back(std::move(one));
    }
    return list;
}

Json weather_zones_json(std::span<const WeatherZone> zones) {
    Json list = Json::array();
    for (const WeatherZone& z : zones) {
        const LocalWeather& w = z.weather;
        Json one{{"name", z.name},
                 {"x", z.x},
                 {"z", z.z},
                 {"radius", z.radius},
                 {"edge", z.edge},
                 {"weather",
                  {{"cloud_cover", w.cloud_cover},
                   {"cloud_density", w.cloud_density},
                   {"wind_direction_degrees", w.wind_direction_degrees},
                   {"wind_speed", w.wind_speed},
                   {"fog_density", w.fog_density},
                   {"fog_height", w.fog_height},
                   {"haze", w.haze},
                   {"dust", w.dust},
                   {"precipitation", w.precipitation},
                   {"temperature", w.temperature},
                   {"wetness", w.wetness},
                   {"snow_cover", w.snow_cover},
                   {"ice", w.ice}}}};
        if (z.strength != 1.0f) one["strength"] = z.strength;
        if (!z.enabled) one["enabled"] = false;
        list.push_back(std::move(one));
    }
    return list;
}

Json player_start_json(const PlayerStart& s) {
    return {{"position", dvec3_json(s.position)}, {"yaw", s.yaw_degrees}};
}

Json fall_limit_json(const FallLimit& f) {
    return {{"height", f.height}, {"fade", f.fade_seconds}};
}

Json run_json(const RunSettings& r) {
    // (Every field not at its default.)
    const RunSettings plain;
    Json out = Json::object();
    if (r.autosave_seconds != plain.autosave_seconds) out["autosave_seconds"] = r.autosave_seconds;
    if (r.load_radius != plain.load_radius) out["load_radius"] = r.load_radius;
    if (r.plant_radius != plain.plant_radius) out["plant_radius"] = r.plant_radius;
    if (r.far_radius != plain.far_radius) out["far_radius"] = r.far_radius;
    return out;
}

Json game_json(const GameRules& g) {
    // (Every field not at its default.)
    const GameRules plain;
    Json out = Json::object();
    if (!g.name.empty()) out["name"] = g.name;
    if (!g.version.empty()) out["version"] = g.version;
    if (!g.scripts.empty()) out["scripts"] = g.scripts;
    if (!g.include.empty()) out["include"] = g.include;
    for (const GameRules::Sound& sound : g.sounds) out["sounds"].push_back({{"name", sound.name}, {"path", sound.path}});
    if (g.climb != plain.climb) out["climb"] = g.climb;
    if (g.walk_speed != plain.walk_speed) out["walk_speed"] = g.walk_speed;
    if (g.run_speed != plain.run_speed) out["run_speed"] = g.run_speed;
    if (g.jump_height != plain.jump_height) out["jump_height"] = g.jump_height;
    return out;
}

Json destruction_json(const Destruction& d) {
    // (Every field not at its default.)
    const Destruction plain;
    Json out = Json::object();
    const auto put = [&out](const char* key, const auto& value, const auto& usual) {
        if (!(value == usual)) out[key] = value;
    };
    put("dust", d.dust, plain.dust);
    put("chips", d.chips, plain.chips);
    put("sound", d.sound, plain.sound);
    put("shake", d.shake, plain.shake);
    put("smoke", d.smoke, plain.smoke);
    put("fire", d.fire, plain.fire);
    put("fire_spread", d.fire_spread, plain.fire_spread);
    put("marks", d.marks, plain.marks);
    put("most_marks", d.most_marks, plain.most_marks);
    put("glass_shatters", d.glass_shatters, plain.glass_shatters);
    return out;
}

Json camera_rigs_json(const std::vector<CameraRig>& rigs) {
    Json list = Json::array();
    const CameraRig d;
    const auto vec = [](const Vec3& v) { return Json::array({v.x, v.y, v.z}); };
    for (const CameraRig& r : rigs) {
        // (Every field not at its default, whatever the kind: one changed later finds its own again.)
        Json one{{"name", r.name}, {"kind", to_string(r.kind)}};
        if (r.target != 0) one["target"] = r.target;
        if (!(r.offset == d.offset)) one["offset"] = vec(r.offset);
        if (r.distance != d.distance) one["distance"] = r.distance;
        if (r.yaw_degrees != d.yaw_degrees) one["yaw"] = r.yaw_degrees;
        if (r.pitch_degrees != d.pitch_degrees) one["pitch"] = r.pitch_degrees;
        if (r.orbit_speed != d.orbit_speed) one["orbit_speed"] = r.orbit_speed;
        if (!(r.position == d.position)) one["position"] = dvec3_json(r.position);
        if (r.look_at != d.look_at) one["look_at"] = r.look_at;
        if (!(r.look_offset == d.look_offset)) one["look_offset"] = vec(r.look_offset);
        if (r.damping != d.damping) one["damping"] = r.damping;
        if (r.look_damping != d.look_damping) one["look_damping"] = r.look_damping;
        if (r.collide != d.collide) one["collide"] = r.collide;
        if (r.scale_with_target != d.scale_with_target) one["scale_with_target"] = r.scale_with_target;
        if (r.fov_degrees != d.fov_degrees) one["fov"] = r.fov_degrees;
        if (r.sway != d.sway) one["sway"] = r.sway;
        list.push_back(std::move(one));
    }
    return list;
}

Json trigger_actions_json(const std::vector<TriggerAction>& actions) {
    Json list = Json::array();
    for (const TriggerAction& a : actions) {
        Json one{{"command", a.command}};
        Json args = Json::parse(a.args, nullptr, false);
        if (args.is_object() && !args.empty()) one["args"] = std::move(args);
        list.push_back(std::move(one));
    }
    return list;
}

Json nav_links_json(const std::vector<NavLink>& links) {
    Json list = Json::array();
    for (const NavLink& l : links) {
        Json one{{"name", l.name},
                 {"from", Json::array({l.from.x, l.from.y, l.from.z})},
                 {"to", Json::array({l.to.x, l.to.y, l.to.z})}};
        if (l.both_ways) one["both_ways"] = true;
        if (l.together) one["together"] = true;
        if (!l.clip.empty()) one["clip"] = l.clip;
        if (l.kind != NavLinkKind::jump) one["kind"] = to_string(l.kind);
        if (l.cost != 0.0f) one["cost"] = l.cost;
        if (!l.enabled) one["enabled"] = false;
        list.push_back(std::move(one));
    }
    return list;
}
Json triggers_json(const std::vector<TriggerZone>& zones) {
    Json list = Json::array();
    for (const TriggerZone& z : zones) {
        Json one{{"name", z.name},
                 {"shape", to_string(z.shape)},
                 {"position", Json::array({z.position.x, z.position.y, z.position.z})},
                 {"size", Json::array({z.size.x, z.size.y, z.size.z})},
                 {"who", to_string(z.who)}};
        if (z.yaw_degrees != 0.0f) one["yaw"] = z.yaw_degrees;
        if (!z.entities.empty()) one["entities"] = z.entities;
        if (!z.on_enter.empty()) one["on_enter"] = trigger_actions_json(z.on_enter);
        if (!z.on_exit.empty()) one["on_exit"] = trigger_actions_json(z.on_exit);
        if (!z.enabled) one["enabled"] = false;
        if (z.once) one["once"] = true;
        if (z.cooldown != 0.0f) one["cooldown"] = z.cooldown;
        if (!z.each) one["each"] = false;
        list.push_back(std::move(one));
    }
    return list;
}

Json uses_json(const std::vector<UsePoint>& points) {
    Json list = Json::array();
    for (const UsePoint& u : points) {
        Json one{{"name", u.name}, {"position", Json::array({u.position.x, u.position.y, u.position.z})}};
        if (u.entity != 0) one["entity"] = u.entity;
        if (u.reach != 2.0f) one["reach"] = u.reach;
        if (!u.label.empty()) one["label"] = u.label;
        if (!u.actions.empty()) one["actions"] = trigger_actions_json(u.actions);
        if (!u.enabled) one["enabled"] = false;
        if (u.once) one["once"] = true;
        if (u.cooldown != 0.0f) one["cooldown"] = u.cooldown;
        if (!u.look) one["look"] = false;
        if (u.through_walls) one["through_walls"] = true;
        list.push_back(std::move(one));
    }
    return list;
}

Json key_binds_json(const std::vector<KeyBind>& binds) {
    Json list = Json::array();
    for (const KeyBind& b : binds) {
        Json one{{"key", b.key}, {"command", b.command}};
        // (Text that is no object is kept out of the file: it would not load.)
        Json args = Json::parse(b.args, nullptr, false);
        if (args.is_object() && !args.empty()) one["args"] = std::move(args);
        if (!b.label.empty()) one["label"] = b.label;
        list.push_back(std::move(one));
    }
    return list;
}

Json languages_json(const std::vector<Language>& list) {
    Json out = Json::array();
    for (const Language& l : list) {
        // As [key, text] pairs, by key: an object of thousands of keys is slow to make and read in
        // this file's JSON (its keys kept in order, each looked for along the list).
        Json strings = Json::array();
        for (const auto& [key, text] : l.strings) strings.push_back(Json::array({key, text}));
        Json one{{"code", l.code}, {"strings", std::move(strings)}};
        if (!l.name.empty()) one["name"] = l.name;
        out.push_back(std::move(one));
    }
    return out;
}

Json ui_fonts_json(const std::vector<UiFont>& list) {
    Json out = Json::array();
    for (const UiFont& f : list) out.push_back({{"name", f.name}, {"path", f.path}});
    return out;
}

Json character_json(const EntityCharacter& c) {
    Json j = Json::object();
    for (const ShapeWeight& s : c.shapes) j["shapes"][s.name] = s.weight;
    if (c.jiggle) j["jiggle"] = *c.jiggle;
    if (c.jiggle_hz) j["jiggle_hz"] = *c.jiggle_hz;
    if (c.jiggle_damping) j["jiggle_damping"] = *c.jiggle_damping;
    if (c.jiggle_amount) j["jiggle_amount"] = *c.jiggle_amount;
    return j;
}

Json character_animations_json(const std::vector<CharacterAnimations>& list) {
    Json out = Json::array();
    for (const CharacterAnimations& c : list) out.push_back({{"mesh", c.mesh}, {"files", c.files}});
    return out;
}

Json clock_json(const Clock& c) {
    Json out = {
        {"on", c.on},
        {"hours", c.hours},
        {"day", c.day},
        {"latitude", c.latitude},
        {"north_degrees", c.north_degrees},
        {"speed", c.speed},
    };
    if (c.seasons != 1.0f) out["seasons"] = c.seasons;
    if (c.season_day != 0) out["season_day"] = c.season_day;
    return out;
}

Json lighting_json(const Lighting& l) {
    return {
        {"sun_elevation_degrees", l.sun_elevation_degrees},
        {"sun_azimuth_degrees", l.sun_azimuth_degrees},
        {"sun_color", vec3_json(l.sun_color)},
        {"sun_intensity", l.sun_intensity},
        {"sky_color", vec3_json(l.sky_color)},
        {"ground_color", vec3_json(l.ground_color)},
        {"ambient_intensity", l.ambient_intensity},
        {"exposure", l.exposure},
        {"eclipse", l.eclipse},
    };
}

Json kit_pieces_json(std::span<const KitPiece> all) {
    Json pieces = Json::array();
    for (const KitPiece& p : all) {
        Json piece = {{"name", p.name}};
        write_look(piece, p.shape, p.mesh, {}, p.transform, p.material, p.decal);
        if (!(p.lamp == Lamp{})) piece["lamp"] = lamp_json(p.lamp);
        if (p.parent != k_no_parent) piece["parent"] = p.parent;
        if (p.level != 0) piece["level"] = p.level;
        if (p.whole) piece["whole"] = true;
        if (!p.hull.empty()) {
            Json hull = Json::array();
            for (const Vec3& v : p.hull) hull.push_back(vec3_json(v));
            piece["hull"] = std::move(hull);
            if (!p.hull_parts.empty()) piece["hull_parts"] = p.hull_parts;
        }
        if (p.strength != 0.0f) piece["strength"] = p.strength;
        if (p.support) piece["support"] = true;
        if (p.anchor) piece["anchor"] = true;
        pieces.push_back(std::move(piece));
    }
    return pieces;
}

Json kits_json(std::span<const Kit> kits) {
    Json out = Json::array();
    for (const Kit& k : kits) {
        Json kit = {{"name", k.name}, {"pieces", kit_pieces_json(k.pieces)}};
        if (k.breakable) kit["breakable"] = true;
        if (k.strength != 0.0f) kit["strength"] = k.strength;
        if (k.hold != 1.0f) kit["hold"] = k.hold;
        if (k.break_effects != 1.0f) kit["break_effects"] = k.break_effects;
        if (k.bend != 1.0f) kit["bend"] = k.bend;
        if (k.burns != 1.0f) kit["burns"] = k.burns;
        if (!k.joins) kit["joins"] = false;
        if (k.own_look) kit["own_look"] = true;
        if (k.cuts != 0) kit["cuts"] = k.cuts;
        if (k.in_turn) kit["in_turn"] = true;
        if (!k.other_cuts.empty()) {
            Json cuts = Json::array();
            for (const Kit& cut : k.other_cuts) cuts.push_back(kit_pieces_json(cut.pieces));
            kit["other_cuts"] = std::move(cuts);
        }
        out.push_back(std::move(kit));
    }
    return out;
}

// The ground recipe's steps: each with only what its kind takes.
Json recipe_json(const GroundRecipe& recipe, bool with_baked = true) {
    Json out = Json::array();
    const RecipeStep none;
    for (const RecipeStep& s : recipe.steps) {
        Json step = {{"kind", recipe_step_kind_name(s.kind)}};
        if (!s.name.empty()) step["name"] = s.name;
        if (!s.enabled) step["enabled"] = false;
        if (s.strength != none.strength) step["strength"] = s.strength;
        if (s.falloff != none.falloff) step["falloff"] = s.falloff;
        if (!s.outline.empty()) {
            Json outline = Json::array();
            for (const GroundPoint& p : s.outline) outline.push_back(Json::array({p.x, p.z}));
            step["outline"] = std::move(outline);
        }
        switch (s.kind) {
        case RecipeStepKind::import:
        case RecipeStepKind::stamp:
            step["file"] = s.file;
            step["from"] = Json::array({s.from.x, s.from.z});
            step["to"] = Json::array({s.to.x, s.to.z});
            step["low"] = s.low;
            step["high"] = s.high;
            if (s.made_with != 0) {
                char mark[17];
                std::snprintf(mark, sizeof(mark), "%016llx", static_cast<unsigned long long>(s.made_with));
                step["made_with"] = mark;
            }
            break;
        case RecipeStepKind::noise:
            step["amount"] = s.amount;
            step["wavelength"] = s.wavelength;
            step["octaves"] = s.octaves;
            step["seed"] = s.seed;
            if (s.ridged) step["ridged"] = true;
            break;
        case RecipeStepKind::terrace:
            step["amount"] = s.amount;
            step["sharpness"] = s.sharpness;
            break;
        case RecipeStepKind::raise:
            step["amount"] = s.amount;
            break;
        case RecipeStepKind::flatten:
            step["height"] = s.height;
            break;
        case RecipeStepKind::river:
        case RecipeStepKind::path: {
            Json points = Json::array();
            for (const RecipePathPoint& p : s.path) points.push_back({{"x", p.x}, {"z", p.z}, {"width", p.width}});
            step["path"] = std::move(points);
            step["amount"] = s.amount;
            if (s.kind == RecipeStepKind::river) step["seed"] = s.seed;
            if (s.kind == RecipeStepKind::river && !s.water) step["water"] = false;
            if (s.kind == RecipeStepKind::path) {
                if (s.surface != none.surface) step["surface"] = path_surface_name(s.surface);
                if (s.layer != none.layer) step["layer"] = s.layer;
                if (s.edge != none.edge) step["edge"] = s.edge;
                if (s.dip != none.dip) step["dip"] = s.dip;
                if (s.wear != none.wear) step["wear"] = s.wear;
                if (!s.wear_pictures.empty()) {
                    Json pictures = Json::array();
                    const WearPicture plain;
                    for (const WearPicture& w : s.wear_pictures) {
                        Json p = {{"size", w.size}, {"every", w.every}};
                        if (w.aspect != plain.aspect) p["aspect"] = w.aspect;
                        if (w.spread != plain.spread) p["spread"] = w.spread;
                        if (w.turn != plain.turn) p["turn"] = w.turn;
                        if (w.depth != plain.depth) p["depth"] = w.depth;
                        if (!w.height_map.empty()) p["height_map"] = w.height_map;
                        if (w.height_surface != plain.height_surface) p["height_surface"] = w.height_surface;
                        if (!(w.color == plain.color)) p["color"] = vec3_json(w.color);
                        if (w.roughness != plain.roughness) p["roughness"] = w.roughness;
                        if (w.opacity != plain.opacity) p["opacity"] = w.opacity;
                        write_maps(p, w.maps);
                        pictures.push_back(std::move(p));
                    }
                    step["wear_pictures"] = std::move(pictures);
                }
                // (A road's look, when not the default.)
                if (!(s.road_color == none.road_color) || s.road_roughness != none.road_roughness ||
                    !(s.road_maps == none.road_maps) || s.road_tiling != none.road_tiling ||
                    s.road_soft_edge != none.road_soft_edge || s.road_puddles != none.road_puddles ||
                    s.road_snow_tracks != none.road_snow_tracks || s.road_dry_roughness != none.road_dry_roughness ||
                    s.road_image != none.road_image || s.road_image_way != none.road_image_way || s.road_image_flipped ||
                    s.road_image_length != none.road_image_length || s.road_clear_crossings != none.road_clear_crossings) {
                    Json road = {{"color", vec3_json(s.road_color)}, {"roughness", s.road_roughness}, {"tiling", s.road_tiling}};
                    if (s.road_soft_edge != none.road_soft_edge) road["soft_edge"] = s.road_soft_edge;
                    if (s.road_puddles != none.road_puddles) road["puddles"] = s.road_puddles;
                    if (s.road_snow_tracks != none.road_snow_tracks) road["snow_tracks"] = s.road_snow_tracks;
                    if (s.road_dry_roughness >= 0.0f) road["dry_roughness"] = s.road_dry_roughness; // (left out: automatic)
                    if (s.road_image != none.road_image) road["image"] = road_image_kind_name(s.road_image);
                    if (s.road_image_way != none.road_image_way) road["image_way"] = road_image_way_name(s.road_image_way);
                    if (s.road_image_flipped) road["image_flipped"] = true;
                    if (s.road_image_length != none.road_image_length) road["image_length"] = s.road_image_length;
                    if (!s.road_clear_crossings) road["clear_crossings"] = false;
                    write_maps(road, s.road_maps);
                    step["road"] = std::move(road);
                }
            }
            if (s.kind == RecipeStepKind::path && !s.props.empty()) {
                // (Each rule's numbers that are not the default's.)
                const RoadPropRule plain;
                Json props = Json::array();
                for (const RoadPropRule& p : s.props) {
                    Json rule = {{"kit", p.kit}};
                    if (p.placing != plain.placing) rule["placing"] = to_string(p.placing);
                    if (p.side != plain.side) rule["side"] = to_string(p.side);
                    const auto put = [&](const char* key, float value, float usual) {
                        if (value != usual) rule[key] = value;
                    };
                    put("spacing", p.spacing, plain.spacing);
                    put("offset", p.offset, plain.offset);
                    put("turn", p.turn, plain.turn);
                    put("start", p.start, plain.start);
                    put("jitter", p.jitter, plain.jitter);
                    if (p.seed != plain.seed) rule["seed"] = p.seed;
                    put("speed", p.speed, plain.speed);
                    put("lead", p.lead, plain.lead);
                    put("drop", p.drop, plain.drop);
                    put("drop_reach", p.drop_reach, plain.drop_reach);
                    if (p.wires) rule["wires"] = true;
                    put("wire_height", p.wire_height, plain.wire_height);
                    put("wire_sag", p.wire_sag, plain.wire_sag);
                    if (p.wire_count != plain.wire_count) rule["wire_count"] = p.wire_count;
                    put("wire_spread", p.wire_spread, plain.wire_spread);
                    props.push_back(std::move(rule));
                }
                step["props"] = std::move(props);
                if (!s.prop_changes.empty()) {
                    Json changes = Json::array();
                    for (const RoadPropChange& c : s.prop_changes) {
                        Json change = {{"rule", c.rule}, {"slot", c.slot}};
                        if (c.removed) change["removed"] = true;
                        if (c.dx != 0.0f) change["dx"] = c.dx;
                        if (c.dz != 0.0f) change["dz"] = c.dz;
                        if (c.turn != 0.0f) change["turn"] = c.turn;
                        if (!c.kit.empty()) change["kit"] = c.kit;
                        changes.push_back(std::move(change));
                    }
                    step["prop_changes"] = std::move(changes);
                }
            }
            if (s.kind == RecipeStepKind::path && !s.baked.empty() && with_baked) {
                // (Compact: a decal or item a short array, a whole path baked is thousands.)
                Json baked = Json::array();
                for (const BakedStretch& b : s.baked) {
                    Json decals = Json::array(), items = Json::array();
                    // Each a line of numbers (save_ground_recipe's read_baked says which).
                    for (const BakedDecal& d : b.decals) {
                        std::string line;
                        put_number(line, d.x);
                        put_number(line, d.z);
                        for (const float v : {d.yaw, d.along, d.across}) put_number(line, v);
                        put_number(line, d.shape);
                        for (const float v : {d.color.x, d.color.y, d.color.z, d.opacity, d.roughness, d.softness, d.depth}) {
                            put_number(line, v);
                        }
                        put_number(line, d.seed);
                        decals.push_back(std::move(line));
                    }
                    for (const BakedItem& it : b.items) {
                        std::string line;
                        put_number(line, it.layer);
                        put_number(line, it.item);
                        put_number(line, it.x);
                        put_number(line, it.z);
                        for (const float v : {it.scale, it.yaw, it.align, it.sink}) put_number(line, v);
                        items.push_back(std::move(line));
                    }
                    baked.push_back({{"from", b.from}, {"to", b.to}, {"decals", std::move(decals)}, {"layers", b.layers},
                                     {"items", std::move(items)}});
                }
                step["baked"] = std::move(baked);
            }
            break;
        }
        case RecipeStepKind::erode:
            step["amount"] = s.amount;
            step["seed"] = s.seed;
            break;
        }
        out.push_back(std::move(step));
    }
    return out;
}

// Brush dabs as JSON: [x, z, radius] each.
Json dabs_json(const std::vector<ScatterDab>& dabs) {
    Json out = Json::array();
    for (const ScatterDab& d : dabs) out.push_back(Json::array({d.x, d.z, d.radius}));
    return out;
}

// A scatter graph as JSON: each node's id, op, inputs and only the fields its op uses.
Json scatter_graph_json(const ScatterGraph& g) {
    Json nodes = Json::array();
    for (const ScatterNode& n : g.nodes) {
        Json j = {{"id", n.id}, {"op", to_string(n.op)}};
        if (!n.inputs.empty()) j["inputs"] = n.inputs;
        switch (n.op) {
        case ScatterOp::sample:
            j["spacing"] = n.spacing;
            j["jitter"] = n.jitter;
            j["seed"] = n.seed;
            break;
        case ScatterOp::noise:
            j["size"] = n.size;
            j["amount"] = n.amount;
            j["seed"] = n.seed;
            break;
        case ScatterOp::keep:
            j["share"] = n.share;
            j["seed"] = n.seed;
            break;
        case ScatterOp::density:
        case ScatterOp::height:
        case ScatterOp::slope:
            j["min"] = n.min;
            j["max"] = n.max;
            break;
        case ScatterOp::area:
            j["from"] = Json::array({n.area.from_x, n.area.from_z});
            j["to"] = Json::array({n.area.to_x, n.area.to_z});
            j["outside"] = n.outside;
            break;
        case ScatterOp::outline: {
            Json outline = Json::array();
            for (const GroundPoint& p : n.outline) outline.push_back(Json::array({p.x, p.z}));
            j["outline"] = std::move(outline);
            j["outside"] = n.outside;
            break;
        }
        case ScatterOp::transform:
            j["scale"] = Json::array({n.scale_min, n.scale_max});
            j["yaw"] = Json::array({n.yaw_min, n.yaw_max});
            j["align"] = n.align;
            j["sink"] = n.sink;
            j["seed"] = n.seed;
            break;
        case ScatterOp::prune:
            j["distance"] = n.distance;
            j["by"] = to_string(n.by);
            break;
        case ScatterOp::subtract: j["distance"] = n.distance; break;
        case ScatterOp::avoid_layer:
            j["layer"] = n.layer;
            j["distance"] = n.distance;
            break;
        case ScatterOp::items:
            j["items"] = n.items;
            j["seed"] = n.seed;
            break;
        case ScatterOp::merge: break;
        case ScatterOp::distance_to:
            j["feature"] = to_string(n.to);
            if (!n.match.empty()) j["match"] = n.match;
            j["min"] = n.min;
            j["max"] = n.max;
            j["fade"] = n.fade;
            break;
        case ScatterOp::along:
            j["feature"] = to_string(n.to);
            if (!n.match.empty()) j["match"] = n.match;
            j["spacing"] = n.spacing;
            j["jitter"] = n.jitter;
            j["offset"] = n.offset;
            j["sides"] = to_string(n.sides);
            j["seed"] = n.seed;
            break;
        case ScatterOp::around:
            j["match"] = n.match;
            j["count"] = n.count;
            j["min"] = n.min;
            j["max"] = n.max;
            j["seed"] = n.seed;
            break;
        case ScatterOp::paint:
            j["spacing"] = n.spacing;
            j["jitter"] = n.jitter;
            j["seed"] = n.seed;
            j["dabs"] = dabs_json(n.dabs);
            break;
        case ScatterOp::input: j["index"] = n.index; break;
        case ScatterOp::subgraph: j["subgraph"] = n.subgraph; break;
        }
        if (n.has_xy) { // (where the editor's graph panel draws it: never read in placing)
            j["x"] = n.x;
            j["y"] = n.y;
        }
        nodes.push_back(std::move(j));
    }
    Json out = {{"nodes", std::move(nodes)}};
    if (!g.output.empty()) out["output"] = g.output;
    return out;
}

Json scatter_graphs_json(std::span<const ScatterSubgraph> graphs) {
    Json out = Json::array();
    for (const ScatterSubgraph& g : graphs) out.push_back({{"name", g.name}, {"graph", scatter_graph_json(g.graph)}});
    return out;
}

Json scatter_json(std::span<const ScatterLayer> layers) {
    Json out = Json::array();
    const ScatterLayer none;
    for (const ScatterLayer& l : layers) {
        Json layer = {{"name", l.name},         {"spacing", l.spacing},   {"density", l.density},
                      {"jitter", l.jitter},     {"seed", l.seed},         {"visible", l.visible}};
        if (l.clump_size != none.clump_size || l.clumping != none.clumping) {
            layer["clump_size"] = l.clump_size;
            layer["clumping"] = l.clumping;
        }
        if (l.height_min != none.height_min) layer["height_min"] = l.height_min;
        if (l.height_max != none.height_max) layer["height_max"] = l.height_max;
        if (l.slope_min != none.slope_min) layer["slope_min"] = l.slope_min;
        if (l.slope_max != none.slope_max) layer["slope_max"] = l.slope_max;
        if (l.area) {
            layer["area"] = {{"from", Json::array({l.area->from_x, l.area->from_z})},
                             {"to", Json::array({l.area->to_x, l.area->to_z})}};
        }
        if (!l.outline.empty()) {
            Json outline = Json::array();
            for (const GroundPoint& p : l.outline) outline.push_back(Json::array({p.x, p.z}));
            layer["outline"] = std::move(outline);
        }
        if (!l.avoid.empty()) {
            Json avoid = Json::array();
            for (const ScatterAvoid& a : l.avoid) avoid.push_back({{"layer", a.layer}, {"distance", a.distance}});
            layer["avoid"] = std::move(avoid);
        }
        if (!l.erase.empty()) layer["erase"] = dabs_json(l.erase);
        if (l.graph) layer["graph"] = scatter_graph_json(*l.graph);
        if (l.dense) layer["dense"] = true;
        if (l.dense || l.reach != none.reach) layer["reach"] = l.reach;
        if (l.keep_out_of_water != none.keep_out_of_water) layer["keep_out_of_water"] = l.keep_out_of_water;
        if (l.keep_off_paths != none.keep_off_paths) layer["keep_off_paths"] = l.keep_off_paths;
        if (l.draw_distance != none.draw_distance) layer["draw_distance"] = l.draw_distance;
        Json items = Json::array();
        for (const ScatterItem& i : l.items) {
            Json item = {{"shape", to_string(i.shape)}};
            if (!i.mesh.empty()) item["mesh"] = i.mesh;
            if (!i.kit.empty()) item["kit"] = i.kit;
            item["material"] = {{"base_color", vec3_json(i.material.base_color)},
                                {"roughness", i.material.roughness},
                                {"metallic", i.material.metallic},
                                {"emissive", vec3_json(i.material.emissive)}};
            if (i.material.surface != Surface::standard) item["material"]["surface"] = to_string(i.material.surface);
            write_wind(item["material"], i.material);
            item["weight"] = i.weight;
            item["scale"] = Json::array({i.scale_min, i.scale_max});
            item["align"] = i.align;
            item["sink"] = i.sink;
            if (i.tree) {
                item["tree"] = {{"trunk_radius", i.tree->trunk_radius},
                                {"height", i.tree->height},
                                {"strength", i.tree->strength}};
                if (i.tree->snap != k_default_tree_snap) item["tree"]["snap"] = i.tree->snap;
                if (i.tree->breaks != k_default_tree_breaks) item["tree"]["breaks"] = i.tree->breaks;
            }
            items.push_back(std::move(item));
        }
        layer["items"] = std::move(items);
        out.push_back(std::move(layer));
    }
    return out;
}

// One row of a terrain tile as text: its heights, shortest exact form,
// one space apart (a row per line keeps a tile readable and diffable).
std::string heights_row(std::span<const float> row) {
    std::string out;
    out.reserve(row.size() * 8);
    char text[32];
    for (usize i = 0; i < row.size(); ++i) {
        if (i > 0) out += ' ';
        if (std::isnan(row[i])) {
            out += "nan"; // a hole (Terrain, "Holes"); never "-nan"
            continue;
        }
        const auto [end, ec] = std::to_chars(text, text + sizeof(text), row[i]);
        GIANT_ASSERT(ec == std::errc{}, "a height did not fit its text");
        out.append(text, end);
    }
    return out;
}

// A tile's heights as rows of text, one per row of samples.
Json heights_json(const Terrain::Heights& h, usize n) {
    Json rows = Json::array();
    for (usize j = 0; j < n; ++j) {
        rows.push_back(heights_row(std::span<const float>(h).subspan(j * n, n)));
    }
    return rows;
}

// A tile's paint: n rows of n * k_paint_channels bytes as hex (two digits a byte).
Json paint_json(const Terrain::Paint& p, usize n) {
    static constexpr char k_hex[] = "0123456789abcdef";
    Json rows = Json::array();
    const usize row_bytes = n * k_paint_channels;
    for (usize j = 0; j < n; ++j) {
        std::string text(row_bytes * 2, '0');
        for (usize b = 0; b < row_bytes; ++b) {
            const u8 v = p[j * row_bytes + b];
            text[b * 2] = k_hex[v >> 4];
            text[b * 2 + 1] = k_hex[v & 15];
        }
        rows.push_back(std::move(text));
    }
    return rows;
}

Json terrain_material_json(const TerrainMaterial& m) {
    Json out{{"base_color", vec3_json(m.base_color)}, {"roughness", m.roughness}};
    if (!m.layers.empty()) {
        Json layers = Json::array();
        for (const TerrainLayer& l : m.layers) {
            Json j{{"base_color", vec3_json(l.base_color)}, {"roughness", l.roughness},
                   {"tiling", l.tiling}, {"far_tiling", l.far_tiling},
                   {"min_slope", l.min_slope}, {"max_slope", l.max_slope}, {"slope_blend", l.slope_blend},
                   {"min_height", l.min_height}, {"max_height", l.max_height}, {"height_blend", l.height_blend}};
            write_maps(j, l.maps);
            if (!l.relief_map.empty()) j["relief_map"] = l.relief_map;
            if (l.relief != 0.0f) j["relief"] = l.relief;
            if (!l.patches) j["patches"] = false;
            if (l.mud >= 0.0f) j["mud"] = l.mud;
            if (l.ground != GroundKind::automatic) j["ground"] = to_string(l.ground);
            layers.push_back(std::move(j));
        }
        out["layers"] = std::move(layers);
    }
    return out;
}

Json terrain_json(const Terrain& t) {
    std::vector<CellCoord> cells;
    cells.reserve(t.size());
    for (const auto& [cell, heights] : t.tiles()) cells.push_back(cell);
    std::sort(cells.begin(), cells.end(),
              [](const CellCoord& a, const CellCoord& b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    const usize n = t.samples();
    Json tiles = Json::array();
    for (const CellCoord c : cells) {
        Json tile{{"cell", Json::array({c.x, c.z})}, {"heights", heights_json(*t.find(c), n)}};
        if (const Terrain::Paint* p = t.paint(c)) tile["paint"] = paint_json(*p, n);
        tiles.push_back(std::move(tile));
    }
    return {{"samples", t.samples()}, {"material", terrain_material_json(t.material)}, {"tiles", std::move(tiles)}};
}

Json parts_json(std::span<const PartLook> looks) {
    Json parts = Json::array();
    for (const PartLook& p : looks) parts.push_back({{"name", p.name}, {"material", material_json(p.material)}});
    return parts;
}

Json places_json(std::span<const Place> places) {
    Json out = Json::array();
    for (const Place& p : places) {
        Json place = {{"name", p.name}, {"position", dvec3_json(p.position)}, {"radius", p.radius}};
        if (p.yaw != 0.0f) place["yaw"] = p.yaw;
        if (!p.tags.empty()) place["tags"] = p.tags;
        out.push_back(std::move(place));
    }
    return out;
}

Json person_looks_json(std::span<const PersonLook> looks) {
    Json out = Json::array();
    for (const PersonLook& l : looks) {
        Json look = {{"name", l.name}, {"mesh", l.mesh}, {"height", l.height}, {"material", material_json(l.material)}};
        if (!l.parts.empty()) look["parts"] = parts_json(l.parts);
        if (!(l.hair == Hair{})) look["hair"] = hair_json(l.hair);
        if (!l.matched.empty()) look["matched"] = l.matched;
        if (!l.activities.empty()) {
            Json activities = Json::array();
            for (const LookActivity& a : l.activities) {
                Json activity = {{"activity", a.activity}, {"clip", a.clip}};
                if (a.speed != 1.0f) activity["speed"] = a.speed;
                if (!a.loop) activity["loop"] = false;
                activities.push_back(std::move(activity));
            }
            look["activities"] = std::move(activities);
        }
        if (!l.tints.empty()) {
            Json tints = Json::array();
            for (const Vec3& t : l.tints) tints.push_back(vec3_json(t));
            look["tints"] = std::move(tints);
        }
        out.push_back(std::move(look));
    }
    return out;
}

// People are many (tens of thousands), so each is a row, not an object:
// [id, name, look, home, x, y, z, yaw, seed], its routine after for one that has one, and its
// behaviour after that for one that has one (its routine then "" when it has none).
Json people_json(std::span<const Person> people, PersonId next_person_id) {
    Json list = Json::array();
    for (const Person& p : people) {
        list.push_back(Json::array({p.id, p.name, p.look, p.home, p.position.x, p.position.y, p.position.z, p.yaw, p.seed}));
        if (!p.routine.empty() || !p.behaviour.empty()) list.back().push_back(p.routine);
        if (!p.behaviour.empty()) list.back().push_back(p.behaviour);
    }
    return {{"next_id", next_person_id}, {"list", std::move(list)}};
}

Json routines_json(std::span<const Routine> routines) {
    Json out = Json::array();
    for (const Routine& r : routines) {
        Json entries = Json::array();
        for (const RoutineEntry& e : r.entries) {
            Json entry = {{"from", e.from}, {"activity", e.activity}};
            if (e.at != RoutineAt::stay) entry["at"] = routine_at_name(e.at);
            if (!e.name.empty()) entry["name"] = e.name;
            if (e.speed != RoutineEntry{}.speed) entry["speed"] = e.speed;
            entries.push_back(std::move(entry));
        }
        Json routine = {{"name", r.name}, {"entries", std::move(entries)}};
        if (!r.alarmed.empty()) { // (only when there: older files read and write the same)
            Json alarmed = Json::array();
            for (const RoutineAlarm& a : r.alarmed) {
                Json entry = {{"over", a.over}, {"activity", a.does.activity}};
                if (a.does.at != RoutineAt::stay) entry["at"] = routine_at_name(a.does.at);
                if (!a.does.name.empty()) entry["name"] = a.does.name;
                if (a.does.speed != RoutineEntry{}.speed) entry["speed"] = a.does.speed;
                alarmed.push_back(std::move(entry));
            }
            routine["alarmed"] = std::move(alarmed);
        }
        out.push_back(std::move(routine));
    }
    return out;
}

// The behaviours (only what differs from a state as made is written).
Json behaviours_json(std::span<const Behaviour> behaviours) {
    Json out = Json::array();
    for (const Behaviour& b : behaviours) {
        Json states = Json::array();
        for (const BehaviourState& s : b.states) {
            Json state = {{"name", s.name}};
            if (s.own) {
                state["activity"] = s.does.activity;
                if (s.does.at != RoutineAt::stay) state["at"] = routine_at_name(s.does.at);
                if (!s.does.name.empty()) state["place"] = s.does.name;
                if (s.does.speed != RoutineEntry{}.speed) state["speed"] = s.does.speed;
            }
            if (!s.transitions.empty()) {
                Json transitions = Json::array();
                for (const BehaviourTransition& t : s.transitions) {
                    Json when = Json::array();
                    for (const BehaviourCondition& c : t.conditions) {
                        Json condition = {{"is", behaviour_when_name(c.when)}};
                        if (c.when == BehaviourWhen::alarm_over || c.when == BehaviourWhen::alarm_under ||
                            c.when == BehaviourWhen::after || c.when == BehaviourWhen::hour) {
                            condition["value"] = c.value;
                        }
                        if (c.when == BehaviourWhen::hour) condition["until"] = c.until;
                        if (c.when == BehaviourWhen::sensed) condition["kind"] = c.kind;
                        when.push_back(std::move(condition));
                    }
                    transitions.push_back({{"to", t.to}, {"when", std::move(when)}});
                }
                state["transitions"] = std::move(transitions);
            }
            states.push_back(std::move(state));
        }
        out.push_back({{"name", b.name}, {"states", std::move(states)}});
    }
    return out;
}

// The people's keys of a scene or a world index (only what is there, so
// older files read and write the same).
void write_people(Json& out, std::span<const Place> places, std::span<const PersonLook> looks,
                  std::span<const Routine> routines, std::span<const Person> people, PersonId next_person_id) {
    if (!places.empty()) out["places"] = places_json(places);
    if (!looks.empty()) out["person_looks"] = person_looks_json(looks);
    if (!routines.empty()) out["routines"] = routines_json(routines);
    if (!people.empty() || next_person_id != 1) out["people"] = people_json(people, next_person_id);
}

// Nodes and links are many, so each is a short list, not an object:
// [id, x, y, z] and [a, b, width, kind] (the text still gives a number a
// line: about 25 MB with every node and link there can be).
void write_routes(Json& out, const Routes& routes) {
    if (routes.nodes.empty() && routes.links.empty() && routes.next_id == 1) return;
    Json nodes = Json::array();
    for (const RouteNode& n : routes.nodes) {
        nodes.push_back(Json::array({n.id, n.position.x, n.position.y, n.position.z}));
    }
    Json links = Json::array();
    for (const RouteLink& l : routes.links) {
        links.push_back(Json::array({l.a, l.b, l.width, std::string(route_kind_name(l.kind))}));
    }
    out["routes"] = {{"next_id", routes.next_id}, {"nodes", std::move(nodes)}, {"links", std::move(links)}};
}

Json entity_json(const Entity& e) {
    Json entity = {{"id", e.id}, {"name", e.name}, {"visible", e.visible}};
    write_look(entity, e.shape, e.mesh, e.kit, e.transform, e.material, e.decal);
    // Kept when the shape changes (as the decal is), so written whenever set.
    if (e.shape == Shape::cloth || !(e.cloth == ClothSettings{})) {
        const ClothSettings& c = e.cloth;
        entity["cloth"] = {{"width", c.width},   {"height", c.height},       {"pin", to_string(c.pin)},
                           {"weight", c.weight}, {"stiffness", c.stiffness}};
    }
    if (e.shape == Shape::rope || !(e.rope == RopeSettings{})) {
        const RopeSettings& p = e.rope;
        entity["rope"] = {{"end", {p.end.x, p.end.y, p.end.z}}, {"hold_end", p.hold_end}, {"slack", p.slack},
                          {"thickness", p.thickness},           {"look", to_string(p.look)}, {"weight", p.weight}};
        const auto tie = [&](const char* key, const RopeTie& t) { // (only when tied: older scenes read and write the same)
            if (!t.tied()) return;
            entity["rope"][key] = {{"at", {t.at.x, t.at.y, t.at.z}}};
            if (t.to != 0) entity["rope"][key]["to"] = t.to;
            else entity["rope"][key]["part"] = t.part;
        };
        tie("tie_start", p.tie_start);
        tie("tie_end", p.tie_end);
    }
    if (!(e.swing == SwingSettings{})) {
        const SwingSettings& w = e.swing;
        entity["swing"] = {{"on", w.on},         {"length", w.length}, {"hinge", to_string(w.hinge)},
                           {"weight", w.weight}, {"limit", w.limit}};
    }
    if (!(e.lamp == Lamp{})) entity["lamp"] = lamp_json(e.lamp);
    if (!(e.mirror == Mirror{})) entity["mirror"] = mirror_json(e.mirror);
    if (!e.parts.empty()) entity["parts"] = parts_json(e.parts);
    if (!(e.hair == Hair{})) entity["hair"] = hair_json(e.hair);
    if (!(e.effect == EntityEffect{})) {
        entity["effect"] = {{"on", e.effect.on}, {"effect", e.effect.effect}, {"rate", e.effect.rate}};
    }
    // Only when not the default, so older scenes read and write the same.
    if (e.body != BodyKind::fixed) entity["body"] = to_string(e.body);
    if (e.mass != 0.0f) entity["mass"] = e.mass;
    if (e.collision != Collision::automatic) entity["collision"] = to_string(e.collision);
    if (!(e.animation == EntityAnimation{})) {
        entity["animation"] = {{"clip", e.animation.clip}, {"speed", e.animation.speed}, {"loop", e.animation.loop}};
        if (!e.animation.matched.empty()) entity["animation"]["matched"] = e.animation.matched;
    }
    if (!(e.character == EntityCharacter{})) entity["character"] = character_json(e.character);
    if (e.building.building != 0) {
        const Quat& q = e.building.turn;
        entity["building"] = {{"id", e.building.building}, {"key", e.building.key}, {"at", vec3_json(e.building.at)}, {"turn", Json::array({q.x, q.y, q.z, q.w})}};
        if (e.building.kit != 0) entity["building"]["kit"] = e.building.kit;
    }
    if (!e.prefab.name.empty()) {
        const Transform& o = e.prefab.origin;
        const Quat& q = o.rotation;
        entity["prefab"] = {{"name", e.prefab.name},
                            {"part", e.prefab.part},
                            {"instance", e.prefab.instance},
                            {"position", dvec3_json(o.position)},
                            {"rotation", Json::array({q.x, q.y, q.z, q.w})},
                            {"scale", vec3_json(o.scale)}};
    }
    return entity;
}

Json prefabs_json(std::span<const Prefab> prefabs) {
    Json out = Json::array();
    for (const Prefab& p : prefabs) {
        Json parts = Json::array();
        for (const Entity& e : p.parts) parts.push_back(entity_json(e)); // (its id: the part's key)
        out.push_back({{"name", p.name}, {"parts", std::move(parts)}, {"next_key", p.next_key}});
    }
    return out;
}

Json transform_json(Json& out, const DVec3& position, const Quat& q, const Vec3& scale) {
    out["position"] = dvec3_json(position);
    out["rotation"] = Json::array({q.x, q.y, q.z, q.w});
    out["scale"] = vec3_json(scale);
    return out;
}

// A cell's damage (sorted already: Scene::set_damage keeps it so; sorted
// again for callers that build one by hand).
Json damage_json(CellDamage damage) {
    sort_damage(damage);
    Json out = Json::object();
    if (!damage.kits.empty()) {
        Json kits = Json::array();
        for (const KeptKit& k : damage.kits) {
            Json kit = {{"entity", k.entity}, {"kit", k.kit}};
            if (k.cut != 0) kit["cut"] = k.cut;
            transform_json(kit, k.position, k.rotation, k.scale);
            Json pieces = Json::array();
            for (const KeptPiece& p : k.pieces) {
                Json piece = {{"piece", p.piece}};
                pieces.push_back(transform_json(piece, p.position, p.rotation, p.scale));
            }
            kit["pieces"] = std::move(pieces);
            kits.push_back(std::move(kit));
        }
        out["kits"] = std::move(kits);
    }
    if (!damage.trees.empty()) {
        Json trees = Json::array();
        for (const KeptTree& t : damage.trees) {
            Json tree = {{"x", t.x}, {"z", t.z}, {"height", t.height}, {"trunk_radius", t.trunk_radius}};
            if (t.cut > 0.0f) tree["cut"] = t.cut;
            if (t.logged) tree["logged"] = true;
            if (t.snapped) tree["snapped"] = true;
            if (t.broken > 0.0f) {
                Json butt = {{"broken", t.broken}};
                tree["butt"] = transform_json(butt, t.butt_position, t.butt_rotation, t.scale);
            }
            trees.push_back(transform_json(tree, t.position, t.rotation, t.scale));
        }
        out["trees"] = std::move(trees);
    }
    return out;
}

} // namespace

std::string character_animations_problem(const std::vector<CharacterAnimations>& list) {
    if (list.size() > k_max_animated_characters) {
        return "more than " + std::to_string(k_max_animated_characters) + " characters";
    }
    for (usize i = 0; i < list.size(); ++i) {
        const CharacterAnimations& c = list[i];
        if (c.mesh.empty() || c.mesh.size() > k_max_mesh_path_bytes) {
            return "a character's mesh must be 1 to " + std::to_string(k_max_mesh_path_bytes) + " bytes";
        }
        if (i > 0 && !(list[i - 1].mesh < c.mesh)) return c.mesh + " is listed twice";
        if (c.files.empty() || c.files.size() > k_max_character_animation_files) {
            return c.mesh + " must have 1 to " + std::to_string(k_max_character_animation_files) + " animation files";
        }
        for (usize f = 0; f < c.files.size(); ++f) {
            if (c.files[f].empty() || c.files[f].size() > k_max_mesh_path_bytes) {
                return c.mesh + ": an animation file's path must be 1 to " + std::to_string(k_max_mesh_path_bytes) + " bytes";
            }
            if (std::find(c.files.begin(), c.files.begin() + static_cast<std::ptrdiff_t>(f), c.files[f]) !=
                c.files.begin() + static_cast<std::ptrdiff_t>(f)) {
                return c.mesh + ": " + c.files[f] + " is listed twice";
            }
        }
    }
    return {};
}

std::string language_code_problem(std::string_view code) {
    if (code.empty() || code.size() > 16) return "a language's code is 1 to 16 characters (en, fr, pt_br)";
    for (const char c : code)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return "a language's code is lower-case letters, digits and '_'";
    return {};
}

std::string string_key_problem(std::string_view key) {
    if (key.empty() || key.size() > k_max_string_key) return "a string's key is 1 to " + std::to_string(k_max_string_key) + " characters";
    for (const char c : key)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-'))
            return "a string's key ('" + std::string(key.substr(0, 32)) + "') is lower-case letters, digits, '_', '.' and '-'";
    return {};
}

std::string string_text_problem(std::string_view text) {
    if (text.size() > k_max_string_text) return "a string is at most " + std::to_string(k_max_string_text) + " bytes";
    for (const char c : text)
        if (static_cast<unsigned char>(c) < 0x20 && c != '\n') return "a string has no control characters (but new lines)";
    return {};
}

std::string language_problem(const Language& l) {
    if (std::string p = language_code_problem(l.code); !p.empty()) return p;
    if (l.name.size() > k_max_language_name) return "a language's name is at most " + std::to_string(k_max_language_name) + " bytes";
    for (const char c : l.name)
        if (static_cast<unsigned char>(c) < 0x20) return "a language's name has no control characters";
    if (l.strings.size() > k_max_language_strings) return "a language has at most " + std::to_string(k_max_language_strings) + " strings";
    for (const auto& [key, text] : l.strings) {
        if (std::string p = string_key_problem(key); !p.empty()) return p;
        if (std::string p = string_text_problem(text); !p.empty()) return "'" + key + "': " + p;
    }
    return {};
}

std::string ui_font_problem(const UiFont& font) {
    if (font.name.empty() || font.name.size() > k_max_ui_font_name) return "a font's name is 1 to " + std::to_string(k_max_ui_font_name) + " characters";
    for (const char c : font.name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return "a font's name is lower-case letters, digits and '_'";
    if (font.path.empty() || font.path.size() > k_max_mesh_path_bytes) return "a font's path is 1 to " + std::to_string(k_max_mesh_path_bytes) + " bytes";
    // (Another machine's would be asked for it by opening the world.)
    if (font.path.starts_with("//") || font.path.starts_with("\\\\") || font.path.starts_with("/\\") || font.path.starts_with("\\/")) return "a font's path is one on this machine";
    for (const char c : font.path)
        if (static_cast<unsigned char>(c) < 0x20) return "a font's path has no control characters";
    std::string end = font.path.size() > 4 ? font.path.substr(font.path.size() - 4) : std::string();
    for (char& c : end) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if (end != ".ttf" && end != ".otf" && end != ".ttc") return "a font is a .ttf, .otf or .ttc file";
    return {};
}

const char* to_string(CameraRigKind kind) {
    switch (kind) {
    case CameraRigKind::follow: return "follow";
    case CameraRigKind::orbit: return "orbit";
    case CameraRigKind::fixed: return "fixed";
    }
    return "follow";
}

std::optional<CameraRigKind> camera_rig_kind_from_string(std::string_view name) {
    for (const CameraRigKind k : {CameraRigKind::follow, CameraRigKind::orbit, CameraRigKind::fixed}) {
        if (name == to_string(k)) return k;
    }
    return std::nullopt;
}

std::string camera_rig_problem(const CameraRig& r) {
    if (r.name.empty() || r.name.size() > k_max_name_bytes) return "a name of 1 to " + std::to_string(k_max_name_bytes) + " bytes is needed";
    if (std::any_of(r.name.begin(), r.name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; })) {
        return "its name must be one line, without control characters";
    }
    const auto in = [](double v, double lo, double hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    for (const float v : {r.offset.x, r.offset.y, r.offset.z, r.look_offset.x, r.look_offset.y, r.look_offset.z}) {
        if (!in(v, -10000.0, 10000.0)) return "its offsets must be -10000 to 10000 m";
    }
    if (!in(r.position.x, -1e8, 1e8) || !in(r.position.y, -1e8, 1e8) || !in(r.position.z, -1e8, 1e8)) return "its position must be finite, within 1e8 m";
    if (!in(r.distance, 0.5, 10000.0)) return "its distance must be 0.5 to 10000 m";
    if (!in(r.yaw_degrees, -360.0, 360.0)) return "its yaw must be -360 to 360 degrees";
    if (!in(r.pitch_degrees, -89.0, 89.0)) return "its pitch must be -89 to 89 degrees";
    if (!in(r.orbit_speed, -720.0, 720.0)) return "its orbit speed must be -720 to 720 degrees a second";
    if (!in(r.damping, 0.0, 10.0) || !in(r.look_damping, 0.0, 10.0)) return "its damping must be 0 to 10 seconds";
    if (!(r.fov_degrees == 0.0f || in(r.fov_degrees, 10.0, 150.0))) return "its fov must be 0 (the view's own) or 10 to 150 degrees";
    if (!in(r.sway, 0.0, 10.0)) return "its sway must be 0 to 10 degrees";
    return {};
}

std::string key_bind_problem(const KeyBind& bind) {
    const auto word = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; };
    if (bind.key.empty() || bind.key.size() > 16 || !std::all_of(bind.key.begin(), bind.key.end(), word)) {
        return "key must be 1 to 16 lower-case letters, digits and underscores";
    }
    const auto letter = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'); };
    if (bind.command.empty() || bind.command.size() > 64 || !letter(bind.command[0]) ||
        !std::all_of(bind.command.begin(), bind.command.end(), [&](char ch) { return word(ch) || letter(ch); })) {
        return "command must be a command's name";
    }
    if (bind.args.size() > k_max_key_bind_args || !Json::parse(bind.args, nullptr, false).is_object()) {
        return "args must be an object of at most " + std::to_string(k_max_key_bind_args) + " bytes";
    }
    if (bind.label.size() > k_max_key_bind_label ||
        std::any_of(bind.label.begin(), bind.label.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f; })) {
        return "label must be at most " + std::to_string(k_max_key_bind_label) + " bytes of text on one line";
    }
    return {};
}

const char* to_string(TriggerShape shape) { return shape == TriggerShape::box ? "box" : "sphere"; }

const char* to_string(TriggerWho who) {
    switch (who) {
    case TriggerWho::player: return "player";
    case TriggerWho::bodies: return "bodies";
    case TriggerWho::people: return "people";
    case TriggerWho::entities: return "entities";
    }
    return "player";
}

std::optional<TriggerShape> trigger_shape_from_string(std::string_view name) {
    if (name == "box") return TriggerShape::box;
    if (name == "sphere") return TriggerShape::sphere;
    return std::nullopt;
}

std::optional<TriggerWho> trigger_who_from_string(std::string_view name) {
    for (const TriggerWho w : {TriggerWho::player, TriggerWho::bodies, TriggerWho::people, TriggerWho::entities}) {
        if (name == to_string(w)) return w;
    }
    return std::nullopt;
}

const char* to_string(NavLinkKind kind) {
    switch (kind) {
    case NavLinkKind::jump: return "jump";
    case NavLinkKind::drop: return "drop";
    case NavLinkKind::climb: return "climb";
    }
    return "jump";
}
std::optional<NavLinkKind> nav_link_kind_from_string(std::string_view text) {
    if (text == "jump") return NavLinkKind::jump;
    if (text == "drop") return NavLinkKind::drop;
    if (text == "climb") return NavLinkKind::climb;
    return std::nullopt;
}
std::string nav_link_problem(const NavLink& link) {
    if (link.name.empty() || link.name.size() > k_max_name_bytes) {
        return "name must be 1 to " + std::to_string(k_max_name_bytes) + " bytes";
    }
    if (link.name.find_first_of("\r\n") != std::string::npos) return "name must be on one line";
    const auto place = [](const DVec3& p) {
        return std::fabs(p.x) <= 1e8 && std::fabs(p.y) <= 1e8 && std::fabs(p.z) <= 1e8; // (false for NaN)
    };
    if (!place(link.from) || !place(link.to)) return "from and to must be finite places within 1e8";
    const double run = std::hypot(link.to.x - link.from.x, link.to.z - link.from.z);
    if (run < 1.0) return "from and to must be at least a metre apart over the ground (a link straight up is no move)";
    if (run > static_cast<double>(k_max_nav_link_length)) {
        return "from and to must be no more than " + std::to_string(static_cast<int>(k_max_nav_link_length)) + " m apart over the ground";
    }
    if (!(link.cost >= 0.0f && link.cost <= k_max_nav_link_cost)) return "cost must be 0 to " + std::to_string(static_cast<int>(k_max_nav_link_cost));
    if (link.clip.size() > k_max_name_bytes) return "clip must be at most " + std::to_string(k_max_name_bytes) + " bytes";
    if (std::any_of(link.clip.begin(), link.clip.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; })) {
        return "clip must be on one line";
    }
    return "";
}

std::string trigger_problem(const TriggerZone& zone) {
    if (zone.name.empty() || zone.name.size() > k_max_name_bytes) {
        return "a name of 1 to " + std::to_string(k_max_name_bytes) + " bytes is needed";
    }
    if (std::any_of(zone.name.begin(), zone.name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; })) {
        return "its name must be one line, without control characters";
    }
    const DVec3& p = zone.position;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || std::abs(p.x) > 1e8 || std::abs(p.y) > 1e8 ||
        std::abs(p.z) > 1e8) {
        return "its position must be finite, within 1e8 m";
    }
    for (const float v : {zone.size.x, zone.size.y, zone.size.z}) {
        if (!(v >= 0.001f) || v > k_max_trigger_size) return "its size must be 0.001 to 100000 m";
    }
    if (!std::isfinite(zone.yaw_degrees) || std::abs(zone.yaw_degrees) > 360.0f) return "its yaw must be -360 to 360 degrees";
    if (!(zone.cooldown >= 0.0f) || zone.cooldown > 3600.0f) return "its cooldown must be 0 to 3600 seconds";
    if (zone.entities.size() > k_max_trigger_entities) return "it watches at most 64 entities";
    if (zone.who == TriggerWho::entities && zone.entities.empty()) return "a zone that watches entities needs their ids";
    for (usize i = 0; i < zone.entities.size(); ++i) {
        if (zone.entities[i] == 0) return "an entity id must not be 0";
        for (usize k = 0; k < i; ++k) {
            if (zone.entities[k] == zone.entities[i]) return "entity " + std::to_string(zone.entities[i]) + " is listed twice";
        }
    }
    for (const auto* list : {&zone.on_enter, &zone.on_exit}) {
        if (list->size() > k_max_trigger_actions) return "at most 8 commands on enter and 8 on exit";
        for (const TriggerAction& a : *list) {
            KeyBind as_key{"x", a.command, a.args, {}};
            if (std::string problem = key_bind_problem(as_key); !problem.empty()) return problem;
        }
    }
    return {};
}

std::string use_problem(const UsePoint& point) {
    if (point.name.empty() || point.name.size() > k_max_name_bytes) {
        return "a name of 1 to " + std::to_string(k_max_name_bytes) + " bytes is needed";
    }
    const auto control = [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; };
    if (std::any_of(point.name.begin(), point.name.end(), control)) return "its name must be one line, without control characters";
    const DVec3& p = point.position;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || std::abs(p.x) > 1e8 || std::abs(p.y) > 1e8 ||
        std::abs(p.z) > 1e8) {
        return "its position must be finite, within 1e8 m";
    }
    if (!(point.reach >= 0.1f) || point.reach > 1000.0f) return "its reach must be 0.1 to 1000 m";
    if (point.label.size() > k_max_use_label || std::any_of(point.label.begin(), point.label.end(), control)) {
        return "its label must be at most " + std::to_string(k_max_use_label) + " bytes of text on one line";
    }
    if (!(point.cooldown >= 0.0f) || point.cooldown > 3600.0f) return "its cooldown must be 0 to 3600 seconds";
    if (point.actions.size() > k_max_trigger_actions) return "at most 8 actions";
    for (const TriggerAction& a : point.actions) {
        KeyBind as_key{"x", a.command, a.args, {}};
        if (std::string problem = key_bind_problem(as_key); !problem.empty()) return problem;
    }
    return {};
}

bool trigger_contains(const TriggerZone& zone, const DVec3& point) {
    const DVec3 d = point - zone.position;
    if (zone.shape == TriggerShape::sphere) {
        const double r = 0.5 * static_cast<double>(zone.size.x);
        return d.x * d.x + d.y * d.y + d.z * d.z <= r * r;
    }
    // (Turned back by its yaw, about up: +yaw turns -Z towards -X, as a camera's.)
    const double a = static_cast<double>(zone.yaw_degrees) * 3.14159265358979323846 / 180.0;
    const double c = std::cos(a);
    const double s = std::sin(a);
    const double x = c * d.x - s * d.z;
    const double z = s * d.x + c * d.z;
    return std::abs(x) <= 0.5 * zone.size.x && std::abs(d.y) <= 0.5 * zone.size.y && std::abs(z) <= 0.5 * zone.size.z;
}

std::string save_scene(const Scene& scene) {
    Json out;
    out["format"] = k_format;
    out["version"] = k_version;
    out["next_id"] = scene.next_id();
    out["lighting"] = lighting_json(scene.lighting);
    if (!scene.kits.empty()) {
        out["kits"] = kits_json(scene.kits);
    }
    if (!scene.prefabs.empty()) out["prefabs"] = prefabs_json(scene.prefabs);
    if (!scene.scatter.empty()) {
        out["scatter"] = scatter_json(scene.scatter);
    }
    if (!scene.scatter_graphs.empty()) {
        out["scatter_graphs"] = scatter_graphs_json(scene.scatter_graphs);
    }
    if (!scene.recipe.steps.empty()) {
        out["ground_recipe"] = recipe_json(scene.recipe);
    }
    if (scene.weather) {
        out["weather"] = weather_json(*scene.weather);
    }
    if (!(scene.clock == Clock{})) {
        out["clock"] = clock_json(scene.clock);
    }
    if (scene.player_start) {
        out["player_start"] = player_start_json(*scene.player_start);
    }
    if (scene.fall_limit) out["fall_limit"] = fall_limit_json(*scene.fall_limit);
    if (!(scene.destruction == Destruction{})) out["destruction"] = destruction_json(scene.destruction);
    if (!(scene.run == RunSettings{})) out["run"] = run_json(scene.run);
    if (!(scene.game_rules == GameRules{})) out["game"] = game_json(scene.game_rules);
    if (!scene.languages.empty()) out["languages"] = languages_json(scene.languages);
    if (!scene.ui_fonts.empty()) out["ui_fonts"] = ui_fonts_json(scene.ui_fonts);
    if (!scene.camera_rigs.empty()) out["camera_rigs"] = camera_rigs_json(scene.camera_rigs);
    if (!scene.triggers.empty()) out["triggers"] = triggers_json(scene.triggers);
    if (!scene.uses.empty()) out["uses"] = uses_json(scene.uses);
    if (!scene.nav_links.empty()) out["nav_links"] = nav_links_json(scene.nav_links);
    if (!scene.key_binds.empty()) {
        out["key_binds"] = key_binds_json(scene.key_binds);
    }
    if (!scene.character_animations().empty()) {
        out["character_animations"] = character_animations_json(scene.character_animations());
    }
    if (!scene.water.empty()) {
        out["water"] = water_json(scene.water);
    }
    write_people(out, scene.places, scene.person_looks, scene.routines, scene.people, scene.next_person_id);
    if (!scene.behaviours.empty()) out["behaviours"] = behaviours_json(scene.behaviours);
    write_routes(out, scene.routes);
    if (!scene.particle_looks.empty()) {
        out["particle_looks"] = particle_looks_json(scene.particle_looks);
    }
    if (!scene.effects.empty()) {
        out["effects"] = effects_json(scene.effects);
    }
    if (!scene.cutscenes.empty()) out["cutscenes"] = cutscenes_json(scene.cutscenes);
    if (!scene.sound_emitters.empty()) out["sound_emitters"] = sound_emitters_json(scene.sound_emitters);
    if (!scene.reverb_zones.empty()) out["reverb_zones"] = reverb_zones_json(scene.reverb_zones);
    if (!scene.look_zones.empty()) out["look_zones"] = look_zones_json(scene.look_zones);
    if (!scene.building_sets.empty()) out["building_sets"] = building_sets_json(scene.building_sets);
    if (!scene.buildings.empty()) out["buildings"] = buildings_json(scene.buildings);
    if (!scene.models.empty()) out["models"] = models_json(scene.models);
    if (!scene.weather_zones.empty()) out["weather_zones"] = weather_zones_json(scene.weather_zones);
    if (scene.weather_everywhere) out["weather_everywhere"] = true;
    if (scene.weather_on_lens != 0.0f) out["weather_on_lens"] = scene.weather_on_lens;
    if (scene.icicles != 1.0f) out["icicles"] = scene.icicles;
    if (const Terrain& t = scene.terrain;
        !t.empty() || t.samples() != k_default_terrain_samples || !(t.material == TerrainMaterial{})) {
        out["terrain"] = terrain_json(t);
    }
    Json entities = Json::array();
    for (const Entity& e : scene.entities()) {
        if (e.person == 0) entities.push_back(entity_json(e)); // (one standing for a person is not saved: the person is)
    }
    out["entities"] = std::move(entities);
    if (std::any_of(scene.damage().begin(), scene.damage().end(), [](const auto& d) { return !d.second.empty(); })) {
        std::vector<CellCoord> cells;
        for (const auto& [c, d] : scene.damage()) {
            if (!d.empty()) cells.push_back(c);
        }
        std::sort(cells.begin(), cells.end(), [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
        Json damage = Json::array();
        for (const CellCoord c : cells) {
            Json cell = damage_json(*scene.damage_in(c));
            cell["cell"] = Json::array({c.x, c.z});
            damage.push_back(std::move(cell));
        }
        out["damage"] = std::move(damage);
    }
    return out.dump(2) + "\n";
}

// --- Loading ----------------------------------------------------------------------

namespace {

// Reads one JSON object strictly: every key must be known, every value the
// right type and finite. The first problem is kept, with its path.
class Reader {
public:
    Reader(const Json& object, std::string path, std::string& error)
        : m_object(object), m_path(std::move(path)), m_error(error) {
        if (!object.is_object()) {
            fail("", "must be an object");
        }
    }
    // One inside another's `key` (its `index`th, if not npos): its path
    // ("parent.key[index]") is made only when it is said (a failure).
    Reader(const Json& object, const Reader& parent, const char* key, usize index, std::string& error)
        : m_object(object), m_error(error), m_parent(&parent), m_key(key), m_index(index) {
        if (!object.is_object()) {
            fail("", "must be an object");
        }
    }

    // Call after reading all keys: reports any key nobody asked for.
    void finish() {
        if (!ok() || !m_object.is_object()) {
            return;
        }
        for (const auto& [key, value] : m_object.items()) {
            if (!m_seen.contains(key)) {
                fail(key, "is not a known key");
                return;
            }
        }
    }

    bool ok() const { return m_error.empty(); }

    const Json* get(const char* key, bool required) {
        m_seen.insert(key);
        if (!ok() || !m_object.is_object()) {
            return nullptr;
        }
        const auto it = m_object.find(key);
        if (it == m_object.end()) {
            if (required) {
                fail(key, "is missing");
            }
            return nullptr;
        }
        return &*it;
    }

    // The same limits the editor commands enforce, so a loaded scene is one
    // the editor could have made (and can save again).
    void number(const char* key, float& out, double minimum, double maximum) {
        if (const Json* v = get(key, false)) {
            if (!v->is_number() || !std::isfinite(v->get<double>())) {
                fail(key, "must be a finite number");
                return;
            }
            const double d = v->get<double>();
            // Compared as stored (float), so a saved limit like 0.0001
            // (float 9.99999975e-05) loads again.
            if (!within(d, minimum, maximum)) {
                fail(key, "must be from " + limit(minimum) + " to " + limit(maximum));
                return;
            }
            out = static_cast<float>(d);
        }
    }

    // A double kept whole (not through float).
    void number(const char* key, double& out, double minimum, double maximum) {
        float probe = 0.0f;
        number(key, probe, minimum, maximum);
        if (const Json* v = get(key, false); v != nullptr && v->is_number() && std::isfinite(v->get<double>())) {
            const double d = v->get<double>();
            if (within(d, minimum, maximum)) out = d;
        }
    }

    // A whole number.
    void integer(const char* key, i32& out, i32 minimum, i32 maximum) {
        if (const Json* v = get(key, false)) {
            if (!v->is_number_integer() || v->get<i64>() < minimum || v->get<i64>() > maximum) {
                fail(key, "must be a whole number from " + std::to_string(minimum) + " to " + std::to_string(maximum));
                return;
            }
            out = static_cast<i32>(v->get<i64>());
        }
    }

    template <typename V>
    void vec3(const char* key, V& out, double minimum, double maximum) {
        if (const Json* v = get(key, false)) {
            if (!v->is_array() || v->size() != 3) {
                fail(key, "must be an array of 3 numbers");
                return;
            }
            double xyz[3];
            for (usize i = 0; i < 3; ++i) {
                if (!(*v)[i].is_number() || !std::isfinite((*v)[i].get<double>())) {
                    fail(key, "must be an array of 3 finite numbers");
                    return;
                }
                xyz[i] = (*v)[i].get<double>();
                if (!within(xyz[i], minimum, maximum)) {
                    fail(key, "values must be from " + limit(minimum) + " to " + limit(maximum));
                    return;
                }
            }
            using T = decltype(out.x);
            out = {static_cast<T>(xyz[0]), static_cast<T>(xyz[1]), static_cast<T>(xyz[2])};
        }
    }

    void quat(const char* key, Quat& out) {
        if (const Json* v = get(key, false)) {
            if (!v->is_array() || v->size() != 4) {
                fail(key, "must be an array of 4 numbers (x, y, z, w)");
                return;
            }
            float q[4];
            double big = 0.0;
            for (usize i = 0; i < 4; ++i) {
                if (!(*v)[i].is_number() || !std::isfinite((*v)[i].get<double>())) {
                    fail(key, "must be an array of 4 finite numbers");
                    return;
                }
                big = std::max(big, std::fabs((*v)[i].get<double>()));
            }
            // (Huge values made unit in double first: in float their squares, or they, would overflow.)
            const double scale = big > 1e18 ? big : 1.0;
            for (usize i = 0; i < 4; ++i) q[i] = static_cast<float>((*v)[i].get<double>() / scale);
            const float length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            if (length < 1e-6f) {
                fail(key, "must not be all zeros");
                return;
            }
            // One already unit (as saved) reads back exactly (normalizing
            // again would move it by a rounding: a kept record would no longer
            // be what was kept); others are made unit.
            const Quat read{q[0], q[1], q[2], q[3]};
            out = std::fabs(length - 1.0f) <= 1e-6f ? read : normalize(read);
        }
    }

    void string(const char* key, std::string& out, bool required = false, usize max_bytes = 4096) {
        if (const Json* v = get(key, required)) {
            if (!v->is_string()) {
                fail(key, "must be a string");
                return;
            }
            if (v->get_ref<const std::string&>().size() > max_bytes) {
                fail(key, "must be at most " + std::to_string(max_bytes) + " bytes");
                return;
            }
            out = v->get<std::string>();
        }
    }

    void boolean(const char* key, bool& out) {
        if (const Json* v = get(key, false)) {
            if (!v->is_boolean()) {
                fail(key, "must be true or false");
                return;
            }
            out = v->get<bool>();
        }
    }

    // A positive whole number.
    void id(const char* key, u64& out, bool required, u64 maximum = k_max_entity_id) {
        if (const Json* v = get(key, required)) {
            if (!v->is_number_unsigned() || v->get<u64>() == 0 ||
                v->get<u64>() > maximum) {
                fail(key, "must be a whole number from 1 to " +
                              std::string(maximum == k_max_entity_id + 1 ? "2^52" : "2^52 - 1"));
                return;
            }
            out = v->get<u64>();
        }
    }

    void fail(std::string_view key, std::string_view problem) {
        if (!ok()) {
            return;
        }
        m_error = path();
        if (!key.empty()) {
            m_error += m_error.empty() ? "" : ".";
            m_error += key;
        }
        m_error += m_error.empty() ? "" : " ";
        m_error += problem;
    }

    std::string path() const {
        if (m_parent == nullptr) return m_path;
        std::string p = m_parent->path();
        if (!p.empty()) p += ".";
        p += m_key;
        if (m_index != std::string::npos) p += "[" + std::to_string(m_index) + "]";
        return p;
    }

    static bool within(double v, double minimum, double maximum) {
        // (Past what a float holds it is compared whole: the cast would be undefined.)
        if (!(std::fabs(v) <= static_cast<double>(std::numeric_limits<float>::max()))) return v >= minimum && v <= maximum;
        const float f = static_cast<float>(v);
        return f >= static_cast<float>(minimum) && f <= static_cast<float>(maximum);
    }

    static std::string limit(double v) {
        char text[32];
        std::snprintf(text, sizeof(text), "%g", v);
        return text;
    }

private:
    const Json& m_object;
    std::string m_path;
    std::string& m_error;
    std::set<std::string, std::less<>> m_seen;
    const Reader* m_parent = nullptr; // (a path made when said: see the second constructor)
    const char* m_key = nullptr;
    usize m_index = std::string::npos;
};

void read_lighting(const Json& json, Lighting& l, std::string& error) {
    Reader r(json, "lighting", error);
    r.number("sun_elevation_degrees", l.sun_elevation_degrees, -90, 90);
    r.number("sun_azimuth_degrees", l.sun_azimuth_degrees, -360, 360);
    r.vec3("sun_color", l.sun_color, 0, 1);
    r.number("sun_intensity", l.sun_intensity, 0, 100);
    r.vec3("sky_color", l.sky_color, 0, 1);
    r.vec3("ground_color", l.ground_color, 0, 1);
    r.number("ambient_intensity", l.ambient_intensity, 0, 100);
    r.number("exposure", l.exposure, 0.01, 100);
    r.number("eclipse", l.eclipse, -1, 1);
    r.finish();
}

void read_player_start(const Json& json, std::optional<PlayerStart>& out, std::string& error) {
    Reader r(json, "player_start", error);
    PlayerStart s;
    r.get("position", true);
    r.vec3("position", s.position, -1e8, 1e8);
    r.number("yaw", s.yaw_degrees, -180, 180);
    r.finish();
    if (r.ok()) out = s;
}

void read_fall_limit(const Json& json, std::optional<FallLimit>& out, std::string& error) {
    Reader r(json, "fall_limit", error);
    FallLimit f;
    r.get("height", true);
    r.number("height", f.height, -1e8, 1e8);
    r.number("fade", f.fade_seconds, 0, 10);
    r.finish();
    if (r.ok()) out = f;
}

void read_run(Reader& root, RunSettings& out, std::string& error) {
    const Json* json = root.get("run", false);
    if (json == nullptr || !root.ok()) return;
    Reader r(*json, "run", error);
    RunSettings s;
    r.number("autosave_seconds", s.autosave_seconds, 0, k_max_autosave_seconds);
    r.number("load_radius", s.load_radius, k_min_load_distance, k_max_load_distance);
    r.number("plant_radius", s.plant_radius, k_min_plant_distance, k_max_plant_distance);
    r.number("far_radius", s.far_radius, 0, k_max_far_distance);
    r.finish();
    if (r.ok()) out = s;
}

void read_game(Reader& root, GameRules& out, std::string& error) {
    const Json* json = root.get("game", false);
    if (json == nullptr || !root.ok()) return;
    Reader r(*json, "game", error);
    GameRules g;
    const auto text = [&r](const Json* v, const char* key, std::string& to) {
        if (v == nullptr) return;
        if (v->is_string()) to = v->get<std::string>();
        else r.fail(key, "must be text");
    };
    text(r.get("name", false), "name", g.name);
    text(r.get("version", false), "version", g.version);
    text(r.get("scripts", false), "scripts", g.scripts);
    if (const Json* list = r.get("include", false)) {
        if (!list->is_array() || list->size() > k_max_game_includes) r.fail("include", "must be a list of paths");
        else for (const Json& one : *list) text(&one, "include", g.include.emplace_back());
    }
    if (const Json* list = r.get("sounds", false)) {
        if (!list->is_array() || list->size() > k_max_game_sounds) r.fail("sounds", "must be a list of sounds");
        else for (const Json& one : *list) {
            if (!one.is_object() || one.size() != 2 || !one.contains("name") || !one.contains("path")) {
                r.fail("sounds", "must each have a name and a path");
                break;
            }
            GameRules::Sound& sound = g.sounds.emplace_back();
            text(&one["name"], "sounds", sound.name);
            text(&one["path"], "sounds", sound.path);
        }
    }
    if (const Json* v = r.get("climb", false)) {
        if (v->is_boolean()) g.climb = v->get<bool>();
        else r.fail("climb", "must be true or false");
    }
    r.number("walk_speed", g.walk_speed, 0, k_max_player_speed);
    r.number("run_speed", g.run_speed, 0, k_max_player_speed);
    r.number("jump_height", g.jump_height, 0, k_max_jump_height);
    r.finish();
    if (!r.ok()) return;
    if (const auto problem = game_rules_problem(g)) r.fail("game", problem->c_str());
    else out = std::move(g);
}

void read_destruction(Reader& root, Destruction& out, std::string& error) {
    const Json* json = root.get("destruction", false);
    if (json == nullptr || !root.ok()) return;
    Reader r(*json, "destruction", error);
    Destruction d;
    const auto flag = [&r](const char* key, bool& to) {
        const Json* v = r.get(key, false);
        if (v == nullptr) return;
        if (v->is_boolean()) to = v->get<bool>();
        else r.fail(key, "must be true or false");
    };
    r.number("dust", d.dust, 0, k_max_destruction_times);
    r.number("chips", d.chips, 0, k_max_destruction_times);
    r.number("sound", d.sound, 0, k_max_destruction_times);
    r.number("shake", d.shake, 0, k_max_destruction_times);
    r.number("smoke", d.smoke, 0, k_max_destruction_times);
    flag("fire", d.fire);
    r.number("fire_spread", d.fire_spread, 0, k_max_fire_spread);
    flag("marks", d.marks);
    i32 most = static_cast<i32>(d.most_marks);
    r.integer("most_marks", most, 0, static_cast<i32>(k_max_damage_marks));
    d.most_marks = static_cast<u32>(most);
    flag("glass_shatters", d.glass_shatters);
    r.finish();
    if (r.ok()) out = d;
}

void read_languages(Reader& root, std::vector<Language>& out, std::string& error) {
    const Json* list = root.get("languages", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_languages) {
        root.fail("languages", "must be an array of at most " + std::to_string(k_max_languages) + " languages");
        return;
    }
    std::vector<Language> languages;
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        Reader r((*list)[i], "languages[" + std::to_string(i) + "]", error);
        Language l;
        r.string("code", l.code, true, 16);
        r.string("name", l.name, false, k_max_language_name);
        if (const Json* strings = r.get("strings", false); strings != nullptr && r.ok()) {
            // [[key, text], ...] (as written), or {key: text} (a short one by hand).
            if (!(strings->is_object() || strings->is_array()) || strings->size() > k_max_language_strings) {
                r.fail("strings", "must be [[key, text], ...] of at most " + std::to_string(k_max_language_strings) + " strings");
            } else if (strings->is_array()) {
                for (const Json& pair : *strings) {
                    if (!pair.is_array() || pair.size() != 2 || !pair[0].is_string() || !pair[1].is_string()) {
                        r.fail("strings", "each is [key, text]");
                        break;
                    }
                    if (!l.strings.emplace(pair[0].get<std::string>(), pair[1].get<std::string>()).second) {
                        r.fail("strings", "'" + pair[0].get<std::string>().substr(0, 96) + "' is there twice");
                        break;
                    }
                }
            } else {
                for (const auto& [key, text] : strings->items()) {
                    if (!text.is_string()) {
                        r.fail("strings", "'" + key.substr(0, 96) + "' is not text");
                        break;
                    }
                    l.strings.emplace(key, text.get<std::string>());
                }
            }
        }
        r.finish();
        if (!r.ok()) return;
        if (const std::string problem = language_problem(l); !problem.empty()) {
            r.fail("", problem);
            return;
        }
        for (const Language& other : languages) {
            if (other.code == l.code) {
                r.fail("code", "is there twice");
                return;
            }
        }
        languages.push_back(std::move(l));
    }
    if (!error.empty()) return;
    out = std::move(languages);
}

void read_ui_fonts(Reader& root, std::vector<UiFont>& out, std::string& error) {
    const Json* list = root.get("ui_fonts", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_ui_fonts) {
        root.fail("ui_fonts", "must be an array of at most " + std::to_string(k_max_ui_fonts) + " fonts");
        return;
    }
    std::vector<UiFont> fonts;
    for (usize i = 0; i < list->size(); ++i) {
        Reader r((*list)[i], "ui_fonts[" + std::to_string(i) + "]", error);
        UiFont f;
        r.string("name", f.name, true, k_max_ui_font_name);
        r.string("path", f.path, true, k_max_mesh_path_bytes);
        r.finish();
        if (!r.ok()) return;
        std::string problem = ui_font_problem(f);
        if (std::any_of(fonts.begin(), fonts.end(), [&](const UiFont& other) { return other.name == f.name; })) problem = "its name is there twice";
        if (!problem.empty()) {
            r.fail("", problem);
            return;
        }
        fonts.push_back(std::move(f));
    }
    out = std::move(fonts);
}

void read_camera_rigs(Reader& root, std::vector<CameraRig>& out, std::string& error) {
    const Json* list = root.get("camera_rigs", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_camera_rigs) {
        root.fail("camera_rigs", "must be an array of at most " + std::to_string(k_max_camera_rigs) + " rigs");
        return;
    }
    std::vector<CameraRig> rigs;
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        Reader r((*list)[i], "camera_rigs[" + std::to_string(i) + "]", error);
        CameraRig c;
        r.string("name", c.name, true, k_max_name_bytes);
        std::string kind = to_string(c.kind);
        r.string("kind", kind);
        if (r.ok()) {
            if (const auto parsed = camera_rig_kind_from_string(kind)) c.kind = *parsed;
            else r.fail("kind", "must be follow, orbit or fixed");
        }
        if (const Json* t = r.get("target", false); t != nullptr && r.ok()) {
            if (!t->is_number_unsigned()) r.fail("target", "must be an entity id (0: the player)");
            else c.target = t->get<u64>();
        }
        r.vec3("offset", c.offset, -10000, 10000);
        r.number("distance", c.distance, 0.5, 10000);
        r.number("yaw", c.yaw_degrees, -360, 360);
        r.number("pitch", c.pitch_degrees, -89, 89);
        r.number("orbit_speed", c.orbit_speed, -720, 720);
        r.vec3("position", c.position, -1e8, 1e8);
        r.boolean("look_at", c.look_at);
        r.vec3("look_offset", c.look_offset, -10000, 10000);
        r.number("damping", c.damping, 0, 10);
        r.number("look_damping", c.look_damping, 0, 10);
        r.boolean("collide", c.collide);
        r.boolean("scale_with_target", c.scale_with_target);
        r.number("fov", c.fov_degrees, 0, 150);
        r.number("sway", c.sway, 0, 10);
        r.finish();
        if (!r.ok()) return;
        if (const std::string problem = camera_rig_problem(c); !problem.empty()) {
            r.fail("", problem);
            return;
        }
        if (std::any_of(rigs.begin(), rigs.end(), [&](const CameraRig& o) { return o.name == c.name; })) {
            r.fail("name", "is used twice");
            return;
        }
        rigs.push_back(std::move(c));
    }
    if (error.empty()) out = std::move(rigs);
}

void read_trigger_actions(Reader& r, const char* key, std::vector<TriggerAction>& out) {
    const Json* list = r.get(key, false);
    if (list == nullptr || !r.ok()) return;
    if (!list->is_array() || list->size() > k_max_trigger_actions) {
        r.fail(key, "must be an array of at most 8 commands");
        return;
    }
    for (const Json& one : *list) {
        if (!one.is_object() || !one.contains("command") || !one["command"].is_string() ||
            (one.contains("args") && !one["args"].is_object()) || one.size() > (one.contains("args") ? 2u : 1u)) {
            r.fail(key, "each must be {\"command\": name, \"args\": object}");
            return;
        }
        out.push_back({one["command"].get<std::string>(), one.contains("args") ? one["args"].dump() : std::string("{}")});
    }
}

void read_triggers(Reader& root, std::vector<TriggerZone>& out, std::string& error) {
    const Json* list = root.get("triggers", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_triggers) {
        root.fail("triggers", "must be an array of at most " + std::to_string(k_max_triggers) + " zones");
        return;
    }
    std::vector<TriggerZone> zones;
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        Reader r((*list)[i], "triggers[" + std::to_string(i) + "]", error);
        TriggerZone z;
        r.string("name", z.name, true, k_max_name_bytes);
        std::string shape = to_string(z.shape);
        r.string("shape", shape);
        if (r.ok()) {
            if (const auto parsed = trigger_shape_from_string(shape)) z.shape = *parsed;
            else r.fail("shape", "must be box or sphere");
        }
        r.vec3("position", z.position, -1e8, 1e8);
        r.vec3("size", z.size, 0.001, k_max_trigger_size);
        r.number("yaw", z.yaw_degrees, -360, 360);
        std::string who = to_string(z.who);
        r.string("who", who);
        if (r.ok()) {
            if (const auto parsed = trigger_who_from_string(who)) z.who = *parsed;
            else r.fail("who", "must be player, bodies, people or entities");
        }
        if (const Json* ids = r.get("entities", false); ids != nullptr && r.ok()) {
            if (!ids->is_array() || ids->size() > k_max_trigger_entities) {
                r.fail("entities", "must be an array of at most 64 ids");
            } else {
                for (const Json& id : *ids) {
                    if (!id.is_number_unsigned()) {
                        r.fail("entities", "must be entity ids");
                        break;
                    }
                    z.entities.push_back(id.get<u64>());
                }
            }
        }
        read_trigger_actions(r, "on_enter", z.on_enter);
        read_trigger_actions(r, "on_exit", z.on_exit);
        r.boolean("enabled", z.enabled);
        r.boolean("once", z.once);
        r.number("cooldown", z.cooldown, 0, 3600);
        r.boolean("each", z.each);
        r.finish();
        if (!r.ok()) return;
        if (const std::string problem = trigger_problem(z); !problem.empty()) {
            r.fail("", problem);
            return;
        }
        if (std::any_of(zones.begin(), zones.end(), [&](const TriggerZone& o) { return o.name == z.name; })) {
            r.fail("name", "is used twice");
            return;
        }
        zones.push_back(std::move(z));
    }
    if (error.empty()) out = std::move(zones);
}

void read_uses(Reader& root, std::vector<UsePoint>& out, std::string& error) {
    const Json* list = root.get("uses", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_uses) {
        root.fail("uses", "must be an array of at most " + std::to_string(k_max_uses) + " use points");
        return;
    }
    std::vector<UsePoint> points;
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        Reader r((*list)[i], "uses[" + std::to_string(i) + "]", error);
        UsePoint u;
        r.string("name", u.name, true, k_max_name_bytes);
        if (r.ok() && r.get("position", false) == nullptr && r.get("entity", false) == nullptr) {
            r.fail("position", "is needed (or an entity it is on)");
        }
        r.vec3("position", u.position, -1e8, 1e8);
        if (const Json* id = r.get("entity", false); id != nullptr && r.ok()) {
            if (!id->is_number_unsigned() || id->get<u64>() == 0) r.fail("entity", "must be an entity's id");
            else u.entity = id->get<u64>();
        }
        r.number("reach", u.reach, 0.1, 1000);
        r.string("label", u.label, false, k_max_use_label);
        read_trigger_actions(r, "actions", u.actions);
        r.boolean("enabled", u.enabled);
        r.boolean("once", u.once);
        r.number("cooldown", u.cooldown, 0, 3600);
        r.boolean("look", u.look);
        r.boolean("through_walls", u.through_walls);
        r.finish();
        if (!r.ok()) return;
        if (const std::string problem = use_problem(u); !problem.empty()) {
            r.fail("", problem);
            return;
        }
        if (std::any_of(points.begin(), points.end(), [&](const UsePoint& o) { return o.name == u.name; })) {
            r.fail("name", "is used twice");
            return;
        }
        points.push_back(std::move(u));
    }
    if (error.empty()) out = std::move(points);
}

void read_nav_links(Reader& root, std::vector<NavLink>& out, std::string& error) {
    const Json* list = root.get("nav_links", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_nav_links) {
        root.fail("nav_links", "must be an array of at most " + std::to_string(k_max_nav_links) + " links");
        return;
    }
    std::vector<NavLink> links;
    std::unordered_set<std::string> names;
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        Reader r((*list)[i], "nav_links[" + std::to_string(i) + "]", error);
        NavLink l;
        r.string("name", l.name, true, k_max_name_bytes);
        r.vec3("from", l.from, -1e8, 1e8);
        r.vec3("to", l.to, -1e8, 1e8);
        r.boolean("both_ways", l.both_ways);
        r.boolean("together", l.together);
        r.string("clip", l.clip, false, k_max_name_bytes);
        std::string kind = to_string(l.kind);
        r.string("kind", kind);
        if (r.ok()) {
            if (const auto parsed = nav_link_kind_from_string(kind)) l.kind = *parsed;
            else r.fail("kind", "must be jump, drop or climb");
        }
        r.number("cost", l.cost, 0, k_max_nav_link_cost);
        r.boolean("enabled", l.enabled);
        r.finish();
        if (!r.ok()) return;
        if (const std::string problem = nav_link_problem(l); !problem.empty()) {
            r.fail("", problem);
            return;
        }
        if (!names.insert(l.name).second) {
            r.fail("name", "is used twice");
            return;
        }
        links.push_back(std::move(l));
    }
    if (error.empty()) out = std::move(links);
}

void read_key_binds(Reader& root, std::vector<KeyBind>& out, std::string& error) {
    const Json* list = root.get("key_binds", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_key_binds) {
        root.fail("key_binds", "must be an array of at most " + std::to_string(k_max_key_binds) + " binds");
        return;
    }
    std::vector<KeyBind> binds;
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        Reader r((*list)[i], "key_binds[" + std::to_string(i) + "]", error);
        KeyBind b;
        r.string("key", b.key, true, 16);
        r.string("command", b.command, true, 64);
        r.string("label", b.label, false, k_max_key_bind_label);
        if (const Json* args = r.get("args", false); args != nullptr && r.ok()) {
            if (!args->is_object()) {
                r.fail("args", "must be an object");
            } else {
                b.args = args->dump();
            }
        }
        r.finish();
        if (!r.ok()) return;
        if (const std::string problem = key_bind_problem(b); !problem.empty()) {
            r.fail("", problem);
            return;
        }
        for (const KeyBind& other : binds) {
            if (other.key == b.key) {
                r.fail("key", "is bound twice");
                return;
            }
        }
        binds.push_back(std::move(b));
    }
    if (!error.empty()) return;
    // (By key, as the editor keeps them, whatever order a file by hand has.)
    std::sort(binds.begin(), binds.end(), [](const KeyBind& a, const KeyBind& b) { return a.key < b.key; });
    out = std::move(binds);
}

void read_character_animations(Reader& root, std::vector<CharacterAnimations>& out, std::string& error) {
    const Json* list = root.get("character_animations", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_animated_characters) {
        root.fail("character_animations",
                  "must be an array of at most " + std::to_string(k_max_animated_characters) + " characters");
        return;
    }
    std::vector<CharacterAnimations> read;
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        Reader r((*list)[i], "character_animations[" + std::to_string(i) + "]", error);
        CharacterAnimations c;
        r.string("mesh", c.mesh, true, k_max_mesh_path_bytes);
        if (const Json* files = r.get("files", true); files != nullptr && r.ok()) {
            if (!files->is_array()) {
                r.fail("files", "must be an array of paths");
            } else {
                for (const Json& f : *files) {
                    if (!f.is_string()) {
                        r.fail("files", "must be an array of paths");
                        break;
                    }
                    c.files.push_back(f.get<std::string>());
                }
            }
        }
        r.finish();
        if (!r.ok()) return;
        read.push_back(std::move(c));
    }
    if (!error.empty()) return;
    // (By mesh, as the editor keeps them, whatever order a file by hand has.)
    std::sort(read.begin(), read.end(), [](const CharacterAnimations& a, const CharacterAnimations& b) { return a.mesh < b.mesh; });
    if (const std::string problem = character_animations_problem(read); !problem.empty()) {
        root.fail("character_animations", problem);
        return;
    }
    out = std::move(read);
}

void read_clock(const Json& json, Clock& c, std::string& error) {
    Reader r(json, "clock", error);
    r.boolean("on", c.on);
    r.number("hours", c.hours, 0, 24);
    r.integer("day", c.day, 1, 365);
    r.number("latitude", c.latitude, -90, 90);
    r.number("north_degrees", c.north_degrees, 0, 360);
    r.number("speed", c.speed, 0, 86400);
    r.number("seasons", c.seasons, 0, 1);
    r.integer("season_day", c.season_day, 0, 365);
    r.finish();
    c = midnight_wrapped(c);
}

void read_water(Reader& root, std::vector<Water>& out, std::string& error) {
    const Json* list = root.get("water", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_waters) {
        root.fail("water", "must be an array of at most " + std::to_string(k_max_waters) + " bodies");
        return;
    }
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        const std::string path = "water[" + std::to_string(i) + "]";
        Reader r((*list)[i], path, error);
        Water w;
        r.string("name", w.name, true, 256);
        std::string kind = "lake";
        r.string("kind", kind, true, 16);
        if (r.ok()) {
            if (const auto k = water_kind_from_name(kind)) {
                w.kind = *k;
            } else {
                r.fail("kind", "must be lake, river or sea");
            }
        }
        r.number("level", w.level, -k_max_terrain_height, k_max_terrain_height);
        r.number("flow", w.flow, 0, 20);
        r.vec3("color", w.color, 0, 1);
        r.vec3("absorption", w.absorption, 0, 10);
        r.number("turbidity", w.turbidity, 0, 1);
        r.number("waves", w.waves, 0, 4);
        r.number("litter", w.litter, 0, 1);
        r.boolean("visible", w.visible);
        r.boolean("from_recipe", w.from_recipe);
        r.number("bed_depth", w.bed_depth, 0, k_most_water_bed);
        if (const Json* outline = r.get("outline", false); outline != nullptr && r.ok()) {
            if (!outline->is_array() || outline->size() > k_max_water_points) {
                r.fail("outline", "must be an array of at most " + std::to_string(k_max_water_points) + " [x, z] points");
            }
            for (usize k = 0; r.ok() && k < outline->size(); ++k) {
                const Json& p = (*outline)[k];
                if (!p.is_array() || p.size() != 2 || !p[0].is_number() || !p[1].is_number()) {
                    r.fail("outline[" + std::to_string(k) + "]", "must be [x, z]");
                } else {
                    w.outline.push_back({p[0].get<double>(), p[1].get<double>()});
                }
            }
        }
        if (const Json* points = r.get("path", false); points != nullptr && r.ok()) {
            if (!points->is_array() || points->size() > k_max_water_points) {
                r.fail("path", "must be an array of at most " + std::to_string(k_max_water_points) + " points");
            }
            for (usize k = 0; r.ok() && k < points->size(); ++k) {
                Reader pr((*points)[k], path + ".path[" + std::to_string(k) + "]", error);
                RiverPoint p;
                for (const char* key : {"x", "z", "width", "level"}) pr.get(key, true); // (all four, as the commands ask)
                pr.number("x", p.x, -k_world_reach, k_world_reach);
                pr.number("z", p.z, -k_world_reach, k_world_reach);
                pr.number("width", p.width, 0.5, 2000);
                pr.number("level", p.level, -k_max_terrain_height, k_max_terrain_height);
                pr.finish();
                if (pr.ok()) w.path.push_back(p);
            }
        }
        r.finish();
        if (!error.empty()) return;
        if (const auto bad = check_water(w)) {
            error = path + ": " + *bad;
        } else if (std::any_of(out.begin(), out.end(), [&](const Water& o) { return o.name == w.name; })) {
            error = path + ".name \"" + w.name + "\" is used twice";
        } else {
            out.push_back(std::move(w));
        }
    }
}

// A list of named things: at most `most`, each read by `read_one` (which
// checks it), names unique.
template <typename T, typename Read>
void read_named_list(Reader& root, const char* key, usize most, std::vector<T>& out, std::string& error, Read read_one) {
    const Json* list = root.get(key, false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > most) {
        root.fail(key, "must be an array of at most " + std::to_string(most));
        return;
    }
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        const std::string path = std::string(key) + "[" + std::to_string(i) + "]";
        Reader r((*list)[i], path, error);
        T t;
        read_one(r, path, t);
        r.finish();
        if (!error.empty()) return;
        if (std::any_of(out.begin(), out.end(), [&](const T& o) { return o.name == t.name; })) {
            error = path + ".name \"" + t.name + "\" is used twice";
            return;
        }
        out.push_back(std::move(t));
    }
}

void read_particle_looks(Reader& root, std::vector<ParticleLook>& out, std::string& error) {
    read_named_list(root, "particle_looks", k_max_particle_looks, out, error,
                    [&](Reader& r, const std::string& path, ParticleLook& l) {
        r.string("name", l.name, true, k_max_effect_name_bytes);
        r.number("life_min", l.life_min, 0, k_max_look_life);
        r.number("life_max", l.life_max, 0, k_max_look_life);
        r.number("size_start", l.size_start, 0, k_max_look_size);
        r.number("size_end", l.size_end, 0, k_max_look_size);
        r.vec3("color_start", l.color_start, 0, 1);
        r.vec3("color_end", l.color_end, 0, 1);
        r.number("opacity_start", l.opacity_start, 0, 1);
        r.number("opacity_end", l.opacity_end, 0, 1);
        r.vec3("emissive", l.emissive, 0, k_max_look_light);
        r.number("emissive_end", l.emissive_end, 0, 1);
        r.number("gravity", l.gravity, -k_max_look_pull, k_max_look_pull);
        r.number("buoyancy", l.buoyancy, -k_max_look_buoyancy, k_max_look_buoyancy);
        r.number("drag", l.drag, 0, k_max_look_drag);
        r.number("wind", l.wind, -k_max_look_pull, k_max_look_pull);
        r.number("wobble", l.wobble, 0, k_max_look_size);
        std::string form = to_string(l.form);
        r.string("form", form, false, 16);
        if (r.ok()) {
            if (const auto f = particle_form_from_string(form)) {
                l.form = *f;
            } else {
                r.fail("form", "must be puff, streak, wisp or flame");
            }
        }
        r.boolean("lit", l.lit);
        r.number("soft", l.soft, 0, k_max_look_size);
        // (Older scenes have none of these: they go through, as before.)
        std::string collide = to_string(l.collide);
        r.string("collide", collide, false, 16);
        if (r.ok()) {
            if (const auto c = particle_collision_from_string(collide)) {
                l.collide = *c;
            } else {
                r.fail("collide", "must be none, bounce, stick or die");
            }
        }
        r.number("bounce", l.bounce, 0, 1);
        r.number("friction", l.friction, 0, 1);
        i32 bounces = static_cast<i32>(l.bounces);
        r.integer("bounces", bounces, 1, static_cast<i32>(k_max_look_bounces));
        l.bounces = static_cast<u32>(std::max(bounces, 1));
        if (r.ok()) {
            if (const auto bad = check_particle_look(l)) r.fail("", *bad);
        }
        (void)path;
    });
}

void read_effects(Reader& root, std::vector<Effect>& out, std::string& error) {
    read_named_list(root, "effects", k_max_effects, out, error, [&](Reader& r, const std::string& path, Effect& f) {
        r.string("name", f.name, true, k_max_effect_name_bytes);
        r.number("duration", f.duration, 0, k_max_effect_seconds);
        if (const Json* light = r.get("light", false); light != nullptr && r.ok()) {
            Reader lr(*light, path + ".light", error);
            EffectLight& l = f.light;
            lr.boolean("on", l.on);
            lr.vec3("color", l.color, 0, 1);
            lr.number("intensity", l.intensity, 0, k_max_effect_light_intensity);
            lr.number("range", l.range, 0.1, k_max_effect_light_range);
            lr.vec3("offset", l.offset, -k_max_emitter_reach, k_max_emitter_reach);
            lr.number("flicker", l.flicker, 0, 1);
            lr.number("source_radius", l.source_radius, 0, 10);
            lr.boolean("shadows", l.shadows);
            lr.number("shadow_near", l.shadow_near, 0.01, 10);
            lr.finish();
        }
        const Json* emitters = r.get("emitters", true);
        if (emitters == nullptr || !r.ok()) return;
        if (!emitters->is_array() || emitters->empty() || emitters->size() > k_max_emitters) {
            r.fail("emitters", "must be an array of 1 to " + std::to_string(k_max_emitters) + " emitters");
            return;
        }
        for (usize k = 0; r.ok() && k < emitters->size(); ++k) {
            Reader er((*emitters)[k], path + ".emitters[" + std::to_string(k) + "]", error);
            Emitter e;
            er.string("look", e.look, true, k_max_effect_name_bytes);
            er.number("rate", e.rate, 0, k_max_emitter_rate);
            i32 burst = static_cast<i32>(e.burst);
            er.integer("burst", burst, 0, static_cast<i32>(k_max_emitter_burst));
            e.burst = static_cast<u32>(burst);
            std::string shape = to_string(e.shape);
            er.string("shape", shape, false, 16);
            if (er.ok()) {
                if (const auto parsed = emitter_shape_from_string(shape)) {
                    e.shape = *parsed;
                } else {
                    er.fail("shape", "must be point, sphere, box or disc");
                }
            }
            er.vec3("size", e.size, 0, k_max_emitter_reach);
            er.vec3("offset", e.offset, -k_max_emitter_reach, k_max_emitter_reach);
            er.vec3("direction", e.direction, -1e6, 1e6);
            er.number("cone_degrees", e.cone_degrees, 0, 180);
            er.number("speed_min", e.speed_min, 0, k_max_emitter_speed);
            er.number("speed_max", e.speed_max, 0, k_max_emitter_speed);
            er.number("size_scale", e.size_scale, 0, 1000);
            er.boolean("ground", e.ground);
            er.finish();
            if (er.ok()) f.emitters.push_back(std::move(e));
        }
        if (r.ok() && error.empty()) {
            if (const auto bad = check_effect(f)) r.fail("", *bad);
        }
    });
}

// A list in a cutscene: an array of at most `most` objects, each read by
// `read_one(json, index)` (its reader made with Reader(json, r, key, index, error)).
template <typename Read>
void read_cutscene_list(Reader& r, const char* key, usize most, const char* what, Read read_one) {
    const Json* list = r.get(key, false);
    if (list == nullptr || !r.ok()) return;
    if (!list->is_array() || list->size() > most) {
        r.fail(key, std::string("must be an array of at most ") + std::to_string(most) + " " + what);
        return;
    }
    for (usize i = 0; r.ok() && i < list->size(); ++i) read_one((*list)[i], i);
}

std::optional<CutsceneEase> read_ease(Reader& r) {
    std::string ease = "linear";
    r.string("ease", ease, false, 16);
    if (!r.ok()) return std::nullopt;
    const auto e = cutscene_ease_from_string(ease);
    if (!e) r.fail("ease", "must be linear or smooth");
    return e;
}

// A track key's rotation: {pitch, yaw, roll} degrees (as create_entity and
// set_entity take an entity's), or a quaternion [x, y, z, w] (as the scene
// file keeps one).
void read_key_rotation(Reader& r, Quat& out, std::string& error) {
    const Json* v = r.get("rotation", false);
    if (v == nullptr || !r.ok()) return;
    if (!v->is_object()) {
        r.quat("rotation", out);
        return;
    }
    Reader rr(*v, r, "rotation", std::string::npos, error);
    EulerDegrees e;
    rr.number("pitch", e.pitch, -360, 360);
    rr.number("yaw", e.yaw, -360, 360);
    rr.number("roll", e.roll, -360, 360);
    rr.finish();
    if (rr.ok()) out = normalize(quat_from_euler(e));
}

// A look_at: an entity's id (a whole number, or {entity, offset}), a point [x, y, z] within reach, or
// (`own_too`: a camera key's) "own".
void read_camera_look(Reader& r, CameraLook& out, bool own_too, std::string& error) {
    const Json* v = r.get("look_at", false);
    if (v == nullptr || !r.ok()) return;
    if (v->is_number()) {
        r.id("look_at", out.entity, true);
        if (r.ok()) out.kind = CameraLook::Kind::entity;
    } else if (v->is_array()) {
        r.vec3("look_at", out.point, -k_max_cutscene_reach, k_max_cutscene_reach);
        if (r.ok()) out.kind = CameraLook::Kind::point;
    } else if (v->is_object()) {
        Reader lr(*v, r, "look_at", std::string::npos, error);
        lr.id("entity", out.entity, true);
        if (lr.get("offset", false) != nullptr) {
            DVec3 offset{};
            lr.vec3("offset", offset, -k_max_cutscene_reach, k_max_cutscene_reach);
            out.offset = offset;
        }
        lr.finish();
        if (lr.ok()) out.kind = CameraLook::Kind::entity;
    } else if (own_too && v->is_string() && v->get<std::string>() == "own") {
        out.kind = CameraLook::Kind::own;
    } else {
        r.fail("look_at", own_too ? "must be an entity's id, {entity, offset}, a point [x, y, z] or \"own\""
                                  : "must be an entity's id, {entity, offset} or a point [x, y, z]");
    }
}

void read_one_cutscene(Reader& r, Cutscene& c, std::string& error) {
    r.string("name", c.name, true, k_max_cutscene_name_bytes);
    r.get("seconds", true);
    r.number("seconds", c.seconds, k_min_cutscene_seconds, k_max_cutscene_seconds);
    std::string end = to_string(c.end);
    r.string("end", end, false, 16);
    if (r.ok()) {
        if (const auto e = cutscene_end_from_string(end)) {
            c.end = *e;
        } else {
            r.fail("end", "must be stop, hold or loop");
        }
    }
    read_camera_look(r, c.look_at, false, error);
    const double reach = k_max_cutscene_reach;
    read_cutscene_list(r, "camera", k_max_cutscene_keys, "keys", [&](const Json& json, usize i) {
        Reader kr(json, r, "camera", i, error);
        CameraKey k;
        kr.get("t", true);
        kr.number("t", k.t, 0, k_max_cutscene_seconds);
        kr.get("position", true);
        kr.vec3("position", k.position, -reach, reach);
        kr.number("yaw", k.yaw_degrees, -360, 360);
        kr.number("pitch", k.pitch_degrees, -89, 89);
        kr.number("vertical_fov_degrees", k.fov_degrees, k_min_cutscene_fov, k_max_cutscene_fov);
        kr.number("focus", k.focus, k_min_cutscene_focus, k_max_cutscene_focus);
        kr.number("focus_blur", k.focus_blur, 0, 1);
        if (const auto e = read_ease(kr)) k.ease = *e;
        read_camera_look(kr, k.look_at, true, error);
        kr.finish();
        if (kr.ok()) c.camera.push_back(k);
    });
    read_cutscene_list(r, "tracks", k_max_cutscene_tracks, "tracks", [&](const Json& json, usize ti) {
        Reader tr(json, r, "tracks", ti, error);
        EntityTrack t;
        tr.id("entity", t.entity, true);
        const Json* keys = tr.get("keys", true);
        if (keys != nullptr && tr.ok() && (!keys->is_array() || keys->empty() || keys->size() > k_max_cutscene_keys)) {
            tr.fail("keys", "must be an array of 1 to " + std::to_string(k_max_cutscene_keys) + " keys");
        }
        for (usize i = 0; keys != nullptr && tr.ok() && i < keys->size(); ++i) {
            const Json& one = (*keys)[i];
            Reader kr(one, tr, "keys", i, error);
            EntityKey k;
            const bool turns = one.is_object() && one.contains("rotation");
            const bool scales = one.is_object() && one.contains("scale");
            if (i == 0) {
                t.turns = turns;
                t.scales = scales;
            } else if (turns != t.turns) {
                kr.fail("rotation", "must be given on every key of a track or none");
            } else if (scales != t.scales) {
                kr.fail("scale", "must be given on every key of a track or none");
            }
            kr.get("t", true);
            kr.number("t", k.t, 0, k_max_cutscene_seconds);
            kr.get("position", true);
            kr.vec3("position", k.position, -reach, reach);
            read_key_rotation(kr, k.rotation, error);
            kr.vec3("scale", k.scale, 0.0001, 1e6);
            if (const auto e = read_ease(kr)) k.ease = *e;
            kr.finish();
            if (kr.ok()) t.keys.push_back(k);
        }
        tr.finish();
        if (tr.ok()) c.tracks.push_back(std::move(t));
    });
    read_cutscene_list(r, "clips", k_max_cutscene_events, "clips", [&](const Json& json, usize i) {
        Reader er(json, r, "clips", i, error);
        ClipEvent e;
        er.get("t", true);
        er.number("t", e.t, 0, k_max_cutscene_seconds);
        er.id("entity", e.entity, true);
        er.string("clip", e.clip, true, k_max_cutscene_clip_bytes);
        er.number("blend_seconds", e.blend_seconds, 0, k_max_cutscene_blend);
        er.boolean("loop", e.loop);
        er.number("speed", e.speed, -k_max_cutscene_clip_speed, k_max_cutscene_clip_speed);
        er.finish();
        if (er.ok()) c.clips.push_back(std::move(e));
    });
    read_cutscene_list(r, "sounds", k_max_cutscene_events, "sounds", [&](const Json& json, usize i) {
        Reader er(json, r, "sounds", i, error);
        SoundEvent e;
        er.get("t", true);
        er.number("t", e.t, 0, k_max_cutscene_seconds);
        er.string("sound", e.sound, true, k_max_cutscene_sound_bytes);
        er.id("entity", e.entity, false);
        er.vec3("at", e.at, -reach, reach);
        er.number("loudness", e.loudness, 0, k_max_cutscene_loudness);
        er.number("rate", e.rate, k_min_cutscene_sound_rate, k_max_cutscene_sound_rate);
        if (er.ok() && json.is_object() && json.contains("entity") == json.contains("at")) {
            er.fail("", "must have an entity (who says it) or at (where it is made), not both");
        }
        er.finish();
        if (er.ok()) c.sounds.push_back(std::move(e));
    });
    if (!r.ok()) return;
    // (Events in time order, whatever order a file by hand has; at one time, as given.)
    std::stable_sort(c.clips.begin(), c.clips.end(), [](const ClipEvent& a, const ClipEvent& b) { return a.t < b.t; });
    std::stable_sort(c.sounds.begin(), c.sounds.end(), [](const SoundEvent& a, const SoundEvent& b) { return a.t < b.t; });
    if (const auto bad = check_cutscene(c)) r.fail("", *bad);
}

void read_sound_emitters(Reader& root, std::vector<SoundEmitter>& out, std::string& error) {
    read_named_list(root, "sound_emitters", k_max_sound_emitters, out, error, [&](Reader& r, const std::string&, SoundEmitter& e) {
        r.string("name", e.name, true, k_max_name_bytes);
        r.string("sound", e.sound, true, k_max_sound_name_bytes);
        r.get("position", true);
        r.vec3("position", e.position, -1e8, 1e8);
        r.id("entity", e.entity, false, k_max_any_entity_id);
        r.number("loudness", e.loudness, 0, k_max_sound_loudness);
        r.number("reach", e.reach, 1, k_max_sound_reach);
        r.number("size", e.size, 0, 100);
        r.boolean("occlude", e.occlude);
        r.number("through", e.through, 0, 1);
        r.boolean("playing", e.playing);
        if (r.ok()) {
            if (const std::string bad = sound_emitter_problem(e); !bad.empty()) r.fail("", bad);
        }
    });
}

void read_reverb_zones(Reader& root, std::vector<ReverbZone>& out, std::string& error) {
    read_named_list(root, "reverb_zones", k_max_reverb_zones, out, error, [&](Reader& r, const std::string&, ReverbZone& z) {
        r.string("name", z.name, true, k_max_name_bytes);
        std::string shape = to_string(z.shape);
        r.string("shape", shape, false, 16);
        if (r.ok()) {
            if (const auto parsed = reverb_shape_from_string(shape)) z.shape = *parsed;
            else r.fail("shape", "must be box or sphere");
        }
        r.get("position", true);
        r.vec3("position", z.position, -1e8, 1e8);
        r.vec3("size", z.size, 0.01, k_max_reverb_zone_size);
        r.number("yaw", z.yaw_degrees, -360, 360);
        r.number("seconds", z.seconds, 0.1, k_max_reverb_seconds);
        r.number("wet", z.wet, 0, 2);
        r.number("blend", z.blend, 0, 100);
        r.boolean("enabled", z.enabled);
        if (r.ok()) {
            if (const std::string bad = reverb_zone_problem(z); !bad.empty()) r.fail("", bad);
        }
    });
}

void read_look_zones(Reader& root, std::vector<LookZone>& out, std::string& error) {
    read_named_list(root, "look_zones", k_max_look_zones, out, error, [&](Reader& r, const std::string&, LookZone& z) {
        r.string("name", z.name, true, k_max_name_bytes);
        std::string shape = to_string(z.shape);
        r.string("shape", shape, false, 16);
        if (r.ok()) {
            if (const auto parsed = reverb_shape_from_string(shape)) z.shape = *parsed;
            else r.fail("shape", "must be box or sphere");
        }
        r.get("position", true);
        r.vec3("position", z.position, -1e8, 1e8);
        r.vec3("size", z.size, 0.01, k_max_reverb_zone_size);
        r.number("yaw", z.yaw_degrees, -360, 360);
        r.number("blend", z.blend, 0, 100);
        r.number("strength", z.strength, 0, 1);
        r.boolean("enabled", z.enabled);
        ZoneLook& l = z.look;
        r.number("temperature", l.temperature, -1, 1);
        r.number("tint", l.tint, -1, 1);
        r.vec3("lift", l.lift, -0.5, 0.5);
        r.vec3("gamma", l.gamma, 0.25, 4);
        r.vec3("gain", l.gain, 0, 4);
        r.number("vignette", l.vignette, 0, 1);
        r.number("vignette_start", l.vignette_start, 0, 0.95);
        r.number("film_grain", l.film_grain, 0, 1);
        r.number("exposure", l.exposure, -8, 8);
        r.number("saturation", l.saturation, 0, 2);
        r.number("contrast", l.contrast, 0.5, 2);
        if (r.ok()) {
            if (const std::string bad = look_zone_problem(z); !bad.empty()) r.fail("", bad);
        }
    });
}

void read_building_sets(Reader& root, std::vector<BuildingSet>& out, std::string& error) {
    read_named_list(root, "building_sets", k_max_building_sets, out, error, [&](Reader& r, const std::string& path, BuildingSet& b) {
        r.string("name", b.name, true, k_max_name_bytes);
        r.number("width", b.width, 0.1, 100);
        r.number("height", b.height, 0.1, 100);
        r.number("thickness", b.thickness, 0, 10);
        r.boolean("breakable", b.breakable);
        const Json* pieces = r.get("pieces", false);
        if (pieces != nullptr && r.ok()) {
            if (!pieces->is_array() || pieces->size() > k_max_building_pieces) {
                r.fail("pieces", "must be an array of at most " + std::to_string(k_max_building_pieces));
            } else {
                for (usize i = 0; i < pieces->size() && error.empty(); ++i) {
                    Reader p((*pieces)[i], path + ".pieces[" + std::to_string(i) + "]", error);
                    BuildingPiece piece;
                    std::string role;
                    p.string("role", role, true, 32);
                    if (p.ok()) {
                        if (const std::optional<BuildingRole> known = building_role_from_string(role)) piece.role = *known;
                        else p.fail("role", "is not a building role");
                    }
                    p.string("mesh", piece.mesh, false, k_max_mesh_path_bytes);
                    p.string("kit", piece.kit, false, k_max_name_bytes);
                    p.number("weight", piece.weight, 0, 100);
                    p.finish();
                    b.pieces.push_back(std::move(piece));
                }
            }
        }
        if (r.ok()) {
            if (const std::string bad = building_set_problem(b); !bad.empty()) r.fail("", bad);
        }
    });
}

void read_buildings(Reader& root, std::vector<Building>& out, std::string& error) {
    read_named_list(root, "buildings", k_max_buildings, out, error, [&](Reader& r, const std::string&, Building& b) {
        r.id("id", b.id, true, k_max_building_id);
        r.string("name", b.name, true, k_max_name_bytes);
        r.vec3("position", b.position, -1e8, 1e8);
        r.number("yaw", b.yaw, -360, 360);
        r.string("set", b.look.set, true, k_max_name_bytes);
        r.string("roof", b.look.roof, false, 16);
        r.number("pitch", b.look.pitch, 5, 75);
        r.number("overhang", b.look.overhang, 0, 2);
        r.boolean("roof_edges", b.look.roof_edges);
        r.boolean("floors", b.look.floors);
        r.boolean("door", b.look.door);
        r.boolean("stairs", b.look.stairs);
        const auto whole = [&](const char* key, u32& value, i32 from, i32 to) {
            i32 v = static_cast<i32>(value);
            r.integer(key, v, from, to);
            value = static_cast<u32>(v);
        };
        whole("windows", b.look.windows, 0, 16);
        whole("storeys", b.storeys, 1, static_cast<i32>(k_max_building_storeys));
        whole("seed", b.seed, 0, 1000000000);
        whole("pieces", b.pieces, 0, 100000000);
        if (const Json* points = r.get("points", true); points != nullptr && r.ok()) {
            if (!points->is_array() || points->size() < 3 || points->size() > k_max_building_points) {
                r.fail("points", "must be an array of 3 to " + std::to_string(k_max_building_points) + " [x, z, side]");
            } else {
                for (const Json& p : *points) {
                    if (!p.is_array() || p.size() != 3 || !p[2].is_number_unsigned() || p[2].get<u64>() > k_max_building_side || !p[0].is_number() || !p[1].is_number() || !(std::abs(p[0].get<double>()) <= 1e6) || !(std::abs(p[1].get<double>()) <= 1e6)) {
                        r.fail("points", "must be [x, z, side] each, within 1,000 km");
                        break;
                    }
                    b.points.push_back({p[0].get<double>(), p[1].get<double>(), p[2].get<u32>()});
                }
            }
        }
        if (const Json* gone = r.get("gone", false); gone != nullptr && r.ok()) {
            if (!gone->is_array() || gone->size() > k_max_building_gone) {
                r.fail("gone", "must be an array of at most " + std::to_string(k_max_building_gone));
            } else {
                for (const Json& k : *gone) {
                    if (!k.is_number_unsigned() || k.get<u64>() == 0 || k.get<u64>() > k_max_building_key) {
                        r.fail("gone", "must be whole numbers from 1 to 2^52 - 1");
                        break;
                    }
                    b.gone.push_back(k.get<u64>());
                }
            }
        }
        if (r.ok()) {
            if (const std::string bad = building_problem(b); !bad.empty()) r.fail("", bad);
            else if (std::any_of(out.begin(), out.end(), [&](const Building& o) { return o.id == b.id; })) r.fail("id", "is used twice");
        }
    });
}

void read_models(Reader& root, std::vector<Model>& out, std::string& error) {
    read_named_list(root, "models", k_max_models, out, error, [&](Reader& r, const std::string&, Model& m) {
        r.string("name", m.name, true, k_max_name_bytes);
        const Json* points = r.get("points", true);
        const Json* faces = r.get("faces", true);
        const Json* colours = r.get("colours", false);
        const Json* face_colours = r.get("face_colours", false);
        if (!r.ok()) return;
        const auto number = [](const Json& j) { return j.is_number() ? std::optional<double>(j.get<double>()) : std::nullopt; };
        if (!points->is_array() || points->size() % 3 != 0 || points->size() / 3 > k_max_model_points) {
            r.fail("points", "must be x y z numbers, at most " + std::to_string(k_max_model_points) + " points");
            return;
        }
        m.points.resize(points->size() / 3);
        for (usize i = 0; i < m.points.size(); ++i) {
            const auto x = number((*points)[3 * i]), y = number((*points)[3 * i + 1]), z = number((*points)[3 * i + 2]);
            if (!x || !y || !z) {
                r.fail("points", "must be numbers");
                return;
            }
            m.points[i] = {static_cast<float>(*x), static_cast<float>(*y), static_cast<float>(*z)};
        }
        if (!faces->is_array() || faces->size() > k_max_model_faces) {
            r.fail("faces", "must be an array of at most " + std::to_string(k_max_model_faces));
            return;
        }
        m.faces.resize(faces->size());
        for (usize f = 0; f < faces->size(); ++f) {
            const Json& corners = (*faces)[f];
            if (!corners.is_array() || corners.size() > k_max_face_corners) {
                r.fail("faces", "each must be an array of points");
                return;
            }
            for (const Json& c : corners) {
                if (!c.is_number_unsigned() || c.get<u64>() >= m.points.size()) {
                    r.fail("faces", "face " + std::to_string(f) + " names no point");
                    return;
                }
                m.faces[f].corners.push_back(static_cast<u32>(c.get<u64>()));
            }
        }
        if (colours != nullptr) {
            if (!colours->is_array() || colours->empty() || colours->size() > k_max_model_colours) {
                r.fail("colours", "must be 1 to " + std::to_string(k_max_model_colours) + " [r, g, b]");
                return;
            }
            m.colours.clear();
            for (const Json& c : *colours) {
                if (!c.is_array() || c.size() != 3 || !c[0].is_number() || !c[1].is_number() || !c[2].is_number()) {
                    r.fail("colours", "each must be [r, g, b]");
                    return;
                }
                m.colours.push_back({c[0].get<float>(), c[1].get<float>(), c[2].get<float>()});
            }
        }
        if (face_colours != nullptr) {
            if (!face_colours->is_array() || face_colours->size() != m.faces.size()) {
                r.fail("face_colours", "must be one colour a face");
                return;
            }
            for (usize f = 0; f < m.faces.size(); ++f) {
                const Json& c = (*face_colours)[f];
                if (!c.is_number_unsigned() || c.get<u64>() >= m.colours.size()) {
                    r.fail("face_colours", "face " + std::to_string(f) + " names no colour");
                    return;
                }
                m.faces[f].colour = static_cast<u8>(c.get<u64>());
            }
        }
        if (const std::string bad = model_problem(m); !bad.empty()) r.fail("", bad);
    });
}

void read_weather_zones(Reader& root, std::vector<WeatherZone>& out, std::string& error) {
    read_named_list(root, "weather_zones", k_max_weather_zones, out, error, [&](Reader& r, const std::string& path, WeatherZone& z) {
        r.string("name", z.name, true, k_max_name_bytes);
        r.get("x", true);
        r.number("x", z.x, -1e8, 1e8);
        r.get("z", true);
        r.number("z", z.z, -1e8, 1e8);
        r.number("radius", z.radius, k_least_zone_radius, k_most_zone_radius);
        r.number("edge", z.edge, 1, k_most_zone_radius);
        r.number("strength", z.strength, 0, 1);
        r.boolean("enabled", z.enabled);
        if (const Json* own = r.get("weather", false); own != nullptr && r.ok()) {
            Reader wr(*own, path + ".weather", error);
            LocalWeather& w = z.weather;
            wr.number("cloud_cover", w.cloud_cover, 0, 1);
            wr.number("cloud_density", w.cloud_density, 0, 1);
            wr.number("wind_direction_degrees", w.wind_direction_degrees, -360, 360);
            wr.number("wind_speed", w.wind_speed, 0, 200);
            wr.number("fog_density", w.fog_density, 0, 1);
            wr.number("fog_height", w.fog_height, 1, 10000);
            wr.number("haze", w.haze, 0, 10);
            wr.number("dust", w.dust, 0, 1);
            wr.number("precipitation", w.precipitation, 0, 1);
            wr.number("temperature", w.temperature, -50, 50);
            wr.number("wetness", w.wetness, 0, 1);
            wr.number("snow_cover", w.snow_cover, 0, 1);
            wr.number("ice", w.ice, 0, 1);
            wr.finish();
        }
        if (r.ok()) {
            if (const std::string bad = weather_zone_problem(z); !bad.empty()) r.fail("", bad);
        }
    });
}

void read_cutscenes(Reader& root, std::vector<Cutscene>& out, std::string& error) {
    read_named_list(root, "cutscenes", k_max_cutscenes, out, error, [&](Reader& r, const std::string&, Cutscene& c) {
        read_one_cutscene(r, c, error);
    });
    if (error.empty()) {
        if (const auto bad = check_cutscene_totals(out)) root.fail("cutscenes", *bad);
    }
}

void read_weather(const Json& json, std::optional<Weather>& out, std::string& error) {
    Reader r(json, "weather", error);
    Weather w;
    r.number("cloud_cover", w.cloud_cover, 0, 1);
    r.number("cloud_density", w.cloud_density, 0, 1);
    r.number("high_clouds", w.high_clouds, 0, 1);
    r.number("rainbow", w.rainbow, 0, 1);
    r.number("aurora", w.aurora, 0, 1);
    r.number("cloud_base", w.cloud_base, 100, 10000);
    r.number("cloud_thickness", w.cloud_thickness, 100, 10000);
    r.number("cloud_scale", w.cloud_scale, 0.25, 4);
    r.number("wind_direction_degrees", w.wind_direction_degrees, -360, 360);
    r.number("wind_speed", w.wind_speed, 0, 200);
    r.number("fog_density", w.fog_density, 0, 1);
    r.number("fog_height", w.fog_height, 1, 10000);
    r.number("haze", w.haze, 0, 10);
    r.number("dust", w.dust, 0, 1);
    r.number("precipitation", w.precipitation, 0, 1);
    r.number("temperature", w.temperature, -50, 50);
    r.number("storms", w.storms, 0, 1);
    r.number("changes", w.changes, 0, 1);
    r.number("wetness", w.wetness, 0, 1);
    r.number("snow_cover", w.snow_cover, 0, 1);
    r.number("ice", w.ice, 0, 1);
    r.number("sea_ice", w.sea_ice, 0, 1);
    r.number("extreme_cold", w.extreme_cold, 0, 1);
    r.vec3("dust_color", w.dust_color, 0, 1);
    r.number("ground_level", w.ground_level, -10000, 10000);
    r.finish();
    if (error.empty()) out = w;
}

// A material's "surface" (what bullets meet), by name.
void read_season(Reader& r, SeasonTurn& out) {
    std::string name = to_string(out);
    r.string("season", name, false, 16);
    if (!r.ok()) return;
    if (const auto parsed = season_turn_from_string(name)) {
        out = *parsed;
    } else {
        r.fail("season", "must be automatic, evergreen, leaves or grass");
    }
}

void read_glow(Reader& r, Material& m) {
    r.boolean("glow_light", m.glow_light);
    r.number("glow_dip", m.glow_dip, 0, 1);
    r.number("glow_speed", m.glow_speed, k_least_glow_speed, k_most_glow_speed);
    r.boolean("glow_at_night", m.glow_at_night);
    std::string name = to_string(m.glow_motion);
    r.string("glow_motion", name, false, 16);
    if (!r.ok()) return;
    if (const auto parsed = glow_motion_from_string(name)) {
        m.glow_motion = *parsed;
    } else {
        r.fail("glow_motion", "must be steady, flicker, pulse or blink");
    }
}

void read_surface(Reader& r, Surface& out) {
    std::string name = to_string(out);
    r.string("surface", name, false, 64);
    if (!r.ok()) return;
    if (const auto parsed = surface_from_string(name)) {
        out = *parsed;
    } else {
        r.fail("surface", "must be standard, flesh, wood, glass, dirt, foliage, brick, concrete or metal");
    }
}

// A material's "through_color", if given.
void read_through_color(Reader& r, Material& material) {
    if (r.get("through_color", false) != nullptr) {
        Vec3 through = material.through_color.value_or(Vec3{1.0f, 1.0f, 1.0f});
        r.vec3("through_color", through, 0, 4);
        material.through_color = through;
    }
}

// A material's "maps" (its image files), if given.
void read_maps(Reader& r, const std::string& path, MaterialMaps& out, std::string& error) {
    if (const Json* m = r.get("maps", false); m != nullptr && r.ok()) {
        Reader mr(*m, path + ".maps", error);
        mr.string("base_color", out.base_color, false, k_max_mesh_path_bytes);
        mr.string("normal", out.normal, false, k_max_mesh_path_bytes);
        mr.string("roughness_metal", out.roughness_metal, false, k_max_mesh_path_bytes);
        mr.string("occlusion", out.occlusion, false, k_max_mesh_path_bytes);
        mr.string("roughness", out.roughness, false, k_max_mesh_path_bytes);
        mr.string("metallic", out.metallic, false, k_max_mesh_path_bytes);
        mr.string("opacity", out.opacity, false, k_max_mesh_path_bytes);
        mr.string("emissive", out.emissive, false, k_max_mesh_path_bytes);
        mr.string("through", out.through, false, k_max_mesh_path_bytes);
        mr.boolean("normal_green_down", out.normal_green_down);
        if (const Json* shade = mr.get("shade", false); shade != nullptr && mr.ok()) {
            Reader sr(*shade, path + ".maps.shade", error);
            ColourShade& s = out.shade;
            sr.string("gradient", s.gradient, false, k_max_mesh_path_bytes);
            i32 channel = static_cast<i32>(s.gradient_channel);
            sr.integer("gradient_channel", channel, 0, 2);
            s.gradient_channel = static_cast<u32>(channel);
            sr.number("front", s.front, 0, 4);
            sr.number("back", s.back, 0, 4);
            sr.string("kinds", s.kinds, false, k_max_mesh_path_bytes);
            sr.number("brightness", s.brightness[0], 0, 4);
            sr.number("saturation", s.saturation[0], 0, 4);
            sr.number("second_brightness", s.brightness[1], 0, 4);
            sr.number("second_saturation", s.saturation[1], 0, 4);
            sr.string("hollows", s.hollows, false, k_max_mesh_path_bytes);
            Vec3 power{s.hollow_power[0], s.hollow_power[1], s.hollow_power[2]};
            sr.vec3("hollow_power", power, 0, 8);
            s.hollow_power[0] = power.x, s.hollow_power[1] = power.y, s.hollow_power[2] = power.z;
            sr.string("overlay", s.overlay, false, k_max_mesh_path_bytes);
            sr.number("overlay_strength", s.overlay_strength, 0, 1);
            sr.boolean("overlay_multiplies", s.overlay_multiplies);
            sr.finish();
        }
        mr.string("normal_second", out.normal_second, false, k_max_mesh_path_bytes);
        mr.number("normal_second_strength", out.normal_second_strength, 0, 2);
        mr.finish();
    }
}

bool read_pair(const Json& v, double limit, double& a, double& b); // ([a, b], each finite within limit)

// A material's grime (keys left out keep `out`'s values).
void read_grime(Reader& r, const std::string& path, Grime& out, std::string& error) {
    if (const Json* m = r.get("grime", false); m != nullptr && r.ok()) {
        Reader gr(*m, path + ".grime", error);
        const auto optional = [&gr](const char* key, std::optional<float>& value, double lo, double hi) {
            if (gr.get(key, false) != nullptr) {
                float v = value.value_or(static_cast<float>(lo));
                gr.number(key, v, lo, hi);
                value = v;
            }
        };
        optional("copy_tone", out.copy_tone, 0, 1);
        optional("noise", out.noise, 0, 1);
        optional("noise_size", out.noise_size, k_grime_noise_size_min, k_grime_noise_size_max);
        optional("ground", out.ground, 0, 1);
        optional("seam", out.seam, 0, k_grime_seam_max);
        optional("streaks", out.streaks, 0, 1);
        optional("algae", out.algae, 0, 1);
        optional("abandoned", out.abandoned, 0, 1);
        optional("ground_height", out.ground_height, k_grime_ground_height_min, k_grime_ground_height_max);
        optional("smudges", out.smudges, 0, 1);
        optional("prints", out.prints, 0, 1);
        optional("dust", out.dust, 0, 1);
        optional("spots", out.spots, 0, 1);
        gr.finish();
    }
}

// A material's skin, when it has one.
void read_skin(Reader& r, const std::string& path, std::optional<SkinLook>& out, std::string& error) {
    if (const Json* m = r.get("skin", false); m != nullptr && r.ok()) {
        Reader sr(*m, path + ".skin", error);
        SkinLook s;
        sr.number("scatter", s.scatter, 0.0005, 0.1);
        sr.number("strength", s.strength, 0, 1);
        if (const Json* lobes = sr.get("lobe_roughness", false); lobes != nullptr && sr.ok()) {
            double lo = 0.0, hi = 0.0;
            if (!read_pair(*lobes, 4.0, lo, hi) || lo < 0.1 || hi < 0.1) {
                sr.fail("lobe_roughness", "must be two numbers from 0.1 to 4");
            } else {
                s.lobe_roughness[0] = static_cast<float>(lo);
                s.lobe_roughness[1] = static_cast<float>(hi);
            }
        }
        sr.number("lobe_mix", s.lobe_mix, 0, 1);
        sr.number("transmission", s.transmission, 0, 1);
        sr.string("transmission_map", s.transmission_map, false, k_max_mesh_path_bytes);
        sr.string("detail_mask", s.detail_mask, false, k_max_mesh_path_bytes);
        sr.string("spread_mask", s.spread_mask, false, k_max_mesh_path_bytes);
        sr.string("detail_normal", s.detail_normal, false, k_max_mesh_path_bytes);
        sr.number("detail_tiling", s.detail_tiling, 1, 256);
        sr.number("detail_strength", s.detail_strength, 0, 1);
        sr.number("gloss", s.gloss, 0, 1);
        sr.boolean("detail_green_down", s.detail_green_down);
        sr.string("displacement", s.displacement, false, k_max_mesh_path_bytes);
        sr.number("displacement_depth", s.displacement_depth, 0, 0.05);
        i32 levels = static_cast<i32>(s.relief_levels);
        sr.integer("relief_levels", levels, 0, 6);
        s.relief_levels = static_cast<u32>(levels);
        if (const Json* shine = sr.get("shine", false); shine != nullptr && sr.ok()) {
            Reader hr(*shine, path + ".skin.shine", error);
            hr.string("mask", s.shine.mask, false, k_max_mesh_path_bytes);
            hr.string("cavity_map", s.shine.cavity_map, false, k_max_mesh_path_bytes);
            hr.number("cavity", s.shine.cavity, 0, 1);
            if (const Json* areas = hr.get("areas", false); areas != nullptr && hr.ok()) {
                if (!areas->is_array() || areas->size() > k_max_skin_shine_areas) {
                    hr.fail("areas", "must be a list of at most 3");
                } else {
                    for (usize i = 0; i < areas->size() && hr.ok(); ++i) {
                        Reader ar((*areas)[i], path + ".skin.shine.areas[" + std::to_string(i) + "]", error);
                        SkinShineArea a;
                        ar.string("mask", a.mask, true, k_max_mesh_path_bytes);
                        if (const Json* gloss = ar.get("gloss", true); gloss != nullptr && ar.ok()) {
                            bool good = gloss->is_array() && gloss->size() == 4;
                            for (usize c = 0; good && c < 4; ++c) {
                                const double g = (*gloss)[c].is_number() ? (*gloss)[c].get<double>() : -1.0;
                                good = g >= 0.0 && g <= 2.0;
                                if (good) a.gloss[c] = static_cast<float>(g);
                            }
                            if (!good) ar.fail("gloss", "must be four numbers from 0 to 2");
                        }
                        ar.finish();
                        if (ar.ok()) s.shine.areas.push_back(std::move(a));
                    }
                }
            }
            hr.number("wet", s.shine.wet, 0, 1);
            if (const Json* spots = hr.get("wet_spots", false); spots != nullptr && hr.ok()) {
                bool good = spots->is_array() && spots->size() <= k_max_skin_wet_spots;
                for (usize i = 0; good && i < spots->size(); ++i) {
                    const Json& given = (*spots)[i];
                    std::array<float, 4> w{};
                    good = given.is_array() && given.size() == 4;
                    for (usize c = 0; good && c < 4; ++c) {
                        const double at = given[c].is_number() ? given[c].get<double>() : -1.0;
                        good = at >= 0.0 && at <= 1.0;
                        if (good) w[c] = static_cast<float>(at);
                    }
                    if (good) s.shine.wet_spots.push_back(w);
                }
                if (!good) hr.fail("wet_spots", "must be a list of at most 4, each four numbers from 0 to 1");
            }
            hr.finish();
        }
        sr.finish();
        if (sr.ok()) out = std::move(s);
    }
}

// A material's eye, when it has one (never with skin).
void read_eye(Reader& r, const std::string& path, Material& material, std::string& error) {
    if (const Json* m = r.get("eye", false); m != nullptr && r.ok()) {
        if (material.skin) {
            r.fail("eye", "a material is skin or an eye, not both");
            return;
        }
        Reader er(*m, path + ".eye", error);
        EyeLook e;
        er.number("iris_radius", e.iris_radius, 0.02, 0.5);
        er.number("pupil_radius", e.pupil_radius, 0, 0.95);
        er.number("iris_depth", e.iris_depth, 0, 0.45);
        er.number("limbal", e.limbal, 0, 0.5);
        er.number("limbal_darkness", e.limbal_darkness, 0, 1);
        er.number("limbal_to", e.limbal_to, 0, 4);
        er.number("limbal_from", e.limbal_from, 0, 4);
        if (e.limbal_from > e.limbal_to) er.fail("limbal_from", "must not be past limbal_to");
        er.number("white_to", e.white_to, 0, 4);
        er.number("white_from", e.white_from, 0, 4);
        if (e.white_from > e.white_to) er.fail("white_from", "must not be past white_to");
        er.vec3("white_color", e.white_color, 0, 1);
        er.vec3("iris_color", e.iris_color, 0, 1);
        er.boolean("painted", e.painted);
        er.number("cornea_roughness", e.cornea_roughness, 0.045, 1);
        er.number("bulge", e.bulge, 0, 1);
        er.number("shade", e.shade, 0, 1);
        er.vec3("shade_color", e.shade_color, 0, 1);
        er.number("white_brightness", e.white_brightness, 0, 2);
        er.number("iris_brightness", e.iris_brightness, 0, 2);
        er.number("shade_to", e.shade_to, 0, 1);
        er.number("shade_from", e.shade_from, 0, 1);
        if (e.shade_from > e.shade_to) er.fail("shade_from", "must not be past shade_to");
        if (e.shade_to > 0.0f && e.shade_to < 0.02f) er.fail("shade_to", "must be 0 or from 0.02 to 1");
        er.number("lid_shade", e.lid_shade, 0, 1);
        er.vec3("lid_color", e.lid_color, 0, 1);
        er.number("lid_from", e.lid_from, -1, 1);
        er.number("lid_to", e.lid_to, -1, 1);
        er.number("lid_angle", e.lid_angle, -180, 180);
        er.number("tear_line", e.tear_line, 0, 1);
        er.number("tear_width", e.tear_width, 0.002, 0.1);
        if (e.lid_from > e.lid_to) er.fail("lid_from", "must not be past lid_to");
        er.finish();
        if (er.ok()) material.eye = e;
    }
}

// A material's hair cards, when it has them (never with skin or an eye).
void read_hair_cards(Reader& r, const std::string& path, Material& material, std::string& error) {
    if (const Json* m = r.get("hair_cards", false); m != nullptr && r.ok()) {
        if (material.skin || material.eye) {
            r.fail("hair_cards", "a material is skin, an eye or hair cards, not two of them");
            return;
        }
        Reader hr(*m, path + ".hair_cards", error);
        HairCardLook h;
        hr.number("shine", h.shine, 0, 4);
        hr.number("second_shine", h.second_shine, 0, 4);
        hr.number("shift", h.shift, -0.5, 0.5);
        hr.number("backlight", h.backlight, 0, 1);
        hr.number("root_darkness", h.root_darkness, 0, 1);
        hr.number("strands", h.strands, 1, 1024);
        hr.number("variation", h.variation, 0, 1);
        hr.number("depth_shade", h.depth_shade, 0, 1);
        hr.boolean("along_u", h.along_u);
        hr.boolean("flip", h.flip);
        hr.string("flow_map", h.flow_map, false, k_max_mesh_path_bytes);
        hr.boolean("flow_green_down", h.flow_green_down);
        hr.string("root_map", h.root_map, false, k_max_mesh_path_bytes);
        hr.string("id_map", h.id_map, false, k_max_mesh_path_bytes);
        hr.string("shine_mask", h.shine_mask, false, k_max_mesh_path_bytes);
        hr.number("id_shift_dark", h.id_shift_dark, -0.5, 0.5);
        hr.number("id_shift_light", h.id_shift_light, -0.5, 0.5);
        hr.number("recolor", h.recolor, 0, 1);
        hr.number("root_tip", h.root_tip, 0, 1);
        hr.vec3("root_color", h.root_color, 0, 1);
        hr.vec3("tip_color", h.tip_color, 0, 1);
        hr.number("painted", h.painted, 0, 1);
        hr.vec3("painted_color", h.painted_color, 0, 1);
        if (const Json* dyes = hr.get("dyes", false); dyes != nullptr && hr.ok()) {
            if (!dyes->is_array() || dyes->size() > 2) {
                hr.fail("dyes", "must be a list of at most two dyes");
            } else {
                for (usize i = 0; i < dyes->size() && hr.ok(); ++i) {
                    Reader dr((*dyes)[i], hr.path() + ".dyes[" + std::to_string(i) + "]", error);
                    HairDye& dye = h.dyes[i];
                    dr.vec3("color", dye.color, 0, 1);
                    dr.number("strength", dye.strength, 0, 1);
                    dr.number("from", dye.from, 0, 1);
                    dr.number("peak", dye.peak, 0, 1);
                    dr.number("to", dye.to, 0, 1);
                    dr.number("root_mask", dye.root_mask, 0, 1);
                    dr.number("root_mask_invert", dye.root_mask_invert, 0, 1);
                    dr.finish();
                    if (dr.ok() && !(dye.from <= dye.peak && dye.peak <= dye.to)) {
                        dr.fail("peak", "must lie from `from` to `to`");
                    }
                }
            }
        }
        hr.finish();
        if (hr.ok()) material.hair_cards = h;
    }
}

// A material (material_json): keys left out keep `material`'s values.
void read_material(const Json& json, const std::string& path, Material& material, std::string& error) {
    Reader mr(json, path, error);
    mr.vec3("base_color", material.base_color, 0, 1);
    mr.number("roughness", material.roughness, 0, 1);
    mr.number("metallic", material.metallic, 0, 1);
    mr.vec3("emissive", material.emissive, 0, 1000);
    read_surface(mr, material.surface);
    mr.number("sway", material.sway, 0, 4);
    mr.number("flutter", material.flutter, 0, 4);
    mr.boolean("two_sided", material.two_sided);
    mr.boolean("casts_shadow", material.casts_shadow);
    read_glow(mr, material);
    mr.number("translucency", material.translucency, 0, 1);
    read_through_color(mr, material);
    mr.boolean("glass", material.glass);
    mr.number("refraction", material.refraction, 0, 1);
    mr.number("alpha_cutoff", material.alpha_cutoff, 0, 1);
    mr.number("canopy", material.canopy, 0, 1);
    read_season(mr, material.season);
    read_grime(mr, path, material.grime, error);
    read_maps(mr, path, material.maps, error);
    read_skin(mr, path, material.skin, error);
    read_eye(mr, path, material, error);
    read_hair_cards(mr, path, material, error);
    mr.finish();
}

// Shape, files, transform, material and decal of an entity or kit piece.
void read_look(Reader& r, const std::string& path, Shape& shape, std::string& mesh, std::string* kit,
               Transform& t, Material& material, DecalSettings& decal, std::string& error) {
    std::string name = to_string(shape);
    r.string("shape", name);
    if (r.ok()) {
        if (const auto parsed = shape_from_string(name);
            parsed && (kit != nullptr || (*parsed != Shape::kit && *parsed != Shape::cloth && *parsed != Shape::rope))) {
            shape = *parsed;
        } else {
            r.fail("shape", kit != nullptr ? "must be cube, sphere, plane, mesh, kit, decal, cloth or rope"
                                           : "must be cube, sphere, plane, mesh or decal (kits do not nest, "
                                             "and cloth and ropes hang from entities alone)");
        }
    }
    r.string("mesh", mesh, false, k_max_mesh_path_bytes);
    if (r.ok() && shape == Shape::mesh && mesh.empty()) {
        r.fail("mesh", "is needed when the shape is mesh");
    }
    if (kit != nullptr) {
        const bool given = r.get("kit", false) != nullptr;
        r.string("kit", *kit, false, k_max_name_bytes);
        if (r.ok() && given && kit->empty()) {
            r.fail("kit", "must not be empty");
        }
        if (r.ok() && shape == Shape::kit && kit->empty()) {
            r.fail("kit", "is needed when the shape is kit");
        }
    }
    r.vec3("position", t.position, -1e8, 1e8);
    r.quat("rotation", t.rotation);
    r.vec3("scale", t.scale, 0.0001, 1e6);
    if (const Json* m = r.get("material", false); m != nullptr && r.ok()) {
        read_material(*m, path + ".material", material, error);
    }
    if (const Json* d = r.get("decal", false); d != nullptr && r.ok()) {
        Reader dr(*d, path + ".decal", error);
        std::string mask = to_string(decal.shape);
        dr.string("shape", mask);
        if (dr.ok()) {
            if (const auto parsed = decal_shape_from_string(mask)) {
                decal.shape = *parsed;
            } else {
                dr.fail("shape", "must be disc, rectangle, ring, splat, cracks or image");
            }
        }
        dr.number("opacity", decal.opacity, 0, 1);
        dr.number("softness", decal.softness, 0, 1);
        dr.number("depth", decal.depth, 0, k_max_decal_depth);
        dr.string("height_map", decal.height_map, false, k_max_mesh_path_bytes);
        dr.number("height_surface", decal.height_surface, 0.01, 1);
        dr.number("reach", decal.reach, 0, k_max_decal_reach);
        u64 seed = u64{decal.seed} + 1; // id() wants 1 or more
        if (const Json* v = dr.get("seed", false); v != nullptr && dr.ok()) {
            if (!v->is_number_unsigned() || v->get<u64>() > 0xFFFF'FFFFull) {
                dr.fail("seed", "must be a whole number from 0 to 4294967295");
            } else {
                seed = v->get<u64>() + 1;
            }
        }
        decal.seed = static_cast<u32>(seed - 1);
        dr.finish();
    }
}

void read_lamp(Reader& r, const std::string& path, Lamp& l, std::string& error) {
    if (const Json* j = r.get("lamp", false); j != nullptr && r.ok()) {
        Reader lr(*j, path + ".lamp", error);
        lr.boolean("on", l.on);
        std::string kind = to_string(l.kind);
        lr.string("kind", kind);
        if (lr.ok()) {
            if (const auto parsed = lamp_kind_from_string(kind)) {
                l.kind = *parsed;
            } else {
                lr.fail("kind", "must be point, spot or rect");
            }
        }
        lr.vec3("color", l.color, 0, 1);
        lr.number("intensity", l.intensity, 0, k_max_lamp_intensity);
        lr.number("range", l.range, 0.1, 1000);
        lr.vec3("offset", l.offset, -100, 100);
        lr.number("inner_degrees", l.inner_degrees, 0, 89);
        lr.number("outer_degrees", l.outer_degrees, 0.1, 89);
        lr.number("source_radius", l.source_radius, 0, 10);
        lr.number("width", l.width, 0.01, 100);
        lr.number("height", l.height, 0.01, 100);
        lr.boolean("shadows", l.shadows);
        lr.number("shadow_near", l.shadow_near, 0.01, 10);
        lr.boolean("at_night", l.at_night);
        lr.finish();
    }
}

void read_mirror(Reader& r, const std::string& path, Mirror& m, std::string& error) {
    if (const Json* j = r.get("mirror", false); j != nullptr && r.ok()) {
        Reader mr(*j, path + ".mirror", error);
        mr.boolean("on", m.on);
        std::string facing = to_string(m.facing);
        mr.string("facing", facing);
        if (mr.ok()) {
            if (const auto parsed = mirror_facing_from_string(facing)) {
                m.facing = *parsed;
            } else {
                mr.fail("facing", "must be front or up");
            }
        }
        mr.number("width", m.width, 0.01, 1000);
        mr.number("height", m.height, 0.01, 1000);
        mr.vec3("offset", m.offset, -100, 100);
        mr.boolean("glass", m.glass);
        mr.finish();
    }
}

void read_hair(Reader& r, const std::string& path, Hair& h, std::string& error) {
    if (const Json* j = r.get("hair", false); j != nullptr && r.ok()) {
        Reader hr(*j, path + ".hair", error);
        hr.boolean("on", h.on);
        hr.integer("strands", h.strands, 1, k_max_hair_strands);
        hr.integer("guides", h.guides, 1, k_max_hair_guides);
        hr.number("top", h.top, 0.01, 1);
        hr.string("joint", h.joint, false, k_max_hair_joint_bytes);
        hr.boolean("from_file", h.from_file);
        hr.string("file", h.file, false, k_max_mesh_path_bytes);
        hr.number("file_scale", h.file_scale, 0.0001, 10000);
        std::string axes = to_string(h.file_axes);
        hr.string("file_axes", axes, false, 16);
        if (hr.ok()) {
            if (const auto parsed = hair_axes_from_string(axes)) {
                h.file_axes = *parsed;
            } else {
                hr.fail("file_axes", "must be y_up, z_up or z_up_left");
            }
        }
        hr.number("length", h.length, 0.001, 10);
        hr.number("length_variation", h.length_variation, 0, 1);
        hr.number("droop", h.droop, 0, 1);
        hr.number("curl_radius", h.curl_radius, 0, 1);
        hr.number("curl_turns", h.curl_turns, 0, 100);
        hr.number("frizz", h.frizz, 0, 1);
        hr.number("clump", h.clump, 0, 1);
        hr.integer("seed", h.seed, 1, 1000000);
        hr.number("melanin", h.melanin, 0, 1);
        hr.number("redness", h.redness, 0, 1);
        hr.vec3("tint", h.tint, 0, 1);
        hr.number("roughness", h.roughness, 0.05, 1);
        hr.number("width", h.width, 0.00001, 0.01);
        hr.number("tip_width", h.tip_width, 0, 1);
        hr.number("variation", h.variation, 0, 1);
        hr.boolean("moves", h.moves);
        hr.number("stiffness", h.stiffness, 0, 60);
        hr.number("damping", h.damping, 0, 60);
        hr.finish();
    }
}

// The clips a character is motion matched among (key "matched").
void read_character(Reader& r, const std::string& path, EntityCharacter& out, std::string& error) {
    const Json* c = r.get("character", false);
    if (c == nullptr || !r.ok()) return;
    Reader cr(*c, path + ".character", error);
    if (const Json* shapes = cr.get("shapes", false); shapes != nullptr && cr.ok()) {
        if (!shapes->is_object() || shapes->size() > k_max_entity_shapes) {
            cr.fail("shapes", "must be an object of at most " + std::to_string(k_max_entity_shapes) + " weights by name");
            return;
        }
        for (const auto& [name, weight] : shapes->items()) { // (each once, in the file's order)
            if (name.empty() || name.size() > k_max_name_bytes || !weight.is_number() ||
                !(std::fabs(weight.get<double>()) <= static_cast<double>(k_max_shape_weight))) {
                cr.fail("shapes", "must hold weights within +-" + std::to_string(static_cast<int>(k_max_shape_weight)) +
                                      " by names of 1 to " + std::to_string(k_max_name_bytes) + " bytes");
                return;
            }
            out.shapes.push_back({name, weight.get<float>()});
        }
        std::sort(out.shapes.begin(), out.shapes.end(), [](const ShapeWeight& a, const ShapeWeight& b) { return a.name < b.name; });
    }
    const auto own = [&cr](const char* key, std::optional<float>& to, float lo, float hi) {
        if (cr.get(key, false) == nullptr) return;
        float v = lo;
        cr.number(key, v, lo, hi);
        to = v;
    };
    if (cr.get("jiggle", false) != nullptr) {
        bool on = true;
        cr.boolean("jiggle", on);
        out.jiggle = on;
    }
    own("jiggle_hz", out.jiggle_hz, 0.5f, 8.0f);
    own("jiggle_damping", out.jiggle_damping, 0.05f, 1.0f);
    own("jiggle_amount", out.jiggle_amount, 0.0f, 3.0f);
    cr.finish();
}

void read_matched(Reader& r, std::vector<std::string>& out) {
    const Json* matched = r.get("matched", false);
    if (matched == nullptr || !r.ok()) return;
    if (!matched->is_array() || matched->size() > k_max_matched_clips) {
        r.fail("matched", "must be a list of at most " + std::to_string(k_max_matched_clips) + " clip names");
        return;
    }
    for (const Json& name : *matched) {
        if (!name.is_string() || name.get_ref<const std::string&>().empty() ||
            name.get_ref<const std::string&>().size() > k_max_name_bytes) {
            r.fail("matched", "must hold clip names of 1 to " + std::to_string(k_max_name_bytes) + " bytes");
            return;
        }
        out.push_back(name.get<std::string>());
        if (std::find(out.begin(), out.end() - 1, out.back()) != out.end() - 1) {
            r.fail("matched", "names " + out.back() + " twice");
            return;
        }
        if (out.size() > 1 && (out.front() == "*" || out.back() == "*")) {
            r.fail("matched", "must hold \"*\" (every clip) alone");
            return;
        }
    }
}

// The looks of a mesh's parts (key "parts").
void read_parts(Reader& r, const std::string& path, std::vector<PartLook>& out, std::string& error) {
    const Json* parts = r.get("parts", false);
    if (parts == nullptr || !r.ok()) return;
    if (!parts->is_array() || parts->size() > k_max_entity_parts) {
        r.fail("parts", "must be a list of at most " + std::to_string(k_max_entity_parts) + " parts' looks");
        return;
    }
    for (usize i = 0; i < parts->size() && r.ok(); ++i) {
        const std::string part_path = path + ".parts[" + std::to_string(i) + "]";
        Reader pr((*parts)[i], part_path, error);
        PartLook look;
        pr.string("name", look.name, true, k_max_name_bytes);
        if (const Json* m = pr.get("material", true); m != nullptr && pr.ok()) {
            read_material(*m, part_path + ".material", look.material, error);
        }
        pr.finish();
        if (!pr.ok()) return;
        for (const PartLook& had : out) {
            if (had.name == look.name) {
                r.fail("parts", "names \"" + look.name + "\" twice");
                return;
            }
        }
        out.push_back(std::move(look));
    }
}

void read_entity(const Json& json, const std::string& path, Entity& e, std::string& error) {
    Reader r(json, path, error);
    r.id("id", e.id, true);
    r.string("name", e.name, false, k_max_name_bytes);
    r.boolean("visible", e.visible);
    read_look(r, path, e.shape, e.mesh, &e.kit, e.transform, e.material, e.decal, error);
    if (const Json* c = r.get("cloth", false); c != nullptr && r.ok()) {
        Reader cr(*c, path + ".cloth", error);
        cr.number("width", e.cloth.width, 0.05, 20);
        cr.number("height", e.cloth.height, 0.05, 20);
        std::string pin = to_string(e.cloth.pin);
        cr.string("pin", pin);
        if (cr.ok()) {
            if (const auto parsed = cloth_pin_from_string(pin)) {
                e.cloth.pin = *parsed;
            } else {
                cr.fail("pin", "must be top, corners or left");
            }
        }
        cr.number("weight", e.cloth.weight, 0.02, 5);
        cr.number("stiffness", e.cloth.stiffness, 0, 1);
        cr.finish();
    }
    if (const Json* p = r.get("rope", false); p != nullptr && r.ok()) {
        Reader pr(*p, path + ".rope", error);
        pr.vec3("end", e.rope.end, -100, 100);
        pr.boolean("hold_end", e.rope.hold_end);
        pr.number("slack", e.rope.slack, 1, 3);
        pr.number("thickness", e.rope.thickness, 0.005, 0.5);
        std::string look = to_string(e.rope.look);
        pr.string("look", look);
        if (pr.ok()) {
            if (const auto parsed = rope_look_from_string(look)) {
                e.rope.look = *parsed;
            } else {
                pr.fail("look", "must be rope or chain");
            }
        }
        pr.number("weight", e.rope.weight, 0.01, 50);
        const auto tie = [&](const char* key, RopeTie& out) {
            const Json* t = pr.get(key, false);
            if (t == nullptr || !pr.ok()) return;
            Reader tr(*t, path + ".rope." + key, error);
            tr.vec3("at", out.at, -k_max_rope_tie_at, k_max_rope_tie_at);
            if (t->is_object() && t->contains("part")) {
                tr.id("part", out.part, true, k_max_prefab_part_key);
            } else {
                tr.id("to", out.to, true, k_max_any_entity_id); // (a person too)
            }
            tr.finish();
        };
        tie("tie_start", e.rope.tie_start);
        tie("tie_end", e.rope.tie_end);
        if (pr.ok() && !rope_problem(e.rope).empty()) pr.fail("end", "must be 0.05 to 100 metres from the origin");
        pr.finish();
    }
    if (const Json* w = r.get("swing", false); w != nullptr && r.ok()) {
        Reader wr(*w, path + ".swing", error);
        wr.boolean("on", e.swing.on);
        wr.number("length", e.swing.length, 0.02, 20);
        std::string hinge = to_string(e.swing.hinge);
        wr.string("hinge", hinge);
        if (wr.ok()) {
            if (const auto parsed = swing_hinge_from_string(hinge)) {
                e.swing.hinge = *parsed;
            } else {
                wr.fail("hinge", "must be free or x");
            }
        }
        wr.number("weight", e.swing.weight, 0.05, 1000);
        wr.number("limit", e.swing.limit, 5, 175);
        wr.finish();
    }
    if (const Json* v = r.get("body", false); v != nullptr && r.ok()) {
        const std::optional<BodyKind> body = v->is_string() ? body_from_string(v->get<std::string>()) : std::nullopt;
        if (body) {
            e.body = *body;
        } else {
            r.fail("body", "must be fixed, dynamic or none");
        }
    }
    r.number("mass", e.mass, 0, k_max_body_mass);
    if (const Json* v = r.get("collision", false); v != nullptr && r.ok()) {
        const std::optional<Collision> collision = v->is_string() ? collision_from_string(v->get<std::string>()) : std::nullopt;
        if (collision) {
            e.collision = *collision;
        } else {
            r.fail("collision", "must be automatic, exact, hulls, hull or box");
        }
    }
    if (const Json* a = r.get("animation", false); a != nullptr && r.ok()) {
        Reader ar(*a, path + ".animation", error);
        ar.string("clip", e.animation.clip, false, k_max_name_bytes);
        ar.number("speed", e.animation.speed, -k_max_animation_speed, k_max_animation_speed);
        ar.boolean("loop", e.animation.loop);
        read_matched(ar, e.animation.matched);
        ar.finish();
    }
    read_character(r, path, e.character, error);
    read_parts(r, path, e.parts, error);
    read_lamp(r, path, e.lamp, error);
    read_mirror(r, path, e.mirror, error);
    read_hair(r, path, e.hair, error);
    if (const Json* f = r.get("effect", false); f != nullptr && r.ok()) {
        Reader fr(*f, path + ".effect", error);
        fr.boolean("on", e.effect.on);
        fr.string("effect", e.effect.effect, false, k_max_effect_name_bytes);
        fr.number("rate", e.effect.rate, 0, k_max_effect_rate_scale);
        fr.finish();
        if (fr.ok()) {
            if (const auto bad = check_entity_effect(e.effect)) fr.fail("", *bad);
        }
    }
    if (const Json* f = r.get("building", false); f != nullptr && r.ok()) {
        Reader br(*f, path + ".building", error);
        br.id("id", e.building.building, true, k_max_building_id);
        br.id("key", e.building.key, true, k_max_building_key);
        br.id("kit", e.building.kit, false, k_max_building_key);
        br.vec3("at", e.building.at, -1e6, 1e6);
        br.quat("turn", e.building.turn);
        br.finish();
    }
    if (const Json* f = r.get("prefab", false); f != nullptr && r.ok()) {
        Reader pr(*f, path + ".prefab", error);
        pr.string("name", e.prefab.name, true, k_max_name_bytes);
        if (pr.ok() && e.prefab.name.empty()) pr.fail("name", "must not be empty");
        pr.id("part", e.prefab.part, true, k_max_prefab_part_key);
        pr.id("instance", e.prefab.instance, true);
        pr.vec3("position", e.prefab.origin.position, -1e8, 1e8);
        pr.quat("rotation", e.prefab.origin.rotation);
        pr.vec3("scale", e.prefab.origin.scale, 0.0001, 1e6);
        pr.finish();
    }
    r.finish();
}

// The people's keys of a scene or a world index: places, person_looks,
// routines and people, each checked alone and then together (people.h).
// `read` says whose people are there: a scene's or a world's own, or a mod's,
// numbered in the mod (no next_id, and not checked against the places and
// looks here: they may be the world's).
enum class PeopleRead : u8 { world, mod };
void read_people(Reader& root, std::vector<Place>& places, std::vector<PersonLook>& looks, std::vector<Routine>& routines,
                 std::vector<Person>& people, PersonId& next_person_id, std::string& error, PeopleRead read = PeopleRead::world) {
    if (const Json* list = root.get("places", false); list != nullptr && root.ok()) {
        if (!list->is_array() || list->size() > k_max_places) {
            root.fail("places", "must be an array of at most " + std::to_string(k_max_places));
            return;
        }
        places.reserve(list->size());
        for (usize i = 0; i < list->size(); ++i) {
            const std::string path = "places[" + std::to_string(i) + "]";
            Reader r((*list)[i], path, error);
            Place p;
            r.string("name", p.name, true, k_max_name_bytes);
            r.get("position", true);
            r.vec3("position", p.position, -1e8, 1e8);
            r.number("radius", p.radius, 0.25, 1000);
            r.number("yaw", p.yaw, -360, 360);
            if (const Json* tags = r.get("tags", false); tags != nullptr && r.ok()) {
                if (!tags->is_array() || tags->size() > k_max_place_tags) {
                    r.fail("tags", "must be a list of at most " + std::to_string(k_max_place_tags) + " tags");
                } else {
                    for (const Json& tag : *tags) {
                        if (!tag.is_string()) {
                            r.fail("tags", "must hold strings");
                            break;
                        }
                        p.tags.push_back(tag.get<std::string>());
                    }
                }
            }
            r.finish();
            if (!error.empty()) return;
            if (const auto bad = check_place(p)) {
                error = path + ": " + *bad;
                return;
            }
            places.push_back(std::move(p));
        }
    }
    if (const Json* list = root.get("person_looks", false); list != nullptr && root.ok()) {
        if (!list->is_array() || list->size() > k_max_person_looks) {
            root.fail("person_looks", "must be an array of at most " + std::to_string(k_max_person_looks));
            return;
        }
        for (usize i = 0; i < list->size(); ++i) {
            const std::string path = "person_looks[" + std::to_string(i) + "]";
            Reader r((*list)[i], path, error);
            PersonLook l;
            r.string("name", l.name, true, k_max_name_bytes);
            r.string("mesh", l.mesh, true, k_max_mesh_path_bytes);
            r.number("height", l.height, 0.1, 10);
            if (const Json* m = r.get("material", false); m != nullptr && r.ok()) {
                read_material(*m, path + ".material", l.material, error);
            }
            read_parts(r, path, l.parts, error);
            read_hair(r, path, l.hair, error);
            read_matched(r, l.matched);
            if (const Json* acts = r.get("activities", false); acts != nullptr && r.ok()) {
                if (!acts->is_array() || acts->size() > k_max_look_activities) {
                    r.fail("activities", "must be an array of at most " + std::to_string(k_max_look_activities));
                    return;
                }
                for (usize k = 0; k < acts->size(); ++k) {
                    Reader ar((*acts)[k], path + ".activities[" + std::to_string(k) + "]", error);
                    LookActivity a;
                    ar.string("activity", a.activity, true, k_max_tag_bytes);
                    ar.string("clip", a.clip, true, k_max_name_bytes);
                    ar.number("speed", a.speed, 0.01, k_max_animation_speed);
                    ar.boolean("loop", a.loop);
                    ar.finish();
                    if (!error.empty()) return;
                    l.activities.push_back(std::move(a));
                }
            }
            if (const Json* tints = r.get("tints", false); tints != nullptr && r.ok()) {
                if (!tints->is_array() || tints->size() > k_max_look_tints) {
                    r.fail("tints", "must be an array of at most " + std::to_string(k_max_look_tints) + " colours");
                    return;
                }
                for (usize k = 0; k < tints->size(); ++k) {
                    const Json& t = (*tints)[k];
                    double rgb[3] = {0.0, 0.0, 0.0};
                    bool colour = t.is_array() && t.size() == 3;
                    for (usize c = 0; c < 3 && colour; ++c) {
                        colour = t[c].is_number();
                        if (colour) rgb[c] = t[c].get<double>();
                        colour = colour && rgb[c] >= 0.0 && rgb[c] <= 1.0; // (not so for what is not a number)
                    }
                    if (!colour) {
                        r.fail("tints[" + std::to_string(k) + "]", "must be a colour, [r, g, b] each 0 to 1");
                        return;
                    }
                    l.tints.push_back({static_cast<float>(rgb[0]), static_cast<float>(rgb[1]), static_cast<float>(rgb[2])});
                }
            }
            r.finish();
            if (!error.empty()) return;
            if (const auto bad = check_person_look(l)) {
                error = path + ": " + *bad;
                return;
            }
            looks.push_back(std::move(l));
        }
    }
    if (const Json* list = root.get("routines", false); list != nullptr && root.ok()) {
        if (!list->is_array() || list->size() > k_max_routines) {
            root.fail("routines", "must be an array of at most " + std::to_string(k_max_routines));
            return;
        }
        for (usize i = 0; i < list->size(); ++i) {
            const std::string path = "routines[" + std::to_string(i) + "]";
            Reader r((*list)[i], path, error);
            Routine routine;
            r.string("name", routine.name, true, k_max_name_bytes);
            const Json* entries = r.get("entries", true);
            const Json* alarmed = r.get("alarmed", false);
            r.finish();
            if (!error.empty() || entries == nullptr) return;
            if (!entries->is_array() || entries->empty() || entries->size() > k_max_routine_entries) {
                error = path + ".entries must be a list of 1 to " + std::to_string(k_max_routine_entries);
                return;
            }
            if (alarmed != nullptr && (!alarmed->is_array() || alarmed->size() > k_max_routine_alarms)) {
                error = path + ".alarmed must be a list of at most " + std::to_string(k_max_routine_alarms);
                return;
            }
            const usize days = entries->size();
            const usize all = days + (alarmed != nullptr ? alarmed->size() : 0);
            for (usize k = 0; k < all; ++k) {
                const bool alarm = k >= days;
                const std::string entry_path =
                    path + (alarm ? ".alarmed[" + std::to_string(k - days) : ".entries[" + std::to_string(k)) + "]";
                Reader e(alarm ? (*alarmed)[k - days] : (*entries)[k], entry_path, error);
                RoutineEntry entry;
                float over = 0.0f;
                if (alarm) {
                    e.get("over", true);
                    e.number("over", over, 0, 1);
                } else {
                    e.get("from", true);
                    e.number("from", entry.from, 0, 24);
                }
                e.string("activity", entry.activity, true, k_max_tag_bytes);
                std::string at = "stay";
                e.string("at", at, false, 8);
                e.string("name", entry.name, false, k_max_name_bytes);
                e.number("speed", entry.speed, 0.1, 20);
                e.finish();
                if (!error.empty()) return;
                const std::optional<RoutineAt> where = routine_at_named(at);
                if (!where) {
                    error = entry_path + ".at must be stay, home, place or tag";
                    return;
                }
                entry.at = *where;
                if (alarm) {
                    routine.alarmed.push_back({over, std::move(entry)});
                } else {
                    routine.entries.push_back(std::move(entry));
                }
            }
            if (const auto bad = check_routine(routine)) {
                error = path + ": " + *bad;
                return;
            }
            routines.push_back(std::move(routine));
        }
    }
    const bool of_mod = read == PeopleRead::mod;
    if (const Json* json = root.get("people", false); json != nullptr && root.ok()) {
        Reader r(*json, "people", error);
        u64 next = 1;
        if (const Json* v = of_mod ? nullptr : r.get("next_id", true)) {
            if (!v->is_number_unsigned() || v->get<u64>() == 0 || v->get<u64>() > k_mod_person_base) { // (from there on: mods' people)
                r.fail("next_id", "must be a whole number from 1 to 2^30");
            } else {
                next = v->get<u64>();
            }
        }
        const Json* list = r.get("list", true);
        r.finish();
        if (!error.empty() || list == nullptr) return;
        const usize most = of_mod ? usize{k_max_mod_people} : k_max_people;
        if (!list->is_array() || list->size() > most) {
            error = "people.list must be an array of at most " + std::to_string(most);
            return;
        }
        next_person_id = static_cast<PersonId>(next);
        people.reserve(list->size());
        for (usize i = 0; i < list->size(); ++i) {
            const Json& row = (*list)[i];
            const std::string path = "people.list[" + std::to_string(i) + "]";
            const auto number = [&](usize k) { return row[k].is_number() && std::isfinite(row[k].get<double>()); };
            const auto whole = [&](usize k) { return row[k].is_number_unsigned() && row[k].get<u64>() <= 0xffffffffu; };
            if (!row.is_array() || row.size() < 9 || row.size() > 11 || !whole(0) || !row[1].is_string() ||
                !row[2].is_string() || !row[3].is_string() || !number(4) || !number(5) || !number(6) || !number(7) ||
                !whole(8) || (row.size() >= 10 && !row[9].is_string()) ||
                (row.size() == 10 && row[9].get_ref<const std::string&>().empty()) ||
                (row.size() == 11 && (!row[10].is_string() || row[10].get_ref<const std::string&>().empty()))) {
                error = path + " must be [id, name, look, home, x, y, z, yaw, seed], or those and its routine's name, or "
                               "those, its routine's name (\"\" for none) and its behaviour's name";
                return;
            }
            Person p;
            p.id = row[0].get<PersonId>();
            p.name = row[1].get<std::string>();
            p.look = row[2].get<std::string>();
            p.home = row[3].get<std::string>();
            p.position = {row[4].get<double>(), row[5].get<double>(), row[6].get<double>()};
            const double yaw = row[7].get<double>();
            if (yaw < -360.0 || yaw > 360.0) {
                error = path + ": yaw must be from -360 to 360 degrees";
                return;
            }
            p.yaw = static_cast<float>(yaw);
            p.seed = row[8].get<u32>();
            if (row.size() >= 10) p.routine = row[9].get<std::string>();
            if (row.size() == 11) p.behaviour = row[10].get<std::string>();
            if (const auto bad = check_person(p)) {
                error = path + ": " + *bad;
                return;
            }
            if (of_mod && (p.id > k_max_mod_people || (!people.empty() && p.id <= people.back().id))) {
                error = path + ": a mod's people are numbered from 1 to " + std::to_string(k_max_mod_people) + ", in order, each once";
                return;
            }
            people.push_back(std::move(p));
        }
    }
    if (!error.empty()) return;
    // (A mod's people use what the world has too: they are looked at when the mod is laid over it.)
    if (const auto bad = check_people(places, looks, routines, of_mod ? std::span<const Person>() : std::span<const Person>(people), next_person_id)) {
        error = "people: " + *bad;
    }
}

// The behaviours' key of a scene or a world index (after the people are
// read: a person's behaviour must be there), each checked alone and then
// all together (people.h).
void read_behaviours(Reader& root, std::vector<Behaviour>& behaviours, std::span<const Person> people, std::string& error) {
    if (const Json* list = root.get("behaviours", false); list != nullptr && root.ok()) {
        if (!list->is_array() || list->size() > k_max_behaviours) {
            root.fail("behaviours", "must be an array of at most " + std::to_string(k_max_behaviours));
            return;
        }
        for (usize i = 0; i < list->size(); ++i) {
            const std::string path = "behaviours[" + std::to_string(i) + "]";
            Reader r((*list)[i], path, error);
            Behaviour behaviour;
            r.string("name", behaviour.name, true, k_max_name_bytes);
            const Json* states = r.get("states", true);
            r.finish();
            if (!error.empty() || states == nullptr) return;
            if (!states->is_array() || states->empty() || states->size() > k_max_behaviour_states) {
                error = path + ".states must be a list of 1 to " + std::to_string(k_max_behaviour_states);
                return;
            }
            for (usize k = 0; k < states->size(); ++k) {
                const std::string state_path = path + ".states[" + std::to_string(k) + "]";
                Reader s((*states)[k], state_path, error);
                BehaviourState state;
                s.string("name", state.name, true, k_max_tag_bytes);
                state.own = s.get("activity", false) != nullptr;
                s.string("activity", state.does.activity, false, k_max_tag_bytes);
                std::string at = "stay";
                const bool has_at = s.get("at", false) != nullptr;
                s.string("at", at, false, 8);
                const bool has_place = s.get("place", false) != nullptr;
                s.string("place", state.does.name, false, k_max_name_bytes);
                const bool has_speed = s.get("speed", false) != nullptr;
                s.number("speed", state.does.speed, 0.1, 20);
                const Json* transitions = s.get("transitions", false);
                s.finish();
                if (!error.empty()) return;
                if (!state.own && (has_at || has_place || has_speed)) {
                    error = state_path + ": at, place and speed are given only with an activity";
                    return;
                }
                const std::optional<RoutineAt> where = routine_at_named(at);
                if (!where) {
                    error = state_path + ".at must be stay, home, place or tag";
                    return;
                }
                state.does.at = *where;
                if (transitions != nullptr) {
                    if (!transitions->is_array() || transitions->size() > k_max_behaviour_transitions) {
                        error = state_path + ".transitions must be a list of at most " + std::to_string(k_max_behaviour_transitions);
                        return;
                    }
                    for (usize t = 0; t < transitions->size(); ++t) {
                        const std::string transition_path = state_path + ".transitions[" + std::to_string(t) + "]";
                        Reader tr((*transitions)[t], transition_path, error);
                        BehaviourTransition transition;
                        tr.string("to", transition.to, true, k_max_tag_bytes);
                        const Json* when = tr.get("when", true);
                        tr.finish();
                        if (!error.empty() || when == nullptr) return;
                        if (!when->is_array() || when->empty() || when->size() > k_max_behaviour_conditions) {
                            error = transition_path + ".when must be a list of 1 to " + std::to_string(k_max_behaviour_conditions);
                            return;
                        }
                        for (usize c = 0; c < when->size(); ++c) {
                            const std::string condition_path = transition_path + ".when[" + std::to_string(c) + "]";
                            Reader w((*when)[c], condition_path, error);
                            BehaviourCondition condition;
                            std::string is;
                            w.string("is", is, true, 16);
                            const bool has_value = w.get("value", false) != nullptr;
                            w.number("value", condition.value, 0, 86400);
                            const bool has_until = w.get("until", false) != nullptr;
                            w.number("until", condition.until, 0, 24);
                            const bool has_kind = w.get("kind", false) != nullptr;
                            w.string("kind", condition.kind, false, k_max_tag_bytes);
                            w.finish();
                            if (!error.empty()) return;
                            const std::optional<BehaviourWhen> named = behaviour_when_named(is);
                            if (!named) {
                                error = condition_path + ".is must be alarm_over, alarm_under, sensed, arrived, failed, after or hour";
                                return;
                            }
                            condition.when = *named;
                            // Each has what it needs and nothing else (a number left out is not read as 0).
                            const bool valued = *named == BehaviourWhen::alarm_over || *named == BehaviourWhen::alarm_under ||
                                                *named == BehaviourWhen::after || *named == BehaviourWhen::hour;
                            if (has_value != valued || has_until != (*named == BehaviourWhen::hour) ||
                                has_kind != (*named == BehaviourWhen::sensed)) {
                                error = condition_path + ": " + is +
                                        (valued ? (*named == BehaviourWhen::hour ? " has a value and an until, and no kind"
                                                                                 : " has a value, and no until or kind")
                                                : (*named == BehaviourWhen::sensed ? " has a kind, and no value or until"
                                                                                   : " has no value, until or kind"));
                                return;
                            }
                            transition.conditions.push_back(std::move(condition));
                        }
                        state.transitions.push_back(std::move(transition));
                    }
                }
                behaviour.states.push_back(std::move(state));
            }
            if (const auto bad = check_behaviour(behaviour)) {
                error = path + ": " + *bad;
                return;
            }
            behaviours.push_back(std::move(behaviour));
        }
    }
    if (!error.empty()) return;
    if (const auto bad = check_behaviours(behaviours, people)) error = "behaviours: " + *bad;
}

// The routes' key of a scene or a world index, each row checked alone and
// then all together (routes.h).
void read_routes(Reader& root, Routes& routes, std::string& error) {
    const Json* json = root.get("routes", false);
    if (json == nullptr || !root.ok()) return;
    Reader r(*json, "routes", error);
    if (const Json* v = r.get("next_id", true)) {
        if (!v->is_number_unsigned() || v->get<u64>() == 0 || v->get<u64>() > 0xffffffffu) {
            r.fail("next_id", "must be a whole number from 1 to 2^32 - 1");
        } else {
            routes.next_id = static_cast<RouteNodeId>(v->get<u64>());
        }
    }
    const Json* nodes = r.get("nodes", true);
    const Json* links = r.get("links", true);
    r.finish();
    if (!error.empty() || nodes == nullptr || links == nullptr) return;
    if (!nodes->is_array() || nodes->size() > k_max_route_nodes) {
        error = "routes.nodes must be an array of at most " + std::to_string(k_max_route_nodes);
        return;
    }
    if (!links->is_array() || links->size() > k_max_route_links) {
        error = "routes.links must be an array of at most " + std::to_string(k_max_route_links);
        return;
    }
    const auto whole = [](const Json& v) { return v.is_number_unsigned() && v.get<u64>() <= 0xffffffffu; };
    const auto number = [](const Json& v) { return v.is_number() && std::isfinite(v.get<double>()); };
    routes.nodes.reserve(nodes->size());
    for (usize i = 0; i < nodes->size(); ++i) {
        const Json& row = (*nodes)[i];
        const std::string path = "routes.nodes[" + std::to_string(i) + "]";
        if (!row.is_array() || row.size() != 4 || !whole(row[0]) || !number(row[1]) || !number(row[2]) || !number(row[3])) {
            error = path + " must be [id, x, y, z]";
            return;
        }
        RouteNode n;
        n.id = row[0].get<RouteNodeId>();
        n.position = {row[1].get<double>(), row[2].get<double>(), row[3].get<double>()};
        if (const auto bad = check_route_node(n)) {
            error = path + ": " + *bad;
            return;
        }
        routes.nodes.push_back(n);
    }
    routes.links.reserve(links->size());
    for (usize i = 0; i < links->size(); ++i) {
        const Json& row = (*links)[i];
        const std::string path = "routes.links[" + std::to_string(i) + "]";
        if (!row.is_array() || row.size() != 4 || !whole(row[0]) || !whole(row[1]) || !number(row[2]) || !row[3].is_string()) {
            error = path + " must be [a, b, width, kind]";
            return;
        }
        RouteLink l;
        l.a = row[0].get<RouteNodeId>();
        l.b = row[1].get<RouteNodeId>();
        const double width = row[2].get<double>();
        const auto kind = route_kind_from_name(row[3].get_ref<const std::string&>());
        if (width < 0.5 || width > 100.0) {
            error = path + ": width must be from 0.5 to 100 metres";
            return;
        }
        if (!kind) {
            error = path + ": kind must be path or road";
            return;
        }
        l.width = static_cast<float>(width);
        l.kind = *kind;
        if (const auto bad = check_route_link(l)) {
            error = path + ": " + *bad;
            return;
        }
        routes.links.push_back(l);
    }
    if (const auto bad = check_routes(routes)) error = "routes: " + *bad;
}

// A pre-cut piece's own keys (KitPiece: parent, level, whole, hull, hull_parts, strength,
// support, anchor). `index`: its place in the kit (a parent comes before it).
void read_breakable_piece(Reader& r, const std::string& path, KitPiece& p, usize index, std::string& error) {
    if (!r.ok()) return;
    if (const Json* parent = r.get("parent", false)) {
        if (!parent->is_number_unsigned() || parent->get<u64>() >= index) {
            r.fail("parent", "must be the index of an earlier piece");
            return;
        }
        p.parent = static_cast<u32>(parent->get<u64>());
    }
    i32 level = 0;
    r.integer("level", level, 0, static_cast<i32>(k_max_piece_level));
    p.level = static_cast<u32>(level);
    r.boolean("whole", p.whole);
    if (r.ok() && p.whole && p.parent != k_no_parent) r.fail("whole", "a whole piece is cut from nothing (no parent)");
    if (const Json* hull = r.get("hull", false); hull != nullptr && r.ok()) {
        // Several hulls: how many of the points are each one's.
        if (const Json* parts = r.get("hull_parts", false)) {
            if (!parts->is_array() || parts->empty() || parts->size() > k_max_hull_parts) {
                r.fail("hull_parts", "must be an array of 1 to " + std::to_string(k_max_hull_parts) + " counts of points");
                return;
            }
            usize points = 0;
            for (const Json& n : *parts) {
                if (!n.is_number_unsigned() || n.get<u64>() < 4 || n.get<u64>() > k_max_hull_points) {
                    r.fail("hull_parts", "each must be 4 to " + std::to_string(k_max_hull_points));
                    return;
                }
                p.hull_parts.push_back(static_cast<u32>(n.get<u64>()));
                points += p.hull_parts.back();
            }
            if (!hull->is_array() || hull->size() != points) {
                r.fail("hull", "must be an array of as many points as hull_parts counts (" + std::to_string(points) + ")");
                return;
            }
        } else if (!hull->is_array() || hull->size() < 4 || hull->size() > k_max_hull_points) {
            r.fail("hull", "must be an array of 4 to " + std::to_string(k_max_hull_points) + " points");
            return;
        }
        for (usize i = 0; i < hull->size(); ++i) {
            const Json& v = (*hull)[i];
            if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number()) {
                r.fail("hull", "point " + std::to_string(i) + " must be [x, y, z]");
                return;
            }
            // (Read as doubles: a number past a float's range made a float is undefined.)
            const double x = v[0].get<double>(), y = v[1].get<double>(), z = v[2].get<double>();
            const Vec3 point{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || std::fabs(x) > 1e6 || std::fabs(y) > 1e6 ||
                std::fabs(z) > 1e6) {
                r.fail("hull", "point " + std::to_string(i) + " must be finite numbers within a million metres");
                return;
            }
            p.hull.push_back(point);
        }
    }
    r.number("strength", p.strength, 0, k_max_kit_strength);
    r.boolean("support", p.support);
    r.boolean("anchor", p.anchor);
    (void)path;
    (void)error;
}

// A kit's pieces, or those of another of its cuts, under `key` of it.
void read_kit_pieces(Reader& r, const Json& pieces, const std::string& path, const std::string& key, std::vector<KitPiece>& out, std::string& error) {
    if (!pieces.is_array() || pieces.empty() || pieces.size() > k_max_kit_pieces) {
        r.fail(key, "must be an array of 1 to " + std::to_string(k_max_kit_pieces) + " pieces");
    } else {
        std::vector<usize> cut_from(pieces.size(), 0); // pieces cut from each
        for (usize i = 0; i < pieces.size() && error.empty(); ++i) {
            const std::string piece_path = path + "." + key + "[" + std::to_string(i) + "]";
            KitPiece p;
            Reader pr(pieces[i], piece_path, error);
            pr.string("name", p.name, false, k_max_name_bytes);
            read_look(pr, piece_path, p.shape, p.mesh, nullptr, p.transform, p.material, p.decal, error);
            read_lamp(pr, piece_path, p.lamp, error);
            read_breakable_piece(pr, piece_path, p, i, error);
            if (pr.ok() && p.parent != k_no_parent) {
                // Cut from a piece that can come loose (not the uncut look), a level below it, and
                // no more pieces under one than a file may cut (breakable.h's 64).
                const KitPiece& from = out[p.parent];
                if (from.whole) pr.fail("parent", "must not be a whole piece (nothing is cut from the uncut look)");
                if (pr.ok() && p.level != 0 && from.level != 0 && p.level != from.level + 1) {
                    pr.fail("level", "must be one below its parent's (" + std::to_string(from.level + 1) + ")");
                }
                if (pr.ok() && ++cut_from[p.parent] > k_max_piece_children) {
                    pr.fail("parent", "has more than " + std::to_string(k_max_piece_children) + " pieces cut from it");
                }
            }
            pr.finish();
            out.push_back(std::move(p));
        }
    }
}

void read_kit(const Json& json, const std::string& path, Kit& k, std::string& error) {
    Reader r(json, path, error);
    r.string("name", k.name, true, k_max_name_bytes);
    if (r.ok() && !kit_name_ok(k.name)) r.fail("name", "must have no control characters");
    if (r.ok() && k.name.empty()) {
        r.fail("name", "must not be empty");
    }
    if (const Json* pieces = r.get("pieces", true); pieces != nullptr && r.ok()) read_kit_pieces(r, *pieces, path, "pieces", k.pieces, error);
    r.boolean("breakable", k.breakable);
    r.number("strength", k.strength, 0, k_max_kit_strength);
    r.number("hold", k.hold, 0, k_max_kit_hold);
    r.number("break_effects", k.break_effects, 0, k_max_kit_break_effects);
    r.number("bend", k.bend, 0, k_max_kit_bend);
    r.number("burns", k.burns, 0, k_max_kit_burns);
    r.boolean("joins", k.joins);
    r.boolean("own_look", k.own_look);
    r.boolean("in_turn", k.in_turn);
    if (const Json* cuts = r.get("cuts", false); cuts != nullptr) {
        if (!cuts->is_number_unsigned() || cuts->get<u64>() == 0 || cuts->get<u64>() > k_most_kit_cuts) {
            r.fail("cuts", "must be a whole number from 1 to " + std::to_string(k_most_kit_cuts));
        } else {
            k.cuts = cuts->get<u32>();
        }
    }
    if (const Json* others = r.get("other_cuts", false); others != nullptr && r.ok()) {
        if (!others->is_array() || others->size() >= k_most_kit_cuts) {
            r.fail("other_cuts", "must be an array of at most " + std::to_string(k_most_kit_cuts - 1) + " cuts, each an array of pieces");
        } else {
            std::vector<Kit> cuts(others->size());
            for (usize i = 0; i < cuts.size() && r.ok(); ++i) read_kit_pieces(r, (*others)[i], path, "other_cuts[" + std::to_string(i) + "]", cuts[i].pieces, error);
            k.other_cuts.set(std::move(cuts));
            match_cuts(k);
        }
    }
    r.finish();
}

// A [x, z] pair of whole numbers in i32.
std::optional<CellCoord> read_cell(const Json& v) {
    if (!v.is_array() || v.size() != 2 || !v[0].is_number_integer() || !v[1].is_number_integer()) {
        return std::nullopt;
    }
    const i64 x = v[0].get<i64>();
    const i64 z = v[1].get<i64>();
    const i64 lo = std::numeric_limits<i32>::min();
    const i64 hi = std::numeric_limits<i32>::max();
    if (x < lo || x > hi || z < lo || z > hi) {
        return std::nullopt;
    }
    return CellCoord{static_cast<i32>(x), static_cast<i32>(z)};
}

// A transform's "position" (metres, within 1e8), "rotation" and "scale" (all required).
// (Scales as small or big as a piece's within a scaled placement can be:
// the two limits multiplied.)
void read_transform(Reader& r, DVec3& position, Quat& rotation, Vec3& scale) {
    for (const char* key : {"position", "rotation", "scale"}) {
        if (r.get(key, true) == nullptr) return;
    }
    r.vec3("position", position, -1e8, 1e8);
    r.quat("rotation", rotation);
    r.vec3("scale", scale, 1e-8, 1e12);
}

// A cell's damage (`json`: its "kits" and "trees", with `extra` keys
// allowed beside them for the caller to read). Every kit placement and
// tree foot must be in `cell`.
void read_damage(Reader& r, const std::string& path, CellCoord cell, CellDamage& out, std::string& error) {
    const std::string where = "is not in cell [" + std::to_string(cell.x) + ", " + std::to_string(cell.z) + "]";
    if (const Json* kits = r.get("kits", false); kits != nullptr && r.ok()) {
        if (!kits->is_array() || kits->size() > k_max_kept_kits) {
            r.fail("kits", "must be an array of at most " + std::to_string(k_max_kept_kits) + " kit placements");
            return;
        }
        std::set<u64> seen;
        for (usize i = 0; i < kits->size() && error.empty(); ++i) {
            const std::string kit_path = path + "kits[" + std::to_string(i) + "]";
            KeptKit k;
            Reader kr((*kits)[i], kit_path, error);
            kr.id("entity", k.entity, true, k_max_any_entity_id); // (a guest's: a prop along a road)
            if (k.entity > k_max_entity_id && !is_guest(k.entity)) kr.fail("entity", "must be a whole number from 1 to 2^52 - 1");
            kr.string("kit", k.kit, true, k_max_name_bytes);
            if (u64 cut = 0; kr.get("cut", false) != nullptr) {
                kr.id("cut", cut, false, std::numeric_limits<u32>::max());
                k.cut = static_cast<u32>(cut);
            }
            read_transform(kr, k.position, k.rotation, k.scale);
            if (kr.ok() && !seen.insert(k.entity).second) kr.fail("entity", "is listed twice");
            if (kr.ok() && !(cell_of(k.position) == cell)) kr.fail("position", where);
            if (const Json* pieces = kr.get("pieces", true); pieces != nullptr && kr.ok()) {
                if (!pieces->is_array() || pieces->empty() || pieces->size() > k_max_kit_pieces) {
                    kr.fail("pieces", "must be an array of 1 to " + std::to_string(k_max_kit_pieces) + " pieces");
                } else {
                    std::set<u32> taken;
                    for (usize j = 0; j < pieces->size() && error.empty(); ++j) {
                        KeptPiece p;
                        Reader pr((*pieces)[j], kit_path + ".pieces[" + std::to_string(j) + "]", error);
                        if (const Json* v = pr.get("piece", true); v != nullptr && pr.ok()) {
                            if (!v->is_number_unsigned() || v->get<u64>() >= k_max_kit_pieces) {
                                pr.fail("piece", "must be a whole number below " + std::to_string(k_max_kit_pieces));
                            } else {
                                p.piece = static_cast<u32>(v->get<u64>());
                                if (!taken.insert(p.piece).second) pr.fail("piece", "is listed twice");
                            }
                        }
                        read_transform(pr, p.position, p.rotation, p.scale);
                        pr.finish();
                        k.pieces.push_back(p);
                    }
                }
            }
            kr.finish();
            out.kits.push_back(std::move(k));
        }
    }
    if (const Json* trees = r.get("trees", false); trees != nullptr && r.ok() && error.empty()) {
        if (!trees->is_array() || trees->size() > k_max_kept_trees) {
            r.fail("trees", "must be an array of at most " + std::to_string(k_max_kept_trees) + " trees");
            return;
        }
        for (usize i = 0; i < trees->size() && error.empty(); ++i) {
            KeptTree t;
            Reader tr((*trees)[i], path + "trees[" + std::to_string(i) + "]", error);
            for (const char* key : {"x", "z"}) {
                if (const Json* v = tr.get(key, true); v != nullptr && tr.ok()) {
                    if (!v->is_number() || !std::isfinite(v->get<double>()) || std::fabs(v->get<double>()) > 1e8) {
                        tr.fail(key, "must be a finite number within 1e8");
                    } else {
                        (key[0] == 'x' ? t.x : t.z) = v->get<double>();
                    }
                }
            }
            // (A layer's sizes times a point's scale, at their limits.)
            if (tr.get("height", true) != nullptr) tr.number("height", t.height, 1e-8, 1e8);
            if (tr.get("trunk_radius", true) != nullptr) tr.number("trunk_radius", t.trunk_radius, 1e-8, 1e8);
            if (tr.get("cut", false) != nullptr) tr.number("cut", t.cut, 0, 1e8);
            if (tr.get("logged", false) != nullptr) tr.boolean("logged", t.logged);
            if (tr.get("snapped", false) != nullptr) tr.boolean("snapped", t.snapped);
            if (const Json* butt = tr.get("butt", false); butt != nullptr && tr.ok()) {
                Reader br(*butt, path + "trees[" + std::to_string(i) + "].butt", error);
                Vec3 scale{1.0f, 1.0f, 1.0f}; // (the tree's own)
                if (br.get("broken", true) != nullptr) br.number("broken", t.broken, 0, 1e8);
                read_transform(br, t.butt_position, t.butt_rotation, scale);
                br.finish();
            }
            read_transform(tr, t.position, t.rotation, t.scale);
            if (tr.ok() && !(cell_of({t.x, 0.0, t.z}) == cell)) tr.fail("x", where);
            tr.finish();
            out.trees.push_back(t);
        }
    }
    sort_damage(out);
}

// A terrain layer's values (TerrainLayer; the editor's set_terrain_layers
// enforces the same limits).
void read_terrain_layer(Reader& r, const std::string& path, TerrainLayer& l, std::string& error) {
    r.vec3("base_color", l.base_color, 0, 1);
    r.number("roughness", l.roughness, 0, 1);
    r.number("tiling", l.tiling, k_min_terrain_tiling, k_max_terrain_tiling);
    r.number("far_tiling", l.far_tiling, 1, k_max_terrain_far_tiling);
    r.boolean("patches", l.patches);
    r.number("mud", l.mud, 0, 1);
    r.number("min_slope", l.min_slope, 0, 90);
    r.number("max_slope", l.max_slope, 0, 90);
    r.number("slope_blend", l.slope_blend, 0, 90);
    r.number("min_height", l.min_height, -k_max_terrain_layer_height, k_max_terrain_layer_height);
    r.number("max_height", l.max_height, -k_max_terrain_layer_height, k_max_terrain_layer_height);
    r.number("height_blend", l.height_blend, 0, k_max_terrain_layer_height);
    r.string("relief_map", l.relief_map, false, k_max_mesh_path_bytes);
    r.number("relief", l.relief, 0, k_max_terrain_relief);
    if (r.get("ground", false) != nullptr) {
        std::string ground;
        r.string("ground", ground);
        if (const auto kind = ground_kind_from_string(ground)) {
            l.ground = *kind;
        } else if (r.ok()) {
            r.fail("ground", "must be automatic, rock, gravel, dirt, grass, sand, mud or snow");
        }
    }
    read_maps(r, path, l.maps, error);
    if (r.ok() && (!l.maps.metallic.empty() || !l.maps.opacity.empty() || !l.maps.emissive.empty() || !l.maps.through.empty() ||
                   !l.maps.shade.empty() || !l.maps.normal_second.empty())) {
        r.fail("maps", "metallic, opacity, emissive and through images, a shade and a second normal map have no place on the ground's layers");
    }
}

// "samples" and "material" of a terrain (or a world's terrain settings).
void read_terrain_settings(Reader& r, const std::string& path, u32& samples, TerrainMaterial& material,
                           std::string& error) {
    if (const Json* v = r.get("samples", false); v != nullptr && r.ok()) {
        if (!v->is_number_unsigned() || !valid_terrain_samples(static_cast<u32>(std::min<u64>(v->get<u64>(), 1u << 20)))) {
            r.fail("samples", "must be 8, 16, 32, 64 or 128");
        } else {
            samples = v->get<u32>();
        }
    }
    if (const Json* m = r.get("material", false); m != nullptr && r.ok()) {
        Reader mr(*m, path + ".material", error);
        mr.vec3("base_color", material.base_color, 0, 1);
        mr.number("roughness", material.roughness, 0, 1);
        if (const Json* layers = mr.get("layers", false); layers != nullptr && mr.ok()) {
            if (!layers->is_array() || layers->size() > k_max_terrain_layers) {
                mr.fail("layers", "must be an array of at most " + std::to_string(k_max_terrain_layers) + " layers");
            } else {
                material.layers.clear();
                for (usize i = 0; i < layers->size() && error.empty(); ++i) {
                    TerrainLayer l;
                    const std::string at = path + ".material.layers[" + std::to_string(i) + "]";
                    Reader lr((*layers)[i], at, error);
                    read_terrain_layer(lr, at, l, error);
                    lr.finish();
                    material.layers.push_back(std::move(l));
                }
            }
        }
        mr.finish();
    }
}

// A tile's heights under `key`: n rows of n numbers as text.
void read_heights(Reader& tr, const char* key, usize n, Terrain::Heights& heights) {
    const Json* rows = tr.get(key, true);
    if (rows == nullptr || !tr.ok()) {
        return;
    }
    if (!rows->is_array() || rows->size() != n) {
        tr.fail(key, "must be " + std::to_string(n) + " rows (samples)");
        return;
    }
    heights.reserve(n * n);
    for (usize j = 0; tr.ok() && j < n; ++j) {
        const Json& row = (*rows)[j];
        const std::string where = std::string(key) + "[" + std::to_string(j) + "]";
        if (!row.is_string()) {
            tr.fail(where, "must be a string of numbers");
            break;
        }
        const std::string& text = row.get_ref<const std::string&>();
        const char* at = text.data();
        const char* end = text.data() + text.size();
        usize count = 0;
        while (tr.ok()) {
            while (at < end && *at == ' ') ++at;
            if (at == end) break;
            float h = 0.0f;
            const auto [next, ec] = std::from_chars(at, end, h);
            // (nan: a hole, no ground there.)
            if (ec != std::errc{} || (next < end && *next != ' ') || std::isinf(h) ||
                std::fabs(h) > k_max_terrain_height) {
                tr.fail(where, "must hold numbers from -10000 to 10000 (or nan: a hole), one space apart");
                break;
            }
            if (std::isnan(h)) h = std::numeric_limits<float>::quiet_NaN(); // ("-nan" too: one hole)
            heights.push_back(h);
            ++count;
            at = next;
        }
        if (tr.ok() && count != n) {
            tr.fail(where, "must hold " + std::to_string(n) + " heights (samples)");
        }
    }
}

// A tile's paint under `key`, if there: n rows of n * k_paint_channels bytes in hex.
void read_paint(Reader& tr, const char* key, usize n, Terrain::Paint& paint) {
    const Json* rows = tr.get(key, false);
    if (rows == nullptr || !tr.ok()) {
        return;
    }
    if (!rows->is_array() || rows->size() != n) {
        tr.fail(key, "must be " + std::to_string(n) + " rows (samples)");
        return;
    }
    const usize row_bytes = n * k_paint_channels;
    paint.assign(n * row_bytes, 0);
    const auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (usize j = 0; j < n; ++j) {
        const Json& row = (*rows)[j];
        const std::string where = std::string(key) + "[" + std::to_string(j) + "]";
        if (!row.is_string() || row.get_ref<const std::string&>().size() != row_bytes * 2) {
            tr.fail(where, "must be " + std::to_string(row_bytes * 2) + " hex digits (" +
                               std::to_string(k_paint_channels) + " bytes a sample)");
            return;
        }
        const std::string& text = row.get_ref<const std::string&>();
        for (usize b = 0; b < row_bytes; ++b) {
            const int hi = digit(text[b * 2]);
            const int lo = digit(text[b * 2 + 1]);
            if (hi < 0 || lo < 0) {
                tr.fail(where, "must be hex digits");
                return;
            }
            paint[j * row_bytes + b] = static_cast<u8>(hi * 16 + lo);
        }
    }
    // All 0 is no paint (as Terrain keeps it).
    if (std::all_of(paint.begin(), paint.end(), [](u8 v) { return v == 0; })) paint.clear();
}

// A terrain: its sample spacing, material and tiles (heights as rows of text).
void read_terrain(const Json& json, Terrain& out, std::string& error) {
    Reader r(json, "terrain", error);
    Terrain t;
    u32 samples = t.samples();
    read_terrain_settings(r, "terrain", samples, t.material, error);
    t.set_samples(samples);
    const Json* tiles = r.get("tiles", false);
    if (tiles != nullptr && r.ok() && !tiles->is_array()) {
        r.fail("tiles", "must be an array");
    }
    const usize n = t.samples();
    for (usize k = 0; tiles != nullptr && r.ok() && error.empty() && k < tiles->size(); ++k) {
        const std::string path = "terrain.tiles[" + std::to_string(k) + "]";
        Reader tr((*tiles)[k], path, error);
        std::optional<CellCoord> cell;
        if (const Json* c = tr.get("cell", true); c != nullptr && tr.ok()) {
            cell = read_cell(*c);
            if (!cell) {
                tr.fail("cell", "must be [x, z], whole numbers");
            } else if (t.find(*cell) != nullptr) {
                tr.fail("cell", "is listed twice");
            }
        }
        Terrain::Heights heights;
        read_heights(tr, "heights", n, heights);
        Terrain::Paint paint;
        read_paint(tr, "paint", n, paint);
        tr.finish();
        if (tr.ok() && error.empty()) {
            t.set(*cell, std::move(heights));
            if (!paint.empty()) t.set_paint(*cell, std::move(paint));
        }
    }
    r.finish();
    if (error.empty()) {
        out = std::move(t);
    }
}

// The JSON in `text`, or why it is not JSON.
std::optional<LoadError> parse(std::string_view text, Json& json) {
    try {
        json = Json::parse(text);
    } catch (const nlohmann::json::parse_error& e) {
        return LoadError{std::string("not valid JSON: ") + e.what()};
    }
    return std::nullopt;
}

// "format" and "version" (1) of a giant text file.
void read_header(Reader& root, const char* format_name, const char* what) {
    std::string format;
    root.string("format", format, true);
    if (root.ok() && format != format_name) {
        root.fail("format", std::string("must be \"") + format_name + "\"");
    }
    if (const Json* version = root.get("version", true); version != nullptr && root.ok()) {
        if (!version->is_number_integer() || version->get<i64>() != k_version) {
            root.fail("version", std::string("must be 1 (this editor reads version 1 ") + what + ")");
        }
    }
}

void read_kits(Reader& root, std::vector<Kit>& out, std::string& error) {
    const Json* kits = root.get("kits", false);
    if (kits == nullptr || !root.ok()) {
        return;
    }
    if (!kits->is_array()) {
        root.fail("kits", "must be an array");
        return;
    }
    for (usize i = 0; i < kits->size() && error.empty(); ++i) {
        const std::string path = "kits[" + std::to_string(i) + "]";
        Kit kit;
        read_kit((*kits)[i], path, kit, error);
        if (error.empty() &&
            std::any_of(out.begin(), out.end(), [&](const Kit& k) { return k.name == kit.name; })) {
            error = path + ".name \"" + kit.name + "\" is used twice";
        }
        if (error.empty()) {
            out.push_back(std::move(kit));
        }
    }
}

// Prefabs (prefabs_json's): names unique, parts' keys unique within each, no part linked to a prefab,
// nor standing for a person.
void read_prefabs(Reader& root, std::vector<Prefab>& out, std::string& error) {
    const Json* list = root.get("prefabs", false);
    if (list == nullptr || !root.ok()) return;
    if (!list->is_array() || list->size() > k_max_prefabs) {
        root.fail("prefabs", "must be an array of at most " + std::to_string(k_max_prefabs) + " prefabs");
        return;
    }
    for (usize i = 0; i < list->size() && error.empty(); ++i) {
        const std::string path = "prefabs[" + std::to_string(i) + "]";
        Prefab p;
        Reader r((*list)[i], path, error);
        r.string("name", p.name, true, k_max_name_bytes);
        if (r.ok() && p.name.empty()) r.fail("name", "must not be empty");
        const Json* parts = r.get("parts", true);
        if (parts != nullptr && r.ok() && (!parts->is_array() || parts->empty() || parts->size() > k_max_prefab_parts)) {
            r.fail("parts", "must be an array of 1 to " + std::to_string(k_max_prefab_parts) + " entities");
        }
        for (usize k = 0; parts != nullptr && r.ok() && k < parts->size(); ++k) {
            const std::string at = path + ".parts[" + std::to_string(k) + "]";
            Entity e;
            read_entity((*parts)[k], at, e, error);
            if (!error.empty()) break;
            if (e.id > k_max_prefab_part_key) {
                error = at + ".id must be a whole number from 1 to " + std::to_string(k_max_prefab_part_key);
            } else if (!e.prefab.name.empty()) {
                error = at + ": prefabs do not nest";
            } else if (std::any_of(p.parts.begin(), p.parts.end(), [&](const Entity& o) { return o.id == e.id; })) {
                error = at + ".id " + std::to_string(e.id) + " is used twice";
            }
            if (!error.empty()) break;
            p.parts.push_back(std::move(e));
        }
        r.id("next_key", p.next_key, false, k_max_prefab_part_key + 1);
        r.finish();
        for (const Entity& part : p.parts) p.next_key = std::max(p.next_key, part.id + 1);
        if (error.empty() && std::any_of(out.begin(), out.end(), [&](const Prefab& o) { return o.name == p.name; })) {
            error = path + ".name \"" + p.name + "\" is used twice";
        }
        if (error.empty()) out.push_back(std::move(p));
    }
}

// Brush dabs from JSON ([x, z, radius] each, at most k_max_scatter_dabs): false when not so.
bool read_dabs(const Json& v, std::vector<ScatterDab>& out) {
    if (!v.is_array() || v.size() > k_max_scatter_dabs) return false;
    for (const Json& d : v) {
        if (!d.is_array() || d.size() != 3 || !d[0].is_number() || !d[1].is_number() || !d[2].is_number()) return false;
        const ScatterDab dab{d[0].get<double>(), d[1].get<double>(), d[2].get<float>()};
        if (!std::isfinite(dab.x) || !std::isfinite(dab.z) || std::fabs(dab.x) > 1e8 || std::fabs(dab.z) > 1e8 ||
            !std::isfinite(dab.radius) || dab.radius < k_min_scatter_dab_radius || dab.radius > k_max_scatter_dab_radius) {
            return false;
        }
        out.push_back(dab);
    }
    return true;
}

// A pair of numbers [a, b], each within +-limit.
bool read_pair(const Json& v, double limit, double& a, double& b) {
    if (!v.is_array() || v.size() != 2 || !v[0].is_number() || !v[1].is_number()) return false;
    a = v[0].get<double>();
    b = v[1].get<double>();
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a) <= limit && std::fabs(b) <= limit;
}

// A scatter graph from JSON (scatter_graph_json's), read strictly: each node only the keys its op uses.
void read_scatter_graph(const Json& json, const std::string& path, ScatterGraph& g, std::string& error) {
    Reader r(json, path, error);
    r.string("output", g.output, false, k_max_name_bytes);
    const Json* nodes = r.get("nodes", true);
    if (nodes != nullptr && r.ok() && (!nodes->is_array() || nodes->size() > k_max_scatter_nodes)) {
        r.fail("nodes", "must be an array of 1 to " + std::to_string(k_max_scatter_nodes) + " nodes");
    }
    for (usize k = 0; nodes != nullptr && r.ok() && k < nodes->size(); ++k) {
        const std::string at = path + ".nodes[" + std::to_string(k) + "]";
        Reader nr((*nodes)[k], at, error);
        ScatterNode n;
        nr.string("id", n.id, true, k_max_name_bytes);
        std::string op;
        nr.string("op", op, true, 32);
        if (nr.ok()) {
            if (const auto parsed = scatter_op_from_string(op)) {
                n.op = *parsed;
            } else {
                nr.fail("op", "must be sample, noise, keep, density, height, slope, area, outline, transform, prune, "
                              "subtract, avoid_layer, items, merge, distance_to, along, around, paint, input or subgraph");
            }
        }
        if (const Json* in = nr.get("inputs", false); in != nullptr && nr.ok()) {
            if (!in->is_array() || in->size() > k_max_scatter_node_inputs) {
                nr.fail("inputs", "must be an array of at most " + std::to_string(k_max_scatter_node_inputs) + " node ids");
            }
            for (usize i = 0; nr.ok() && i < in->size(); ++i) {
                const Json& id = (*in)[i];
                if (!id.is_string() || id.get<std::string>().empty() || id.get<std::string>().size() > k_max_name_bytes) {
                    nr.fail("inputs", "must hold node ids (1 to 128 bytes)");
                } else {
                    n.inputs.push_back(id.get<std::string>());
                }
            }
        }
        const auto seed = [&] {
            if (const Json* v = nr.get("seed", false); v != nullptr && nr.ok()) {
                if (!v->is_number_unsigned() || v->get<u64>() > 0xFFFF'FFFFull) {
                    nr.fail("seed", "must be a whole number from 0 to 4294967295");
                } else {
                    n.seed = static_cast<u32>(v->get<u64>());
                }
            }
        };
        const auto read_to = [&] {
            if (const Json* v = nr.get("feature", true); v != nullptr && nr.ok()) {
                const auto parsed = v->is_string() ? scatter_feature_from_string(v->get<std::string>()) : std::nullopt;
                if (!parsed) {
                    nr.fail("feature", "must be water, rivers, paths or places");
                } else {
                    n.to = *parsed;
                }
            }
        };
        const auto pair = [&](const char* key, float& lo, float& hi, double limit) {
            if (const Json* v = nr.get(key, false); v != nullptr && nr.ok()) {
                double a = 0.0, b = 0.0;
                if (!read_pair(*v, limit, a, b)) {
                    nr.fail(key, "must be [min, max]");
                } else {
                    lo = static_cast<float>(a);
                    hi = static_cast<float>(b);
                }
            }
        };
        switch (n.op) {
        case ScatterOp::sample:
            nr.number("spacing", n.spacing, k_min_scatter_spacing, k_max_scatter_spacing);
            nr.number("jitter", n.jitter, 0, 1);
            seed();
            break;
        case ScatterOp::noise:
            nr.number("size", n.size, 1, 100000);
            nr.number("amount", n.amount, 0, 1);
            seed();
            break;
        case ScatterOp::keep:
            nr.number("share", n.share, 0, 1);
            seed();
            break;
        case ScatterOp::density:
            n.min = 0.0f;
            n.max = 1.0f;
            nr.number("min", n.min, 0, 1);
            nr.number("max", n.max, 0, 1);
            break;
        case ScatterOp::height:
            n.min = -k_max_terrain_height;
            n.max = k_max_terrain_height;
            nr.number("min", n.min, -k_max_terrain_height, k_max_terrain_height);
            nr.number("max", n.max, -k_max_terrain_height, k_max_terrain_height);
            break;
        case ScatterOp::slope:
            n.min = 0.0f;
            n.max = 90.0f;
            nr.number("min", n.min, 0, 90);
            nr.number("max", n.max, 0, 90);
            break;
        case ScatterOp::area: {
            const Json* from = nr.get("from", true);
            const Json* to = nr.get("to", true);
            if (nr.ok() && (!read_pair(*from, 1e8, n.area.from_x, n.area.from_z) ||
                            !read_pair(*to, 1e8, n.area.to_x, n.area.to_z))) {
                nr.fail("", "from and to must be [x, z], within 1e8 metres");
            }
            if (nr.ok()) { // either corner first
                const ScatterArea a = n.area;
                n.area = {std::min(a.from_x, a.to_x), std::min(a.from_z, a.to_z), std::max(a.from_x, a.to_x),
                          std::max(a.from_z, a.to_z)};
            }
            nr.boolean("outside", n.outside);
            break;
        }
        case ScatterOp::outline:
            if (const Json* o = nr.get("outline", true); o != nullptr && nr.ok()) {
                if (!o->is_array() || o->size() > k_max_scatter_outline) {
                    nr.fail("outline", "must be an array of 3 to " + std::to_string(k_max_scatter_outline) + " points");
                }
                for (usize i = 0; nr.ok() && i < o->size(); ++i) {
                    GroundPoint p;
                    if (!read_pair((*o)[i], 1e8, p.x, p.z)) {
                        nr.fail("outline", "points must be [x, z], within 1e8 metres");
                    } else {
                        n.outline.push_back(p);
                    }
                }
            }
            nr.boolean("outside", n.outside);
            break;
        case ScatterOp::transform:
            pair("scale", n.scale_min, n.scale_max, 1e4);
            pair("yaw", n.yaw_min, n.yaw_max, 360);
            nr.number("align", n.align, -1, 1);
            nr.number("sink", n.sink, -1000, 1000);
            seed();
            break;
        case ScatterOp::prune:
            nr.number("distance", n.distance, 0.01, k_max_scatter_avoid_distance);
            if (const Json* by = nr.get("by", false); by != nullptr && nr.ok()) {
                const auto parsed = by->is_string() ? scatter_prune_by_from_string(by->get<std::string>()) : std::nullopt;
                if (!parsed) {
                    nr.fail("by", "must be random, larger or denser");
                } else {
                    n.by = *parsed;
                }
            }
            break;
        case ScatterOp::subtract: nr.number("distance", n.distance, 0.01, k_max_scatter_avoid_distance); break;
        case ScatterOp::avoid_layer:
            nr.string("layer", n.layer, true, k_max_name_bytes);
            nr.number("distance", n.distance, 0.01, k_max_scatter_avoid_distance);
            break;
        case ScatterOp::items:
            if (const Json* list = nr.get("items", true); list != nullptr && nr.ok()) {
                if (!list->is_array() || list->size() > k_max_scatter_items) {
                    nr.fail("items", "must be an array of 1 to " + std::to_string(k_max_scatter_items) + " item indices");
                }
                for (usize i = 0; nr.ok() && i < list->size(); ++i) {
                    const Json& v = (*list)[i];
                    if (!v.is_number_unsigned() || v.get<u64>() >= k_max_scatter_items) {
                        nr.fail("items", "must hold the layer's item indices (0 to 63)");
                    } else {
                        n.items.push_back(static_cast<u32>(v.get<u64>()));
                    }
                }
            }
            seed();
            break;
        case ScatterOp::merge: break;
        case ScatterOp::distance_to:
            read_to();
            nr.string("match", n.match, false, k_max_name_bytes);
            n.min = 0.0f;
            n.max = 256.0f;
            nr.number("min", n.min, -256, 256);
            nr.number("max", n.max, -256, 256);
            nr.number("fade", n.fade, 0, 256);
            break;
        case ScatterOp::along:
            read_to();
            nr.string("match", n.match, false, k_max_name_bytes);
            nr.number("spacing", n.spacing, k_min_scatter_spacing, k_max_scatter_spacing);
            nr.number("jitter", n.jitter, 0, 1);
            nr.number("offset", n.offset, -256, 256);
            if (const Json* v = nr.get("sides", false); v != nullptr && nr.ok()) {
                const auto parsed = v->is_string() ? scatter_sides_from_string(v->get<std::string>()) : std::nullopt;
                if (!parsed) {
                    nr.fail("sides", "must be both, left, right, middle or steps");
                } else {
                    n.sides = *parsed;
                }
            }
            seed();
            break;
        case ScatterOp::around: {
            n.to = ScatterFeature::places;
            nr.string("match", n.match, true, k_max_tag_bytes);
            double count = n.count;
            nr.number("count", count, 1, 256);
            if (nr.ok() && count != std::floor(count)) nr.fail("count", "must be a whole number");
            n.count = static_cast<u32>(count);
            n.min = 0.0f;
            n.max = 8.0f;
            nr.number("min", n.min, 0, 256);
            nr.number("max", n.max, 0, 256);
            seed();
            break;
        }
        case ScatterOp::paint:
            nr.number("spacing", n.spacing, k_min_scatter_spacing, k_max_scatter_spacing);
            nr.number("jitter", n.jitter, 0, 1);
            seed();
            if (const Json* d = nr.get("dabs", false); d != nullptr && nr.ok() && !read_dabs(*d, n.dabs)) {
                nr.fail("dabs", "must be an array of at most " + std::to_string(k_max_scatter_dabs) +
                                    " [x, z, radius] dabs (within 1e8 metres, radius 0.1 to 256)");
            }
            break;
        case ScatterOp::input: {
            double index = 0.0;
            nr.number("index", index, 0, static_cast<double>(k_max_scatter_node_inputs - 1));
            if (nr.ok() && index != std::floor(index)) nr.fail("index", "must be a whole number");
            n.index = static_cast<u32>(index);
            break;
        }
        case ScatterOp::subgraph: nr.string("subgraph", n.subgraph, true, k_max_name_bytes); break;
        }
        // Where the editor draws it: both or neither.
        const Json* x = nr.get("x", false);
        const Json* y = nr.get("y", false);
        if (nr.ok() && (x != nullptr) != (y != nullptr)) nr.fail(x != nullptr ? "y" : "x", "goes with x and y both, or neither");
        if (nr.ok() && x != nullptr) {
            nr.number("x", n.x, -k_max_scatter_node_xy, k_max_scatter_node_xy);
            nr.number("y", n.y, -k_max_scatter_node_xy, k_max_scatter_node_xy);
            n.has_xy = true;
        }
        nr.finish();
        g.nodes.push_back(std::move(n));
    }
    r.finish();
}

void read_scatter_layer(const Json& json, const std::string& path, ScatterLayer& l, std::span<const ScatterSubgraph> graphs,
                        std::string& error) {
    Reader r(json, path, error);
    r.string("name", l.name, true, k_max_name_bytes);
    r.number("spacing", l.spacing, k_min_scatter_spacing, k_max_scatter_spacing);
    r.number("density", l.density, 0, 1);
    r.number("jitter", l.jitter, 0, 1);
    r.number("clump_size", l.clump_size, 0, 100000);
    r.number("clumping", l.clumping, 0, 1);
    r.number("height_min", l.height_min, -k_max_terrain_height, k_max_terrain_height);
    r.number("height_max", l.height_max, -k_max_terrain_height, k_max_terrain_height);
    r.number("slope_min", l.slope_min, 0, 90);
    r.number("slope_max", l.slope_max, 0, 90);
    r.boolean("visible", l.visible);
    r.boolean("dense", l.dense);
    r.number("reach", l.reach, k_min_dense_reach, k_max_dense_reach);
    r.boolean("keep_out_of_water", l.keep_out_of_water);
    r.boolean("keep_off_paths", l.keep_off_paths);
    r.number("draw_distance", l.draw_distance, 0, k_max_scatter_draw_distance);
    if (const Json* v = r.get("seed", false); v != nullptr && r.ok()) {
        if (!v->is_number_unsigned() || v->get<u64>() > 0xFFFF'FFFFull) {
            r.fail("seed", "must be a whole number from 0 to 4294967295");
        } else {
            l.seed = static_cast<u32>(v->get<u64>());
        }
    }
    if (const Json* a = r.get("area", false); a != nullptr && r.ok()) {
        Reader ar(*a, path + ".area", error);
        ScatterArea area;
        const Json* from = ar.get("from", true);
        const Json* to = ar.get("to", true);
        if (ar.ok() && (!read_pair(*from, 1e8, area.from_x, area.from_z) || !read_pair(*to, 1e8, area.to_x, area.to_z))) {
            ar.fail("", "from and to must be [x, z], within 1e8 metres");
        }
        ar.finish();
        l.area = area;
    }
    if (const Json* outline = r.get("outline", false); outline != nullptr && r.ok()) {
        if (!outline->is_array() || outline->size() > k_max_scatter_outline) {
            r.fail("outline", "must be an array of at most " + std::to_string(k_max_scatter_outline) + " points");
        } else {
            for (const Json& p : *outline) {
                GroundPoint point;
                if (!read_pair(p, 1e8, point.x, point.z)) {
                    r.fail("outline", "points must be [x, z], within 1e8 metres");
                    break;
                }
                l.outline.push_back(point);
            }
        }
    }
    if (const Json* avoid = r.get("avoid", false); avoid != nullptr && r.ok()) {
        if (!avoid->is_array() || avoid->size() > k_max_scatter_avoid) {
            r.fail("avoid", "must be an array of at most " + std::to_string(k_max_scatter_avoid) + " rules");
        }
        for (usize k = 0; r.ok() && error.empty() && k < avoid->size(); ++k) {
            Reader ar((*avoid)[k], path + ".avoid[" + std::to_string(k) + "]", error);
            ScatterAvoid a;
            ar.string("layer", a.layer, true, k_max_name_bytes);
            ar.number("distance", a.distance, 0.01, k_max_scatter_avoid_distance);
            ar.finish();
            l.avoid.push_back(std::move(a));
        }
    }
    if (const Json* erase = r.get("erase", false); erase != nullptr && r.ok() && !read_dabs(*erase, l.erase)) {
        r.fail("erase", "must be an array of at most " + std::to_string(k_max_scatter_dabs) +
                            " [x, z, radius] dabs (within 1e8 metres, radius 0.1 to 256)");
    }
    if (const Json* graph = r.get("graph", false); graph != nullptr && r.ok() && !graph->is_null()) {
        ScatterGraph g;
        read_scatter_graph(*graph, path + ".graph", g, error);
        l.graph = std::move(g);
    }
    if (const Json* items = r.get("items", true); items != nullptr && r.ok()) {
        if (!items->is_array() || items->size() > k_max_scatter_items) {
            r.fail("items", "must be an array of 1 to " + std::to_string(k_max_scatter_items) + " items");
        }
        for (usize k = 0; r.ok() && error.empty() && k < items->size(); ++k) {
            const std::string at = path + ".items[" + std::to_string(k) + "]";
            Reader ir((*items)[k], at, error);
            ScatterItem item;
            std::string shape = to_string(item.shape);
            ir.string("shape", shape);
            if (ir.ok()) {
                const auto parsed = shape_from_string(shape);
                if (parsed && *parsed != Shape::decal && *parsed != Shape::cloth && *parsed != Shape::rope) {
                    item.shape = *parsed;
                } else {
                    ir.fail("shape", "must be cube, sphere, plane, mesh or kit");
                }
            }
            ir.string("mesh", item.mesh, false, k_max_mesh_path_bytes);
            ir.string("kit", item.kit, false, k_max_name_bytes);
            if (const Json* m = ir.get("material", false); m != nullptr && ir.ok()) {
                Reader mr(*m, at + ".material", error);
                mr.vec3("base_color", item.material.base_color, 0, 1);
                mr.number("roughness", item.material.roughness, 0, 1);
                mr.number("metallic", item.material.metallic, 0, 1);
                mr.vec3("emissive", item.material.emissive, 0, 1000);
                read_surface(mr, item.material.surface);
                mr.number("sway", item.material.sway, 0, 4);
                mr.number("flutter", item.material.flutter, 0, 4);
                mr.boolean("two_sided", item.material.two_sided);
                mr.boolean("casts_shadow", item.material.casts_shadow);
                read_glow(mr, item.material);
                mr.number("translucency", item.material.translucency, 0, 1);
                read_through_color(mr, item.material);
                mr.boolean("glass", item.material.glass);
                mr.number("refraction", item.material.refraction, 0, 1);
                mr.number("alpha_cutoff", item.material.alpha_cutoff, 0, 1);
                mr.number("canopy", item.material.canopy, 0, 1);
                read_season(mr, item.material.season);
                read_grime(mr, at + ".material", item.material.grime, error);
                read_maps(mr, at + ".material", item.material.maps, error);
                read_skin(mr, at + ".material", item.material.skin, error);
                read_eye(mr, at + ".material", item.material, error);
                read_hair_cards(mr, at + ".material", item.material, error);
                mr.finish();
            }
            ir.number("weight", item.weight, 1e-6, 1e6);
            if (const Json* sc = ir.get("scale", false); sc != nullptr && ir.ok()) {
                double lo = 0.0, hi = 0.0;
                if (!read_pair(*sc, 1e4, lo, hi)) {
                    ir.fail("scale", "must be [min, max]");
                } else {
                    item.scale_min = static_cast<float>(lo);
                    item.scale_max = static_cast<float>(hi);
                }
            }
            ir.number("align", item.align, 0, 1);
            ir.number("sink", item.sink, -1000, 1000);
            if (const Json* tr = ir.get("tree", false); tr != nullptr && ir.ok() && !tr->is_null()) {
                Reader tree_reader(*tr, at + ".tree", error);
                ScatterTree tree;
                tree_reader.number("trunk_radius", tree.trunk_radius, 0.01, 100);
                tree_reader.number("height", tree.height, 0.1, 1000);
                tree_reader.number("strength", tree.strength, 0, 1e9);
                if (tree_reader.get("snap", false) != nullptr) tree_reader.number("snap", tree.snap, 0, k_max_tree_snap);
                if (tree_reader.get("breaks", false) != nullptr) tree_reader.number("breaks", tree.breaks, 0, k_max_tree_snap);
                tree_reader.finish();
                item.tree = tree;
            }
            ir.finish();
            l.items.push_back(std::move(item));
        }
    }
    r.finish();
    if (error.empty()) {
        if (const auto bad = check_scatter_layer(l, graphs)) error = path + ": " + *bad;
    }
}

bool read_ground_point(const Json& json, GroundPoint& out) {
    if (!json.is_array() || json.size() != 2 || !json[0].is_number() || !json[1].is_number()) return false;
    out = {json[0].get<double>(), json[1].get<double>()};
    return true;
}

// A path step's "baked" stretches (save writes them): each {from, to, decals, layers, items}, a
// decal a line "x z yaw along across shape r g b opacity roughness softness depth seed" and an
// item a line "layer item x z scale yaw align sink"; check_recipe_step checks the ranges.
// A path step's roadside props ("props", "prop_changes"); their limits are check_recipe_step's.
void read_road_props(Reader& r, const std::string& path, RecipeStep& s, std::string& error) {
    const Json* props = r.get("props", false);
    if (props == nullptr || !r.ok()) {
        if (r.ok() && r.get("prop_changes", false) != nullptr) r.fail("prop_changes", "needs props");
        return;
    }
    if (!props->is_array() || props->size() > k_max_road_prop_rules) {
        r.fail("props", "must be an array of at most " + std::to_string(k_max_road_prop_rules) + " rules");
        return;
    }
    for (usize k = 0; k < props->size() && error.empty(); ++k) {
        Reader pr((*props)[k], path + ".props[" + std::to_string(k) + "]", error);
        RoadPropRule rule;
        pr.string("kit", rule.kit, true, 128);
        std::string placing = to_string(rule.placing), side = to_string(rule.side);
        pr.string("placing", placing, false, 16);
        pr.string("side", side, false, 16);
        if (pr.ok()) {
            if (const auto known = road_prop_placing_from_string(placing)) {
                rule.placing = *known;
            } else {
                pr.fail("placing", "must be spaced, bends, drops or guards");
            }
        }
        if (pr.ok()) {
            if (const auto known = road_prop_side_from_string(side)) {
                rule.side = *known;
            } else {
                pr.fail("side", "must be left, right, both, alternate or outside");
            }
        }
        pr.number("spacing", rule.spacing, 0.5, 1000.0);
        pr.number("offset", rule.offset, -32.0, 64.0);
        pr.number("turn", rule.turn, -7.0, 7.0);
        pr.number("start", rule.start, 0.0, 1000.0);
        pr.number("jitter", rule.jitter, 0.0, 0.45);
        i32 seed = static_cast<i32>(rule.seed);
        pr.integer("seed", seed, 0, std::numeric_limits<i32>::max());
        rule.seed = static_cast<u32>(seed);
        pr.number("speed", rule.speed, 10.0, 300.0);
        pr.number("lead", rule.lead, 0.0, 100.0);
        pr.number("drop", rule.drop, 0.25, 100.0);
        pr.number("drop_reach", rule.drop_reach, 1.0, 32.0);
        pr.boolean("wires", rule.wires);
        pr.number("wire_height", rule.wire_height, 0.5, 60.0);
        pr.number("wire_sag", rule.wire_sag, 0.0, 0.2);
        i32 wire_count = static_cast<i32>(rule.wire_count);
        pr.integer("wire_count", wire_count, 1, 6);
        rule.wire_count = static_cast<u32>(wire_count);
        pr.number("wire_spread", rule.wire_spread, 0.0, 10.0);
        pr.finish();
        s.props.push_back(std::move(rule));
    }
    if (!error.empty()) return;
    const Json* changes = r.get("prop_changes", false);
    if (changes == nullptr || !r.ok()) return;
    if (!changes->is_array() || changes->size() > k_max_road_prop_changes) {
        r.fail("prop_changes", "must be an array of at most " + std::to_string(k_max_road_prop_changes) + " changes");
        return;
    }
    for (usize k = 0; k < changes->size() && error.empty(); ++k) {
        Reader cr((*changes)[k], path + ".prop_changes[" + std::to_string(k) + "]", error);
        RoadPropChange change;
        i32 rule = 0, slot = 0;
        cr.get("rule", true);
        cr.get("slot", true);
        cr.integer("rule", rule, 0, static_cast<i32>(k_max_road_prop_rules) - 1);
        cr.integer("slot", slot, 0, std::numeric_limits<i32>::max());
        change.rule = static_cast<u32>(rule);
        change.slot = static_cast<u32>(slot);
        cr.boolean("removed", change.removed);
        cr.number("dx", change.dx, -64.0, 64.0);
        cr.number("dz", change.dz, -64.0, 64.0);
        cr.number("turn", change.turn, -7.0, 7.0);
        cr.string("kit", change.kit, false, 128);
        cr.finish();
        s.prop_changes.push_back(std::move(change));
    }
}

void read_baked(Reader& r, const std::string& path, RecipeStep& s, std::string& error) {
    const Json* baked = r.get("baked", false);
    if (baked == nullptr || !r.ok()) return;
    if (!baked->is_array() || baked->size() > k_max_baked_stretches) {
        r.fail("baked", "must be an array of at most " + std::to_string(k_max_baked_stretches) + " stretches");
        return;
    }
    for (usize k = 0; k < baked->size() && error.empty(); ++k) {
        const std::string at = path + ".baked[" + std::to_string(k) + "]";
        Reader br((*baked)[k], at, error);
        BakedStretch b;
        br.get("from", true);
        br.get("to", true);
        br.number("from", b.from, 0.0, k_max_recipe_path_length);
        br.number("to", b.to, 0.0, k_max_recipe_path_length);
        if (const Json* decals = br.get("decals", false); decals != nullptr && br.ok()) {
            if (!decals->is_array() || decals->size() > k_max_baked_decals) {
                br.fail("decals", "must be an array of at most " + std::to_string(k_max_baked_decals) + " decals");
            } else {
                b.decals.reserve(decals->size());
                for (usize i = 0; i < decals->size() && br.ok(); ++i) {
                    const Json& line = (*decals)[i];
                    double d[14];
                    if (!line.is_string() || !read_numbers(line.get_ref<const std::string&>(), d, 14) || !whole_u32(d[5]) ||
                        !whole_u32(d[13])) {
                        br.fail("decals[" + std::to_string(i) + "]",
                                "must be \"x z yaw along across shape r g b opacity roughness softness depth seed\"");
                        break;
                    }
                    BakedDecal o;
                    o.x = d[0];
                    o.z = d[1];
                    o.yaw = static_cast<float>(d[2]);
                    o.along = static_cast<float>(d[3]);
                    o.across = static_cast<float>(d[4]);
                    o.shape = static_cast<u32>(d[5]);
                    o.color = {static_cast<float>(d[6]), static_cast<float>(d[7]), static_cast<float>(d[8])};
                    o.opacity = static_cast<float>(d[9]);
                    o.roughness = static_cast<float>(d[10]);
                    o.softness = static_cast<float>(d[11]);
                    o.depth = static_cast<float>(d[12]);
                    o.seed = static_cast<u32>(d[13]);
                    b.decals.push_back(o);
                }
            }
        }
        if (const Json* layers = br.get("layers", false); layers != nullptr && br.ok()) {
            if (!layers->is_array() || layers->size() > k_max_baked_layers) {
                br.fail("layers", "must be an array of at most " + std::to_string(k_max_baked_layers) + " names");
            } else {
                for (const Json& l : *layers) {
                    if (!l.is_string()) {
                        br.fail("layers", "must be names");
                        break;
                    }
                    b.layers.push_back(l.get<std::string>());
                }
            }
        }
        if (const Json* items = br.get("items", false); items != nullptr && br.ok()) {
            if (!items->is_array() || items->size() > k_max_baked_items) {
                br.fail("items", "must be an array of at most " + std::to_string(k_max_baked_items) + " items");
            } else {
                b.items.reserve(items->size());
                for (usize i = 0; i < items->size() && br.ok(); ++i) {
                    const Json& line = (*items)[i];
                    double d[8];
                    if (!line.is_string() || !read_numbers(line.get_ref<const std::string&>(), d, 8) || !whole_u32(d[0]) ||
                        !whole_u32(d[1])) {
                        br.fail("items[" + std::to_string(i) + "]", "must be \"layer item x z scale yaw align sink\"");
                        break;
                    }
                    BakedItem o;
                    o.layer = static_cast<u32>(d[0]);
                    o.item = static_cast<u32>(d[1]);
                    o.x = d[2];
                    o.z = d[3];
                    o.scale = static_cast<float>(d[4]);
                    o.yaw = static_cast<float>(d[5]);
                    o.align = static_cast<float>(d[6]);
                    o.sink = static_cast<float>(d[7]);
                    b.items.push_back(o);
                }
            }
        }
        br.finish();
        s.baked.edit().push_back(std::move(b));
    }
}

void read_recipe(Reader& root, GroundRecipe& out, std::string& error) {
    const Json* steps = root.get("ground_recipe", false);
    if (steps == nullptr || !root.ok()) return;
    if (!steps->is_array() || steps->size() > k_max_recipe_steps) {
        root.fail("ground_recipe", "must be an array of at most " + std::to_string(k_max_recipe_steps) + " steps");
        return;
    }
    for (usize i = 0; i < steps->size() && error.empty(); ++i) {
        const std::string path = "ground_recipe[" + std::to_string(i) + "]";
        Reader r((*steps)[i], path, error);
        RecipeStep s;
        std::string kind;
        r.string("kind", kind, true, 16);
        if (!r.ok()) return;
        const std::optional<RecipeStepKind> known = recipe_step_kind_of(kind);
        if (!known) {
            r.fail("kind", "must be import, stamp, noise, terrace, raise, flatten, river, path or erode");
            return;
        }
        s.kind = *known;
        r.string("name", s.name, false, 128);
        r.boolean("enabled", s.enabled);
        r.number("strength", s.strength, 0.0, 1.0);
        r.number("falloff", s.falloff, 0.0, k_max_recipe_falloff);
        if (const Json* outline = r.get("outline", false); outline != nullptr && r.ok()) {
            if (!outline->is_array() || outline->size() > k_max_recipe_outline) {
                r.fail("outline", "must be an array of at most " + std::to_string(k_max_recipe_outline) + " points");
                return;
            }
            for (const Json& p : *outline) {
                GroundPoint point;
                if (!read_ground_point(p, point)) {
                    r.fail("outline", "points must be [x, z]");
                    return;
                }
                s.outline.push_back(point);
            }
        }
        const auto point = [&](const char* key, GroundPoint& to) {
            if (const Json* p = r.get(key, true); p != nullptr && r.ok() && !read_ground_point(*p, to)) {
                r.fail(key, "must be [x, z]");
            }
        };
        switch (s.kind) {
        case RecipeStepKind::import:
        case RecipeStepKind::stamp:
            r.string("file", s.file, true, 1024);
            point("from", s.from);
            point("to", s.to);
            r.number("low", s.low, -10000.0, 10000.0);
            r.number("high", s.high, -10000.0, 10000.0);
            {
                std::string mark;
                r.string("made_with", mark, false, 16);
                if (r.ok() && !mark.empty()) {
                    u64 value = 0;
                    bool hex = mark.size() == 16;
                    for (const char c : mark) {
                        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
                        hex = hex && digit >= 0;
                        value = value * 16 + static_cast<u64>(digit >= 0 ? digit : 0);
                    }
                    if (!hex) {
                        r.fail("made_with", "must be 16 hex digits (the editor writes it)");
                    } else {
                        s.made_with = value;
                    }
                }
            }
            break;
        case RecipeStepKind::noise: {
            i32 octaves = static_cast<i32>(s.octaves), seed = static_cast<i32>(s.seed);
            r.number("amount", s.amount, -10000.0, 10000.0);
            r.number("wavelength", s.wavelength, 0.5, k_max_recipe_wavelength);
            r.integer("octaves", octaves, 1, static_cast<i32>(k_max_recipe_octaves));
            r.integer("seed", seed, 0, 2147483647);
            r.boolean("ridged", s.ridged);
            s.octaves = static_cast<u32>(octaves);
            s.seed = static_cast<u32>(seed);
            break;
        }
        case RecipeStepKind::terrace:
            r.number("amount", s.amount, 0.05, 10000.0);
            r.number("sharpness", s.sharpness, 0.0, 1.0);
            break;
        case RecipeStepKind::raise:
            r.number("amount", s.amount, -10000.0, 10000.0);
            break;
        case RecipeStepKind::flatten:
            r.number("height", s.height, -10000.0, 10000.0);
            break;
        case RecipeStepKind::river:
        case RecipeStepKind::path: {
            if (s.kind == RecipeStepKind::path) s.amount = 0.1f; // (a grade of 1 in 10 unless given)
            if (s.kind == RecipeStepKind::river) {
                i32 seed = static_cast<i32>(s.seed);
                r.integer("seed", seed, 0, 2147483647);
                s.seed = static_cast<u32>(seed);
                r.boolean("water", s.water);
            }
            r.number("amount", s.amount, -10000.0, 10000.0);
            if (s.kind == RecipeStepKind::path) {
                std::string surface = path_surface_name(s.surface);
                r.string("surface", surface, false, 16);
                if (!r.ok()) return;
                const std::optional<PathSurface> known_surface = path_surface_of(surface);
                if (!known_surface) {
                    r.fail("surface", "must be plain, trail or road");
                    return;
                }
                s.surface = *known_surface;
                i32 layer = static_cast<i32>(s.layer);
                r.integer("layer", layer, 0, 7);
                s.layer = static_cast<u32>(layer);
                r.number("edge", s.edge, 0.0, k_max_path_edge);
                r.number("dip", s.dip, 0.0, k_max_path_dip);
                r.number("wear", s.wear, 0.0, 1.0);
                if (const Json* pictures = r.get("wear_pictures", false); pictures != nullptr && r.ok()) {
                    if (!pictures->is_array() || pictures->size() > k_max_wear_pictures) {
                        r.fail("wear_pictures", "must be an array of at most " + std::to_string(k_max_wear_pictures) + " pictures");
                        return;
                    }
                    for (usize k = 0; k < pictures->size() && error.empty(); ++k) {
                        const std::string at = path + ".wear_pictures[" + std::to_string(k) + "]";
                        Reader wr((*pictures)[k], at, error);
                        WearPicture w;
                        wr.number("size", w.size, 0.1, 16.0);
                        wr.number("aspect", w.aspect, 0.1, 10.0);
                        wr.number("spread", w.spread, 0.0, 0.9);
                        wr.number("every", w.every, 1.0, 1000.0);
                        wr.number("turn", w.turn, 0.0, 1.0);
                        wr.number("depth", w.depth, 0.0, 2.0);
                        wr.string("height_map", w.height_map, false, k_max_mesh_path_bytes);
                        wr.number("height_surface", w.height_surface, 0.01, 1.0);
                        wr.vec3("color", w.color, 0, 1);
                        wr.number("roughness", w.roughness, 0.0, 1.0);
                        wr.number("opacity", w.opacity, 0.0, 1.0);
                        read_maps(wr, at, w.maps, error);
                        wr.finish();
                        if (!error.empty()) return;
                        s.wear_pictures.push_back(std::move(w));
                    }
                }
                if (const Json* road = r.get("road", false); road != nullptr && r.ok()) {
                    Reader rr(*road, path + ".road", error);
                    rr.vec3("color", s.road_color, 0, 1);
                    rr.number("roughness", s.road_roughness, 0.0, 1.0);
                    rr.number("tiling", s.road_tiling, k_min_road_tiling, k_max_road_tiling);
                    rr.number("soft_edge", s.road_soft_edge, 0.0, 1.0);
                    rr.number("puddles", s.road_puddles, 0.0, k_max_road_puddles);
                    rr.number("snow_tracks", s.road_snow_tracks, 0.0, 1.0);
                    rr.number("dry_roughness", s.road_dry_roughness, 0.0, 1.0);
                    std::string image = road_image_kind_name(s.road_image), way = road_image_way_name(s.road_image_way);
                    rr.string("image", image, false, 16);
                    rr.string("image_way", way, false, 16);
                    rr.boolean("image_flipped", s.road_image_flipped);
                    rr.number("image_length", s.road_image_length, 0.0, k_max_road_image_length);
                    rr.boolean("clear_crossings", s.road_clear_crossings);
                    if (error.empty()) {
                        const std::optional<RoadImageKind> shows = road_image_kind_of(image);
                        const std::optional<RoadImageWay> runs = road_image_way_of(way);
                        if (!shows) rr.fail("image", "must be auto, tile, whole or half");
                        else if (!runs) rr.fail("image_way", "must be auto, up or right");
                        else s.road_image = *shows, s.road_image_way = *runs;
                    }
                    read_maps(rr, path + ".road", s.road_maps, error);
                    rr.finish();
                    if (!error.empty()) return;
                }
            }
            const Json* points = r.get("path", true);
            if (points == nullptr || !r.ok()) return;
            if (!points->is_array() || points->size() > k_max_recipe_path) {
                r.fail("path", "must be an array of at most " + std::to_string(k_max_recipe_path) + " points");
                return;
            }
            for (usize k = 0; k < points->size() && error.empty(); ++k) {
                Reader pr((*points)[k], path + ".path[" + std::to_string(k) + "]", error);
                RecipePathPoint along;
                pr.get("x", true);
                pr.get("z", true);
                pr.number("x", along.x, -k_world_reach, k_world_reach);
                pr.number("z", along.z, -k_world_reach, k_world_reach);
                pr.number("width", along.width, 0.5, k_max_recipe_path_width);
                pr.finish();
                s.path.push_back(along);
            }
            if (!error.empty()) return;
            if (s.kind == RecipeStepKind::path) read_road_props(r, path, s, error);
            if (!error.empty()) return;
            if (s.kind == RecipeStepKind::path) read_baked(r, path, s, error);
            if (!error.empty()) return;
            break;
        }
        case RecipeStepKind::erode: {
            i32 seed = static_cast<i32>(s.seed);
            r.number("amount", s.amount, 0.05, 4.0);
            r.integer("seed", seed, 0, 2147483647);
            s.seed = static_cast<u32>(seed);
            break;
        }
        }
        r.finish();
        if (error.empty()) {
            if (const auto bad = check_recipe_step(s)) error = path + ": " + *bad;
        }
        if (error.empty()) out.steps.push_back(std::move(s));
    }
}

// The library of scatter graphs ("scatter_graphs"), checked together (calls name graphs of it).
void read_scatter_graphs(Reader& root, std::vector<ScatterSubgraph>& out, std::string& error) {
    const Json* graphs = root.get("scatter_graphs", false);
    if (graphs == nullptr || !root.ok()) return;
    if (!graphs->is_array() || graphs->size() > k_max_scatter_subgraphs) {
        root.fail("scatter_graphs", "must be an array of at most " + std::to_string(k_max_scatter_subgraphs) + " graphs");
        return;
    }
    for (usize i = 0; i < graphs->size() && error.empty(); ++i) {
        const std::string path = "scatter_graphs[" + std::to_string(i) + "]";
        Reader r((*graphs)[i], path, error);
        ScatterSubgraph g;
        r.string("name", g.name, true, k_max_name_bytes);
        if (const Json* graph = r.get("graph", true); graph != nullptr && r.ok()) {
            read_scatter_graph(*graph, path + ".graph", g.graph, error);
        }
        r.finish();
        if (error.empty()) out.push_back(std::move(g));
    }
    if (error.empty()) {
        if (const auto bad = check_scatter_subgraphs(out)) error = "scatter_graphs: " + *bad;
    }
}

// After read_kits and read_scatter_graphs: a kit item names one of `kits`, a subgraph node one of `graphs`.
void read_scatter(Reader& root, const std::vector<Kit>& kits, std::span<const ScatterSubgraph> graphs,
                  std::vector<ScatterLayer>& out, std::string& error) {
    const Json* layers = root.get("scatter", false);
    if (layers == nullptr || !root.ok()) return;
    if (!layers->is_array() || layers->size() > k_max_scatter_layers) {
        root.fail("scatter", "must be an array of at most " + std::to_string(k_max_scatter_layers) + " layers");
        return;
    }
    for (usize i = 0; i < layers->size() && error.empty(); ++i) {
        const std::string path = "scatter[" + std::to_string(i) + "]";
        ScatterLayer layer;
        read_scatter_layer((*layers)[i], path, layer, graphs, error);
        if (error.empty() &&
            std::any_of(out.begin(), out.end(), [&](const ScatterLayer& l) { return l.name == layer.name; })) {
            error = path + ".name \"" + layer.name + "\" is used twice";
        }
        for (usize k = 0; error.empty() && k < layer.items.size(); ++k) {
            const ScatterItem& item = layer.items[k];
            if (item.shape == Shape::kit &&
                std::none_of(kits.begin(), kits.end(), [&](const Kit& kit) { return kit.name == item.kit; })) {
                error = path + ".items[" + std::to_string(k) + "].kit \"" + item.kit + "\" is not one of the kits";
            }
        }
        if (error.empty()) out.push_back(std::move(layer));
    }
    if (error.empty()) {
        if (const auto bad = check_scatter_layers(out, graphs)) error = "scatter: " + *bad;
    }
}

// Calls `take` with each entity of the "entities" array, read strictly;
// `take` returns an error to stop.
template <typename Take>
void read_entities(Reader& root, std::string& error, Take take) {
    const Json* entities = root.get("entities", false);
    if (entities == nullptr || !root.ok()) {
        return;
    }
    if (!entities->is_array()) {
        root.fail("entities", "must be an array");
        return;
    }
    for (usize i = 0; i < entities->size() && error.empty(); ++i) {
        const std::string path = "entities[" + std::to_string(i) + "]";
        Entity entity;
        read_entity((*entities)[i], path, entity, error);
        // (A prefab's part has a key for an id, which another entity's id may be.)
        for (const RopeTie* tie : {&entity.rope.tie_start, &entity.rope.tie_end}) {
            if (error.empty() && tie->to != 0 && tie->to == entity.id) error = path + ".rope: an end must not be tied to the rope itself";
        }
        if (error.empty()) {
            error = take(path, std::move(entity));
        }
    }
}

} // namespace

std::string save_ground_recipe(const GroundRecipe& recipe, bool baked) { return recipe_json(recipe, baked).dump(2) + "\n"; }

std::optional<LoadError> load_ground_recipe(std::string_view text, GroundRecipe& out) {
    Json json;
    if (auto bad = parse(text, json)) {
        return bad;
    }
    std::string error;
    const Json wrapped = {{"ground_recipe", std::move(json)}};
    Reader root(wrapped, "", error);
    GroundRecipe recipe;
    read_recipe(root, recipe, error);
    if (!error.empty()) {
        return LoadError{error};
    }
    out = std::move(recipe);
    return std::nullopt;
}

std::string save_cutscene(const Cutscene& cutscene) { return cutscene_json(cutscene).dump(2) + "\n"; }

std::optional<LoadError> load_cutscene(std::string_view text, Cutscene& out) {
    Json json;
    if (auto bad = parse(text, json)) {
        return bad;
    }
    std::string error;
    Reader r(json, "", error);
    Cutscene c;
    read_one_cutscene(r, c, error);
    r.finish();
    if (!error.empty()) {
        return LoadError{error};
    }
    out = std::move(c);
    return std::nullopt;
}

std::optional<LoadError> load_scene(std::string_view text, Scene& out) {
    Json json;
    if (auto bad = parse(text, json)) {
        return bad;
    }
    std::string error;
    Reader root(json, "", error);
    read_header(root, k_format, "scenes");
    u64 next_id = 1;
    root.id("next_id", next_id, false, k_max_entity_id + 1); // one past the last id

    Scene scene;
    if (const Json* lighting = root.get("lighting", false); lighting != nullptr && root.ok()) {
        read_lighting(*lighting, scene.lighting, error);
    }
    if (const Json* weather = root.get("weather", false); weather != nullptr && root.ok()) {
        read_weather(*weather, scene.weather, error);
    }
    if (const Json* clock = root.get("clock", false); clock != nullptr && root.ok()) {
        read_clock(*clock, scene.clock, error);
    }
    if (const Json* start = root.get("player_start", false); start != nullptr && root.ok()) {
        read_player_start(*start, scene.player_start, error);
    }
    if (const Json* fall = root.get("fall_limit", false); fall != nullptr && root.ok()) {
        read_fall_limit(*fall, scene.fall_limit, error);
    }
    read_destruction(root, scene.destruction, error);
    read_run(root, scene.run, error);
    read_game(root, scene.game_rules, error);
    read_key_binds(root, scene.key_binds, error);
    read_languages(root, scene.languages, error);
    read_ui_fonts(root, scene.ui_fonts, error);
    read_camera_rigs(root, scene.camera_rigs, error);
    read_triggers(root, scene.triggers, error);
    read_uses(root, scene.uses, error);
    read_nav_links(root, scene.nav_links, error);
    std::vector<CharacterAnimations> animated;
    read_character_animations(root, animated, error);
    if (!animated.empty()) scene.set_character_animations(std::move(animated));
    read_kits(root, scene.kits, error);
    read_prefabs(root, scene.prefabs, error);
    read_scatter_graphs(root, scene.scatter_graphs, error);
    read_scatter(root, scene.kits, scene.scatter_graphs, scene.scatter, error);
    read_recipe(root, scene.recipe, error);
    read_water(root, scene.water, error);
    read_people(root, scene.places, scene.person_looks, scene.routines, scene.people, scene.next_person_id, error);
    read_behaviours(root, scene.behaviours, scene.people, error);
    read_routes(root, scene.routes, error);
    read_particle_looks(root, scene.particle_looks, error);
    read_effects(root, scene.effects, error);
    read_cutscenes(root, scene.cutscenes, error);
    read_sound_emitters(root, scene.sound_emitters, error);
    read_reverb_zones(root, scene.reverb_zones, error);
    read_look_zones(root, scene.look_zones, error);
    read_building_sets(root, scene.building_sets, error);
    read_buildings(root, scene.buildings, error);
    read_models(root, scene.models, error);
    read_weather_zones(root, scene.weather_zones, error);
    root.boolean("weather_everywhere", scene.weather_everywhere);
    root.number("weather_on_lens", scene.weather_on_lens, 0, 1);
    root.number("icicles", scene.icicles, 0, 1);
    if (const Json* terrain = root.get("terrain", false); terrain != nullptr && root.ok()) {
        read_terrain(*terrain, scene.terrain, error);
    }
    read_entities(root, error, [&](const std::string& path, Entity entity) -> std::string {
        if (scene.find(entity.id) != nullptr) {
            return path + ".id " + std::to_string(entity.id) + " is used twice";
        }
        if (entity.shape == Shape::kit && scene.find_kit(entity.kit) == nullptr) {
            return path + ".kit \"" + entity.kit + "\" is not one of the scene's kits";
        }
        scene.add(std::move(entity));
        return {};
    });
    if (const Json* damage = root.get("damage", false); damage != nullptr && root.ok() && error.empty()) {
        if (!damage->is_array()) {
            root.fail("damage", "must be an array of cells");
        }
        for (usize i = 0; root.ok() && error.empty() && i < damage->size(); ++i) {
            const std::string path = "damage[" + std::to_string(i) + "]";
            Reader dr((*damage)[i], path, error);
            std::optional<CellCoord> cell;
            if (const Json* c = dr.get("cell", true); c != nullptr && dr.ok()) {
                cell = read_cell(*c);
                if (!cell) dr.fail("cell", "must be [x, z], whole numbers");
            }
            CellDamage d;
            if (cell) {
                if (scene.damage_in(*cell) != nullptr) dr.fail("cell", "is listed twice");
                read_damage(dr, path + ".", *cell, d, error);
            }
            dr.finish();
            if (error.empty() && cell) scene.set_damage(*cell, std::move(d));
        }
    }
    root.finish();
    if (!error.empty()) {
        return LoadError{std::move(error)};
    }
    // A hand-edited next_id that is too low must not hand out used ids.
    scene.reserve_ids_below(next_id);
    out = std::move(scene);
    return std::nullopt;
}

// --- Worlds -----------------------------------------------------------------------

namespace {

constexpr const char* k_world_format = "giant-world";
constexpr const char* k_mod_world_format = "giant-mod-world";
constexpr const char* k_cell_format = "giant-cell";

Json cell_json(CellCoord c) { return Json::array({c.x, c.z}); }


} // namespace

std::string cell_file_name(CellCoord cell) {
    return std::to_string(cell.x) + "_" + std::to_string(cell.z) + ".cell.json";
}

std::string save_mod_world(const ModWorld& world) {
    Json out;
    out["format"] = k_mod_world_format;
    out["version"] = k_version;
    write_people(out, world.places, world.person_looks, world.routines, {}, 1);
    if (!world.people.empty()) {
        Json people = people_json(world.people, 1);
        people.erase("next_id"); // (theirs are numbers in the mod, not ids: none is ever made here)
        out["people"] = std::move(people);
    }
    if (!world.behaviours.empty()) {
        out["behaviours"] = behaviours_json(world.behaviours);
    }
    if (!world.kits.empty()) {
        out["kits"] = kits_json(world.kits);
    }
    return out.dump(2) + "\n";
}

std::optional<LoadError> load_mod_world(std::string_view text, ModWorld& out) {
    Json json;
    if (auto bad = parse(text, json)) {
        return bad;
    }
    std::string error;
    Reader root(json, "", error);
    read_header(root, k_mod_world_format, "mod worlds");
    ModWorld world;
    std::vector<Person> nobody;
    PersonId next_person_id = 1;
    read_people(root, world.places, world.person_looks, world.routines, world.people, next_person_id, error, PeopleRead::mod);
    read_behaviours(root, world.behaviours, nobody, error);
    read_kits(root, world.kits, error);
    root.finish();
    if (error.empty()) {
        if (const auto wrong = check_mod_files(world)) {
            error = *wrong;
        }
    }
    if (!error.empty()) {
        return LoadError{error};
    }
    out = std::move(world);
    return std::nullopt;
}

std::string save_world_index(const WorldIndex& world) {
    Json out;
    out["format"] = k_world_format;
    out["version"] = k_version;
    out["next_id"] = world.next_id;
    out["lighting"] = lighting_json(world.lighting);
    if (!world.kits.empty()) {
        out["kits"] = kits_json(world.kits);
    }
    if (!world.prefabs.empty()) out["prefabs"] = prefabs_json(world.prefabs);
    if (!world.scatter.empty()) {
        out["scatter"] = scatter_json(world.scatter);
    }
    if (!world.scatter_graphs.empty()) {
        out["scatter_graphs"] = scatter_graphs_json(world.scatter_graphs);
    }
    if (!world.recipe.steps.empty()) {
        out["ground_recipe"] = recipe_json(world.recipe);
    }
    if (world.weather) {
        out["weather"] = weather_json(*world.weather);
    }
    if (!(world.clock == Clock{})) {
        out["clock"] = clock_json(world.clock);
    }
    if (world.player_start) {
        out["player_start"] = player_start_json(*world.player_start);
    }
    if (world.fall_limit) out["fall_limit"] = fall_limit_json(*world.fall_limit);
    if (!(world.destruction == Destruction{})) out["destruction"] = destruction_json(world.destruction);
    if (!(world.run == RunSettings{})) out["run"] = run_json(world.run);
    if (!(world.game_rules == GameRules{})) out["game"] = game_json(world.game_rules);
    if (!world.languages.empty()) out["languages"] = languages_json(world.languages);
    if (!world.ui_fonts.empty()) out["ui_fonts"] = ui_fonts_json(world.ui_fonts);
    if (!world.camera_rigs.empty()) out["camera_rigs"] = camera_rigs_json(world.camera_rigs);
    if (!world.triggers.empty()) out["triggers"] = triggers_json(world.triggers);
    if (!world.uses.empty()) out["uses"] = uses_json(world.uses);
    if (!world.nav_links.empty()) out["nav_links"] = nav_links_json(world.nav_links);
    if (!world.key_binds.empty()) {
        out["key_binds"] = key_binds_json(world.key_binds);
    }
    if (!world.character_animations.empty()) {
        out["character_animations"] = character_animations_json(world.character_animations);
    }
    if (!world.water.empty()) {
        out["water"] = water_json(world.water);
    }
    write_people(out, world.places, world.person_looks, world.routines, world.people, world.next_person_id);
    if (!world.behaviours.empty()) out["behaviours"] = behaviours_json(world.behaviours);
    write_routes(out, world.routes);
    if (!world.particle_looks.empty()) {
        out["particle_looks"] = particle_looks_json(world.particle_looks);
    }
    if (!world.effects.empty()) {
        out["effects"] = effects_json(world.effects);
    }
    if (!world.cutscenes.empty()) out["cutscenes"] = cutscenes_json(world.cutscenes);
    if (!world.sound_emitters.empty()) out["sound_emitters"] = sound_emitters_json(world.sound_emitters);
    if (!world.reverb_zones.empty()) out["reverb_zones"] = reverb_zones_json(world.reverb_zones);
    if (!world.look_zones.empty()) out["look_zones"] = look_zones_json(world.look_zones);
    if (!world.building_sets.empty()) out["building_sets"] = building_sets_json(world.building_sets);
    if (!world.buildings.empty()) out["buildings"] = buildings_json(world.buildings);
    if (!world.models.empty()) out["models"] = models_json(world.models);
    if (!world.weather_zones.empty()) out["weather_zones"] = weather_zones_json(world.weather_zones);
    if (world.weather_everywhere) out["weather_everywhere"] = true;
    if (world.weather_on_lens != 0.0f) out["weather_on_lens"] = world.weather_on_lens;
    if (world.icicles != 1.0f) out["icicles"] = world.icicles;
    std::vector<std::string> meshes = world.meshes;
    std::sort(meshes.begin(), meshes.end());
    meshes.erase(std::unique(meshes.begin(), meshes.end()), meshes.end());
    out["meshes"] = meshes;
    std::vector<CellCoord> cells = world.cells;
    const auto by_zx = [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; };
    std::sort(cells.begin(), cells.end(), by_zx);
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
    Json list = Json::array();
    for (const CellCoord c : cells) {
        list.push_back(cell_json(c));
    }
    out["cells"] = std::move(list);
    std::vector<CellCoord> ground = world.terrain_cells;
    std::sort(ground.begin(), ground.end(), by_zx);
    ground.erase(std::unique(ground.begin(), ground.end()), ground.end());
    const auto sorted_list = [&](std::vector<CellCoord> owed) {
        std::sort(owed.begin(), owed.end(), by_zx);
        owed.erase(std::unique(owed.begin(), owed.end()), owed.end());
        Json array = Json::array();
        for (const CellCoord c : owed) array.push_back(cell_json(c));
        return array;
    };
    if (!ground.empty() || world.terrain_samples != k_default_terrain_samples ||
        !(world.terrain_material == TerrainMaterial{}) || !world.far_owed.empty() || !world.far_owed_2.empty()) {
        Json tiles = Json::array();
        for (const CellCoord c : ground) {
            tiles.push_back(cell_json(c));
        }
        out["terrain"] = {{"samples", world.terrain_samples},
                          {"material", terrain_material_json(world.terrain_material)},
                          {"cells", std::move(tiles)}};
        if (!world.far_owed.empty()) out["terrain"]["far_owed"] = sorted_list(world.far_owed);
        if (!world.far_owed_2.empty()) out["terrain"]["far_owed_2"] = sorted_list(world.far_owed_2);
    }
    if (!world.seen_far.empty()) {
        std::vector<WorldIndex::SeenFar> seen = world.seen_far;
        std::sort(seen.begin(), seen.end(), [&](const WorldIndex::SeenFar& a, const WorldIndex::SeenFar& b) { return by_zx(a.cell, b.cell); });
        Json array = Json::array();
        for (const WorldIndex::SeenFar& s : seen) array.push_back({s.cell.x, s.cell.z, s.metres});
        out["seen_far"] = std::move(array);
    }
    return out.dump(2) + "\n";
}

std::optional<LoadError> load_world_index(std::string_view text, WorldIndex& out) {
    Json json;
    if (auto bad = parse(text, json)) {
        return bad;
    }
    std::string error;
    Reader root(json, "", error);
    read_header(root, k_world_format, "worlds");
    WorldIndex world;
    root.id("next_id", world.next_id, false, k_max_entity_id + 1);
    if (const Json* lighting = root.get("lighting", false); lighting != nullptr && root.ok()) {
        read_lighting(*lighting, world.lighting, error);
    }
    if (const Json* weather = root.get("weather", false); weather != nullptr && root.ok()) {
        read_weather(*weather, world.weather, error);
    }
    if (const Json* clock = root.get("clock", false); clock != nullptr && root.ok()) {
        read_clock(*clock, world.clock, error);
    }
    if (const Json* start = root.get("player_start", false); start != nullptr && root.ok()) {
        read_player_start(*start, world.player_start, error);
    }
    if (const Json* fall = root.get("fall_limit", false); fall != nullptr && root.ok()) {
        read_fall_limit(*fall, world.fall_limit, error);
    }
    read_destruction(root, world.destruction, error);
    read_run(root, world.run, error);
    read_game(root, world.game_rules, error);
    read_key_binds(root, world.key_binds, error);
    read_languages(root, world.languages, error);
    read_ui_fonts(root, world.ui_fonts, error);
    read_camera_rigs(root, world.camera_rigs, error);
    read_triggers(root, world.triggers, error);
    read_uses(root, world.uses, error);
    read_nav_links(root, world.nav_links, error);
    read_character_animations(root, world.character_animations, error);
    read_kits(root, world.kits, error);
    read_prefabs(root, world.prefabs, error);
    read_scatter_graphs(root, world.scatter_graphs, error);
    read_scatter(root, world.kits, world.scatter_graphs, world.scatter, error);
    read_recipe(root, world.recipe, error);
    read_water(root, world.water, error);
    read_people(root, world.places, world.person_looks, world.routines, world.people, world.next_person_id, error);
    read_behaviours(root, world.behaviours, world.people, error);
    read_routes(root, world.routes, error);
    read_particle_looks(root, world.particle_looks, error);
    read_effects(root, world.effects, error);
    read_cutscenes(root, world.cutscenes, error);
    read_sound_emitters(root, world.sound_emitters, error);
    read_reverb_zones(root, world.reverb_zones, error);
    read_look_zones(root, world.look_zones, error);
    read_building_sets(root, world.building_sets, error);
    read_buildings(root, world.buildings, error);
    read_models(root, world.models, error);
    read_weather_zones(root, world.weather_zones, error);
    root.boolean("weather_everywhere", world.weather_everywhere);
    root.number("weather_on_lens", world.weather_on_lens, 0, 1);
    root.number("icicles", world.icicles, 0, 1);
    if (const Json* meshes = root.get("meshes", false); meshes != nullptr && root.ok()) {
        if (!meshes->is_array()) {
            root.fail("meshes", "must be an array of paths");
        }
        for (usize i = 0; root.ok() && i < meshes->size(); ++i) {
            const Json& m = (*meshes)[i];
            if (!m.is_string() || m.get_ref<const std::string&>().empty() ||
                m.get_ref<const std::string&>().size() > k_max_mesh_path_bytes) {
                root.fail("meshes[" + std::to_string(i) + "]", "must be a path of 1 to " +
                                                                  std::to_string(k_max_mesh_path_bytes) + " bytes");
            } else {
                world.meshes.push_back(m.get<std::string>());
            }
        }
    }
    if (const Json* cells = root.get("cells", true); cells != nullptr && root.ok()) {
        if (!cells->is_array()) {
            root.fail("cells", "must be an array of [x, z] cells");
        }
        std::unordered_map<CellCoord, bool, CellCoordHash> seen;
        for (usize i = 0; root.ok() && i < cells->size(); ++i) {
            const std::string key = "cells[" + std::to_string(i) + "]";
            const auto c = read_cell((*cells)[i]);
            if (!c) {
                root.fail(key, "must be [x, z], two whole numbers");
            } else if (!seen.emplace(*c, true).second) {
                root.fail(key, "is listed twice");
            } else {
                world.cells.push_back(*c);
            }
        }
    }
    if (const Json* terrain = root.get("terrain", false); terrain != nullptr && root.ok()) {
        Reader tr(*terrain, "terrain", error);
        read_terrain_settings(tr, "terrain", world.terrain_samples, world.terrain_material, error);
        std::unordered_map<CellCoord, bool, CellCoordHash> listed;
        for (const CellCoord c : world.cells) listed.emplace(c, true);
        if (const Json* cells = tr.get("cells", false); cells != nullptr && tr.ok()) {
            if (!cells->is_array()) {
                tr.fail("cells", "must be an array of [x, z] cells");
            }
            std::unordered_map<CellCoord, bool, CellCoordHash> seen;
            for (usize i = 0; tr.ok() && i < cells->size(); ++i) {
                const std::string key = "cells[" + std::to_string(i) + "]";
                const auto c = read_cell((*cells)[i]);
                if (!c) {
                    tr.fail(key, "must be [x, z], two whole numbers");
                } else if (!seen.emplace(*c, true).second) {
                    tr.fail(key, "is listed twice");
                } else if (!listed.contains(*c)) {
                    tr.fail(key, "is not in the world's cells (a cell with ground has a file)");
                } else {
                    world.terrain_cells.push_back(*c);
                }
            }
        }
        for (const auto& [key, list] : {std::pair<const char*, std::vector<CellCoord>*>{"far_owed", &world.far_owed},
                                        {"far_owed_2", &world.far_owed_2}}) {
            const Json* owed = tr.get(key, false);
            if (owed == nullptr || !tr.ok()) continue;
            if (!owed->is_array()) {
                tr.fail(key, "must be an array of [x, z] cells");
                continue;
            }
            for (usize i = 0; tr.ok() && i < owed->size(); ++i) {
                const auto c = read_cell((*owed)[i]);
                if (!c) {
                    tr.fail(std::string(key) + "[" + std::to_string(i) + "]", "must be [x, z], two whole numbers");
                } else {
                    list->push_back(*c);
                }
            }
        }
        tr.finish();
    }
    if (const Json* seen_far = root.get("seen_far", false); seen_far != nullptr && root.ok()) {
        if (!seen_far->is_array()) root.fail("seen_far", "must be an array of [x, z, metres]");
        std::unordered_map<CellCoord, bool, CellCoordHash> listed;
        for (const CellCoord c : world.cells) listed.emplace(c, false);
        for (usize i = 0; root.ok() && i < seen_far->size(); ++i) {
            const std::string key = "seen_far[" + std::to_string(i) + "]";
            const Json& entry = (*seen_far)[i];
            const bool shaped = entry.is_array() && entry.size() == 3 && entry[2].is_number();
            const auto c = shaped ? read_cell(Json::array({entry[0], entry[1]})) : std::nullopt;
            // (As the float kept: one too small to be one would be written back as 0.)
            const float metres = shaped ? static_cast<float>(entry[2].get<double>()) : 0.0f;
            if (!c || !(metres > 0.0f) || !(metres <= k_max_seen_far)) {
                root.fail(key, "must be [x, z, metres]: a cell and over 0 to " + std::to_string(static_cast<int>(k_max_seen_far)) + " metres");
            } else if (const auto at = listed.find(*c); at == listed.end()) {
                root.fail(key, "is not in the world's cells");
            } else if (at->second) {
                root.fail(key, "is listed twice");
            } else {
                at->second = true;
                world.seen_far.push_back({*c, metres});
            }
        }
    }
    root.finish();
    if (!error.empty()) {
        return LoadError{std::move(error)};
    }
    out = std::move(world);
    return std::nullopt;
}

namespace {
constexpr const char* k_entities_format = "giant-entities";
} // namespace

std::string save_entities(std::span<const Entity> entities) {
    Json out;
    out["format"] = k_entities_format;
    out["version"] = k_version;
    Json list = Json::array();
    for (const Entity& e : entities) list.push_back(entity_json(e));
    out["entities"] = std::move(list);
    return out.dump(1) + "\n";
}

std::optional<LoadError> load_entities(std::string_view text, std::vector<Entity>& out) {
    Json json;
    if (auto bad = parse(text, json)) return bad;
    std::string error;
    Reader root(json, "", error);
    read_header(root, k_entities_format, "entities");
    std::vector<Entity> entities;
    std::unordered_map<EntityId, bool> ids;
    read_entities(root, error, [&](const std::string& path, Entity entity) -> std::string {
        if (!ids.emplace(entity.id, true).second) return path + ".id " + std::to_string(entity.id) + " is used twice";
        entities.push_back(std::move(entity));
        return {};
    });
    root.finish();
    if (!error.empty()) return LoadError{std::move(error)};
    out = std::move(entities);
    return std::nullopt;
}

std::string save_cell(CellCoord cell, std::span<const Entity> entities, const Terrain::Heights* heights,
                      const CellDamage* damage, const Terrain::Paint* paint) {
    std::vector<const Entity*> sorted;
    sorted.reserve(entities.size());
    for (const Entity& e : entities) {
        if (e.person == 0) sorted.push_back(&e);
    }
    std::sort(sorted.begin(), sorted.end(), [](const Entity* a, const Entity* b) { return a->id < b->id; });
    Json out;
    out["format"] = k_cell_format;
    out["version"] = k_version;
    out["cell"] = cell_json(cell);
    Json list = Json::array();
    for (const Entity* e : sorted) {
        list.push_back(entity_json(*e));
    }
    out["entities"] = std::move(list);
    if (heights != nullptr) {
        const auto n = static_cast<usize>(std::lround(std::sqrt(static_cast<double>(heights->size()))));
        GIANT_ASSERT(n * n == heights->size() && valid_terrain_samples(static_cast<u32>(n)),
                     "a terrain tile is samples x samples heights");
        out["heights"] = heights_json(*heights, n);
        if (paint != nullptr && !paint->empty()) {
            GIANT_ASSERT(paint->size() == n * n * k_paint_channels, "a tile's paint matches its heights");
            out["paint"] = paint_json(*paint, n);
        }
    }
    if (damage != nullptr && !damage->empty()) out["damage"] = damage_json(*damage);
    return out.dump(2) + "\n";
}

std::optional<LoadError> load_cell(std::string_view text, CellCoord cell, std::vector<Entity>& out) {
    std::optional<Terrain::Heights> heights;
    return load_cell(text, cell, 0, out, heights);
}

std::optional<LoadError> load_cell(std::string_view text, CellCoord cell, u32 terrain_samples,
                                   std::vector<Entity>& out, std::optional<Terrain::Heights>& heights_out,
                                   CellDamage* damage_out, Terrain::Paint* paint_out) {
    GIANT_ASSERT(terrain_samples == 0 || valid_terrain_samples(terrain_samples), "terrain samples must be valid");
    Json json;
    if (auto bad = parse(text, json)) {
        return bad;
    }
    std::string error;
    Reader root(json, "", error);
    read_header(root, k_cell_format, "cells");
    if (const Json* c = root.get("cell", true); c != nullptr && root.ok()) {
        const auto read = read_cell(*c);
        if (!read || !(*read == cell)) {
            root.fail("cell", "must be [" + std::to_string(cell.x) + ", " + std::to_string(cell.z) +
                                  "], the cell its file name says");
        }
    }
    std::vector<Entity> entities;
    std::unordered_map<EntityId, bool> ids;
    read_entities(root, error, [&](const std::string& path, Entity entity) -> std::string {
        if (!ids.emplace(entity.id, true).second) {
            return path + ".id " + std::to_string(entity.id) + " is used twice";
        }
        if (!(cell_of(entity.transform.position) == cell)) {
            return path + ".position is not in cell [" + std::to_string(cell.x) + ", " +
                   std::to_string(cell.z) + "] (cells are " + std::to_string(static_cast<int>(k_cell_size)) +
                   " m on x and z)";
        }
        entities.push_back(std::move(entity));
        return {};
    });
    std::optional<Terrain::Heights> heights;
    if (root.ok() && error.empty() && root.get("heights", false) != nullptr) {
        if (terrain_samples == 0) {
            root.fail("heights", "is a terrain tile, and this cell is read without terrain");
        } else {
            heights.emplace();
            read_heights(root, "heights", terrain_samples, *heights);
        }
    }
    Terrain::Paint paint;
    if (root.ok() && error.empty() && root.get("paint", false) != nullptr) {
        if (!heights) {
            root.fail("paint", "is a terrain tile's, and this cell has none");
        } else {
            read_paint(root, "paint", terrain_samples, paint);
        }
    }
    CellDamage damage;
    if (const Json* d = root.get("damage", false); d != nullptr && root.ok() && error.empty()) {
        Reader dr(*d, "damage", error);
        read_damage(dr, "damage.", cell, damage, error);
        dr.finish();
    }
    root.finish();
    if (!error.empty()) {
        return LoadError{std::move(error)};
    }
    out = std::move(entities);
    heights_out = std::move(heights);
    if (damage_out != nullptr) *damage_out = std::move(damage);
    if (paint_out != nullptr) *paint_out = std::move(paint);
    return std::nullopt;
}

// --- Far ground chunks -----------------------------------------------------------

std::string far_chunk_file_name(CellCoord chunk) {
    return std::to_string(chunk.x) + "_" + std::to_string(chunk.z) + ".ground.json";
}

std::string save_far_chunk(u32 level, CellCoord chunk, const Terrain::Heights& heights) {
    const usize n = k_far_samples;
    GIANT_ASSERT(heights.size() == n * n, "a far ground chunk is k_far_samples squared heights");
    Json out;
    out["format"] = "giant-ground";
    out["version"] = k_version;
    out["level"] = level;
    out["chunk"] = cell_json(chunk);
    Json rows = Json::array();
    char text[32];
    for (usize j = 0; j < n; ++j) {
        std::string row;
        row.reserve(n * 8);
        for (usize i = 0; i < n; ++i) {
            if (i > 0) row += ' ';
            const float h = heights[j * n + i];
            if (std::isnan(h)) {
                row += '-';
                continue;
            }
            const auto [end, ec] = std::to_chars(text, text + sizeof(text), h);
            GIANT_ASSERT(ec == std::errc{}, "a height did not fit its text");
            row.append(text, end);
        }
        rows.push_back(std::move(row));
    }
    out["heights"] = std::move(rows);
    return out.dump(2) + "\n";
}

std::optional<LoadError> load_far_chunk(std::string_view text, u32 level, CellCoord chunk, Terrain::Heights& out) {
    Json json;
    if (auto bad = parse(text, json)) {
        return bad;
    }
    std::string error;
    Reader root(json, "", error);
    read_header(root, "giant-ground", "far ground chunks");
    if (const Json* l = root.get("level", true); l != nullptr && root.ok()) {
        if (!l->is_number_unsigned() || l->get<u64>() != level) {
            root.fail("level", "must be " + std::to_string(level) + ", the level its folder says");
        }
    }
    if (const Json* c = root.get("chunk", true); c != nullptr && root.ok()) {
        const auto read = read_cell(*c);
        if (!read || !(*read == chunk)) {
            root.fail("chunk", "must be [" + std::to_string(chunk.x) + ", " + std::to_string(chunk.z) +
                                   "], the chunk its file name says");
        }
    }
    const usize n = k_far_samples;
    Terrain::Heights heights;
    if (const Json* rows = root.get("heights", true); rows != nullptr && root.ok()) {
        if (!rows->is_array() || rows->size() != n) {
            root.fail("heights", "must be " + std::to_string(n) + " rows");
        }
        heights.reserve(n * n);
        for (usize j = 0; root.ok() && j < n; ++j) {
            const Json& row = (*rows)[j];
            const std::string where = "heights[" + std::to_string(j) + "]";
            if (!row.is_string()) {
                root.fail(where, "must be a string of numbers");
                break;
            }
            const std::string& t = row.get_ref<const std::string&>();
            const char* at = t.data();
            const char* end = t.data() + t.size();
            usize count = 0;
            while (root.ok()) {
                while (at < end && *at == ' ') ++at;
                if (at == end) break;
                float h = std::numeric_limits<float>::quiet_NaN();
                const char* next = at + 1;
                if (*at != '-' || (next < end && *next != ' ')) {
                    const auto [after, ec] = std::from_chars(at, end, h);
                    next = after;
                    if (ec != std::errc{} || (next < end && *next != ' ') || !std::isfinite(h) ||
                        std::fabs(h) > k_max_terrain_height) {
                        root.fail(where, "must hold numbers from -10000 to 10000 or -, one space apart");
                        break;
                    }
                }
                heights.push_back(h);
                ++count;
                at = next;
            }
            if (root.ok() && count != n) {
                root.fail(where, "must hold " + std::to_string(n) + " heights");
            }
        }
    }
    root.finish();
    if (!error.empty()) {
        return LoadError{std::move(error)};
    }
    out = std::move(heights);
    return std::nullopt;
}

std::string save_cell_damage(const CellDamage& damage, const Terrain::Heights* ground) {
    Json json = damage_json(damage);
    if (ground != nullptr) {
        usize n = 0;
        while (n * n < ground->size()) ++n;
        GIANT_ASSERT(n * n == ground->size() && valid_terrain_samples(static_cast<u32>(n)),
                     "a game's ground must be a whole tile");
        json["heights"] = heights_json(*ground, n);
    }
    return json.dump(1) + "\n";
}

std::optional<LoadError> load_cell_damage(std::string_view text, CellCoord cell, CellDamage& out,
                                          std::optional<Terrain::Heights>* ground) {
    Json json;
    if (auto bad = parse(text, json)) return bad;
    std::string error;
    Reader root(json, "", error);
    CellDamage damage;
    read_damage(root, "", cell, damage, error);
    std::optional<Terrain::Heights> heights;
    if (ground != nullptr) {
        if (const Json* rows = root.get("heights", false); rows != nullptr && root.ok()) {
            const usize n = rows->is_array() ? rows->size() : 0;
            if (n > k_max_terrain_samples || !valid_terrain_samples(static_cast<u32>(n))) {
                root.fail("heights", "must be 8 to 128 rows (samples, a power of two)");
            } else {
                Terrain::Heights h;
                read_heights(root, "heights", n, h);
                if (root.ok()) heights = std::move(h);
            }
        }
    }
    root.finish();
    if (!error.empty()) return LoadError{std::move(error)};
    out = std::move(damage);
    if (ground != nullptr) *ground = std::move(heights);
    return std::nullopt;
}

std::string save_weather(const Weather& weather) { return weather_json(weather).dump(1) + "\n"; }

std::optional<LoadError> load_weather(std::string_view text, Weather& out) {
    Json json;
    if (auto bad = parse(text, json)) return bad;
    std::string error;
    std::optional<Weather> w;
    read_weather(json, w, error);
    if (!error.empty() || !w) return LoadError{error.empty() ? std::string("no weather") : std::move(error)};
    out = *w;
    return std::nullopt;
}

std::string save_water(std::span<const Water> water) {
    Json out = Json::object();
    out["water"] = water_json(water);
    return out.dump(1) + "\n";
}

std::optional<LoadError> load_water(std::string_view text, std::vector<Water>& out) {
    Json json;
    if (auto bad = parse(text, json)) return bad;
    std::string error;
    std::vector<Water> water;
    {
        Reader root(json, "", error);
        read_water(root, water, error);
        root.finish();
    }
    if (!error.empty()) return LoadError{std::move(error)};
    out = std::move(water);
    return std::nullopt;
}

std::string scatter_graph_text(const ScatterGraph& graph) { return scatter_graph_json(graph).dump(); }

std::optional<std::string> read_scatter_graph_text(std::string_view text, ScatterGraph& out) {
    Json json;
    if (auto bad = parse(text, json)) return bad->message;
    std::string error;
    ScatterGraph graph;
    read_scatter_graph(json, "graph", graph, error);
    if (!error.empty()) return error;
    out = std::move(graph);
    return std::nullopt;
}

} // namespace giant::world
