#include "world_streaming.h"

#include "mesh_library.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/world/far_ground.h"
#include "giant/world/mods.h"
#include "giant/world/people.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace giant::editor {

namespace {

using world::CellCoord;
using world::Entity;


std::optional<std::string> read_text(const std::filesystem::path& path) { return read_text_file(path); }
bool write_text(const std::filesystem::path& path, const std::string& text) { return write_text_file(path, text); }

// How far `p` is from the cell's square, on the ground.
double square_distance(const DVec3& p, CellCoord c, double size) {
    const double x0 = c.x * size;
    const double z0 = c.z * size;
    const double dx = std::max({x0 - p.x, 0.0, p.x - (x0 + size)});
    const double dz = std::max({z0 - p.z, 0.0, p.z - (z0 + size)});
    return std::sqrt(dx * dx + dz * dz);
}
double ground_distance(const DVec3& p, CellCoord c) { return square_distance(p, c, world::k_cell_size); }

// How far a cell counts as from `p` for loading: a cell with a terrain tile
// goes by its level-1 far ground chunk, so whole chunks load and unload
// together (a chunk draws its full tiles only once it has them all).
double load_distance(const DVec3& p, CellCoord c, bool ground) {
    return ground ? square_distance(p, world::far_chunk_of_cell(c, 1), world::far_tile_size(1)) : ground_distance(p, c);
}

// The entities of `cell` as the scene holds them now (the frame's list,
// less those since moved out or deleted).
std::vector<const Entity*> cell_entities(const world::Scene& scene, const SceneFrame& frame, CellCoord cell) {
    std::vector<const Entity*> out;
    const auto it = frame.grid.find(cell);
    if (it == frame.grid.end()) {
        return out;
    }
    for (const world::EntityId id : it->second.ids) {
        const Entity* e = scene.find(id);
        // (One standing for a person is not the cell's: the people's keeper makes and takes it.)
        if (e != nullptr && e->person == 0 && world::cell_of(e->transform.position) == cell) {
            out.push_back(e);
        }
    }
    return out;
}

bool by_id(const Entity& a, const Entity& b) { return a.id < b.id; }

// Whether the scene has any entity in `cell` now.
bool has_entities(const world::Scene& scene, const SceneFrame::Cell& built, CellCoord cell) {
    for (const world::EntityId id : built.ids) {
        const Entity* e = scene.find(id);
        if (e != nullptr && e->person == 0 && world::cell_of(e->transform.position) == cell) {
            return true;
        }
    }
    return false;
}

} // namespace

bool WorldStreaming::matches(std::vector<const Entity*>& now, const std::vector<Entity>& saved) {
    if (now.size() != saved.size()) {
        return false;
    }
    std::sort(now.begin(), now.end(), [](const Entity* a, const Entity* b) { return a->id < b->id; });
    for (usize i = 0; i < now.size(); ++i) {
        if (!(*now[i] == saved[i])) {
            return false;
        }
    }
    return true;
}

bool WorldStreaming::same_damage(const world::Scene& scene, CellCoord coord, const Cell& cell) {
    const world::CellDamage* now = scene.damage_in(coord);
    return now == nullptr ? cell.saved_damage.empty() : *now == cell.saved_damage;
}

bool WorldStreaming::same_tile(const world::Terrain& terrain, CellCoord coord, const Cell& cell) {
    const u64 version = terrain.version(coord);
    if (!cell.saved_tile) {
        return version == 0;
    }
    return version != 0 && version == cell.saved_version;
}

bool WorldStreaming::played_ground(const world::Terrain& terrain, CellCoord coord, const Cell& cell) const {
    return cell.saved_tile && ground_can_go && ground_go && ground_can_go(terrain, coord, cell.saved_version);
}

bool WorldStreaming::same_paint(const world::Terrain& terrain, CellCoord coord, const Cell& cell) {
    return terrain.paint_version(coord) == cell.saved_paint_version;
}

namespace {
// What a tile weighs against entities_per_frame: as many entities as its
// heights over 64 (64 at 64 samples, 256 at 128).
usize tile_weight(u32 samples) { return std::max<usize>(1, usize{samples} * samples / 64); }
} // namespace

std::optional<u32> WorldStreaming::ground_samples() const {
    if (m_ground.empty()) {
        return std::nullopt;
    }
    return m_index.terrain_samples;
}

bool WorldStreaming::ground_on_disk(CellCoord cell) const {
    if (!m_ground.contains(cell)) {
        return false;
    }
    const auto it = m_cells.find(cell);
    return it != m_cells.end() && it->second.state != State::loaded;
}

std::optional<float> character_seen_from(const MeshLibrary& meshes, const world::Entity& entity) {
    if (entity.shape != world::Shape::mesh || entity.mesh.empty()) return 0.0f;
    const MeshLibrary::Mesh* mesh = meshes.find_normalized(entity.mesh);
    if (mesh == nullptr) return std::nullopt;
    if (!mesh->skinned) return 0.0f;
    const Vec3& s = entity.transform.scale;
    const float scale = std::max({std::abs(s.x), std::abs(s.y), std::abs(s.z)});
    const float metres = 2.0f * mesh->skinned->rest_radius * scale * k_seen_heights;
    return metres > 0.0f ? std::min(metres, world::k_max_seen_far) : 0.0f; // (not a number: 0)
}

WorldStreaming::WorldStreaming() = default;

WorldStreaming::~WorldStreaming() { wait_reads(); }

void WorldStreaming::wait_reads() {
    m_jobs.wait(m_reads);
    m_more.wait();
}

std::filesystem::path WorldStreaming::cell_path(CellCoord cell) const {
    return m_folder / "cells" / world::cell_file_name(cell);
}

std::filesystem::path WorldStreaming::far_chunk_path(u32 level, CellCoord chunk) const {
    return m_folder / "ground" / std::to_string(level) / world::far_chunk_file_name(chunk);
}

bool WorldStreaming::ground_coming(CellCoord cell) const {
    if (!m_ground.contains(cell)) return false;
    const auto it = m_cells.find(cell);
    return it != m_cells.end() && it->second.state != State::loaded && it->second.state != State::failed;
}

u32 WorldStreaming::coming() const {
    const usize queued = m_wanted.size() + m_touched.size(); // (an upper bound: one read meanwhile is skipped when its turn comes)
    return static_cast<u32>(std::min<usize>(queued, 1u << 30)) + m_count[static_cast<usize>(State::reading)] +
           m_count[static_cast<usize>(State::ready)];
}

const std::unordered_set<CellCoord, world::CellCoordHash>& WorldStreaming::far_chunks(u32 level) const {
    GIANT_ASSERT(level >= 1 && level <= world::k_far_levels, "far ground levels are 1 and 2");
    return m_far[level - 1];
}

namespace {

// The far ground chunk files in a level's folder ("<x>_<z>.ground.json").
std::unordered_set<CellCoord, world::CellCoordHash> list_far_chunks(const std::filesystem::path& folder) {
    std::unordered_set<CellCoord, world::CellCoordHash> out;
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const std::string name = path_to_utf8(it->path().filename());
        constexpr std::string_view suffix = ".ground.json";
        if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
            continue;
        }
        const std::string stem = name.substr(0, name.size() - suffix.size());
        const usize bar = stem.find('_', 1);
        if (bar == std::string::npos) continue;
        i32 x = 0;
        i32 z = 0;
        const char* a = stem.data();
        const auto [xe, xc] = std::from_chars(a, a + bar, x);
        const auto [ze, zc] = std::from_chars(a + bar + 1, a + stem.size(), z);
        if (xc != std::errc{} || zc != std::errc{} || xe != a + bar || ze != a + stem.size()) continue;
        if (world::far_chunk_file_name({x, z}) == name) out.insert({x, z});
    }
    return out;
}

} // namespace

std::optional<std::string> WorldStreaming::open(const std::filesystem::path& folder, world::Scene& scene,
                                                u64 generation) {
    const std::filesystem::path index_path = folder / "world.json";
    const auto text = read_text(index_path);
    if (!text) {
        return "could not open " + path_to_utf8(index_path);
    }
    world::WorldIndex index;
    if (const auto error = world::load_world_index(*text, index)) {
        return path_to_utf8(index_path) + ": " + error->message;
    }
    for (std::string& m : index.meshes) {
        m = MeshLibrary::normalize(m);
    }
    for (std::string& m : index.meshes_later) {
        m = MeshLibrary::normalize(m);
    }
    for (world::Kit& kit : index.kits) {
        world::each_piece(kit, [](world::KitPiece& p) {
            if (!p.mesh.empty()) p.mesh = MeshLibrary::normalize(p.mesh);
        });
    }
    for (world::ScatterLayer& layer : index.scatter) {
        for (world::ScatterItem& i : layer.items) {
            if (!i.mesh.empty()) i.mesh = MeshLibrary::normalize(i.mesh);
        }
    }
    for (world::PersonLook& look : index.person_looks) look.mesh = MeshLibrary::normalize(look.mesh);
    for (world::Prefab& prefab : index.prefabs) {
        for (world::Entity& part : prefab.parts) {
            if (!part.mesh.empty()) part.mesh = MeshLibrary::normalize(part.mesh);
        }
    }
    world::Scene base;
    base.lighting = index.lighting;
    base.kits = index.kits;
    base.prefabs = index.prefabs;
    base.scatter = index.scatter;
    base.scatter_graphs = index.scatter_graphs;
    base.weather = index.weather;
    base.clock = index.clock;
    base.player_start = index.player_start;
    base.fall_limit = index.fall_limit;
    base.destruction = index.destruction;
    base.run = index.run;
    base.camera_rigs = index.camera_rigs;
    base.key_binds = index.key_binds;
    base.languages = index.languages;
    base.ui_fonts = index.ui_fonts;
    ++base.ui_fonts_revision;
    ++base.languages_revision;
    base.triggers = index.triggers;
    base.uses = index.uses;
    base.nav_links = index.nav_links;
    base.set_character_animations(index.character_animations);
    base.water = index.water;
    base.recipe = index.recipe;
    base.places = index.places;
    base.person_looks = index.person_looks;
    base.routines = index.routines;
    base.behaviours = index.behaviours;
    base.people = index.people;
    base.next_person_id = index.next_person_id;
    base.routes = index.routes;
    base.particle_looks = index.particle_looks;
    base.effects = index.effects;
    base.cutscenes = index.cutscenes;
    base.sound_emitters = index.sound_emitters;
    base.reverb_zones = index.reverb_zones;
    base.look_zones = index.look_zones;
    base.building_sets = index.building_sets;
    base.buildings = index.buildings;
    base.models = index.models;
    base.weather_zones = index.weather_zones;
    base.weather_everywhere = index.weather_everywhere;
    base.weather_on_lens = index.weather_on_lens;
    base.icicles = index.icicles;
    base.reserve_ids_below(index.next_id);
    base.terrain.set_samples(index.terrain_samples);
    base.terrain.material = index.terrain_material;
    // The world's mods over it (the index stays what the file holds).
    ModsLaid mods = lay_mods(folder, base);
    close(); // (only now: whatever went wrong before left the open world be)
    scene = std::move(base);
    m_mods = std::move(mods);
    m_scene = scene.identity();
    m_folder = folder;
    m_generation = generation;
    m_index = std::move(index);
    for (const CellCoord c : m_index.cells) {
        m_cells[c] = Cell{};
    }
    m_ground.insert(m_index.terrain_cells.begin(), m_index.terrain_cells.end());
    for (const world::WorldIndex::SeenFar& seen : m_index.seen_far) m_seen_far[seen.cell] = seen.metres;
    for (u32 level = 1; level <= world::k_far_levels; ++level) {
        m_far[level - 1] = list_far_chunks(folder / "ground" / std::to_string(level));
    }
    m_far_owed.insert(m_index.far_owed.begin(), m_index.far_owed.end());
    m_far_owed2.insert(m_index.far_owed_2.begin(), m_index.far_owed_2.end());
    m_count[static_cast<usize>(State::on_disk)] = static_cast<u32>(m_cells.size());
    m_wanted_stale = true;
    return std::nullopt;
}

void WorldStreaming::close() {
    ++m_session;
    ++m_epoch; // reads still in flight are dropped when they finish
    m_count = {};
    m_loaded.clear();
    m_wanted.clear();
    m_touched.clear();
    m_brought.clear();
    m_held.clear();
    m_folder.clear();
    m_generation = 0;
    m_index = {};
    m_mods = {};
    m_cells.clear();
    m_ground.clear();
    m_seen_far.clear();
    for (auto& level : m_far) level.clear();
    m_far_owed.clear();
    m_far_owed2.clear();
    m_ready.clear();
    m_origin.clear();
    m_ids_seen = 1;
    m_scene = 0;
    m_totals = {};
    m_frames = 0;
    const std::lock_guard lock(m_mutex);
    m_finished.clear();
}

void WorldStreaming::set_state(CellCoord coord, Cell& cell, State state) {
    --m_count[static_cast<usize>(cell.state)];
    ++m_count[static_cast<usize>(state)];
    if (cell.state == State::loaded) m_loaded.erase(coord);
    if (state == State::loaded) m_loaded.insert(coord);
    if (state == State::on_disk) m_wanted_stale = true;
    cell.state = state;
}

void WorldStreaming::forget(CellCoord coord) {
    const auto it = m_cells.find(coord);
    if (it != m_cells.end()) {
        --m_count[static_cast<usize>(it->second.state)];
        m_loaded.erase(coord);
        m_cells.erase(it);
    }
    m_ground.erase(coord);
    m_seen_far.erase(coord);
    std::erase_if(m_ready, [&](const Read& r) { return r.cell == coord; });
}

float WorldStreaming::seen_far(CellCoord cell) const {
    const auto it = m_seen_far.find(cell);
    return it != m_seen_far.end() ? it->second : 0.0f;
}

float WorldStreaming::seen_at(CellCoord cell) const {
    float seen = seen_far(cell);
    if (const auto it = m_seen_more.find(cell); it != m_seen_more.end() && it->second > seen) seen = it->second;
    return seen;
}

void WorldStreaming::set_seen_more(const std::unordered_map<CellCoord, float, world::CellCoordHash>& cells) {
    if (cells == m_seen_more) return;
    // What is wanted is worked out again only when that could change it: a cell that is not in
    // is named, or named with another distance, or no longer named (one loaded is not wanted
    // whatever it says; unloading reads it each time).
    const auto on_disk = [this](CellCoord c) {
        const auto it = m_cells.find(c);
        return it != m_cells.end() && it->second.state == State::on_disk;
    };
    for (const auto& [c, metres] : cells) {
        const auto was = m_seen_more.find(c);
        if ((was == m_seen_more.end() || was->second != metres) && on_disk(c)) m_wanted_stale = true;
    }
    for (const auto& [c, metres] : m_seen_more) {
        if (!cells.contains(c) && on_disk(c)) m_wanted_stale = true;
    }
    m_seen_more = cells;
}

float WorldStreaming::seen_of(const std::vector<Entity>& list, float was) const {
    if (!seen_from) return was; // none to ask: what the files hold stays
    float seen = 0.0f;
    for (const Entity& e : list) {
        const std::optional<float> metres = seen_from(e);
        const float m = metres ? *metres : was;
        if (m > seen) seen = m; // (not a number: never over)
    }
    return seen > k_seen_far_least ? std::min(seen, world::k_max_seen_far) : 0.0f;
}

bool WorldStreaming::follows(const world::Scene& scene) {
    if (scene.identity() == m_scene) {
        return true;
    }
    // Replaced, not by an undo or redo that put back its bookkeeping with
    // it (a script, say): what it holds of each cell is unknown, so
    // streaming stops rather than guess (open_world again to go on).
    log_warning("world", "the world's scene was replaced: streaming stopped (open the world again)");
    m_generation = 0;
    return false;
}

void WorldStreaming::mods_kit_cut_again(const world::Kit& was, const world::Kit& now) {
    for (world::Kit& kit : m_mods.kits)
        if (kit == was) kit = now;
}

std::shared_ptr<const WorldStreaming::Memo> WorldStreaming::memo(const world::Scene& scene) const {
    m_ids_seen = std::max(m_ids_seen, scene.next_id());
    auto out = std::make_shared<Memo>();
    out->session = m_session;
    out->cells = m_cells;
    return out;
}

void WorldStreaming::restore(const Memo& memo, world::Scene& scene) {
    if (!is_open() || memo.session != m_session) {
        return; // another world (or none) since: that scene is no longer streamed
    }
    ++m_epoch; // reads in flight were for the bookkeeping replaced here
    m_ready.clear();
    m_touched.clear();
    m_brought.clear();
    m_held.clear();
    // Which cells have a file, and what they hold, is as it is now (origins
    // too); the memo says only which of them that scene holds in full.
    // A cell whose file was written since (by a save the memo does not
    // know of) is read again and merged, as a cell on disk the scene has
    // entities in is, so nothing in the scene or the file is lost.
    m_count = {};
    m_loaded.clear();
    for (auto& [coord, cell] : m_cells) {
        const auto then = memo.cells.find(coord);
        if (then != memo.cells.end() && then->second.state == State::loaded &&
            then->second.written == cell.written) {
            cell.state = State::loaded;
            cell.saved = then->second.saved;
            cell.saved_tile = then->second.saved_tile;
            cell.saved_version = then->second.saved_version;
            cell.saved_paint_version = then->second.saved_paint_version;
            cell.saved_damage = then->second.saved_damage;
        } else {
            cell.state = State::on_disk;
            cell.saved = {};
            cell.saved_tile = false;
            cell.saved_version = 0;
            cell.saved_paint_version = 0;
            cell.saved_damage = {};
        }
        ++m_count[static_cast<usize>(cell.state)];
        if (cell.state == State::loaded) m_loaded.insert(coord);
    }
    m_wanted_stale = true;
    // Ids saved, or handed out by another side, since that scene was
    // current must not be handed out again.
    scene.reserve_ids_below(std::max(m_index.next_id, m_ids_seen));
    m_ids_seen = std::max(m_ids_seen, scene.next_id());
    m_scene = scene.identity();
}

void WorldStreaming::start_read(CellCoord cell) {
    set_state(cell, m_cells[cell], State::reading);
    // The loading screen's readers take turns with the one that always reads.
    JobSystem* const more = m_more.next(settings.more_readers, m_jobs.worker_count());
    JobSystem& jobs = more != nullptr ? *more : m_jobs;
    jobs.submit(more != nullptr ? m_more.group() : m_reads,
                [this, cell, path = cell_path(cell), epoch = m_epoch, serial = ++m_read_serial,
                 samples = m_index.terrain_samples] {
        Read read;
        read.cell = cell;
        read.epoch = epoch;
        read.serial = serial;
        if (const auto text = read_text(path)) {
            if (const auto error = world::load_cell(*text, cell, samples, read.entities, read.heights, &read.damage,
                                                &read.paint)) {
                read.error = path_to_utf8(path) + ": " + error->message;
            } else {
                for (Entity& e : read.entities) {
                    if (!e.mesh.empty()) e.mesh = MeshLibrary::normalize(e.mesh);
                }
                std::sort(read.entities.begin(), read.entities.end(), by_id);
            }
        } else {
            std::error_code error;
            read.missing = !std::filesystem::exists(path, error) && !error;
            read.error = "could not open " + path_to_utf8(path);
        }
        const std::lock_guard lock(m_mutex);
        m_finished.push_back(std::move(read));
    });
}

void WorldStreaming::take_reads() {
    std::vector<Read> finished;
    {
        const std::lock_guard lock(m_mutex);
        finished.swap(m_finished);
    }
    // (Several readers finish in any order: the order asked for, nearest first, whatever the threads did.)
    std::sort(finished.begin(), finished.end(), [](const Read& a, const Read& b) { return a.serial < b.serial; });
    for (Read& r : finished) {
        if (r.epoch != m_epoch) {
            continue;
        }
        if (r.missing) {
            // Listed but gone (a save cut short): an empty cell.
            log_warning("world", r.error + "; the cell is taken as empty");
            forget(r.cell);
            continue;
        }
        const auto found = m_cells.find(r.cell);
        if (found == m_cells.end()) {
            continue; // its file was removed since the read began
        }
        Cell& cell = found->second;
        if (!r.error.empty()) {
            log_error("world", r.error);
            set_state(r.cell, cell, State::failed); // not read again until the world is opened again
            continue;
        }
        set_state(r.cell, cell, State::ready);
        if (arriving) arriving(r.entities);
        m_ready.push_back(std::move(r));
    }
}

void WorldStreaming::finish_reads() {
    wait_reads();
    take_reads();
}

void WorldStreaming::insert(world::Scene& scene) {
    usize added = 0;
    usize taken = 0;
    for (; taken < m_ready.size(); ++taken) {
        Read& r = m_ready[taken];
        const usize weight = r.entities.size() + (r.heights ? tile_weight(scene.terrain.samples()) : 0);
        if (taken > 0 && added + weight > settings.entities_per_frame) {
            break;
        }
        const auto found = m_cells.find(r.cell);
        if (found == m_cells.end()) {
            continue; // its file was removed since (never happens: forget drops its read)
        }
        Cell& cell = found->second;
        const usize samples = scene.terrain.samples();
        if (r.heights && r.heights->size() != samples * samples) {
            // Only when the scene's terrain took another spacing while
            // tiles of the world's were on disk (see update): not loaded,
            // so a save cannot write over the file with less.
            log_error("world", "cell [" + std::to_string(r.cell.x) + ", " + std::to_string(r.cell.z) +
                                   "]'s terrain tile is not " + std::to_string(samples) +
                                   " samples a side, as the scene's terrain is: not loaded");
            set_state(r.cell, cell, State::failed);
            continue;
        }
        set_state(r.cell, cell, State::loaded);
        cell.saved = std::move(r.entities);
        cell.saved_tile = r.heights.has_value();
        cell.saved_version = 0;
        cell.saved_paint_version = 0;
        // Kept damage in the scene already (put back by an undo while the
        // cell was on disk) is newer than the file's.
        cell.saved_damage = std::move(r.damage);
        if (scene.damage_in(r.cell) == nullptr) scene.set_damage(r.cell, cell.saved_damage);
        if (r.heights) {
            // A tile in the scene already (made or put back by an undo while
            // the cell was on disk) is newer than the file's: clean only if
            // it holds the same heights.
            if (const world::Terrain::Heights* there = scene.terrain.find(r.cell); there == nullptr) {
                scene.terrain.set(r.cell, std::move(*r.heights));
                if (!r.paint.empty()) scene.terrain.set_paint(r.cell, std::move(r.paint));
                ++m_totals.tiles_loaded;
                added += tile_weight(scene.terrain.samples());
                cell.saved_version = scene.terrain.version(r.cell);
                cell.saved_paint_version = scene.terrain.paint_version(r.cell);
                // (Dented in play when it went: the dents again, over the file's.)
                if (ground_back) ground_back(scene.terrain, r.cell);
            } else {
                // (NaN-aware: a hole's samples are equal to each other.)
                const bool same_heights = std::equal(there->begin(), there->end(), r.heights->begin(), r.heights->end(),
                                                     [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); });
                if (same_heights) cell.saved_version = scene.terrain.version(r.cell);
                // (Dented in play when it went: over the same heights the dents again; over others, forgotten.)
                if (same_heights && ground_back) {
                    ground_back(scene.terrain, r.cell);
                } else if (!same_heights && ground_forget) {
                    ground_forget(r.cell);
                }
                // Its paint likewise: clean only if the same (else the
                // scene's is newer, and is written over the file's).
                const world::Terrain::Paint* paint = scene.terrain.paint(r.cell);
                const bool same = paint == nullptr ? r.paint.empty() : *paint == r.paint;
                cell.saved_paint_version = same ? scene.terrain.paint_version(r.cell) : ~u64{0};
            }
        }
        for (const Entity& e : cell.saved) {
            const Entity* there = scene.find(e.id);
            const auto origin = m_origin.find(e.id);
            if (there == nullptr) {
                scene.add(e);
                m_origin[e.id] = r.cell;
                ++added;
            } else if (world::cell_of(there->transform.position) == r.cell ||
                       (origin != m_origin.end() && origin->second == r.cell)) {
                // The same entity, in the scene already (moved, or put back
                // by an undo, while the cell was on disk): the scene's is newer.
                m_origin[e.id] = r.cell;
            } else {
                // Another entity has its id (two files share it, or a new
                // entity took it): this one gets a new id, so neither is lost.
                Entity copy = e;
                copy.id = 0;
                const world::EntityId id = scene.add(std::move(copy));
                if (id != 0) {
                    log_warning("world", "cell [" + std::to_string(r.cell.x) + ", " + std::to_string(r.cell.z) +
                                             "]: entity id " + std::to_string(e.id) +
                                             " is taken; loaded as " + std::to_string(id) + " (save to keep it)");
                    m_origin[id] = r.cell;
                    ++added;
                    ++m_totals.ids_changed;
                }
            }
        }
    }
    m_ready.erase(m_ready.begin(), m_ready.begin() + static_cast<std::ptrdiff_t>(taken));
    m_totals.entities_loaded += added;
}

bool WorldStreaming::unload(world::Scene& scene, const DVec3& camera, const SceneFrame& frame) {
    const double limit = settings.load_radius + settings.unload_margin;
    std::vector<world::EntityId> gone;
    std::vector<CellCoord> far;
    for (const CellCoord coord : m_loaded) {
        if (m_brought.contains(coord)) continue; // (asked for: stays)
        if (m_held.contains(coord)) continue;    // (something live in it: stays)
        const bool ground = m_cells[coord].saved_tile || scene.terrain.find(coord) != nullptr;
        if (load_distance(camera, coord, ground) <= limit) continue;
        // One holding something seen from farther stays while the camera is that near.
        const float seen = seen_at(coord);
        if (seen > 0.0f && ground_distance(camera, coord) <= double{seen} + settings.unload_margin) {
            continue;
        }
        far.push_back(coord);
    }
    // Level-1 chunks with an unsaved tile keep all their tiles: the chunk's
    // file is older than the edit, so it must keep drawing them in full.
    std::unordered_set<CellCoord, world::CellCoordHash> edited;
    if (!far.empty()) {
        for (const auto& [coord, heights] : scene.terrain.tiles()) {
            const auto it = m_cells.find(coord);
            if (it == m_cells.end() || (it->second.state == State::loaded && !same_tile(scene.terrain, coord, it->second) &&
                                         !played_ground(scene.terrain, coord, it->second))) {
                edited.insert(world::far_chunk_of_cell(coord, 1));
            }
        }
        for (const CellCoord coord : m_loaded) {
            const Cell& cell = m_cells[coord];
            if (cell.saved_tile && scene.terrain.find(coord) == nullptr) edited.insert(world::far_chunk_of_cell(coord, 1));
        }
    }
    u32 let_go = 0;
    bool more = false;
    for (const CellCoord coord : far) {
        if (let_go >= std::max<u32>(1, settings.unloads_per_frame)) {
            more = true;
            break;
        }
        Cell& cell = m_cells[coord];
        if (cell.saved_tile && edited.contains(world::far_chunk_of_cell(coord, 1))) continue;
        std::vector<const Entity*> now = cell_entities(scene, frame, coord);
        if (!same_paint(scene.terrain, coord, cell) || !same_damage(scene, coord, cell) || !matches(now, cell.saved)) {
            continue; // unsaved edits: stays
        }
        if (!same_tile(scene.terrain, coord, cell)) {
            if (!played_ground(scene.terrain, coord, cell)) continue; // (likewise)
            // Dented in play alone: the dents kept aside, the tile as its file has it, and it goes.
            ground_go(scene.terrain, coord);
            if (!same_tile(scene.terrain, coord, cell)) { // (not as told: stays, dented again)
                if (ground_back) ground_back(scene.terrain, coord);
                continue;
            }
        }
        for (const Entity* e : now) {
            gone.push_back(e->id); // its origin stays: met again, it is the same entity
        }
        if (cell.saved_tile) {
            scene.terrain.remove(coord);
            ++m_totals.tiles_unloaded;
        }
        if (scene.damage_in(coord) != nullptr) scene.set_damage(coord, {}); // (an empty entry held too)
        set_state(coord, cell, State::on_disk);
        cell.saved = {};
        cell.saved_tile = false;
        cell.saved_version = 0;
        cell.saved_paint_version = 0;
        cell.saved_damage = {};
        ++let_go;
    }
    if (!gone.empty()) {
        scene.remove_many(gone);
        m_totals.entities_unloaded += gone.size();
    }
    // Cells on disk that the scene already has entities in (moved there, or
    // put back by an undo): loaded first, whatever the distance, so their
    // file's other entities join them and a save keeps everything.
    m_touched.clear();
    for (const auto& [coord, built] : frame.grid) {
        const auto it = m_cells.find(coord);
        if (it != m_cells.end() && it->second.state == State::on_disk && has_entities(scene, built, coord)) {
            m_touched.push_back(coord);
        }
    }
    // And those the scene has a terrain tile or kept damage in.
    for (const auto& [coord, heights] : scene.terrain.tiles()) {
        const auto it = m_cells.find(coord);
        if (it != m_cells.end() && it->second.state == State::on_disk) {
            m_touched.push_back(coord);
        }
    }
    for (const auto& [coord, damage] : scene.damage()) {
        const auto it = m_cells.find(coord);
        if (it != m_cells.end() && it->second.state == State::on_disk) {
            m_touched.push_back(coord);
        }
    }
    // And those asked for (bring), and those something live walked or rolled into (set_held).
    for (const auto* cells : {&m_brought, &m_held}) {
        for (const CellCoord coord : *cells) {
            const auto it = m_cells.find(coord);
            if (it != m_cells.end() && it->second.state == State::on_disk) m_touched.push_back(coord);
        }
    }
    return more;
}

void WorldStreaming::start_reads(const DVec3& camera) {
    const double r = std::min(settings.load_radius, k_max_load_radius);
    const CellCoord at = world::cell_of(camera);
    // The cells to read, made again only when the camera enters another
    // cell, the radius changes or a cell went back on disk.
    if (m_wanted_stale || !(at == m_wanted_at) || r != m_wanted_radius) {
        m_wanted_stale = false;
        m_wanted_at = at;
        m_wanted_radius = r;
        std::vector<std::pair<double, CellCoord>> near;
        const auto consider = [&](CellCoord c, const Cell& cell) {
            if (cell.state == State::on_disk) {
                const double d = load_distance(camera, c, m_ground.contains(c));
                if (d <= r) {
                    near.push_back({d, c});
                } else if (const float seen = seen_at(c); seen > 0.0f) {
                    // Something in it is seen from here (a giant): it loads past the radius.
                    const double flat = ground_distance(camera, c);
                    if (flat <= double{seen}) near.push_back({flat, c});
                }
            }
        };
        // Cells with ground go by their chunk: up to a chunk side farther.
        const i64 reach = static_cast<i64>(std::ceil(r / world::k_cell_size)) + 1 + (m_ground.empty() ? 0 : world::k_far_branch);
        if (m_cells.size() < static_cast<usize>((2 * reach + 1) * (2 * reach + 1))) {
            for (const auto& [coord, cell] : m_cells) consider(coord, cell);
        } else {
            for (i64 z = at.z - reach; z <= at.z + reach; ++z) {
                for (i64 x = at.x - reach; x <= at.x + reach; ++x) {
                    if (x < INT32_MIN || x > INT32_MAX || z < INT32_MIN || z > INT32_MAX) continue;
                    const CellCoord c{static_cast<i32>(x), static_cast<i32>(z)};
                    if (const auto it = m_cells.find(c); it != m_cells.end()) consider(c, it->second);
                }
            }
            // And those seen from afar that the square did not reach.
            for (const auto* seen : {&m_seen_far, &m_seen_more}) {
                for (const auto& [c, metres] : *seen) {
                    if (std::abs(i64{c.x} - at.x) <= reach && std::abs(i64{c.z} - at.z) <= reach) continue;
                    // (In both: once.)
                    if (seen == &m_seen_more && m_seen_far.contains(c)) continue;
                    if (const auto it = m_cells.find(c); it != m_cells.end()) consider(c, it->second);
                }
            }
        }
        // Farthest first: the nearest is at the back, read first.
        std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first > b.first
                                      : (a.second.z != b.second.z ? a.second.z > b.second.z : a.second.x > b.second.x);
        });
        m_wanted.clear();
        for (const auto& [d, c] : near) m_wanted.push_back(c);
    }
    // Cells asked for whatever the distance (see unload) go first.
    while ((!m_touched.empty() || !m_wanted.empty()) &&
           m_count[static_cast<usize>(State::reading)] < settings.reads_in_flight) {
        std::vector<CellCoord>& from = m_touched.empty() ? m_wanted : m_touched;
        const CellCoord c = from.back();
        from.pop_back();
        const auto it = m_cells.find(c);
        if (it != m_cells.end() && it->second.state == State::on_disk) {
            start_read(c);
        }
    }
}

void WorldStreaming::update(world::Scene& scene, u64 generation, const DVec3& camera, const SceneFrame& frame) {
    if (!active(generation)) {
        return;
    }
    if (!follows(scene)) {
        return;
    }
    ++m_updates;
    m_ids_seen = std::max(m_ids_seen, scene.next_id());
    // The scene's terrain takes the spacing of the tiles on disk while it
    // has none of its own (an undo can put another back while it is empty).
    if (!m_ground.empty() && scene.terrain.empty() && scene.terrain.samples() != m_index.terrain_samples) {
        scene.terrain.set_samples(m_index.terrain_samples);
    }
    take_reads();
    // The frame must be of this scene, or its cell lists mean nothing.
    const bool frame_current = frame.scene_identity == scene.identity();
    if (frame_current && ++m_frames >= std::max<u32>(1, settings.unload_every)) {
        m_frames = 0;
        // Cut short by the budget: looked at again next frame.
        if (unload(scene, camera, frame)) m_frames = std::max<u32>(1, settings.unload_every) - 1;
    }
    start_reads(camera);
    insert(scene);
}

WorldStreaming::Saved WorldStreaming::create(const std::filesystem::path& folder, const world::Scene& scene,
                                             u64 generation, std::vector<std::string> meshes, bool replace) {
    if (is_open() && !replace) {
        return {"a world is open (" + path_to_utf8(m_folder) + "): save it, or close_world, before making another"};
    }
    std::error_code error;
    if (std::filesystem::exists(folder / "world.json", error)) {
        return {"a world is already saved in " + path_to_utf8(folder) + "; open it with open_world"};
    }
    if (std::filesystem::exists(folder / "ground", error)) {
        return {"the folder " + path_to_utf8(folder) + " holds a ground folder (another world's far ground): "
                "remove it, or pick another folder"};
    }
    std::filesystem::create_directories(folder / "cells", error);
    if (error) {
        return {"could not make " + path_to_utf8(folder / "cells") + ": " + error.message()};
    }
    close();
    m_folder = folder;
    m_generation = generation;
    m_scene = scene.identity();
    m_index.lighting = scene.lighting;
    m_index.kits = scene.kits;
    m_index.prefabs = scene.prefabs;
    m_index.scatter = scene.scatter;
    m_index.scatter_graphs = scene.scatter_graphs;
    m_index.weather = scene.weather;
    m_index.clock = scene.clock;
    m_index.player_start = scene.player_start;
    m_index.fall_limit = scene.fall_limit;
    m_index.destruction = scene.destruction;
    m_index.run = scene.run;
    m_index.camera_rigs = scene.camera_rigs;
    m_index.key_binds = scene.key_binds;
    m_index.languages = scene.languages;
    m_index.ui_fonts = scene.ui_fonts;
    m_index.triggers = scene.triggers;
    m_index.uses = scene.uses;
    m_index.nav_links = scene.nav_links;
    m_index.character_animations = scene.character_animations();
    m_index.water = scene.water;
    m_index.recipe = scene.recipe;
    m_index.places = scene.places;
    m_index.person_looks = scene.person_looks;
    m_index.routines = scene.routines;
    m_index.behaviours = scene.behaviours;
    m_index.people = scene.people;
    m_index.next_person_id = scene.next_person_id;
    m_index.routes = scene.routes;
    m_index.particle_looks = scene.particle_looks;
    m_index.effects = scene.effects;
    m_index.cutscenes = scene.cutscenes;
    m_index.sound_emitters = scene.sound_emitters;
    m_index.reverb_zones = scene.reverb_zones;
    m_index.look_zones = scene.look_zones;
    m_index.building_sets = scene.building_sets;
    m_index.buildings = scene.buildings;
    m_index.models = scene.models;
    m_index.weather_zones = scene.weather_zones;
    m_index.weather_everywhere = scene.weather_everywhere;
    m_index.weather_on_lens = scene.weather_on_lens;
    m_index.icicles = scene.icicles;
    m_index.terrain_samples = scene.terrain.samples();
    m_index.terrain_material = scene.terrain.material;
    Saved saved = write(scene, std::move(meshes));
    if (!saved.error.empty()) {
        close();
    }
    return saved;
}

WorldStreaming::Saved WorldStreaming::save(const world::Scene& scene, std::vector<std::string> meshes) {
    if (!is_open()) {
        return {"no world is open"};
    }
    if (!follows(scene)) {
        return {"the world's scene was replaced outside undo; streaming stopped: open the world again"};
    }
    finish_reads();
    Saved saved = write(scene, std::move(meshes));
    if (saved.error.empty()) ++m_saves;
    return saved;
}

namespace {

// What of the world's own (an entity of a loaded cell, a scatter layer) places a kit of `mods`
// that is not among `kits` (the world's own), or nothing. (Cells not loaded are as their files
// have them: saved when this held. A kit in neither is as it is without mods: not there.)
std::optional<std::string> places_mods_kit(const world::Scene& scene, const std::vector<world::Kit>& kits,
                                           const std::vector<world::Kit>& mods) {
    std::unordered_set<std::string_view> names;
    for (const world::Kit& kit : mods) {
        names.insert(kit.name);
    }
    for (const world::Kit& kit : kits) {
        names.erase(kit.name);
    }
    if (names.empty()) return std::nullopt;
    for (const Entity& e : scene.entities()) {
        if (e.person == 0 && e.shape == world::Shape::kit && names.contains(e.kit)) {
            return "entity " + std::to_string(e.id) + " places the kit \"" + e.kit + "\"";
        }
    }
    for (const world::Prefab& prefab : scene.prefabs) {
        for (const Entity& part : prefab.parts) {
            if (part.shape == world::Shape::kit && names.contains(part.kit)) {
                return "prefab \"" + prefab.name + "\" places the kit \"" + part.kit + "\"";
            }
        }
    }
    for (const world::ScatterLayer& layer : scene.scatter) {
        for (const world::ScatterItem& item : layer.items) {
            if (item.shape == world::Shape::kit && names.contains(item.kit)) {
                return "the scatter layer \"" + layer.name + "\" places the kit \"" + item.kit + "\"";
            }
        }
    }
    for (usize k = 0; k < scene.recipe.steps.size(); ++k) {
        const world::RecipeStep& step = scene.recipe.steps[k];
        for (const world::RoadPropRule& rule : step.props) {
            if (names.contains(rule.kit)) return "the ground recipe's step " + std::to_string(k) + " stands the kit \"" + rule.kit + "\"";
        }
        for (const world::RoadPropChange& change : step.prop_changes) {
            if (names.contains(change.kit)) return "the ground recipe's step " + std::to_string(k) + " stands the kit \"" + change.kit + "\"";
        }
    }
    return std::nullopt;
}

} // namespace

WorldStreaming::Own WorldStreaming::own(const world::Scene& scene, std::vector<std::string>* not_kept) const {
    if (!m_mods.any) {
        return {scene.places, scene.person_looks, scene.routines, scene.behaviours, scene.people, scene.kits};
    }
    return {world::world_own<world::Place>(m_index.places, m_mods.places, scene.places, not_kept),
            world::world_own<world::PersonLook>(m_index.person_looks, m_mods.person_looks, scene.person_looks, not_kept),
            world::world_own<world::Routine>(m_index.routines, m_mods.routines, scene.routines, not_kept),
            world::world_own<world::Behaviour>(m_index.behaviours, m_mods.behaviours, scene.behaviours, not_kept),
            world::world_own_people(m_mods.people, scene.people, not_kept),
            // (No mod brought a kit: the scene's are the world's, as they are.)
            m_mods.kits.empty() ? scene.kits : world::world_own<world::Kit>(m_index.kits, m_mods.kits, scene.kits, not_kept)};
}

WorldStreaming::Saved WorldStreaming::write(const world::Scene& scene, std::vector<std::string> meshes) {
    Saved saved;
    // The world's own, without what mods brought: it must load without them.
    Own owned = own(scene, &saved.mods_not_kept);
    if (m_mods.any) {
        std::optional<std::string> wrong = world::check_people(owned.places, owned.person_looks, owned.routines, owned.people, scene.next_person_id);
        if (!wrong) {
            wrong = world::check_behaviours(owned.behaviours, owned.people);
        }
        if (wrong) {
            return {"the world cannot be saved: without its mods it would not load (" + *wrong +
                    "). Where its people use what only a mod brings, give them the world's own, or make one for the world under another name"};
        }
    }
    if (m_mods.any && !m_mods.kits.empty()) {
        if (const auto placed = places_mods_kit(scene, owned.kits, m_mods.kits)) {
            return {"the world cannot be saved: " + *placed +
                    " that only a mod brings, and without the mod it is not there (a scatter layer placing it "
                    "would stop the world loading). Remove those, or make a kit for the world under another name"};
        }
    }
    for (const world::PersonLook& look : owned.person_looks) {
        meshes.push_back(MeshLibrary::normalize(look.mesh));
    }
    for (const world::Kit& kit : owned.kits) {
        world::each_piece(kit, [&meshes](const world::KitPiece& piece) {
            if (piece.shape == world::Shape::mesh) meshes.push_back(MeshLibrary::normalize(piece.mesh));
        });
    }
    // What the scene holds, by cell.
    std::unordered_map<CellCoord, std::vector<Entity>, world::CellCoordHash> members;
    for (const Entity& e : scene.entities()) {
        if (e.person == 0) members[world::cell_of(e.transform.position)].push_back(e);
    }
    const world::Terrain& terrain = scene.terrain;
    for (const auto& [coord, heights] : terrain.tiles()) {
        members[coord]; // a cell with ground has a file
    }
    for (const auto& [coord, damage] : scene.damage()) {
        members[coord]; // and one with kept damage
    }
    // The tiles in the files of cells on disk that the scene has no tile
    // in, kept when the file is written again.
    std::unordered_map<CellCoord, world::Terrain::Heights, world::CellCoordHash> kept_heights;
    std::unordered_map<CellCoord, world::Terrain::Paint, world::CellCoordHash> kept_paint; // their paint
    // The same for their kept damage, when the scene has none there.
    std::unordered_map<CellCoord, world::CellDamage, world::CellCoordHash> kept_damage;
    // Cells on disk that an entity of the scene was read from or saved to,
    // and has left since (moved, or put back elsewhere by an undo): their
    // file is written again without it, so it is in one file only.
    for (const Entity& e : scene.entities()) {
        const auto origin = m_origin.find(e.id);
        if (origin == m_origin.end() || origin->second == world::cell_of(e.transform.position)) continue;
        const auto cell = m_cells.find(origin->second);
        // One that could not be read refuses the save (below): written
        // around, it would keep a second copy for when it is fixed.
        if (cell != m_cells.end() && cell->second.state != State::loaded) members[origin->second];
    }
    for (const auto& [coord, cell] : m_cells) {
        if (cell.state == State::failed && members.contains(coord)) {
            return {"cell [" + std::to_string(coord.x) + ", " + std::to_string(coord.z) +
                    "]'s file could not be read (see the log): fix or remove " + path_to_utf8(cell_path(coord)) +
                    " before saving"};
        }
    }
    // The tiles must all be one spacing: the scene's, unless it has none
    // (then the world's stays). Commands keep them so; this is the guard.
    const bool on_disk_ground = std::any_of(m_ground.begin(), m_ground.end(), [&](CellCoord c) {
        const auto it = m_cells.find(c);
        return it != m_cells.end() && it->second.state != State::loaded;
    });
    if (!terrain.empty() && on_disk_ground && terrain.samples() != m_index.terrain_samples) {
        return {"the terrain is " + std::to_string(terrain.samples()) + " samples a side (an undo put back "
                "tiles of an older spacing) and the world's tiles on disk are " +
                std::to_string(m_index.terrain_samples) + ": undo further, or remove_terrain all, to save"};
    }
    const u32 samples = !terrain.empty() || !on_disk_ground ? terrain.samples() : m_index.terrain_samples;
    // While files hold tiles of the old spacing, the first index keeps it
    // (a save cut short then leaves files and index agreeing); the last
    // one, after every file is written, has the new.
    if (m_ground.empty()) m_index.terrain_samples = samples;
    m_index.terrain_material = terrain.material;
    // The index first, with the next id past every id about to be written
    // and every cell about to have a file, so a save cut short never hands
    // out ids on disk nor loses track of a file (a listed file that is
    // missing loads as an empty cell).
    m_ids_seen = std::max(m_ids_seen, scene.next_id());
    m_index.next_id = std::max(m_index.next_id, m_ids_seen);
    for (const auto& [coord, list] : members) {
        if (!m_cells.contains(coord)) m_index.cells.push_back(coord);
    }
    // Every cell about to hold a tile too (listed with a file, or not, is
    // harmless; a tile not listed would be missed by what reads the list).
    m_index.terrain_cells.assign(m_ground.begin(), m_ground.end());
    for (const auto& [coord, heights] : terrain.tiles()) {
        if (!m_ground.contains(coord)) m_index.terrain_cells.push_back(coord);
    }
    // The far ground owed if the save is cut short: every tile that may change
    // (put says exactly which do), and what was owed already.
    std::unordered_set<CellCoord, world::CellCoordHash> may_owe = m_far_owed;
    for (const auto& [coord, heights] : terrain.tiles()) {
        const auto it = m_cells.find(coord);
        if (it == m_cells.end() || it->second.state != State::loaded || !same_tile(terrain, coord, it->second)) {
            may_owe.insert(coord);
        }
    }
    for (const CellCoord coord : m_loaded) {
        if (m_cells[coord].saved_tile && terrain.find(coord) == nullptr) may_owe.insert(coord);
    }
    m_index.far_owed.assign(may_owe.begin(), may_owe.end());
    m_index.far_owed_2.assign(m_far_owed2.begin(), m_far_owed2.end());
    // What is seen from afar, at least as far as any cell about to be written may be (put
    // says exactly): a save cut short never leaves a giant in a file the index does not know.
    {
        std::unordered_map<CellCoord, float, world::CellCoordHash> may_see = m_seen_far;
        for (const auto& [coord, list] : members) {
            const float was = seen_far(coord);
            const float seen = std::max(was, seen_of(list, was));
            if (seen > 0.0f) may_see[coord] = seen;
        }
        m_index.seen_far.clear();
        for (const auto& [coord, metres] : may_see) m_index.seen_far.push_back({coord, metres});
    }
    if (!write_text(m_folder / "world.json", world::save_world_index(m_index))) {
        return {"could not write " + path_to_utf8(m_folder / "world.json")};
    }
    // Cells on disk (or parsed, not yet added) that the scene has entities
    // in: their file's other entities are kept.
    for (auto& [coord, list] : members) {
        const auto it = m_cells.find(coord);
        if (it == m_cells.end() || it->second.state == State::loaded) {
            continue;
        }
        std::vector<Entity> from_file;
        std::optional<world::Terrain::Heights> heights_from_file;
        world::Terrain::Paint paint_from_file;
        world::CellDamage damage_from_file;
        if (it->second.state == State::ready) {
            for (const Read& r : m_ready) {
                if (r.cell == coord) {
                    from_file = r.entities;
                    heights_from_file = r.heights;
                    paint_from_file = r.paint;
                    damage_from_file = r.damage;
                }
            }
        } else if (const auto text = read_text(cell_path(coord))) {
            if (const auto bad = world::load_cell(*text, coord, m_index.terrain_samples, from_file, heights_from_file,
                                                  &damage_from_file, &paint_from_file)) {
                return {path_to_utf8(cell_path(coord)) + ": " + bad->message};
            }
        } else if (std::error_code error; !std::filesystem::exists(cell_path(coord), error) && !error) {
            // Listed but gone (a save cut short, or removed by hand): an
            // empty cell, as streaming takes it.
            log_warning("world", "could not open " + path_to_utf8(cell_path(coord)) + "; the cell is taken as empty");
        } else {
            return {"could not open " + path_to_utf8(cell_path(coord))};
        }
        for (Entity& e : from_file) {
            if (scene.find(e.id) == nullptr) list.push_back(std::move(e));
        }
        if (heights_from_file && terrain.find(coord) == nullptr) {
            if (heights_from_file->size() != usize{terrain.samples()} * terrain.samples()) {
                return {path_to_utf8(cell_path(coord)) + ": its terrain tile is not " +
                        std::to_string(terrain.samples()) + " samples a side, as the terrain is"};
            }
            kept_heights[coord] = std::move(*heights_from_file);
            if (!paint_from_file.empty()) kept_paint[coord] = std::move(paint_from_file);
        }
        if (!damage_from_file.empty() && scene.damage_in(coord) == nullptr) {
            kept_damage[coord] = std::move(damage_from_file);
        }
    }
    // Write what differs from its file. Every loaded cell is looked at,
    // whether or not it still has entities. The bookkeeping follows each
    // file as it is written, so a save cut short leaves it true.
    const auto put = [&](CellCoord coord, std::vector<Entity>& list) -> bool {
        const auto it = m_cells.find(coord);
        const world::Terrain::Heights* heights = terrain.find(coord);
        const world::Terrain::Paint* paint = terrain.paint(coord);
        if (heights == nullptr) {
            const auto kept = kept_heights.find(coord);
            if (kept != kept_heights.end()) heights = &kept->second;
            const auto kept_p = kept_paint.find(coord);
            paint = kept_p != kept_paint.end() ? &kept_p->second : nullptr;
        }
        const bool tile_changed = it == m_cells.end()                 ? heights != nullptr
                                  : it->second.state == State::loaded ? !same_tile(terrain, coord, it->second)
                                                                      : terrain.find(coord) != nullptr;
        // The far ground over it is owed (written after the cells; kept owed
        // across a save cut short, until its chunk is written).
        if (tile_changed || (heights == nullptr && m_ground.contains(coord))) m_far_owed.insert(coord);
        const world::CellDamage* damage = scene.damage_in(coord);
        if (damage == nullptr) {
            const auto kept = kept_damage.find(coord);
            if (kept != kept_damage.end()) damage = &kept->second;
        }
        if (damage != nullptr && damage->empty()) damage = nullptr; // "none here": none written
        if (list.empty() && heights == nullptr && damage == nullptr) {
            if (it != m_cells.end()) {
                std::error_code error;
                std::filesystem::remove(cell_path(coord), error);
                if (error) {
                    saved.error = "could not remove " + path_to_utf8(cell_path(coord)) + ": " + error.message();
                    return false;
                }
                ++saved.cells_removed;
                forget(coord);
            }
            return true;
        }
        std::sort(list.begin(), list.end(), by_id);
        const bool same = it != m_cells.end() && it->second.state == State::loaded &&
                          same_tile(terrain, coord, it->second) && same_paint(terrain, coord, it->second) &&
                          same_damage(scene, coord, it->second) && list == it->second.saved;
        if (!same) {
            if (!write_text(cell_path(coord), world::save_cell(coord, list, heights, damage, paint))) {
                saved.error = "could not write " + path_to_utf8(cell_path(coord));
                return false;
            }
            ++saved.cells_written;
        }
        for (const Entity& e : list) m_origin[e.id] = coord;
        if (const float seen = seen_of(list, seen_far(coord)); seen > 0.0f) {
            m_seen_far[coord] = seen;
        } else {
            m_seen_far.erase(coord);
        }
        if (heights != nullptr) {
            m_ground.insert(coord);
        } else {
            m_ground.erase(coord);
        }
        // A loaded cell's tile is the scene's (kept ones are for cells on disk).
        const auto keep_tile = [&](Cell& cell) {
            cell.saved_tile = heights != nullptr;
            cell.saved_version = terrain.version(coord);
            cell.saved_paint_version = terrain.paint_version(coord);
            cell.saved_damage = damage != nullptr ? *damage : world::CellDamage{};
        };
        if (it == m_cells.end()) {
            Cell& cell = m_cells[coord]; // new: all of it is in the scene
            ++m_count[static_cast<usize>(State::on_disk)];
            set_state(coord, cell, State::loaded);
            cell.saved = std::move(list);
            keep_tile(cell);
            cell.written = ++m_writes;
            return true;
        }
        Cell& cell = it->second;
        if (!same) cell.written = ++m_writes;
        if (cell.state == State::loaded) {
            cell.saved = std::move(list);
            keep_tile(cell);
        } else {
            // On disk with some entities in the scene: stays on disk, and
            // is read in full next (the scene's entities win at insert).
            set_state(coord, cell, State::on_disk);
            cell.saved = {};
            cell.saved_tile = false;
            cell.saved_version = 0;
            cell.saved_paint_version = 0;
            cell.saved_damage = {};
            std::erase_if(m_ready, [&](const Read& r) { return r.cell == coord; });
        }
        return true;
    };
    for (auto& [coord, list] : members) {
        if (!put(coord, list)) return saved;
    }
    std::vector<CellCoord> emptied;
    for (const auto& [coord, cell] : m_cells) {
        if (cell.state == State::loaded && !members.contains(coord)) emptied.push_back(coord);
    }
    for (const CellCoord coord : emptied) {
        std::vector<Entity> none;
        if (!put(coord, none)) return saved;
    }
    if (!write_far(scene, kept_heights, saved)) return saved;
    m_index.lighting = scene.lighting;
    m_index.kits = std::move(owned.kits);
    m_index.prefabs = scene.prefabs;
    m_index.scatter = scene.scatter;
    m_index.scatter_graphs = scene.scatter_graphs;
    m_index.weather = scene.weather;
    m_index.clock = scene.clock;
    m_index.player_start = scene.player_start;
    m_index.fall_limit = scene.fall_limit;
    m_index.destruction = scene.destruction;
    m_index.run = scene.run;
    m_index.camera_rigs = scene.camera_rigs;
    m_index.key_binds = scene.key_binds;
    m_index.languages = scene.languages;
    m_index.ui_fonts = scene.ui_fonts;
    m_index.triggers = scene.triggers;
    m_index.uses = scene.uses;
    m_index.nav_links = scene.nav_links;
    m_index.character_animations = scene.character_animations();
    m_index.water = scene.water;
    m_index.recipe = scene.recipe;
    m_index.places = std::move(owned.places);
    m_index.person_looks = std::move(owned.person_looks);
    m_index.routines = std::move(owned.routines);
    m_index.behaviours = std::move(owned.behaviours);
    m_index.people = std::move(owned.people);
    m_index.next_person_id = scene.next_person_id;
    m_index.routes = scene.routes;
    m_index.particle_looks = scene.particle_looks;
    m_index.effects = scene.effects;
    m_index.cutscenes = scene.cutscenes;
    m_index.sound_emitters = scene.sound_emitters;
    m_index.reverb_zones = scene.reverb_zones;
    m_index.look_zones = scene.look_zones;
    m_index.building_sets = scene.building_sets;
    m_index.buildings = scene.buildings;
    m_index.models = scene.models;
    m_index.weather_zones = scene.weather_zones;
    m_index.weather_everywhere = scene.weather_everywhere;
    m_index.weather_on_lens = scene.weather_on_lens;
    m_index.icicles = scene.icicles;
    m_index.terrain_cells.assign(m_ground.begin(), m_ground.end());
    m_index.terrain_samples = samples;
    m_index.far_owed.assign(m_far_owed.begin(), m_far_owed.end()); // empty, unless chunks failed
    m_index.far_owed_2.assign(m_far_owed2.begin(), m_far_owed2.end());
    m_index.seen_far.clear();
    for (const auto& [coord, metres] : m_seen_far) m_index.seen_far.push_back({coord, metres});
    for (std::string& m : meshes) {
        m_index.meshes.push_back(std::move(m));
    }
    std::sort(m_index.meshes.begin(), m_index.meshes.end());
    m_index.meshes.erase(std::unique(m_index.meshes.begin(), m_index.meshes.end()), m_index.meshes.end());
    // Which may be read as their cells come: plain ones by the library's word; one it has not read
    // (never come near since the world opened) as it was.
    {
        const std::unordered_set<std::string> was(m_index.meshes_later.begin(), m_index.meshes_later.end());
        m_index.meshes_later.clear();
        for (const std::string& m : m_index.meshes) {
            const MeshLibrary::Mesh* known = library != nullptr ? library->find_normalized(m) : nullptr;
            if (known != nullptr ? library->plain(*known) : was.contains(m)) m_index.meshes_later.push_back(m);
        }
    }
    m_index.cells.clear();
    for (const auto& [coord, cell] : m_cells) {
        m_index.cells.push_back(coord);
    }
    if (!write_text(m_folder / "world.json", world::save_world_index(m_index))) {
        saved.error = "could not write " + path_to_utf8(m_folder / "world.json");
        return saved;
    }
    saved.cells = static_cast<u32>(m_cells.size());
    return saved;
}

bool WorldStreaming::write_far(const world::Scene& scene,
                               const std::unordered_map<CellCoord, world::Terrain::Heights, world::CellCoordHash>& kept,
                               Saved& saved) {
    const auto& changed = m_far_owed;
    using Heights = world::Terrain::Heights;
    constexpr usize k_chunk = usize{world::k_far_samples} * world::k_far_samples;
    const auto none = [] { return Heights(k_chunk, std::numeric_limits<float>::quiet_NaN()); };
    const auto empty = [](const Heights& h) { return std::all_of(h.begin(), h.end(), [](float v) { return std::isnan(v); }); };
    // A chunk's file, if there is one (an unreadable one is written afresh).
    const auto read_chunk = [&](u32 level, CellCoord chunk) -> std::optional<Heights> {
        if (!m_far[level - 1].contains(chunk)) return std::nullopt;
        const auto text = read_text(far_chunk_path(level, chunk));
        Heights h;
        if (!text) {
            log_warning("world", "could not open " + path_to_utf8(far_chunk_path(level, chunk)) + "; written afresh");
            return std::nullopt;
        }
        if (const auto bad = world::load_far_chunk(*text, level, chunk, h)) {
            log_warning("world", path_to_utf8(far_chunk_path(level, chunk)) + ": " + bad->message + "; written afresh");
            return std::nullopt;
        }
        return h;
    };
    // Writes (or, with no ground left, removes) a chunk's file.
    const auto put_chunk = [&](u32 level, CellCoord chunk, Heights heights) -> bool {
        const std::filesystem::path path = far_chunk_path(level, chunk);
        std::error_code error;
        if (empty(heights)) {
            if (m_far[level - 1].contains(chunk)) {
                std::filesystem::remove(path, error);
                if (error) {
                    saved.error = "could not remove " + path_to_utf8(path) + ": " + error.message();
                    return false;
                }
                m_far[level - 1].erase(chunk);
                ++saved.chunks_written;
                saved.chunks.push_back({level, chunk, std::nullopt});
            }
            return true;
        }
        std::filesystem::create_directories(path.parent_path(), error);
        if (error || !write_text(path, world::save_far_chunk(level, chunk, heights))) {
            saved.error = "could not write " + path_to_utf8(path);
            return false;
        }
        m_far[level - 1].insert(chunk);
        ++saved.chunks_written;
        saved.chunks.push_back({level, chunk, std::move(heights)});
        return true;
    };
    // Level 1, over the changed cells: the file's heights where nothing
    // changed, the tiles (the scene's, kept ones, or read from their cell's
    // file when the chunk had no file yet) elsewhere.
    std::unordered_set<CellCoord, world::CellCoordHash> chunks1;
    for (const CellCoord c : changed) chunks1.insert(world::far_chunk_of_cell(c, 1));
    std::unordered_map<CellCoord, std::optional<Heights>, world::CellCoordHash> made1; // nullopt: no ground
    const u32 samples = scene.terrain.samples();
    const auto side = [](usize size) {
        u32 n = 1;
        while (usize{n} * n < size) n *= 2;
        return n;
    };
    for (const CellCoord chunk : chunks1) {
        const std::optional<Heights> file = read_chunk(1, chunk);
        Heights heights = file ? *file : none();
        for (i32 b = 0; b < world::k_far_branch; ++b) {
            for (i32 a = 0; a < world::k_far_branch; ++a) {
                const CellCoord cell{chunk.x * world::k_far_branch + a, chunk.z * world::k_far_branch + b};
                const Heights* tile = scene.terrain.find(cell);
                if (tile == nullptr) {
                    if (const auto k = kept.find(cell); k != kept.end()) tile = &k->second;
                }
                std::optional<Heights> from_file;
                if (tile == nullptr && m_ground.contains(cell)) {
                    if (file && !changed.contains(cell)) continue; // as the chunk's file has it
                    // On disk only, and the chunk's file is not to be trusted with it: its own file.
                    std::vector<Entity> entities;
                    if (const auto text = read_text(cell_path(cell))) {
                        if (const auto bad = world::load_cell(*text, cell, m_index.terrain_samples, entities, from_file)) {
                            log_warning("world", path_to_utf8(cell_path(cell)) + ": " + bad->message);
                            from_file.reset();
                        }
                    }
                    if (from_file && from_file->size() == usize{side(from_file->size())} * side(from_file->size())) {
                        tile = &*from_file;
                    }
                }
                // A tile read from its file has the file's spacing (the scene's when it has tiles).
                const u32 n = tile == nullptr ? world::k_far_samples : (from_file && tile == &*from_file) ? side(tile->size()) : samples;
                world::far_fill(1, chunk, cell, tile, n, heights);
            }
        }
        made1[chunk] = empty(heights) ? std::nullopt : std::optional<Heights>(heights);
        if (!put_chunk(1, chunk, std::move(heights))) return false;
        for (i32 b = 0; b < world::k_far_branch; ++b) {
            for (i32 a = 0; a < world::k_far_branch; ++a) {
                m_far_owed.erase({chunk.x * world::k_far_branch + a, chunk.z * world::k_far_branch + b});
            }
        }
        m_far_owed2.insert(chunk);
    }
    // Level 2, over the level-1 chunks written (this save or one cut short).
    std::unordered_set<CellCoord, world::CellCoordHash> chunks2;
    for (const CellCoord c : m_far_owed2) chunks2.insert(world::far_parent(c));
    for (const CellCoord chunk : chunks2) {
        const std::optional<Heights> file = read_chunk(2, chunk);
        Heights heights = file ? *file : none();
        for (i32 b = 0; b < world::k_far_branch; ++b) {
            for (i32 a = 0; a < world::k_far_branch; ++a) {
                const CellCoord child{chunk.x * world::k_far_branch + a, chunk.z * world::k_far_branch + b};
                std::optional<Heights> h;
                if (const auto m = made1.find(child); m != made1.end()) {
                    h = m->second;
                } else if (file && !m_far_owed2.contains(child)) {
                    continue; // as the chunk's file has it
                } else {
                    h = read_chunk(1, child);
                }
                world::far_fill(2, chunk, child, h ? &*h : nullptr, world::k_far_samples, heights);
            }
        }
        if (!put_chunk(2, chunk, std::move(heights))) return false;
        for (i32 b = 0; b < world::k_far_branch; ++b) {
            for (i32 a = 0; a < world::k_far_branch; ++a) {
                m_far_owed2.erase({chunk.x * world::k_far_branch + a, chunk.z * world::k_far_branch + b});
            }
        }
    }
    return true;
}

bool WorldStreaming::all_loaded() const { return m_loaded.size() == m_cells.size(); }

void WorldStreaming::set_held(const std::unordered_set<CellCoord, world::CellCoordHash>& cells) {
    m_held.clear();
    for (const CellCoord c : cells) {
        if (m_cells.contains(c)) m_held.insert(c);
    }
}

void WorldStreaming::bring(std::vector<CellCoord> cells) {
    m_brought.clear();
    for (const CellCoord c : cells) {
        if (m_cells.contains(c)) m_brought.insert(c);
    }
}

u32 WorldStreaming::unsaved_cells(const world::Scene& scene) const {
    std::unordered_map<CellCoord, std::vector<const Entity*>, world::CellCoordHash> members;
    for (const Entity& e : scene.entities()) {
        if (e.person == 0) members[world::cell_of(e.transform.position)].push_back(&e);
    }
    for (const auto& [coord, heights] : scene.terrain.tiles()) {
        members[coord];
    }
    for (const auto& [coord, damage] : scene.damage()) {
        members[coord];
    }
    u32 unsaved = 0;
    for (auto& [coord, list] : members) {
        const auto it = m_cells.find(coord);
        if (it == m_cells.end() || it->second.state != State::loaded) {
            ++unsaved; // no file yet, or entities, a tile or damage in a cell still on disk
        } else if (!same_tile(scene.terrain, coord, it->second) || !same_paint(scene.terrain, coord, it->second) ||
                   !same_damage(scene, coord, it->second) || !matches(list, it->second.saved)) {
            ++unsaved;
        }
    }
    for (const CellCoord coord : m_loaded) {
        unsaved += members.contains(coord) ? 0u : 1u; // emptied
    }
    return unsaved;
}

bool WorldStreaming::unsaved_settings(const world::Scene& scene) const {
    // (With mods on, the scene's are not the file's: the world's own among them are what is compared.
    // A mods' thing changed in the scene is not unsaved: it is not the world's to save.)
    bool same_people_things = false; // (and kits)
    if (m_mods.any) {
        same_people_things =
            world::world_own<world::Place>(m_index.places, m_mods.places, scene.places) == m_index.places &&
            world::world_own<world::PersonLook>(m_index.person_looks, m_mods.person_looks, scene.person_looks) == m_index.person_looks &&
            world::world_own<world::Routine>(m_index.routines, m_mods.routines, scene.routines) == m_index.routines &&
            world::world_own<world::Behaviour>(m_index.behaviours, m_mods.behaviours, scene.behaviours) == m_index.behaviours &&
            world::world_own_people_are(m_index.people, m_mods.people, scene.people) &&
            (m_mods.kits.empty() ? scene.kits == m_index.kits
                                 : world::world_own<world::Kit>(m_index.kits, m_mods.kits, scene.kits) == m_index.kits);
    } else {
        same_people_things = scene.places == m_index.places && scene.person_looks == m_index.person_looks &&
                             scene.routines == m_index.routines && scene.behaviours == m_index.behaviours &&
                             scene.people == m_index.people && scene.kits == m_index.kits;
    }
    return !(scene.lighting == m_index.lighting) || !(scene.prefabs == m_index.prefabs) ||
           !(scene.scatter == m_index.scatter) || !(scene.scatter_graphs == m_index.scatter_graphs) || !(scene.recipe == m_index.recipe) || !(scene.weather == m_index.weather) ||
           !(scene.clock == m_index.clock) || !(scene.player_start == m_index.player_start) || !(scene.fall_limit == m_index.fall_limit) || !(scene.destruction == m_index.destruction) || !(scene.run == m_index.run) || !(scene.camera_rigs == m_index.camera_rigs) || !(scene.key_binds == m_index.key_binds) || !(scene.languages == m_index.languages) || !(scene.ui_fonts == m_index.ui_fonts) || !(scene.triggers == m_index.triggers) || !(scene.uses == m_index.uses) || !(scene.nav_links == m_index.nav_links) || !(scene.character_animations() == m_index.character_animations) || !(scene.water == m_index.water) || !same_people_things ||
           scene.next_person_id != m_index.next_person_id ||
           !(scene.routes == m_index.routes) ||
           !(scene.particle_looks == m_index.particle_looks) || !(scene.effects == m_index.effects) ||
           !(scene.cutscenes == m_index.cutscenes) || !(scene.sound_emitters == m_index.sound_emitters) ||
           !(scene.reverb_zones == m_index.reverb_zones) || !(scene.look_zones == m_index.look_zones) ||
           !(scene.building_sets == m_index.building_sets) || !(scene.buildings == m_index.buildings) || !(scene.models == m_index.models) ||
           !(scene.weather_zones == m_index.weather_zones) || scene.weather_everywhere != m_index.weather_everywhere ||
           scene.weather_on_lens != m_index.weather_on_lens || scene.icicles != m_index.icicles;
}

StreamingStats WorldStreaming::stats() const {
    StreamingStats s = m_totals;
    s.cells = static_cast<u32>(m_cells.size());
    s.loaded = m_count[static_cast<usize>(State::loaded)];
    s.reading = m_count[static_cast<usize>(State::reading)];
    s.waiting = m_count[static_cast<usize>(State::ready)];
    s.failed = m_count[static_cast<usize>(State::failed)];
    s.ground = static_cast<u32>(m_ground.size());
    s.seen_far = static_cast<u32>(m_seen_far.size());
    s.held = static_cast<u32>(m_held.size());
    return s;
}

} // namespace giant::editor
