#include "living_building.h"

#include "building_commands.h"
#include "play_state.h"
#include "world_streaming.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Building;
using world::BuildingPoint;
using world::BuildingRole;
using world::BuildingSet;
using world::EntityId;

constexpr double k_pi = 3.14159265358979323846;
constexpr double k_least_side = 0.1;      // metres
constexpr double k_moved_by_hand = 2e-3;  // metres off its place, and the turn off it:
constexpr float k_turned_by_hand = 2.4e-6f; // (one less the turns' dot: a quarter of a degree)

double cross_of(const BuildingPoint& a, const BuildingPoint& b) { return a.x * b.z - a.z * b.x; }
BuildingPoint less(const BuildingPoint& a, const BuildingPoint& b) { return {a.x - b.x, a.z - b.z, 0}; }
double length_of(const BuildingPoint& a) { return std::hypot(a.x, a.z); }

double twice_area(const std::vector<BuildingPoint>& points) {
    double area = 0.0;
    for (usize i = 0, k = points.size() - 1; i < points.size(); k = i++) area += cross_of(less(points[k], points[0]), less(points[i], points[0]));
    return area;
}

// A building's own frame: turned `yaw` about up at its place (x to the yaw, as quat_from_euler turns).
struct Frame {
    DVec3 at;
    double c = 1.0, s = 0.0;
    Quat turn;
    explicit Frame(const Building& b)
        : at(b.position), c(std::cos(static_cast<double>(b.yaw) * k_pi / 180.0)), s(std::sin(static_cast<double>(b.yaw) * k_pi / 180.0)),
          turn(quat_from_euler({0.0f, b.yaw, 0.0f})) {}
    DVec3 to_world(const DVec3& p) const { return {at.x + p.x * c + p.z * s, at.y + p.y, at.z - p.x * s + p.z * c}; }
    DVec3 to_own(const DVec3& p) const {
        const DVec3 d = p - at;
        return {d.x * c - d.z * s, d.y, d.x * s + d.z * c};
    }
    Quat to_world(const Quat& q) const { return normalize(turn * q); }
    Quat to_own(const Quat& q) const { return normalize(Quat{-turn.x, -turn.y, -turn.z, turn.w} * q); }
};

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xBF58476D1CE4E5B9ull;
    return h ^ (h >> 31);
}
u64 as_number(u64 h) { return h % world::k_max_building_key + 1; }
u64 name_number(const std::string& name) {
    u64 h = 1469598103934665603ull;
    for (const char c : name) h = (h ^ static_cast<u8>(c)) * 1099511628211ull;
    return as_number(mix(h, name.size()));
}

bool wall_kind(BuildingRole r) { return r == BuildingRole::wall || r == BuildingRole::window || r == BuildingRole::door; }

// Each place's number: a whole wall's by its storey, its side and its place along it; anything else's by what and where
// it is in the building's own frame.
std::vector<u64> place_numbers(const Building& b, const BuildingSet& set, const std::vector<PiecePlace>& places) {
    std::vector<u64> out;
    std::unordered_set<u64> taken;
    out.reserve(places.size());
    taken.reserve(places.size());
    for (const PiecePlace& p : places) {
        u64 h = 0;
        if (p.side != PiecePlace::k_no_side && p.side < b.points.size() && wall_kind(p.role)) {
            h = mix(mix(mix(1, static_cast<u64>(std::llround(p.at.y / static_cast<double>(set.height)))), b.points[p.side].side), p.along);
        } else {
            h = mix(2, static_cast<u64>(p.role));
            for (const double v : {p.at.x, p.at.y, p.at.z}) h = mix(h, static_cast<u64>(std::llround(v * 50.0)));
            h = mix(h, static_cast<u64>((std::llround(static_cast<double>(p.yaw)) % 360 + 360) % 360)); // (half a turn is half a turn either way)
        }
        u64 key = as_number(h);
        while (!taken.insert(key).second) key = as_number(mix(h = mix(h, 3), key));
        out.push_back(key);
    }
    return out;
}

Json points_json(const std::vector<DVec3>& points) {
    Json out = Json::array();
    for (const DVec3& p : points) out.push_back({p.x, p.y, p.z});
    return out;
}

// What one building's change does to the scene, worked out before anything is changed.
struct Step {
    std::optional<Building> before, after; // none: it is new, or it goes
    std::vector<std::pair<world::Entity, world::Entity>> changed;
    std::vector<world::Entity> added;
    std::vector<EntityId> gone;
    std::vector<world::Kit> kits;
    Json notes = Json::object();
};

std::vector<const world::Entity*> pieces_of_building(const world::Scene& scene, u64 id) {
    std::vector<const world::Entity*> out;
    for (const world::Entity& e : scene.entities()) {
        if (e.building.building == id && e.person == 0) out.push_back(&e);
    }
    return out;
}

// Whether all of a building's pieces are here to be changed (empty: they are).
std::string not_here(const EditorState& state, const Building& b, usize found) {
    if (found >= b.pieces || state.world == nullptr || !state.world->active(state.scene_generation) || state.world->all_loaded()) return {};
    return "\"" + b.name + "\" is not all loaded (" + std::to_string(b.pieces - found) + " of its " + std::to_string(b.pieces) +
           " pieces are in parts of the world further off): go nearer first, or load further (set_world_streaming load_radius)";
}

// Where a piece moved by hand goes when its place does: off the new one as it was off the old (each in its building).
void carry_by_hand(const Frame& was, const Frame& now, const world::BuildingLink& from, const world::BuildingLink& to, world::Transform& t) {
    const Quat back{-from.turn.x, -from.turn.y, -from.turn.z, from.turn.w}; // (the old place's turn undone)
    const Quat turned = normalize(to.turn * back);
    const DVec3 off = was.to_own(t.position) - DVec3{from.at.x, from.at.y, from.at.z};
    const Vec3 o = rotate(turned, Vec3{static_cast<float>(off.x), static_cast<float>(off.y), static_cast<float>(off.z)});
    t.position = now.to_world(DVec3{to.at.x, to.at.y, to.at.z} + DVec3{o.x, o.y, o.z});
    t.rotation = now.to_world(normalize(turned * was.to_own(t.rotation)));
}

bool moved_by_hand(const Frame& frame, const world::Entity& e) {
    const DVec3 at = frame.to_world(DVec3{e.building.at.x, e.building.at.y, e.building.at.z});
    const DVec3 d = e.transform.position - at;
    const Quat q = frame.to_world(e.building.turn), &t = e.transform.rotation;
    const float dot4 = std::abs(q.x * t.x + q.y * t.y + q.z * t.z + q.w * t.w);
    return std::max({std::abs(d.x), std::abs(d.y), std::abs(d.z)}) > k_moved_by_hand || 1.0f - dot4 > k_turned_by_hand ||
           !(e.transform.scale == Vec3{1.0f, 1.0f, 1.0f});
}

bool same_shape(const Building& a, const Building& b) {
    return a.points == b.points && a.storeys == b.storeys && a.look == b.look && a.seed == b.seed && a.gone == b.gone && a.roof_shape == b.roof_shape;
}

// How long empty most of a building's pieces stand (set_building_abandoned): what is added to it stands as long.
std::optional<float> common_abandoned(const std::vector<const world::Entity*>& pieces) {
    std::unordered_map<float, usize> by_amount;
    usize none = 0;
    for (const world::Entity* e : pieces) {
        if (e->material.grime.abandoned) ++by_amount[*e->material.grime.abandoned];
        else ++none;
    }
    std::optional<float> most;
    usize count = none;
    for (const auto& [amount, n] : by_amount) {
        if (n > count || (n == count && most && amount < *most)) most = amount, count = n;
    }
    return most;
}

// A mesh's box without its file being read where its name says it: what bend_kit asks for.
bool box_of_mesh(EditorState& state, const std::string& mesh, Vec3& lo, Vec3& hi) {
    if (const std::optional<Vec3> size = MeshLibrary::box_size(mesh)) {
        lo = *size * -0.5f;
        hi = *size * 0.5f;
        return true;
    }
    if (const std::optional<MeshLibrary::Wedge> w = MeshLibrary::wedge_size(mesh)) {
        lo = {0.0f, 0.0f, w->depth * -0.5f};
        hi = {w->width, std::max(w->from, w->to), w->depth * 0.5f};
        return true;
    }
    const MeshLibrary::Mesh* m = state.meshes != nullptr ? state.meshes->find(mesh) : nullptr;
    // (A section of tiles let go of while its kit came back with an undo.)
    if (m == nullptr && state.meshes != nullptr && MeshLibrary::comes_and_goes(mesh)) m = state.meshes->load_made(mesh).mesh;
    if (m == nullptr || m->box_min.x > m->box_max.x) return false;
    lo = m->box_min;
    hi = m->box_max;
    return true;
}

// Its roof's pieces, its gables and the tops of its highest walls made to follow its sag and what was sculpted.
// `later`: those of files are made in the background; the paths of those not there yet are given (its kits are then not to be used).
// What was asked for its last shape and is not for this one is let go of: a brush asks anew many times a second.
std::vector<std::string> bend_to_roof(EditorState& state, const Building& b, PreparedBuilding& made, bool later) {
    std::vector<std::string> waiting;
    std::unordered_set<std::string> asked;
    const auto end = [&] {
        std::vector<std::string>& before = state.roof_meshes_asked[b.id];
        std::erase_if(before, [&](const std::string& mesh) { return asked.contains(mesh); });
        if (state.meshes != nullptr && !before.empty()) state.meshes->not_wanted(before, state.scene);
        before.assign(asked.begin(), asked.end());
        if (waiting.empty()) state.roof_meshes_asked.erase(b.id);
        return waiting;
    };
    const RoofField field(made.frame, b.look.sag, b.roof_shape);
    if (field.flat() || state.meshes == nullptr) return end();
    std::vector<std::string> now; // made at the end, all at once
    const auto get = [&](const std::string& mesh) -> MeshLibrary::Loaded {
        if (!later) return state.meshes->load_made(mesh);
        if (MeshLibrary::comes_and_goes(mesh)) asked.insert(mesh);
        const MeshLibrary::Loading on = state.meshes->load_later(mesh);
        if (!on.done) waiting.push_back(mesh);
        return on.loaded;
    };
    std::unordered_map<std::string, usize> kits; // (where each made one is)
    for (usize i = 0; i < made.kits.size(); ++i) kits.emplace(made.kits[i].name, i);
    const auto box = [&state](const std::string& mesh, Vec3& lo, Vec3& hi) { return box_of_mesh(state, mesh, lo, hi); };
    for (usize i = 0; i < made.pieces.size() && i < made.places.size(); ++i) {
        const PiecePlace& place = made.places[i];
        world::Entity& piece = made.pieces[i];
        const bool upright = wall_kind(place.role) || place.role == BuildingRole::gable || place.role == BuildingRole::corner || place.role == BuildingRole::inner_corner ||
                             place.role == BuildingRole::pillar;
        if (!place.on_roof && (!upright || piece.transform.position.y < made.frame.top - made.frame.storey * 1.01)) continue;
        const auto at = kits.find(piece.kit);
        const world::Kit* kit = at != kits.end() ? &made.kits[at->second] : state.scene.find_kit(piece.kit);
        if (kit == nullptr) continue;
        // (Its look's box is its mesh's: one a loaded scene stands with may still be on its way.)
        const usize waited = waiting.size();
        for (const world::KitPiece& p : kit->pieces) {
            if (p.shape == world::Shape::mesh && (p.whole || p.hull.empty()) && !p.mesh.starts_with('@') && state.meshes->find(p.mesh) == nullptr) (void)get(p.mesh);
        }
        if (waiting.size() != waited) continue;
        std::optional<world::Kit> bent = bend_kit(*kit, piece.transform.position, piece.transform.rotation, field, upright, box);
        if (!bent) continue;
        // (One there already is this one, unless the kit it is bent from was changed since: another then, by another number.)
        bool there = false;
        for (usize number = 2;; ++number) {
            const auto had = kits.find(bent->name);
            const world::Kit* same = had != kits.end() ? &made.kits[had->second] : state.scene.find_kit(bent->name);
            there = same != nullptr && made_alike(*same, *bent);
            if (same == nullptr || there) break;
            bent->name = numbered_by(kit->name, " bent ", bent->name + "#" + std::to_string(number));
        }
        piece.kit = bent->name;
        if (there) continue;
        // (Made now: small, and no file is read for them that is not read already.)
        for (const world::KitPiece& p : bent->pieces) {
            if (p.mesh.find(k_bend_marker) == std::string::npos) continue;
            if (p.mesh.starts_with('@')) {
                now.push_back(p.mesh);
                continue;
            }
            const usize before = waiting.size();
            const MeshLibrary::Loaded l = get(p.mesh);
            if (l.mesh == nullptr && waiting.size() == before) log_warning("editor", "a roof piece cannot be bent: " + l.error);
        }
        kits.emplace(bent->name, made.kits.size());
        made.kits.push_back(std::move(*bent));
    }
    if (waiting.empty()) {
        state.meshes->load_made_all(now, edit_jobs(state));
        for (const std::string& mesh : now) {
            if (state.meshes->find(mesh) == nullptr) log_warning("editor", "a roof piece cannot be bent: " + mesh.substr(0, mesh.find(k_bend_marker)));
        }
    }
    return end();
}

// What only these kits drew, now they are out of the scene: let go of after a while (each brush stroke makes its own).
void let_go_of(EditorState& state, std::span<const world::Kit> kits) {
    if (state.meshes == nullptr) return;
    std::vector<std::string> meshes;
    for (const world::Kit& k : kits) {
        if (!made_for_a_roof(k.name)) continue;
        for (const world::KitPiece& p : k.pieces) {
            if (p.shape == world::Shape::mesh) meshes.push_back(p.mesh);
        }
    }
    state.meshes->superseded(meshes, state.scene);
}

// `after` in place of `before` (none: a new one): `again` makes it anew even where nothing of it changed (its set did),
// `forget` lets go of what was changed by hand. Ok with nothing to say (the step is then whole), a failure, or what it
// waits for.
CommandResult plan_step(EditorState& state, const std::optional<Building>& before, Building after, bool again, bool forget, bool background, Step& step,
                        const std::vector<const world::Entity*>* pieces = nullptr) {
    if (const std::string bad = world::building_problem(after); !bad.empty()) return CommandResult::failure(bad);
    if (const std::string bad = outline_problem(after.points); !bad.empty()) return CommandResult::failure(bad);
    const std::vector<const world::Entity*> had = pieces != nullptr ? *pieces : before ? pieces_of_building(state.scene, before->id) : std::vector<const world::Entity*>{};
    if (before) {
        if (const std::string why = not_here(state, *before, had.size()); !why.empty()) return CommandResult::failure(why);
    }
    const Frame was(before ? *before : after), now(after);
    step.before = before;
    if (forget) after.gone.clear();
    if (before && !again && !forget && same_shape(*before, after)) {
        // Only its place or its name: every piece goes along as it stands.
        for (const world::Entity* e : had) {
            world::Entity to = *e;
            if (moved_by_hand(was, *e)) {
                carry_by_hand(was, now, e->building, e->building, to.transform);
            } else {
                to.transform.position = now.to_world(DVec3{e->building.at.x, e->building.at.y, e->building.at.z});
                to.transform.rotation = now.to_world(e->building.turn);
            }
            if (!(to.transform == e->transform)) step.changed.emplace_back(*e, std::move(to));
        }
        after.pieces = static_cast<u32>(had.size());
        step.after = std::move(after);
        return CommandResult::success(Json::object());
    }
    // Its places planned in its own frame, its foot at 0.
    std::vector<DVec3> own;
    own.reserve(after.points.size());
    for (const BuildingPoint& p : after.points) own.push_back({p.x, 0.0, p.z});
    Json args{{"set", after.look.set}, {"points", points_json(own)}, {"storeys", after.storeys}, {"roof", after.look.roof}, {"pitch", after.look.pitch},
                    {"overhang", after.look.overhang}, {"roof_edges", after.look.roof_edges}, {"floors", after.look.floors}, {"windows", after.look.windows},
                    {"door", after.look.door}, {"stairs", after.look.stairs}, {"roof_tiles", after.look.roof_tiles}, {"background", background}};
    std::unordered_map<u64, const world::Entity*> by_number;
    by_number.reserve(had.size());
    for (const world::Entity* e : had) by_number.emplace(e->building.key, e);
    std::vector<u64> numbers;
    // Another piece there by hand: of this set (taken into the plan, cut as its place is), or whatever it was made, left so.
    enum class Hand : u8 { none, of_set, as_is };
    std::vector<Hand> by_hand;
    PieceLookup lookup;
    PreparedBuilding made;
    const auto arrange = [&](const BuildingSet& set, std::vector<PiecePlace>& places) {
        numbers.clear();
        by_hand.clear();
        const std::vector<u64> all = place_numbers(after, set, places);
        usize kept = 0;
        for (usize i = 0; i < places.size(); ++i) {
            const u64 number = all[i];
            if (std::binary_search(after.gone.begin(), after.gone.end(), number)) continue;
            PiecePlace p = std::move(places[i]);
            Hand hand = Hand::none;
            const auto at = by_number.find(number);
            if (!forget && at != by_number.end() && (at->second->shape != world::Shape::kit || name_number(at->second->kit) != at->second->building.kit)) {
                hand = Hand::as_is;
                // Swapped by hand: what it was swapped for, where the set has that (its variant where it is still that set).
                if (const std::optional<PlacedPiece> of = building_piece_of(state.scene, *at->second, &lookup)) {
                    // (A roof edge's length is its own: it stays as the swap laid it.)
                    const bool may = of->role != BuildingRole::roof_edge && (of->role == p.role || (wall_kind(of->role) && wall_kind(p.role)));
                    if (may && of->set == &set) {
                        p.variant = of->variant;
                        p.role = of->role;
                        hand = Hand::of_set;
                    } else if (may && before && before->look.set != after.look.set && of->set->name == before->look.set && !world::pieces_of(set, of->role).empty()) {
                        // (Another set for the whole: a window put in by hand is one of the new set's.)
                        p.role = of->role;
                        hand = Hand::of_set;
                    }
                }
            }
            if (!p.variant) p.variant = seeded_variant(set, p.role, number, after.seed);
            places[kept++] = std::move(p);
            numbers.push_back(number);
            by_hand.push_back(hand);
        }
        places.resize(kept);
    };
    CommandResult planned = prepare_building(state, args, arrange, made);
    if (!planned.ok && !gable_fits(own) && (after.look.roof == "gable" || after.look.roof == "hip")) {
        // (A shape its roof does not fit, a wing pulled out of a house: flat while it is so, the roof asked for again once it fits.)
        args["roof"] = "flat";
        made = {};
        if (CommandResult flat = prepare_building(state, args, arrange, made); flat.ok) {
            flat.value["roof_note"] = after.look.roof + " roof not on this shape: flat until it fits (" + planned.error + ")";
            planned = std::move(flat);
        }
    }
    if (!planned.ok || planned.value.contains("loading")) return planned;
    step.notes = planned.value;
    const bool later = background && (state.play == nullptr || !state.play->playing());
    if (const std::vector<std::string> waiting = bend_to_roof(state, after, made, later); !waiting.empty()) {
        Json meshes = Json::array();
        for (const std::string& path : waiting) meshes.push_back({{"path", path}});
        return CommandResult::success({{"loading", true}, {"meshes", std::move(meshes)}});
    }
    step.kits = std::move(made.kits);
    std::unordered_set<EntityId> used;
    used.reserve(had.size());
    const std::optional<float> abandoned = common_abandoned(had);
    for (usize i = 0; i < made.pieces.size(); ++i) {
        world::Entity& piece = made.pieces[i];
        const world::BuildingLink link{after.id, numbers[i], by_hand[i] != Hand::none ? u64{0} : name_number(piece.kit),
                                       {static_cast<float>(piece.transform.position.x), static_cast<float>(piece.transform.position.y), static_cast<float>(piece.transform.position.z)},
                                       piece.transform.rotation};
        world::Transform place;
        place.position = now.to_world(DVec3{link.at.x, link.at.y, link.at.z});
        place.rotation = now.to_world(link.turn);
        const auto at = by_number.find(numbers[i]);
        if (at == by_number.end()) {
            piece.transform = place;
            piece.building = link;
            piece.material.grime.abandoned = abandoned;
            step.added.push_back(std::move(piece));
            continue;
        }
        const world::Entity& e = *at->second;
        used.insert(e.id);
        world::Entity to = e;
        if (by_hand[i] != Hand::as_is) {
            to.kit = piece.kit;
            to.shape = world::Shape::kit;
        }
        to.building = link;
        if (by_hand[i] != Hand::as_is && world::building_role_from_string(e.name)) to.name = piece.name; // (one named by hand keeps its name)
        if (!forget && moved_by_hand(was, e)) {
            carry_by_hand(was, now, e.building, link, to.transform);
        } else {
            to.transform = place;
        }
        if (!(to.transform == e.transform) || to.kit != e.kit || !(to.building == e.building) || to.name != e.name || to.shape != e.shape) {
            step.changed.emplace_back(e, std::move(to));
        }
    }
    for (const world::Entity* e : had) {
        if (!used.contains(e->id)) step.gone.push_back(e->id);
    }
    // (A piece left as it was swapped stands in a place a kit was cut for, and one bent stands for the one it was made of:
    // those have no use.)
    std::unordered_set<std::string_view> stand;
    for (const world::Entity& e : step.added) stand.insert(e.kit);
    for (const auto& [from, to] : step.changed) stand.insert(to.kit);
    std::erase_if(step.kits, [&](const world::Kit& k) { return (k.name.find(" cut ") != std::string::npos || made_for_a_roof(k.name)) && !stand.contains(k.name); });
    after.pieces = static_cast<u32>(made.pieces.size());
    step.after = std::move(after);
    return CommandResult::success(Json::object());
}

// The picked thing, when it went: another piece of its building, so the building stays picked.
void keep_picked(EditorState& state, u64 building) {
    if (state.selected != 0 && state.scene.find(state.selected) != nullptr) return;
    state.selected = 0;
    if (building == 0 || find_building(state.scene, building) == nullptr) return;
    for (const world::Entity& e : state.scene.entities()) {
        if (e.building.building != building || e.person != 0) continue;
        state.selected = e.id;
        return;
    }
}

u64 picked_id(const EditorState& state) {
    const world::Entity* e = state.scene.find(state.selected);
    return e != nullptr ? e->building.building : 0;
}

// The cut kits a step's pieces stood with and stand with no more, into `maybe` (each new pitch or length cuts its own: they
// would pile up in the scene). Only those cut from a set's piece: a kit of one's own stays, whatever its name.
void note_cuts(const EditorState& state, const Step& step, std::unordered_set<std::string>& maybe) {
    std::unordered_set<std::string> seen;
    PieceLookup lookup;
    // (A building further off in a world, not all loaded, may stand with the same bent kits, where its roof has the same shape.)
    const bool shared = step.before && state.world != nullptr && state.world->active(state.scene_generation) &&
                        std::any_of(state.scene.buildings.begin(), state.scene.buildings.end(), [&](const Building& b) {
                            return b.id != step.before->id && b.look.sag == step.before->look.sag && b.roof_shape == step.before->roof_shape;
                        });
    const auto note = [&](const world::Entity& e) {
        if (e.shape != world::Shape::kit || !seen.insert(e.kit).second) return;
        if (made_for_a_roof(e.kit)) {
            if (!shared) maybe.insert(e.kit);
            return;
        }
        if (e.kit.find(" cut ") == std::string::npos) return;
        const std::optional<PlacedPiece> of = building_piece_of(state.scene, e, &lookup);
        if (of && (of->far_end || !(of->by == Vec3{1.0f, 1.0f, 1.0f}))) maybe.insert(e.kit);
    };
    for (const auto& [from, to] : step.changed) {
        // (Another cut beside it under its name and a number: it was changed by hand, so it is kept.)
        if (from.kit != to.kit && !to.kit.starts_with(from.kit + " (")) note(from);
    }
    for (const EntityId id : step.gone) {
        if (const world::Entity* e = state.scene.find(id)) note(*e);
    }
}

// Takes those of `maybe` away that nothing stands with now, its own part of the command's undo step: after the last
// building is made, since each was planned with the kits the scene had.
void drop_unused_cuts(EditorState& state, CommandContext& context, std::unordered_set<std::string> maybe) {
    // (A world's cells not loaded may stand with them; a broken piece's damage names how it was cut.)
    // (What is bent is its own building's, which is all here: note_cuts.)
    if (state.world != nullptr && state.world->active(state.scene_generation)) std::erase_if(maybe, [](const std::string& kit) { return kit.find(" bent ") == std::string::npos; });
    for (const world::Damage* damage : {&state.scene.damage(), &state.scene.game_damage()}) {
        for (const auto& [cell, of] : *damage) {
            for (const world::KeptKit& k : of.kits) maybe.erase(k.kit);
        }
    }
    if (maybe.empty()) return;
    for (const world::Entity& e : state.scene.entities()) {
        if (e.shape == world::Shape::kit && maybe.erase(e.kit) != 0 && maybe.empty()) return;
    }
    for (const BuildingSet& s : state.scene.building_sets) {
        for (const world::BuildingPiece& p : s.pieces) maybe.erase(p.kit);
    }
    for (const world::Prefab& p : state.scene.prefabs) {
        for (const world::Entity& e : p.parts) maybe.erase(e.kit);
    }
    for (const world::ScatterLayer& l : state.scene.scatter) {
        for (const world::ScatterItem& i : l.items) maybe.erase(i.kit);
    }
    for (const world::RecipeStep& s : state.scene.recipe.steps) {
        for (const world::RoadPropRule& r : s.props) maybe.erase(r.kit);
        for (const world::RoadPropChange& p : s.prop_changes) maybe.erase(p.kit);
    }
    std::vector<std::pair<usize, world::Kit>> out; // by their places, lowest first
    for (usize i = 0; i < state.scene.kits.size(); ++i) {
        if (maybe.contains(state.scene.kits[i].name)) out.emplace_back(i, state.scene.kits[i]);
    }
    if (out.empty()) return;
    const auto kept = std::make_shared<const std::vector<std::pair<usize, world::Kit>>>(std::move(out));
    const auto drop = [&state, kept, names = std::move(maybe)] {
        std::erase_if(state.scene.kits, [&](const world::Kit& k) { return names.contains(k.name); });
        std::vector<world::Kit> gone;
        for (const auto& [place, kit] : *kept) {
            if (made_for_a_roof(kit.name)) gone.push_back(kit);
        }
        let_go_of(state, gone);
    };
    drop();
    context.record(scene_change(
        state,
        [&state, kept] {
            for (const auto& [place, kit] : *kept) {
                state.scene.kits.insert(state.scene.kits.begin() + static_cast<std::ptrdiff_t>(std::min(place, state.scene.kits.size())), kit);
            }
        },
        drop));
}

// Puts a step into the scene; `cuts` are then to be given to drop_unused_cuts (one undo step with what else the command records).
bool make_step(EditorState& state, CommandContext& context, Step step_in, std::unordered_set<std::string>& cuts) {
    struct Kept {
        Step step;
        std::vector<EntityId> added;
        std::vector<world::Scene::Removed> away; // what is out of the scene now: those gone, or (undone) those added
        usize place = 0; // the building's in the list
    };
    auto kept = std::make_shared<Kept>();
    kept->step = std::move(step_in);
    Step& step = kept->step;
    world::Scene& scene = state.scene;
    std::erase_if(step.kits, [&](const world::Kit& k) { return scene.find_kit(k.name) != nullptr; }); // (made by another of the command's buildings)
    note_cuts(state, step, cuts);
    const u64 picked = picked_id(state);
    for (const world::Kit& k : step.kits) scene.kits.push_back(k);
    for (world::Entity& e : step.added) {
        const EntityId id = scene.add(std::move(e));
        if (id == 0) {
            scene.remove_many(kept->added);
            scene.kits.resize(scene.kits.size() - step.kits.size());
            return false;
        }
        kept->added.push_back(id);
    }
    step.added.clear();
    kept->away = scene.remove_many(step.gone);
    const auto put = [&state](const world::Entity& e) {
        if (world::Entity* at = state.scene.modify(e.id)) {
            at->name = e.name;
            at->transform = e.transform;
            at->shape = e.shape;
            at->kit = e.kit;
            at->building = e.building;
        }
    };
    for (const auto& [from, to] : step.changed) put(to);
    const auto at = step.before ? std::find_if(scene.buildings.begin(), scene.buildings.end(), [&](const Building& b) { return b.id == step.before->id; }) : scene.buildings.end();
    kept->place = static_cast<usize>(at - scene.buildings.begin());
    // (`from` in the list becomes `to`; none: not in it.)
    const auto put_building = [&state, kept](const std::optional<Building>& from, const std::optional<Building>& to) {
        std::vector<Building>& list = state.scene.buildings;
        const auto place = std::min(kept->place, list.size());
        if (from && to) {
            if (place < list.size()) list[place] = *to;
        } else if (to) {
            list.insert(list.begin() + static_cast<std::ptrdiff_t>(place), *to);
        } else if (from && place < list.size()) {
            list.erase(list.begin() + static_cast<std::ptrdiff_t>(place));
        }
    };
    put_building(step.before, step.after);
    keep_picked(state, picked);
    const auto swap_away = [&state, kept](const std::vector<EntityId>& out) {
        std::vector<world::Scene::Removed> back = std::move(kept->away);
        kept->away = state.scene.remove_many(out);
        state.scene.restore_many(std::move(back));
    };
    context.record(scene_change(
        state,
        [&state, kept, put, put_building, swap_away] {
            const u64 was_picked = picked_id(state);
            for (const auto& [from, to] : kept->step.changed) put(from);
            swap_away(kept->added);
            put_building(kept->step.after, kept->step.before);
            for (const world::Kit& k : kept->step.kits) {
                std::erase_if(state.scene.kits, [&](const world::Kit& had) { return had.name == k.name; });
            }
            let_go_of(state, kept->step.kits);
            keep_picked(state, was_picked);
        },
        [&state, kept, put, put_building, swap_away] {
            const u64 was_picked = picked_id(state);
            for (const world::Kit& k : kept->step.kits) {
                if (state.scene.find_kit(k.name) == nullptr) state.scene.kits.push_back(k);
            }
            swap_away(kept->step.gone);
            for (const auto& [from, to] : kept->step.changed) put(to);
            put_building(kept->step.before, kept->step.after);
            keep_picked(state, was_picked);
        }));
    return true;
}

const Building* named(const world::Scene& scene, const std::string& name) {
    const auto at = std::find_if(scene.buildings.begin(), scene.buildings.end(), [&](const Building& b) { return b.name == name; });
    return at != scene.buildings.end() ? &*at : nullptr;
}
CommandResult none_named(const std::string& name) { return CommandResult::failure("no living building named \"" + name + "\" (get_buildings lists them)"); }

std::string free_name(const world::Scene& scene) {
    for (usize n = scene.buildings.size() + 1;; ++n) {
        std::string name = "Building " + std::to_string(n);
        if (named(scene, name) == nullptr) return name;
    }
}
u64 free_id(const world::Scene& scene) {
    // (The scene's next entity's number: its pieces take that and more, so no later building gets it again, whether this
    // one is undone, deleted or has its pieces in cells not loaded.)
    u64 id = std::max<u64>(scene.next_id(), 1);
    for (const Building& b : scene.buildings) id = std::max(id, b.id + 1);
    return id;
}

Json building_json(const world::Scene& scene, const Building& b) {
    const BuildingSet module = module_of(scene, b);
    Json sides = Json::array();
    for (usize i = 0; i < b.points.size(); ++i) {
        sides.push_back({{"side", b.points[i].side}, {"length", length_of(less(b.points[(i + 1) % b.points.size()], b.points[i]))}});
    }
    return {{"name", b.name},
            {"position", {b.position.x, b.position.y, b.position.z}},
            {"yaw", b.yaw},
            {"points", points_json(building_outline(b))},
            {"sides", std::move(sides)},
            {"storeys", b.storeys},
            {"wall_height", static_cast<double>(module.height) * b.storeys},
            {"set", b.look.set},
            {"roof", b.look.roof},
            {"pitch", b.look.pitch},
            {"overhang", b.look.overhang},
            {"roof_edges", b.look.roof_edges},
            {"floors", b.look.floors},
            {"windows", b.look.windows},
            {"door", b.look.door},
            {"stairs", b.look.stairs},
            {"roof_tiles", b.look.roof_tiles},
            {"sag", b.look.sag},
            {"sculpted", !b.roof_shape.empty()},
            {"seed", b.seed},
            {"pieces", b.pieces},
            {"left_empty", b.gone.size()}};
}

// What a command that made a building again answers.
Json said(const world::Scene& scene, const Building& b, Json notes) {
    Json out = building_json(scene, b);
    out.update(notes, true);
    out["storeys"] = b.storeys;
    out["roof"] = b.look.roof;
    if (notes.contains("roof")) out["roof_made"] = notes["roof"];
    return out;
}

Json name_schema(const char* about) {
    return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}, {"description", about}};
}
Json number_schema(double lo, double hi) { return {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}; }
Json whole_schema(i64 lo, i64 hi) { return {{"type", "integer"}, {"minimum", lo}, {"maximum", hi}}; }

// A building's look, storeys and seed, as add_building and set_building take them.
void add_look_schema(Json& properties) {
    const Json yes_no{{"type", "boolean"}};
    properties["set"] = name_schema("The building set its pieces are from.");
    properties["storeys"] = whole_schema(1, world::k_max_building_storeys);
    properties["roof"] = {{"type", "string"}, {"enum", {"auto", "none", "flat", "gable", "hip"}}};
    properties["pitch"] = number_schema(5, 75);
    properties["overhang"] = number_schema(0, 2);
    properties["roof_edges"] = yes_no;
    properties["floors"] = yes_no;
    properties["windows"] = whole_schema(0, 16);
    properties["door"] = yes_no;
    properties["stairs"] = yes_no;
    properties["roof_tiles"] = yes_no;
    properties["sag"] = number_schema(0, static_cast<double>(world::k_max_roof_sag));
    properties["seed"] = whole_schema(0, 1000000000);
    properties["background"] = yes_no;
}
void take_look(const Json& args, Building& b) {
    b.look.set = args.value("set", b.look.set);
    b.storeys = args.value("storeys", b.storeys);
    b.look.roof = args.value("roof", b.look.roof);
    b.look.pitch = args.value("pitch", b.look.pitch);
    b.look.overhang = args.value("overhang", b.look.overhang);
    b.look.roof_edges = args.value("roof_edges", b.look.roof_edges);
    b.look.floors = args.value("floors", b.look.floors);
    b.look.windows = args.value("windows", b.look.windows);
    b.look.door = args.value("door", b.look.door);
    b.look.stairs = args.value("stairs", b.look.stairs);
    b.look.roof_tiles = args.value("roof_tiles", b.look.roof_tiles);
    b.look.sag = args.value("sag", b.look.sag);
    b.seed = args.value("seed", b.seed);
}

u32 next_side(const std::vector<BuildingPoint>& points) {
    u32 most = 0;
    for (const BuildingPoint& p : points) most = std::max(most, p.side);
    return most + 1;
}

// An outline given anew: a side from a corner that was there keeps its number (its corner's place the same, or as many
// corners as before), any other gets one of its own.
void number_sides(const std::vector<BuildingPoint>& had, std::vector<BuildingPoint>& points) {
    u32 next = next_side(had);
    std::unordered_set<u32> taken;
    const bool as_many = had.size() == points.size();
    for (usize i = 0; i < points.size(); ++i) {
        points[i].side = 0;
        if (as_many) {
            points[i].side = had[i].side;
            continue;
        }
        for (const BuildingPoint& h : had) {
            if (std::abs(h.x - points[i].x) > 1e-3 || std::abs(h.z - points[i].z) > 1e-3 || !taken.insert(h.side).second) continue;
            points[i].side = h.side;
            break;
        }
    }
    for (BuildingPoint& p : points) {
        if (p.side == 0) p.side = next++;
    }
}

Json point_list() {
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", world::k_max_building_points}, {"items", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number_schema(-1e8, 1e8)}}}};
}

// The middle part of a side pulled `by` metres out as a wing: as many of its modules as leave as many each side, about half.
std::optional<std::vector<BuildingPoint>> pull_wing(const Building& b, const BuildingSet& set, usize side, double by, std::string& why) {
    const usize n = b.points.size();
    const BuildingPoint a = b.points[side], c = b.points[(side + 1) % n];
    const BuildingPoint d = less(c, a);
    const double length = length_of(d), w = static_cast<double>(set.width);
    const auto modules = static_cast<i64>(std::floor(length / w + 1e-3));
    if (modules < 3) {
        why = "a wing takes a side three modules long or more (" + std::to_string(3.0 * w).substr(0, 4) + " m)";
        return std::nullopt;
    }
    if (by < k_least_side) {
        why = "a wing is pulled out of the building (by: more than 0)";
        return std::nullopt;
    }
    const i64 each = std::max<i64>(1, modules / 4);
    const double from = static_cast<double>(each) * w, to = from + static_cast<double>(modules - 2 * each) * w;
    const BuildingPoint e{d.x / length, d.z / length, 0};
    const double turn = twice_area(b.points) > 0.0 ? 1.0 : -1.0;
    const BuildingPoint out{e.z * turn, -e.x * turn, 0};
    if (n + 4 > world::k_max_building_points) {
        why = "too many corners";
        return std::nullopt;
    }
    std::vector<BuildingPoint> points(b.points.begin(), b.points.begin() + static_cast<std::ptrdiff_t>(side) + 1);
    u32 next = next_side(b.points);
    const auto add = [&](double along, double off) { points.push_back({a.x + e.x * along + out.x * off, a.z + e.z * along + out.z * off, next++}); };
    add(from, 0.0);
    add(from, by);
    add(to, by);
    add(to, 0.0);
    points.insert(points.end(), b.points.begin() + static_cast<std::ptrdiff_t>(side) + 1, b.points.end());
    return points;
}

} // namespace

const Building* find_building(const world::Scene& scene, u64 id) {
    if (id == 0) return nullptr;
    const auto at = std::find_if(scene.buildings.begin(), scene.buildings.end(), [&](const Building& b) { return b.id == id; });
    return at != scene.buildings.end() ? &*at : nullptr;
}

const Building* building_of(const world::Scene& scene, const world::Entity& e) { return find_building(scene, e.building.building); }

const Building* picked_building(const EditorState& state) {
    if (state.selected == 0 || state.selected == state.building_part || state.placed_pick) return nullptr;
    const world::Entity* e = state.scene.find(state.selected);
    return e != nullptr ? building_of(state.scene, *e) : nullptr;
}

bool building_waits(const EditorState& state, const std::string& name) {
    return state.building_loads != nullptr && std::any_of(state.building_loads->asks.begin(), state.building_loads->asks.end(), [&](const BuildingLoads::Ask& ask) {
        return ask.args.contains("building") && ask.args["building"] == name;
    });
}

std::optional<RoofFrame> roof_frame_of(EditorState& state, const Building& b) {
    std::vector<DVec3> own;
    for (const BuildingPoint& p : b.points) own.push_back({p.x, 0.0, p.z});
    const RoofFrame frame = plan_roof_frame(state, b.look.set, own, b.storeys, b.look.roof, b.look.pitch, static_cast<double>(b.look.overhang));
    return frame.there() ? std::optional(frame) : std::nullopt;
}

LivingRoof::LivingRoof(EditorState& state, const Building& b) : m_position(b.position) {
    if (const std::optional<RoofFrame> frame = roof_frame_of(state, b)) m_frame = *frame;
    const Frame own(b);
    m_cos = own.c;
    m_sin = own.s;
    follow(b);
}

DVec3 LivingRoof::at(double along, double across) const {
    const DVec3 p = m_field.at(along, across);
    return m_position + DVec3{p.x * m_cos + p.z * m_sin, p.y, p.z * m_cos - p.x * m_sin};
}

bool LivingRoof::hit(const DVec3& from, const Vec3& dir, double& along, double& across) const {
    const auto turned = [this](const DVec3& d) { return DVec3{d.x * m_cos - d.z * m_sin, d.y, d.x * m_sin + d.z * m_cos}; };
    const std::optional<DVec3> at = m_field.hit(turned(from - m_position), turned(DVec3{static_cast<double>(dir.x), static_cast<double>(dir.y), static_cast<double>(dir.z)}));
    if (!at) return false;
    m_field.place(*at, along, across);
    return true;
}

BuildingSet module_of(const world::Scene& scene, const Building& b) {
    const auto at = std::find_if(scene.building_sets.begin(), scene.building_sets.end(), [&](const BuildingSet& s) { return s.name == b.look.set; });
    if (at == scene.building_sets.end()) return {};
    BuildingSet module;
    module.name = at->name;
    module.width = at->width;
    module.height = at->height;
    module.thickness = at->thickness;
    return module;
}

std::vector<DVec3> building_outline(const Building& b) {
    const Frame frame(b);
    std::vector<DVec3> out;
    out.reserve(b.points.size());
    for (const BuildingPoint& p : b.points) out.push_back(frame.to_world(DVec3{p.x, 0.0, p.z}));
    return out;
}

DVec3 building_side_out(const Building& b, usize side) {
    const BuildingPoint d = less(b.points[(side + 1) % b.points.size()], b.points[side]);
    const double n = std::max(length_of(d), 1e-9), turn = twice_area(b.points) > 0.0 ? 1.0 : -1.0;
    const Frame frame(b);
    return frame.to_world(DVec3{d.z / n * turn, 0.0, -d.x / n * turn}) - b.position;
}

std::optional<std::vector<BuildingPoint>> push_building_side(const Building& b, usize side, double by) {
    const usize n = b.points.size();
    if (side >= n || n < 3) return std::nullopt;
    const BuildingPoint a = b.points[side], c = b.points[(side + 1) % n];
    const BuildingPoint d = less(c, a);
    const double length = length_of(d), turn = twice_area(b.points) > 0.0 ? 1.0 : -1.0;
    if (length < 1e-6) return std::nullopt;
    const BuildingPoint out{d.z / length * turn, -d.x / length * turn, 0};
    // Where the moved side meets a neighbour's line (from `at`, its far end `far`); a neighbour in the side's own line
    // stays, a step between them.
    const auto meets = [&](const BuildingPoint& at, const BuildingPoint& far) -> std::optional<BuildingPoint> {
        const BuildingPoint u = less(at, far);
        const double across = u.x * out.x + u.z * out.z;
        if (std::abs(across) < length_of(u) * 0.05) return std::nullopt;
        return BuildingPoint{at.x + u.x / across * by, at.z + u.z / across * by, at.side};
    };
    const BuildingPoint moved_a{a.x + out.x * by, a.z + out.z * by, 0}, moved_c{c.x + out.x * by, c.z + out.z * by, 0};
    const std::optional<BuildingPoint> first = meets(a, b.points[(side + n - 1) % n]), last = meets(c, b.points[(side + 2) % n]);
    std::vector<BuildingPoint> points;
    u32 next = next_side(b.points);
    for (usize i = 0; i < n; ++i) {
        if (i == side) {
            if (first) {
                points.push_back(*first);
            } else {
                points.push_back({a.x, a.z, next++});
                points.push_back({moved_a.x, moved_a.z, a.side});
            }
        } else if (i == (side + 1) % n) {
            if (last) {
                points.push_back(*last);
            } else {
                points.push_back({moved_c.x, moved_c.z, next++});
                points.push_back(c);
            }
        } else {
            points.push_back(b.points[i]);
        }
    }
    // A side pushed flush with the next ones: the steps between them are gone, and what is in one line is one side.
    std::unordered_set<u32> met; // (by their sides' numbers, the corners a step vanished at: one the outline had elsewhere stays)
    for (usize i = 0; i < points.size() && points.size() > 3;) {
        if (length_of(less(points[(i + 1) % points.size()], points[i])) < 1e-4) {
            points.erase(points.begin() + static_cast<std::ptrdiff_t>(i));
            met.insert(points[i % points.size()].side);
        } else {
            ++i;
        }
    }
    for (usize i = 0; !met.empty() && i < points.size() && points.size() > 3;) {
        const BuildingPoint in = less(points[i], points[(i + points.size() - 1) % points.size()]), on = less(points[(i + 1) % points.size()], points[i]);
        if (met.contains(points[i].side) && std::abs(cross_of(in, on)) < 1e-6 * length_of(in) * length_of(on) && in.x * on.x + in.z * on.z > 0.0) points.erase(points.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }
    // (Side 0's far end is point 1, the last side's point 0: in order either way, the steps beside them too.)
    for (usize i = 0; i < points.size(); ++i) {
        const auto had = std::find_if(b.points.begin(), b.points.end(), [&](const BuildingPoint& p) { return p.side == points[i].side; });
        if (had == b.points.end()) continue;
        const BuildingPoint was = less(b.points[static_cast<usize>(had - b.points.begin() + 1) % n], *had), is = less(points[(i + 1) % points.size()], points[i]);
        if (was.x * is.x + was.z * is.z <= 0.0) return std::nullopt; // (turned round)
    }
    if (points.size() > world::k_max_building_points || !outline_problem(points).empty()) return std::nullopt;
    return points;
}

std::string outline_problem(const std::vector<BuildingPoint>& points) {
    const usize n = points.size();
    for (usize i = 0; i < n; ++i) {
        if (length_of(less(points[(i + 1) % n], points[i])) < k_least_side) return "a side is under 10 cm long";
    }
    if (std::abs(twice_area(points)) < 2.0 * k_least_side) return "the outline holds no room";
    for (usize i = 0; i < n; ++i) {
        const BuildingPoint &a = points[i], &b = points[(i + 1) % n];
        for (usize k = i + 1; k < n; ++k) {
            const BuildingPoint &c = points[k], &d = points[(k + 1) % n];
            const BuildingPoint ab = less(b, a), cd = less(d, c);
            if ((k + 1) % n == i || k == i + 1) {
                // (Neighbours: one folded back along the other.)
                const bool after = k == i + 1;
                const BuildingPoint u = after ? ab : cd, v = after ? cd : ab;
                if (std::abs(cross_of(u, v)) < 1e-4 * length_of(u) * length_of(v) && u.x * v.x + u.z * v.z < 0.0) return "a side folds back along the one before it";
                continue;
            }
            const double s0 = cross_of(ab, less(c, a)), s1 = cross_of(ab, less(d, a)), t0 = cross_of(cd, less(a, c)), t1 = cross_of(cd, less(b, c));
            const double la = 1e-4 * length_of(ab), lc = 1e-4 * length_of(cd); // (a tenth of a millimetre)
            const auto apart = [](double p, double q, double by) { return (p > by && q > by) || (p < -by && q < -by); };
            if (apart(s0, s1, la) || apart(t0, t1, lc)) continue;
            if (std::abs(s0) <= la && std::abs(s1) <= la) { // (in one line: do they lie in one another?)
                const double l = length_of(ab);
                const auto along = [&](const BuildingPoint& p) { return (less(p, a).x * ab.x + less(p, a).z * ab.z) / l; };
                if (std::max(along(c), along(d)) < 0.0 || std::min(along(c), along(d)) > l) continue;
            }
            return "its sides cross or touch each other";
        }
    }
    return {};
}

void forget_building_pieces(EditorState& state, CommandContext& context, const std::vector<EntityId>& going) {
    std::optional<std::vector<Building>> before = forget_building_pieces(state.scene, going);
    if (!before) return;
    context.record(scene_change(
        state, [&state, was = std::move(*before)] { state.scene.buildings = was; }, [&state, after = state.scene.buildings] { state.scene.buildings = after; }));
}

std::optional<std::vector<Building>> forget_building_pieces(world::Scene& scene, const std::vector<EntityId>& going) {
    if (scene.buildings.empty()) return std::nullopt;
    std::unordered_map<u64, std::vector<u64>> gone;
    std::unordered_set<EntityId> seen;
    for (const EntityId id : going) {
        const world::Entity* e = scene.find(id);
        if (e == nullptr || e->building.building == 0 || !seen.insert(id).second) continue;
        gone[e->building.building].push_back(e->building.key);
    }
    if (gone.empty()) return std::nullopt;
    std::vector<Building> before = scene.buildings;
    bool any = false;
    for (Building& b : scene.buildings) {
        const auto at = gone.find(b.id);
        if (at == gone.end()) continue;
        any = true;
        b.pieces -= std::min<u32>(b.pieces, static_cast<u32>(at->second.size()));
        b.gone.insert(b.gone.end(), at->second.begin(), at->second.end());
        std::sort(b.gone.begin(), b.gone.end());
        b.gone.erase(std::unique(b.gone.begin(), b.gone.end()), b.gone.end());
        if (b.gone.size() > world::k_max_building_gone) b.gone.resize(world::k_max_building_gone);
    }
    std::erase_if(scene.buildings, [&](const Building& b) { return b.pieces == 0 && gone.contains(b.id); });
    return any ? std::optional(std::move(before)) : std::nullopt;
}

void register_living_building_commands(ai::CommandRegistry& registry, EditorState& state) {
    const auto add = [&registry](ai::CommandDesc desc) {
        const bool added = registry.add(std::move(desc));
        GIANT_ASSERT(added, "a living building command is registered twice");
    };
    Json shape{{"name", name_schema("Its name (default \"Building N\").")}, {"points", point_list()}};
    add_look_schema(shape);
    add({"add_building",
         "Builds a living building: as build_building does (the same `set`, `points`, `storeys`, `roof`, `pitch`, `overhang`, `roof_edges`, "
         "`floors`, `windows`, `door`, `stairs`), but it keeps its outline and its look, so it can be reshaped and restyled at any time and its "
         "pieces follow (set_building, or its handles in the viewport), as procedural building tools do from a rough shape. The outline's sides "
         "may not cross. Which of the set's variants stands where comes from `seed` (default one of its own) and each place, so it looks the same "
         "however often it is made again. `roof_tiles` (default true) covers a gable or hip roof with separate tiles in rows, when the set has a roof_tile piece or is a grey box; `sag` is how many metres the ridge hangs in its middle. Its pieces are ordinary breakable kits. Picks it. One undo step. Returns it as get_buildings does, with "
         "`roof_made`, walls_cut and what build_building notes (`background` too).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"set", "points"}}, {"properties", shape}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.scene.buildings.size() >= world::k_max_buildings) return CommandResult::failure("the scene has 4,096 living buildings already");
             Building b;
             b.id = free_id(state.scene);
             b.name = args.value("name", std::string());
             if (b.name.empty()) b.name = free_name(state.scene);
             if (named(state.scene, b.name) != nullptr) return CommandResult::failure("there is a living building named \"" + b.name + "\" already");
             b.seed = static_cast<u32>(b.id % 1000000000);
             take_look(args, b);
             const Json& points = args["points"];
             b.position = {points[0][0].get<double>(), points[0][1].get<double>(), points[0][2].get<double>()};
             for (usize i = 0; i < points.size(); ++i) {
                 b.points.push_back({points[i][0].get<double>() - b.position.x, points[i][2].get<double>() - b.position.z, static_cast<u32>(i + 1)});
             }
             Step step;
             if (CommandResult r = plan_step(state, std::nullopt, b, false, false, args.value("background", false), step); !r.ok || r.value.contains("loading")) return r;
             const Json notes = step.notes;
             const EntityId picked_before = state.selected;
             std::unordered_set<std::string> cuts; // (nothing goes)
             if (!make_step(state, context, std::move(step), cuts)) return CommandResult::failure("no entity ids left");
             state.selected = 0;
             keep_picked(state, b.id);
             state.building_part = 0;
             state.placed_pick.reset();
             // (Undone: what was picked before.)
             context.record(scene_change(state, [&state, picked_before] { state.selected = state.scene.find(picked_before) != nullptr ? picked_before : 0; },
                                         [&state, id = b.id] {
                                             state.selected = 0;
                                             keep_picked(state, id);
                                         }));
             Json out = said(state.scene, *find_building(state.scene, b.id), notes);
             out["id"] = state.selected;
             return CommandResult::success(std::move(out));
         }});

    Json change{{"building", name_schema("The living building, by name.")},
                {"name", name_schema("A new name.")},
                {"points", point_list()},
                {"side_numbers", {{"type", "array"}, {"minItems", 3}, {"maxItems", world::k_max_building_points}, {"items", whole_schema(1, world::k_max_building_side)}}},
                {"position", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number_schema(-1e8, 1e8)}}},
                {"yaw", number_schema(-360, 360)},
                {"push", {{"type", "object"}, {"additionalProperties", false}, {"required", {"side", "by"}},
                          {"properties", {{"side", whole_schema(0, world::k_max_building_points - 1)}, {"by", number_schema(-10000, 10000)}, {"wing", {{"type", "boolean"}}}}}}},
                {"again", {{"type", "boolean"}}},
                {"forget", {{"type", "boolean"}}},
                {"roof_shape", {{"type", "array"}, {"maxItems", world::k_roof_shape_points}, {"items", whole_schema(-world::k_most_roof_shape, world::k_most_roof_shape)}}},
                {"sculpt", {{"type", "array"}, {"minItems", 1}, {"maxItems", 4096},
                            {"items", {{"type", "object"}, {"additionalProperties", false}, {"required", {"at", "by"}},
                                       {"properties", {{"at", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number_schema(-1e8, 1e8)}}},
                                                       {"radius", number_schema(0.1, 100)}, {"by", number_schema(-10, 10)}, {"smooth", {{"type", "boolean"}}}}}}}}}};
    add_look_schema(change);
    add({"set_building",
         "Changes a living building (`building`, by name) and makes it again where it stands, in one undo step: its look (`set`, `roof`, `pitch`, "
         "`overhang`, `roof_edges`, `floors`, `windows`, `door`, `stairs`), its `storeys`, its `seed` (other variants), its `name`, its shape (`points`, a new "
         "outline where it stands, with `side_numbers` the `side` of each point's side as get_buildings gives them, so that their pieces are known again; or `push`: side number `side`, from the outline's point of that number (0 up) to the next, `by` metres out, in under 0, the "
         "sides beside it following; with `wing` the middle of the side, about half its modules, is pulled out as a wing) and its place (`position` of its first point's "
         "level and `yaw` degrees, which turn and move it whole). Only pieces that change are changed: the others keep their entities. What was changed "
         "by hand stays: a piece swapped (swap_building_pieces) for another of the set, one moved or turned keeps how it was moved, one deleted stays "
         "away, while its place is there; `forget` true lets go of all that. `sculpt` shapes a gable or hip roof with dabs of a brush: each `at` a point of the world over it, `radius` metres (default 2), `by` metres up (under 0 down), or with `smooth` evened out (`by` 0 to 1 how much); `roof_shape` sets the whole map (heights in millimetres, 25 along the ridge times 13 across; [] none). Its tiles, slabs, ridge, boards, gutters, gables and the tops of its walls follow, and the map is kept when the building is resized. `again` true makes it again though nothing of it "
         "changed (its set did). Refused, nothing changed: an outline whose sides cross, a side pushed through another, a world's building not all loaded. "
         "A gable or hip on a shape it does not fit is made flat until it fits (`roof_note`). Returns what add_building does, with how many pieces were `added`, `changed` and `removed` (`background` too).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"building"}}, {"properties", change}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const Building* had = named(state.scene, args["building"].get<std::string>());
             if (had == nullptr) return none_named(args["building"].get<std::string>());
             Building b = *had;
             take_look(args, b);
             if (args.contains("name")) {
                 b.name = args["name"].get<std::string>();
                 if (const Building* other = named(state.scene, b.name); other != nullptr && other->id != b.id) {
                     return CommandResult::failure("there is a living building named \"" + b.name + "\" already");
                 }
             }
             if (args.contains("points") && args.contains("push")) return CommandResult::failure("give points or push, not both");
             if (args.contains("points")) {
                 const Frame frame(b);
                 std::vector<BuildingPoint> points;
                 for (const Json& p : args["points"]) {
                     const DVec3 own = frame.to_own(DVec3{p[0].get<double>(), p[1].get<double>(), p[2].get<double>()});
                     // (One that was there is there to the bit: sums to the world and back must not make it another place.)
                     BuildingPoint point{own.x, own.z, 0};
                     for (const BuildingPoint& h : b.points) {
                         if (std::abs(h.x - point.x) < 1e-5 && std::abs(h.z - point.z) < 1e-5) point = {h.x, h.z, 0};
                     }
                     points.push_back(point);
                 }
                 if (args.contains("side_numbers")) {
                     const Json& numbers = args["side_numbers"];
                     if (numbers.size() != points.size()) return CommandResult::failure("side_numbers: one for each point");
                     for (usize i = 0; i < points.size(); ++i) points[i].side = numbers[i].get<u32>();
                 } else {
                     number_sides(b.points, points);
                 }
                 b.points = std::move(points);
             }
             if (args.contains("push")) {
                 const Json& push = args["push"];
                 const usize side = push["side"].get<usize>();
                 const double by = push["by"].get<double>();
                 if (side >= b.points.size()) return CommandResult::failure("it has " + std::to_string(b.points.size()) + " sides (0 to " + std::to_string(b.points.size() - 1) + ")");
                 std::string why = "pushed that far the side would pass another or vanish";
                 const auto points = push.value("wing", false) ? pull_wing(b, module_of(state.scene, b), side, by, why) : push_building_side(b, side, by);
                 if (!points) return CommandResult::failure(why);
                 b.points = *points;
             }
             if (args.contains("roof_shape")) {
                 const Json& heights = args["roof_shape"];
                 if (!heights.empty() && heights.size() != world::k_roof_shape_points) {
                     return CommandResult::failure("roof_shape takes " + std::to_string(world::k_roof_shape_points) + " heights, or none");
                 }
                 b.roof_shape.clear();
                 for (const Json& v : heights) b.roof_shape.push_back(static_cast<i16>(v.get<i32>()));
                 if (std::all_of(b.roof_shape.begin(), b.roof_shape.end(), [](i16 v) { return v == 0; })) b.roof_shape.clear();
             }
             if (args.contains("sculpt")) {
                 const std::optional<RoofFrame> roof = roof_frame_of(state, b);
                 if (!roof) return CommandResult::failure("only a gable or hip roof is sculpted");
                 const RoofField field(*roof, 0.0f, {});
                 const Frame frame(b);
                 for (const Json& dab : args["sculpt"]) {
                     double along = 0.0, across = 0.0;
                     field.place(frame.to_own(DVec3{dab["at"][0].get<double>(), dab["at"][1].get<double>(), dab["at"][2].get<double>()}), along, across);
                     b.roof_shape = brushed(*roof, b.roof_shape, dab.value("smooth", false) ? RoofBrush::smooth : RoofBrush::raise, along, across,
                                            dab.value("radius", 2.0), dab["by"].get<double>());
                 }
             }
             if (args.contains("position")) b.position = {args["position"][0].get<double>(), args["position"][1].get<double>(), args["position"][2].get<double>()};
             if (args.contains("yaw")) b.yaw = args["yaw"].get<float>();
             Step step;
             const CommandResult r = plan_step(state, *had, b, args.value("again", false), args.value("forget", false), args.value("background", false), step);
             if (!r.ok || r.value.contains("loading")) return r;
             const Json notes = step.notes;
             const usize added = step.added.size(), changed = step.changed.size(), removed = step.gone.size();
             const bool nothing = added + changed + removed == 0 && *step.before == *step.after;
             std::unordered_set<std::string> cuts;
             if (!nothing && !make_step(state, context, std::move(step), cuts)) return CommandResult::failure("no entity ids left");
             drop_unused_cuts(state, context, std::move(cuts));
             Json out = said(state.scene, *find_building(state.scene, b.id), notes);
             out["added"] = added;
             out["changed"] = changed;
             out["removed"] = removed;
             return CommandResult::success(std::move(out));
         }});

    add({"get_buildings",
         "Lists the scene's living buildings (add_building): each one's name, place, outline (`points`, where it stands), its `sides`' lengths in order, "
         "storeys, look, seed, how many pieces it has how many of its places were left empty by hand and whether its roof was `sculpted`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             Json list = Json::array();
             for (const Building& b : state.scene.buildings) list.push_back(building_json(state.scene, b));
             return CommandResult::success({{"buildings", std::move(list)}});
         }});

    // Several made again in one step: each planned before any is changed.
    const auto make_all = [&state](const std::vector<std::pair<Building, Building>>& all, bool again, bool background, CommandContext& context) {
        std::vector<Step> steps;
        Json waiting = Json::array();
        std::unordered_map<u64, std::vector<const world::Entity*>> pieces; // (each one's, in one look over the scene)
        for (const auto& [before, after] : all) pieces.emplace(before.id, std::vector<const world::Entity*>{});
        for (const world::Entity& e : state.scene.entities()) {
            if (e.building.building == 0 || e.person != 0) continue;
            if (const auto at = pieces.find(e.building.building); at != pieces.end()) at->second.push_back(&e);
        }
        for (const auto& [before, after] : all) {
            Step step;
            const CommandResult r = plan_step(state, before, after, again, false, background, step, &pieces[before.id]);
            if (!r.ok) return CommandResult::failure(before.name + ": " + r.error);
            if (r.value.contains("loading")) {
                for (const Json& m : r.value["meshes"]) {
                    if (std::find(waiting.begin(), waiting.end(), m) == waiting.end()) waiting.push_back(m);
                }
                continue;
            }
            steps.push_back(std::move(step));
        }
        if (!waiting.empty()) return CommandResult::success({{"loading", true}, {"meshes", std::move(waiting)}});
        Json names = Json::array();
        std::unordered_set<std::string> cuts;
        for (Step& step : steps) {
            names.push_back(step.after->name);
            if (step.added.empty() && step.changed.empty() && step.gone.empty() && *step.before == *step.after) continue;
            if (!make_step(state, context, std::move(step), cuts)) return CommandResult::failure("no entity ids left");
        }
        drop_unused_cuts(state, context, std::move(cuts));
        return CommandResult::success({{"buildings", std::move(names)}});
    };
    const Json names_schema{{"type", "array"}, {"minItems", 1}, {"maxItems", world::k_max_buildings}, {"items", name_schema("A living building.")}};
    add({"copy_building_look",
         "Gives living buildings (`to`, by name) the look of another (`from`): its set, roof, pitch, overhang, edges, floors, windows, door and stairs, each keeping its "
         "own shape, storeys and seed, so one finished building dresses a street. One undo step. Returns their names (`background` too).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"from", "to"}},
              {"properties", {{"from", name_schema("The one whose look is copied.")}, {"to", names_schema}, {"background", {{"type", "boolean"}}}}}},
         false,
         [&state, make_all](const Json& args, CommandContext& context) {
             const Building* from = named(state.scene, args["from"].get<std::string>());
             if (from == nullptr) return none_named(args["from"].get<std::string>());
             std::vector<std::pair<Building, Building>> all;
             std::unordered_set<u64> seen;
             for (const Json& n : args["to"]) {
                 const Building* to = named(state.scene, n.get<std::string>());
                 if (to == nullptr) return none_named(n.get<std::string>());
                 if (!seen.insert(to->id).second) continue;
                 all.emplace_back(*to, *to);
                 all.back().second.look = from->look;
             }
             return make_all(all, false, args.value("background", false), context);
         }});

    add({"rebuild_buildings",
         "Makes living buildings again after their building set changed (pieces added, weights, its module): those named (`buildings`), else those of the set `set`, "
         "else all. What was changed on them by hand stays. One undo step. Returns their names (`background` too).",
         Json{{"type", "object"}, {"additionalProperties", false},
              {"properties", {{"buildings", names_schema}, {"set", name_schema("Only those of this building set.")}, {"background", {{"type", "boolean"}}}}}},
         false,
         [&state, make_all](const Json& args, CommandContext& context) {
             std::vector<std::pair<Building, Building>> all;
             if (args.contains("buildings")) {
                 std::unordered_set<u64> seen;
                 for (const Json& n : args["buildings"]) {
                     const Building* b = named(state.scene, n.get<std::string>());
                     if (b == nullptr) return none_named(n.get<std::string>());
                     if (seen.insert(b->id).second) all.emplace_back(*b, *b);
                 }
             } else {
                 for (const Building& b : state.scene.buildings) {
                     if (!args.contains("set") || b.look.set == args["set"].get<std::string>()) all.emplace_back(b, b);
                 }
             }
             return make_all(all, true, args.value("background", false), context);
         }});

    add({"duplicate_building",
         "Copies a living building (`building`) `offset` metres away (default beside it: past its widest side and two metres more), with a seed of its own, so its variants stand "
         "elsewhere (`same` true: the same seed, and places left empty). What was swapped or moved on it by hand is not copied. Picks the copy. One undo step. "
         "Returns what add_building does (`background` too).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"building"}},
              {"properties", {{"building", name_schema("The living building, by name.")}, {"name", name_schema("The copy's name.")},
                              {"offset", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number_schema(-1e6, 1e6)}}},
                              {"same", {{"type", "boolean"}}}, {"background", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const Building* from = named(state.scene, args["building"].get<std::string>());
             if (from == nullptr) return none_named(args["building"].get<std::string>());
             if (state.scene.buildings.size() >= world::k_max_buildings) return CommandResult::failure("the scene has 4,096 living buildings already");
             Building b = *from;
             b.id = free_id(state.scene);
             b.name = args.value("name", free_name(state.scene));
             if (named(state.scene, b.name) != nullptr) return CommandResult::failure("there is a living building named \"" + b.name + "\" already");
             if (!args.value("same", false)) {
                 b.seed = static_cast<u32>(mix(from->seed, b.id) % 1000000000);
                 b.gone.clear();
             }
             if (args.contains("offset")) {
                 b.position = b.position + DVec3{args["offset"][0].get<double>(), args["offset"][1].get<double>(), args["offset"][2].get<double>()};
             } else {
                 double lo = 1e300, hi = -1e300;
                 for (const DVec3& p : building_outline(*from)) {
                     lo = std::min(lo, p.x);
                     hi = std::max(hi, p.x);
                 }
                 const double w = static_cast<double>(module_of(state.scene, *from).width);
                 b.position.x += std::ceil((hi - lo + 2.0) / w) * w; // (still on the module's grid)
             }
             Step step;
             if (CommandResult r = plan_step(state, std::nullopt, b, false, false, args.value("background", false), step); !r.ok || r.value.contains("loading")) return r;
             const std::optional<float> abandoned = common_abandoned(pieces_of_building(state.scene, from->id));
             for (world::Entity& e : step.added) e.material.grime.abandoned = abandoned;
             const Json notes = step.notes;
             const EntityId picked_before = state.selected;
             std::unordered_set<std::string> cuts; // (nothing goes)
             if (!make_step(state, context, std::move(step), cuts)) return CommandResult::failure("no entity ids left");
             state.selected = 0;
             keep_picked(state, b.id);
             state.building_part = 0;
             state.placed_pick.reset();
             context.record(scene_change(state, [&state, picked_before] { state.selected = state.scene.find(picked_before) != nullptr ? picked_before : 0; },
                                         [&state, id = b.id] {
                                             state.selected = 0;
                                             keep_picked(state, id);
                                         }));
             Json out = said(state.scene, *find_building(state.scene, b.id), notes);
             out["id"] = state.selected;
             return CommandResult::success(std::move(out));
         }});

    const Json one{{"type", "object"}, {"additionalProperties", false}, {"required", {"building"}}, {"properties", {{"building", name_schema("The living building, by name.")}}}};
    add({"delete_building", "Takes a living building (`building`, by name) away with all its pieces. One undo step. Returns how many pieces went.", one, false,
         [&state](const Json& args, CommandContext& context) {
             const Building* had = named(state.scene, args["building"].get<std::string>());
             if (had == nullptr) return none_named(args["building"].get<std::string>());
             Step step;
             step.before = *had;
             for (const world::Entity* e : pieces_of_building(state.scene, had->id)) step.gone.push_back(e->id);
             if (const std::string why = not_here(state, *had, step.gone.size()); !why.empty()) return CommandResult::failure(why);
             const usize n = step.gone.size();
             std::unordered_set<std::string> cuts;
             (void)make_step(state, context, std::move(step), cuts);
             drop_unused_cuts(state, context, std::move(cuts));
             return CommandResult::success({{"deleted", n}});
         }});
    add({"release_building",
         "Lets a living building (`building`, by name) go: its pieces stay where they are as plain placed pieces, each to move, swap and delete by itself, and it is not "
         "made again. One undo step. Returns how many pieces.",
         one, false,
         [&state](const Json& args, CommandContext& context) {
             const Building* had = named(state.scene, args["building"].get<std::string>());
             if (had == nullptr) return none_named(args["building"].get<std::string>());
             Step step;
             step.before = *had;
             for (const world::Entity* e : pieces_of_building(state.scene, had->id)) {
                 world::Entity to = *e;
                 to.building = {};
                 step.changed.emplace_back(*e, std::move(to));
             }
             if (const std::string why = not_here(state, *had, step.changed.size()); !why.empty()) return CommandResult::failure(why);
             const usize n = step.changed.size();
             std::unordered_set<std::string> cuts;
             (void)make_step(state, context, std::move(step), cuts);
             drop_unused_cuts(state, context, std::move(cuts));
             return CommandResult::success({{"released", n}});
         }});
    add({"set_roof_brush",
         "The brush that sculpts the picked living building's gable or hip roof in the viewport: `brush` grab (drag the roof up or down where it is taken hold of), "
         "raise (pushes up while held, Ctrl pulls down), smooth, or none; `radius` metres; `strength` 0 to 1. View state: not undoable (set_building `sculpt` does it by command).",
         Json{{"type", "object"}, {"additionalProperties", false},
              {"properties", {{"brush", {{"type", "string"}, {"enum", {"none", "grab", "raise", "smooth"}}}}, {"radius", number_schema(0.3, 30)}, {"strength", number_schema(0.01, 1)}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             RoofBrushSettings& brush = state.roof_brush;
             if (args.contains("brush")) {
                 const std::string& to = args["brush"].get_ref<const std::string&>();
                 brush.kind = to == "grab" ? RoofBrushSettings::Kind::grab : to == "raise" ? RoofBrushSettings::Kind::raise : to == "smooth" ? RoofBrushSettings::Kind::smooth : RoofBrushSettings::Kind::none;
             }
             brush.radius = args.value("radius", brush.radius);
             brush.strength = args.value("strength", brush.strength);
             constexpr const char* k_names[] = {"none", "grab", "raise", "smooth"};
             return CommandResult::success({{"brush", k_names[static_cast<usize>(brush.kind)]}, {"radius", brush.radius}, {"strength", brush.strength}});
         }});
    add({"pick_building_part",
         "With a living building picked, whether the picked piece is meant alone (`alone` true: its own handles, Delete and V are the piece's) or stands for the whole "
         "building (false, as a click picks it). View state: not undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"alone"}}, {"properties", {{"alone", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const world::Entity* e = state.scene.find(state.selected);
             if (e == nullptr || building_of(state.scene, *e) == nullptr) return CommandResult::failure("no living building's piece is picked");
             state.building_part = args["alone"].get<bool>() ? e->id : 0;
             return CommandResult::success({{"alone", state.building_part != 0}});
         }});
}

} // namespace giant::editor
