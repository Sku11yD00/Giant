#include "giant/world/terrain.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace giant::world {

bool valid_terrain_samples(u32 samples) {
    return samples >= k_min_terrain_samples && samples <= k_max_terrain_samples && (samples & (samples - 1)) == 0;
}

// --- Terrain ----------------------------------------------------------------------

Terrain::Identity::Identity() {
    static std::atomic<u64> next{1};
    value = next.fetch_add(1, std::memory_order_relaxed);
}

Terrain::Identity& Terrain::Identity::operator=(const Identity&) {
    value = Identity().value;
    return *this;
}

namespace {
std::atomic<u64> g_next_version{1};
u64 next_version() { return g_next_version.fetch_add(1, std::memory_order_relaxed); }
} // namespace

u64 Terrain::latest_version() { return g_next_version.load(std::memory_order_relaxed) - 1; }

Terrain::Terrain(double tile_size, bool holes) : m_tile_size(tile_size), m_holes(holes) {
    GIANT_ASSERT(tile_size > 0.0, "terrain tiles have a positive size");
}

CellCoord Terrain::tile_of(double x, double z) const {
    const auto axis = [&](double v) {
        const double t = std::floor(v / m_tile_size);
        return static_cast<i32>(std::clamp(t, static_cast<double>(std::numeric_limits<i32>::min()),
                                           static_cast<double>(std::numeric_limits<i32>::max())));
    };
    return {axis(x), axis(z)};
}

Terrain::Terrain(const Terrain& other)
    : material(other.material), m_tile_size(other.m_tile_size), m_holes(other.m_holes), m_samples(other.m_samples),
      m_tiles(other.m_tiles), m_versions(other.m_versions), m_paint(other.m_paint),
      m_paint_versions(other.m_paint_versions) {}

Terrain::Terrain(Terrain&& other) noexcept
    : material(other.material), m_tile_size(other.m_tile_size), m_holes(other.m_holes), m_samples(other.m_samples),
      m_tiles(std::move(other.m_tiles)),
      m_versions(std::move(other.m_versions)), m_paint(std::move(other.m_paint)),
      m_paint_versions(std::move(other.m_paint_versions)) {
    other.clear();
}

Terrain& Terrain::operator=(const Terrain& other) {
    if (this != &other) {
        *this = Terrain(other);
    }
    return *this;
}

Terrain& Terrain::operator=(Terrain&& other) noexcept {
    if (this != &other) {
        material = other.material;
        m_tile_size = other.m_tile_size;
        m_holes = other.m_holes;
        m_samples = other.m_samples;
        m_tiles = std::move(other.m_tiles);
        m_versions = std::move(other.m_versions);
        m_paint = std::move(other.m_paint);
        m_paint_versions = std::move(other.m_paint_versions);
        m_changes = {{}, true};
        m_physics_changes = {{}, true};
        m_paint_changes = {{}, true};
        m_identity = Identity();
        other.clear();
    }
    return *this;
}

bool Terrain::set_samples(u32 samples) {
    if (!m_tiles.empty() || !valid_terrain_samples(samples)) {
        return samples == m_samples && valid_terrain_samples(samples);
    }
    m_samples = samples;
    return true;
}

const Terrain::Heights* Terrain::find(CellCoord cell) const {
    const auto it = m_tiles.find(cell);
    return it == m_tiles.end() ? nullptr : &it->second;
}

Terrain::Heights* Terrain::modify(CellCoord cell) {
    const auto it = m_tiles.find(cell);
    if (it == m_tiles.end()) {
        return nullptr;
    }
    changed(cell);
    m_versions[cell] = next_version();
    return &it->second;
}

u64 Terrain::version(CellCoord cell) const {
    const auto it = m_versions.find(cell);
    return it == m_versions.end() ? 0 : it->second;
}

void Terrain::set(CellCoord cell, Heights heights) {
    GIANT_ASSERT(heights.size() == usize{m_samples} * m_samples, "a terrain tile has samples() squared heights");
    GIANT_ASSERT(std::all_of(heights.begin(), heights.end(),
                             [&](float h) {
                                 return (m_holes && std::isnan(h)) ||
                                        (std::isfinite(h) && std::fabs(h) <= k_max_terrain_height);
                             }),
                 "terrain heights are finite and within k_max_terrain_height");
    set_valid(cell, std::move(heights));
}

void Terrain::set_valid(CellCoord cell, Heights heights) {
    GIANT_ASSERT(heights.size() == usize{m_samples} * m_samples, "a terrain tile has samples() squared heights");
    m_tiles[cell] = std::move(heights);
    m_versions[cell] = next_version();
    changed(cell);
}

void Terrain::restore(CellCoord cell, Heights heights, u64 version) {
    // (What a tile held: checked when it was set.)
    set_valid(cell, std::move(heights));
    if (version != 0) m_versions[cell] = version;
}

std::optional<Terrain::Heights> Terrain::remove(CellCoord cell) {
    const auto it = m_tiles.find(cell);
    if (it == m_tiles.end()) {
        return std::nullopt;
    }
    Heights out = std::move(it->second);
    m_tiles.erase(it);
    m_versions.erase(cell);
    changed(cell);
    if (m_paint.erase(cell) != 0) {
        m_paint_versions.erase(cell);
        paint_changed(cell);
    }
    return out;
}

void Terrain::clear() {
    m_tiles.clear();
    m_versions.clear();
    m_paint.clear();
    m_paint_versions.clear();
    m_changes = {{}, true};
    m_physics_changes = {{}, true};
    m_paint_changes = {{}, true};
    ++m_edits;
}

const Terrain::Paint* Terrain::paint(CellCoord cell) const {
    const auto it = m_paint.find(cell);
    return it == m_paint.end() ? nullptr : &it->second;
}

Terrain::Paint* Terrain::modify_paint(CellCoord cell) {
    if (!m_tiles.contains(cell)) return nullptr;
    Paint& p = m_paint[cell];
    if (p.empty()) p.assign(usize{m_samples} * m_samples * k_paint_channels, 0);
    m_paint_versions[cell] = next_version();
    paint_changed(cell);
    return &p;
}

bool Terrain::set_paint(CellCoord cell, Paint paint) {
    if (!m_tiles.contains(cell)) return false;
    GIANT_ASSERT(paint.empty() || paint.size() == usize{m_samples} * m_samples * k_paint_channels,
                 "a tile's paint has samples() squared times k_paint_channels weights");
    if (std::all_of(paint.begin(), paint.end(), [](u8 w) { return w == 0; })) {
        if (m_paint.erase(cell) == 0) return true; // none before, none now
        m_paint_versions.erase(cell);
    } else {
        m_paint[cell] = std::move(paint);
        m_paint_versions[cell] = next_version();
    }
    paint_changed(cell);
    return true;
}

bool Terrain::restore_paint(CellCoord cell, Paint paint, u64 version) {
    if (!set_paint(cell, std::move(paint))) return false;
    if (version != 0 && m_paint.contains(cell)) m_paint_versions[cell] = version;
    return true;
}

Terrain::Paint Terrain::take_paint(CellCoord cell) {
    const auto it = m_paint.find(cell);
    if (it == m_paint.end()) return {};
    Paint out = std::move(it->second);
    m_paint.erase(it);
    m_paint_versions.erase(cell);
    paint_changed(cell);
    return out;
}

u64 Terrain::paint_version(CellCoord cell) const {
    const auto it = m_paint_versions.find(cell);
    return it == m_paint_versions.end() ? 0 : it->second;
}

void Terrain::paint_changed(CellCoord cell) {
    if (m_paint_changes.all) return;
    if (m_paint_changes.tiles.size() >= 4096 + m_paint.size()) {
        m_paint_changes.tiles.clear();
        m_paint_changes.tiles.shrink_to_fit();
        m_paint_changes.all = true;
        return;
    }
    m_paint_changes.tiles.push_back(cell);
}

TerrainChanges Terrain::take_paint_changes() {
    TerrainChanges out = std::move(m_paint_changes);
    m_paint_changes = {};
    return out;
}

void Terrain::changed(CellCoord cell) {
    ++m_edits;
    for (TerrainChanges* log : {&m_changes, &m_physics_changes}) {
        if (log->all) continue;
        // Nobody may be taking them: past a point "everything" says it in less memory.
        if (log->tiles.size() >= 4096 + m_tiles.size()) {
            log->tiles.clear();
            log->tiles.shrink_to_fit();
            log->all = true;
            continue;
        }
        log->tiles.push_back(cell);
    }
}

TerrainChanges Terrain::take_changes() {
    TerrainChanges out = std::move(m_changes);
    m_changes = {};
    return out;
}

TerrainChanges Terrain::take_physics_changes() {
    TerrainChanges out = std::move(m_physics_changes);
    m_physics_changes = {};
    return out;
}

namespace {

// Rounds towards minus infinity (C++ division rounds towards zero).
i64 floor_div(i64 a, i64 b) {
    const i64 q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

constexpr i64 k_i32_min = std::numeric_limits<i32>::min();
constexpr i64 k_i32_max = std::numeric_limits<i32>::max();

} // namespace

std::optional<float> Terrain::sample(i64 i, i64 j, const CellCoord* home) const {
    const i64 n = m_samples;
    const auto tile_of = [&](i64 si, i64 sj, CellCoord& c) {
        const i64 cx = floor_div(si, n);
        const i64 cz = floor_div(sj, n);
        if (cx < k_i32_min || cx > k_i32_max || cz < k_i32_min || cz > k_i32_max) return false;
        c = {static_cast<i32>(cx), static_cast<i32>(cz)};
        return true;
    };
    for (const auto& [di, dj] : {std::pair<i64, i64>{0, 0}, {1, 0}, {0, 1}, {1, 1}}) {
        const i64 si = i - di;
        const i64 sj = j - dj;
        CellCoord c;
        if (!tile_of(si, sj, c)) continue;
        const Heights* t = find(c);
        if (t == nullptr) continue;
        // A tile touching home only at a corner, with no tile between them:
        // its corner is not home's (each keeps its own height there).
        if (home != nullptr && c.x != home->x && c.z != home->z && find({c.x, home->z}) == nullptr &&
            find({home->x, c.z}) == nullptr) {
            continue;
        }
        const float h = (*t)[static_cast<usize>((sj - i64{c.z} * n) * n + (si - i64{c.x} * n))];
        if (std::isnan(h)) return std::nullopt; // a hole: no ground here
        return h;
    }
    return std::nullopt;
}

std::optional<double> Terrain::height_at(double x, double z) const {
    // The tile the point is in, or the one it is the far edge of.
    CellCoord home = tile_of(x, z);
    const Heights* tile = find(home);
    if (tile == nullptr) {
        const bool on_x = x == home.x * m_tile_size && home.x > std::numeric_limits<i32>::min();
        const bool on_z = z == home.z * m_tile_size && home.z > std::numeric_limits<i32>::min();
        const CellCoord before[3] = {{home.x - (on_x ? 1 : 0), home.z},
                                     {home.x, home.z - (on_z ? 1 : 0)},
                                     {home.x - (on_x ? 1 : 0), home.z - (on_z ? 1 : 0)}};
        bool found = false;
        for (const CellCoord c : before) {
            if (!(c == home) && (tile = find(c)) != nullptr) {
                home = c;
                found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }
    const double s = spacing();
    // In samples from the cell's corner: [0, samples()].
    const double u = std::clamp((x - home.x * m_tile_size) / s, 0.0, static_cast<double>(m_samples));
    const double v = std::clamp((z - home.z * m_tile_size) / s, 0.0, static_cast<double>(m_samples));
    const double fu = std::min(std::floor(u), static_cast<double>(m_samples - 1));
    const double fv = std::min(std::floor(v), static_cast<double>(m_samples - 1));
    const i64 i = i64{home.x} * m_samples + static_cast<i64>(fu);
    const i64 j = i64{home.z} * m_samples + static_cast<i64>(fv);
    const double a = u - fu; // along x, 0 to 1
    const double b = v - fv; // along z
    // Corners of a square of the home tile, as its mesh has them (none at a
    // hole: a triangle with a corner in one is not drawn, nor solid).
    // The square's two triangles meet on its (0, 0)-(1, 1) diagonal.
    // (All but the last row and column of squares have every corner in the tile itself: read there, not looked for
    // in the map again corner by corner, which was most of what a look at the ground took.)
    const bool within = fu + 1.0 < static_cast<double>(m_samples) && fv + 1.0 < static_cast<double>(m_samples);
    const usize first = within ? static_cast<usize>(fv) * m_samples + static_cast<usize>(fu) : 0;
    const auto corner = [&](u32 di, u32 dj) -> std::optional<float> {
        if (!within) return sample(i + di, j + dj, &home);
        const float h = (*tile)[first + usize{dj} * m_samples + di];
        return std::isnan(h) ? std::nullopt : std::optional<float>(h);
    };
    const std::optional<float> c00 = corner(0, 0);
    const std::optional<float> c11 = corner(1, 1);
    if (b >= a) {
        const std::optional<float> c01 = corner(0, 1);
        if (!c00 || !c11 || !c01) return std::nullopt;
        const double h00 = *c00, h01 = *c01, h11 = *c11;
        return h00 + a * (h11 - h01) + b * (h01 - h00);
    }
    const std::optional<float> c10 = corner(1, 0);
    if (!c00 || !c11 || !c10) return std::nullopt;
    const double h00 = *c00, h10 = *c10, h11 = *c11;
    return h00 + a * (h10 - h00) + b * (h11 - h10);
}

// --- Hills ----------------------------------------------------------------------

namespace {

// A value from -1 to 1 for a lattice point: integer hashing only, so the
// same on every machine.
double lattice(i64 x, i64 z, u32 seed) {
    u64 h = static_cast<u64>(x) * 0x9E3779B97F4A7C15ull ^ static_cast<u64>(z) * 0xC2B2AE3D27D4EB4Full ^
            (u64{seed} + 0x165667B19E3779F9ull) * 0x27D4EB2F165667C5ull;
    h ^= h >> 31;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 29;
    return static_cast<double>(h >> 11) * (2.0 / 9007199254740992.0) - 1.0;
}

} // namespace

void hills_row(const HillsSettings& hills, double x0, double step, double z, std::span<float> out) {
    const u32 octaves = std::clamp<u32>(hills.octaves, 1, 8);
    const double size = std::max(static_cast<double>(hills.size), 1.0);
    const auto fade = [](double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); };
    // An octave at a time over a stretch of the row: along it the lattice
    // row and z's share are the octave's own, and the four lattice values
    // change only where x crosses a lattice line (smooth value noise, -1 to
    // 1, one lattice square per unit). Each sample's sum is added up in the
    // octaves' order, so a row is, bit for bit, its samples one at a time.
    constexpr usize k_stretch = 128;
    double sums[k_stretch];
    for (usize first = 0; first < out.size(); first += k_stretch) {
        const usize count = std::min(k_stretch, out.size() - first);
        std::fill(sums, sums + count, 0.0);
        double weight = 0.0;
        double scale = 1.0;
        double amplitude = 1.0;
        for (u32 o = 0; o < octaves; ++o) {
            const u32 seed = hills.seed + o * 7919u;
            const double zs = z * scale / size;
            const double fz = std::floor(zs);
            const i64 iz = static_cast<i64>(fz);
            const double b = fade(zs - fz);
            bool known = false;
            i64 at = 0;
            double v00 = 0.0, v10 = 0.0, v01 = 0.0, v11 = 0.0;
            for (usize i = 0; i < count; ++i) {
                const double x = x0 + static_cast<double>(first + i) * step;
                const double xs = x * scale / size;
                // (floor(xs), without the library's call: cut towards zero, a step down below it.)
                i64 ix = static_cast<i64>(xs);
                double fx = static_cast<double>(ix);
                if (fx > xs) {
                    fx -= 1.0;
                    --ix;
                }
                if (!known || ix != at) {
                    v00 = lattice(ix, iz, seed);
                    v10 = lattice(ix + 1, iz, seed);
                    v01 = lattice(ix, iz + 1, seed);
                    v11 = lattice(ix + 1, iz + 1, seed);
                    at = ix;
                    known = true;
                }
                const double a = fade(xs - fx);
                const double low = v00 + (v10 - v00) * a;
                const double high = v01 + (v11 - v01) * a;
                const double value = low + (high - low) * b;
                sums[i] += amplitude * value;
            }
            weight += amplitude;
            scale *= 2.0;
            amplitude *= 0.5;
        }
        for (usize i = 0; i < count; ++i) {
            const double h = static_cast<double>(hills.base) + static_cast<double>(hills.amplitude) * sums[i] / weight;
            out[first + i] = static_cast<float>(std::clamp(h, -static_cast<double>(k_max_terrain_height),
                                                           static_cast<double>(k_max_terrain_height)));
        }
    }
}

namespace {

// terrain.slang's hash (common.slang) and patch_noise, kept the same.
u32 patch_hash(u32 v) {
    const u32 state = v * 747796405u + 2891336453u;
    const u32 word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

// (x and z within the period: patch_wrapped's.)
double patch_wrapped(double v) {
    const double m = std::fmod(v, k_terrain_patch_period);
    return m < 0.0 ? m + k_terrain_patch_period : m;
}
float patch_noise(double x, double z, u32 cells, u32 salt) {
    const double qx = x * (static_cast<double>(cells) / k_terrain_patch_period);
    const double qz = z * (static_cast<double>(cells) / k_terrain_patch_period);
    const double ix = std::floor(qx);
    const double iz = std::floor(qz);
    const auto tx = static_cast<float>(qx - ix);
    const auto tz = static_cast<float>(qz - iz);
    const float ux = tx * tx * (3.0f - 2.0f * tx);
    const float uz = tz * tz * (3.0f - 2.0f * tz);
    const u32 x0 = static_cast<u32>(ix) % cells;
    const u32 z0 = static_cast<u32>(iz) % cells;
    const u32 x1 = (x0 + 1u) % cells;
    const u32 z1 = (z0 + 1u) % cells;
    const auto unit = [salt](u32 cx, u32 cz) {
        return static_cast<float>(patch_hash(cx + cz * 7919u + salt) & 0xFFFFu) / 65535.0f;
    };
    const float a = unit(x0, z0), b = unit(x1, z0), c = unit(x0, z1), d = unit(x1, z1);
    return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uz;
}

} // namespace

const char* to_string(GroundKind kind) {
    switch (kind) {
    case GroundKind::automatic: return "automatic";
    case GroundKind::rock: return "rock";
    case GroundKind::gravel: return "gravel";
    case GroundKind::dirt: return "dirt";
    case GroundKind::grass: return "grass";
    case GroundKind::sand: return "sand";
    case GroundKind::mud: return "mud";
    case GroundKind::snow: return "snow";
    }
    return "automatic";
}

std::optional<GroundKind> ground_kind_from_string(std::string_view name) {
    for (const GroundKind k : {GroundKind::automatic, GroundKind::rock, GroundKind::gravel, GroundKind::dirt, GroundKind::grass,
                               GroundKind::sand, GroundKind::mud, GroundKind::snow}) {
        if (name == to_string(k)) return k;
    }
    return std::nullopt;
}

GroundKind ground_kind_of(const TerrainLayer& layer) {
    if (layer.ground != GroundKind::automatic) return layer.ground;
    // The words of the images' file names (not their folders': a folder "Rocks" holds snow too),
    // lower case, split at anything not a letter: "Snow_Fresh_4K" is snow, fresh, k.
    std::vector<std::string> words;
    bool named = false;
    for (const std::string* path : {&layer.maps.base_color, &layer.maps.normal, &layer.maps.roughness_metal, &layer.maps.roughness,
                                    &layer.maps.occlusion, &layer.relief_map}) {
        const usize slash = path->find_last_of("/\\");
        const std::string_view name = slash == std::string::npos ? std::string_view(*path) : std::string_view(*path).substr(slash + 1);
        named = named || !name.empty();
        std::string word;
        for (const char c : name) {
            if (c >= 'A' && c <= 'Z') {
                word.push_back(static_cast<char>(c - 'A' + 'a'));
            } else if (c >= 'a' && c <= 'z') {
                word.push_back(c);
            } else if (!word.empty()) {
                words.push_back(std::move(word));
                word.clear();
            }
        }
        if (!word.empty()) words.push_back(std::move(word));
    }
    // A word that begins with one of these ("muddy", "pebbles"); the first kind found in this order
    // (snow over everything; paving and brick over the clay or sand they are made of; stone in a
    // word, "sandstone", "mudstone", is rock).
    struct Kind {
        GroundKind kind;
        std::initializer_list<std::string_view> starts;
    };
    static const Kind k_kinds[] = {
        {GroundKind::snow, {"snow", "frost", "ice", "icy", "glacier"}},
        {GroundKind::rock, {"concrete", "asphalt", "paving", "pavement", "cobble", "brick", "tile", "sidewalk", "tarmac"}},
        {GroundKind::mud, {"mud", "swamp", "bog", "clay", "marsh"}},
        {GroundKind::gravel, {"gravel", "pebble", "scree", "shingle", "rubble"}},
        {GroundKind::sand, {"sand", "beach", "dune", "desert"}},
        {GroundKind::rock, {"rock", "stone", "cliff", "granite", "basalt", "slate", "boulder", "limestone", "marble"}},
        {GroundKind::grass, {"grass", "moss", "meadow", "lawn", "turf", "leaves", "leaf", "forest", "foliage"}},
        {GroundKind::dirt, {"dirt", "soil", "earth", "ground", "path", "trail"}},
    };
    for (const Kind& k : k_kinds) {
        for (const std::string& w : words) {
            for (const std::string_view start : k.starts) {
                if (!w.starts_with(start)) continue;
                // (A word with stone or rock in it is rock: sandstone, mudstone, icerock.)
                const bool stony = w.find("stone") != std::string::npos || w.find("rock") != std::string::npos;
                return stony && k.kind != GroundKind::snow ? GroundKind::rock : k.kind;
            }
        }
    }
    // With no images, the colour is the ground's own: pale and grey is snow. (With images it is a tint
    // on them, often white.)
    const Vec3 c = layer.base_color;
    const float lo = std::min({c.x, c.y, c.z}), hi = std::max({c.x, c.y, c.z});
    if (!named && lo > 0.5f && hi - lo < 0.15f * hi) return GroundKind::snow;
    return GroundKind::dirt;
}

GroundGive ground_give(GroundKind kind) {
    switch (kind) {
    case GroundKind::rock: return {0.05f, 0.0f, 0.0f};
    case GroundKind::gravel: return {0.4f, 0.1f, 0.5f};
    case GroundKind::grass: return {0.7f, 0.08f, 0.4f};
    case GroundKind::sand: return {1.3f, 0.25f, 0.6f};
    case GroundKind::mud: return {1.6f, 0.4f, 0.1f};
    case GroundKind::snow: return {2.5f, 0.05f, 0.0f};
    case GroundKind::automatic:
    case GroundKind::dirt: break;
    }
    return {};
}

GroundGive ground_give(GroundGive dry, float wetness, float snow_cover) {
    const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    const float w = unit(wetness), s = unit(snow_cover);
    const auto mix = [](const GroundGive& a, const GroundGive& b, float t) {
        return GroundGive{a.give + (b.give - a.give) * t, a.rim + (b.rim - a.rim) * t, a.soften + (b.soften - a.soften) * t};
    };
    GroundGive out = dry;
    // Wet: what gives at all (not rock, hardly gravel) goes the way of mud, as far as it gives.
    const float soaks = std::clamp((dry.give - 0.3f) / 0.7f, 0.0f, 1.0f);
    out = mix(out, ground_give(GroundKind::mud), 0.75f * w * soaks);
    return mix(out, ground_give(GroundKind::snow), s);
}

GroundGive ground_give_at(const Terrain& terrain, const TerrainMaterial& material, double x, double z, float wetness,
                          float snow_cover) {
    const GroundGive dirt;
    const std::optional<double> here = terrain.height_at(x, z);
    if (!here || material.layers.empty()) return ground_give(dirt, wetness, snow_cover);
    // Its slope, from the heights a spacing either way.
    const double s = terrain.spacing();
    const auto h = [&](double dx, double dz) { return terrain.height_at(x + dx, z + dz).value_or(*here); };
    const double gx = (h(s, 0.0) - h(-s, 0.0)) / (2.0 * s), gz = (h(0.0, s) - h(0.0, -s)) / (2.0 * s);
    const float slope = static_cast<float>(std::atan(std::sqrt(gx * gx + gz * gz)) * 57.29577951308232);
    // The painted weights at the nearest sample of its tile.
    float painted[k_paintable_layers] = {};
    const CellCoord cell = terrain.tile_of(x, z);
    if (const Terrain::Paint* paint = terrain.paint(cell); paint != nullptr) {
        const u32 n = terrain.samples();
        const double tile = terrain.tile_size();
        const u32 i = std::min<u32>(static_cast<u32>(std::clamp(std::round((x - cell.x * tile) / s), 0.0, double(n - 1))), n - 1);
        const u32 j = std::min<u32>(static_cast<u32>(std::clamp(std::round((z - cell.z * tile) / s), 0.0, double(n - 1))), n - 1);
        const usize at = (usize{j} * n + i) * k_paint_channels;
        if (at + k_paintable_layers <= paint->size()) {
            for (u32 l = 0; l < k_paintable_layers; ++l) painted[l] = static_cast<float>((*paint)[at + l]) / 255.0f;
        }
    }
    // The stack, top down: each layer shows through what of it those over it leave.
    GroundGive out{0.0f, 0.0f, 0.0f};
    float left = 1.0f;
    const usize layers = std::min(material.layers.size(), k_max_terrain_layers);
    for (usize i = layers; i-- > 0 && left > 0.0f;) {
        const TerrainLayer& l = material.layers[i];
        float cover = 1.0f;
        if (i > 0) {
            cover = terrain_band(slope, l.min_slope, l.max_slope, l.slope_blend) *
                    terrain_band(static_cast<float>(*here), l.min_height, l.max_height, l.height_blend);
            if (i <= k_paintable_layers) cover = std::max(cover, painted[i - 1]);
        }
        const float shows = left * cover;
        left -= shows;
        if (shows <= 0.0f) continue;
        const GroundGive g = ground_give(ground_kind_of(l));
        out.give += shows * g.give;
        out.rim += shows * g.rim;
        out.soften += shows * g.soften;
    }
    return ground_give(out, wetness, snow_cover);
}

bool terrain_layer_patches(const TerrainLayer& layer) {
    return layer.patches && (!std::isfinite(layer.far_tiling) || layer.far_tiling >= 1.5f);
}

std::array<float, 4> terrain_patch_shares(const std::array<float, 4>& w, const std::array<float, 4>& h, float sharp) {
    // (A height counts fully mid-edge and not at all where its way ends or holds everything.)
    const auto middle = [&](usize i) { return std::clamp(4.0f * w[i] * (1.0f - w[i]), 0.0f, 1.0f); };
    const auto stands = [&](usize i) { return w[i] + k_terrain_patch_height * h[i] * middle(i); };
    float top = -1.0f;
    float most = 0.0f;
    for (usize i = 0; i < 4; ++i) {
        if (w[i] >= 1e-6f) top = std::max(top, stands(i));
        most = std::max(most, middle(i));
    }
    const float soft = k_terrain_patch_soft_rim + (k_terrain_patch_soft - k_terrain_patch_soft_rim) * most;
    std::array<float, 4> over{};
    float sum = 0.0f;
    for (usize i = 0; i < 4; ++i) {
        if (w[i] >= 1e-6f) over[i] = std::max(stands(i) - (top - soft), 0.0f);
        sum += over[i];
    }
    if (!(sum > 0.0f)) return w;
    const float t = std::clamp(sharp, 0.0f, 1.0f);
    std::array<float, 4> out{};
    for (usize i = 0; i < 4; ++i) out[i] = w[i] + (over[i] / sum - w[i]) * t;
    return out;
}

u32 terrain_patch_cells(float tiling) {
    // (In floats, as the shader counts them.)
    const float cell = k_terrain_patch_repeats * std::max(tiling, k_min_terrain_tiling);
    return static_cast<u32>(std::clamp(std::round(static_cast<float>(k_terrain_patch_period) / cell), 4.0f, 16384.0f));
}

TerrainPatch terrain_patch(double x, double z, float tiling) {
    const u32 cells = terrain_patch_cells(tiling);
    const auto edge = [](float n) {
        const float t = std::clamp((n - (0.5f - k_terrain_patch_edge)) / (2.0f * k_terrain_patch_edge), 0.0f, 1.0f);
        const float s = t * t * (3.0f - 2.0f * t);
        // (The last hundredths are one way: no second sample, or image read, for a weight nobody sees.)
        return s < 0.02f ? 0.0f : (s > 0.98f ? 1.0f : s);
    };
    // (The second: other cells' numbers, and cells a little larger, so its edges are not the first's.)
    x = patch_wrapped(x);
    z = patch_wrapped(z);
    float p[4] = {edge(patch_noise(x, z, cells, 0x51u)), edge(patch_noise(x, z, std::max(cells * 7u / 9u, 4u), 0xA3u)),
                  edge(patch_noise(x, z, std::min(cells * 11u / 9u, 16384u), 0x1Du)), edge(patch_noise(x, z, std::min(cells * 10u / 9u, 16384u), 0x77u))};
    // (Two rules' edges at most cross at a place: a third and fourth there are whole, so four ways at most.)
    u32 edges = 0;
    for (float& v : p) {
        if (v > 0.0f && v < 1.0f && ++edges > 2) v = v >= 0.5f ? 1.0f : 0.0f;
    }
    return {p[0], p[1], p[2], p[3]};
}

float hills_height(const HillsSettings& hills, double x, double z) {
    float h = 0.0f;
    hills_row(hills, x, 0.0, z, {&h, 1});
    return h;
}

} // namespace giant::world
