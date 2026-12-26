#include "giant/world/ground_damage.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

bool GroundDamage::ours(const Terrain& terrain, CellCoord cell, const Tile& t) const {
    return t.ours != 0 && terrain.version(cell) == t.ours;
}

void GroundDamage::dent(Terrain& terrain, const Dent& d, double x, double z, std::vector<CellCoord>& changed) {
    if (terrain.identity() != m_terrain) {
        forget();
        m_terrain = terrain.identity();
    }
    const usize first = changed.size();
    // Each tile it changes kept as it is first (once while it stays as we
    // leave it; edited otherwise since, that edit is what it is now).
    apply_dent(terrain, d, x, z, changed, [&](CellCoord c) {
        const auto it = m_tiles.find(c);
        if (it != m_tiles.end() && ours(terrain, c, it->second)) return;
        Tile& t = m_tiles[c];
        t = Tile{};
        t.before = *terrain.find(c);
        t.before_version = terrain.version(c);
    });
    for (usize k = first; k < changed.size(); ++k) m_tiles.at(changed[k]).ours = terrain.version(changed[k]);
    if (changed.size() > first) ++m_dents;
}

bool GroundDamage::press(Terrain& terrain, CellCoord cell, Terrain::Heights heights) {
    if (terrain.identity() != m_terrain) {
        forget();
        m_terrain = terrain.identity();
    }
    const Terrain::Heights* now = terrain.find(cell);
    if (now == nullptr || now->size() != heights.size()) return false;
    const auto it = m_tiles.find(cell);
    if (it == m_tiles.end() || it->second.lifted || !ours(terrain, cell, it->second)) {
        Tile& t = m_tiles[cell];
        t = Tile{};
        t.before = *now;
        t.before_version = terrain.version(cell);
    }
    terrain.set(cell, std::move(heights));
    m_tiles.at(cell).ours = terrain.version(cell);
    ++m_dents;
    return true;
}

std::vector<CellCoord> GroundDamage::ours_tiles(const Terrain& terrain) const {
    std::vector<CellCoord> out;
    if (terrain.identity() != m_terrain) return out;
    for (const auto& [c, t] : m_tiles)
        if (!t.lifted && !t.away && ours(terrain, c, t)) out.push_back(c);
    std::sort(out.begin(), out.end(), [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    return out;
}

usize GroundDamage::restore(Terrain& terrain) {
    usize back = 0;
    if (terrain.identity() == m_terrain) {
        std::vector<CellCoord> cells;
        cells.reserve(m_tiles.size());
        for (const auto& [c, t] : m_tiles) cells.push_back(c);
        std::sort(cells.begin(), cells.end(), [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
        for (const CellCoord c : cells) {
            Tile& t = m_tiles.at(c);
            if (t.lifted || t.away) continue; // lifted (or out with its cell): as it was already
            if (!ours(terrain, c, t)) continue;
            terrain.restore(c, std::move(t.before), t.before_version);
            ++back;
        }
    }
    m_tiles.clear();
    m_dents = 0;
    return back;
}

std::vector<GroundDamage::Kept> GroundDamage::keep(const Terrain& terrain) {
    std::vector<Kept> out;
    if (terrain.identity() == m_terrain) {
        for (auto& [c, t] : m_tiles) {
            if (t.lifted || t.away || !ours(terrain, c, t)) continue;
            out.push_back({c, std::move(t.before), t.before_version, *terrain.find(c), terrain.version(c)});
        }
    }
    std::sort(out.begin(), out.end(), [](const Kept& a, const Kept& b) {
        return a.cell.z != b.cell.z ? a.cell.z < b.cell.z : a.cell.x < b.cell.x;
    });
    // (Those out with their cells stay dents, kept aside: their tiles are not in to keep.)
    if (terrain.identity() == m_terrain) {
        std::erase_if(m_tiles, [](const auto& entry) { return !entry.second.away; });
    } else {
        m_tiles.clear();
    }
    m_kept_out = m_tiles.size();
    m_dents = static_cast<u32>(m_tiles.size()); // (each out counts as one)
    return out;
}

void GroundDamage::lift(Terrain& terrain) {
    if (terrain.identity() != m_terrain) {
        m_tiles.clear();
        return;
    }
    std::erase_if(m_tiles, [&](auto& entry) {
        Tile& t = entry.second;
        if (t.lifted || t.away) return false;
        if (!ours(terrain, entry.first, t)) return true;
        t.lifted = *terrain.find(entry.first);
        terrain.restore(entry.first, t.before, t.before_version);
        return false;
    });
}

void GroundDamage::put_back(Terrain& terrain) {
    if (terrain.identity() != m_terrain) {
        m_tiles.clear();
        return;
    }
    std::erase_if(m_tiles, [&](auto& entry) {
        Tile& t = entry.second;
        if (!t.lifted || t.away) return false;
        // Still as lifted (the saved heights): dented again, as exactly as it
        // was (its version too: nothing that follows it sees a change).
        if (terrain.version(entry.first) != t.before_version) return true;
        terrain.restore(entry.first, std::move(*t.lifted), t.ours);
        t.lifted.reset();
        return false;
    });
}

std::optional<u64> GroundDamage::under(const Terrain& terrain, CellCoord cell) const {
    return under_version(terrain, cell, terrain.version(cell));
}

std::optional<u64> GroundDamage::under_version(const Terrain& terrain, CellCoord cell, u64 version) const {
    if (terrain.identity() != m_terrain) return std::nullopt;
    const auto it = m_tiles.find(cell);
    if (it == m_tiles.end() || it->second.lifted || it->second.away || it->second.ours == 0 || it->second.ours != version) {
        return std::nullopt;
    }
    return it->second.before_version;
}

bool GroundDamage::send_away(Terrain& terrain, CellCoord cell) {
    if (!under(terrain, cell)) return false;
    Tile& t = m_tiles.at(cell);
    t.away = *terrain.find(cell);
    // (Its file's heights now: nothing reads `before` while it is out, bring_back takes what is there.)
    terrain.restore(cell, std::move(t.before), t.before_version);
    t.before = {};
    return true;
}

bool GroundDamage::bring_back(Terrain& terrain, CellCoord cell) {
    if (terrain.identity() != m_terrain) return false;
    const auto it = m_tiles.find(cell);
    if (it == m_tiles.end() || !it->second.away) return false;
    Tile& t = it->second;
    const Terrain::Heights* now = terrain.find(cell);
    if (now == nullptr) return false;
    if (now->size() != t.away->size()) { // (another world's tile size: they cannot go back)
        m_tiles.erase(it);
        return false;
    }
    // (What is there now is what stopping puts back: the cell's file, or an edit made while it was out.)
    t.before = *now;
    t.before_version = terrain.version(cell);
    terrain.set(cell, std::move(*t.away));
    t.away.reset();
    t.ours = terrain.version(cell);
    return true;
}

const Terrain::Heights* GroundDamage::away(CellCoord cell) const {
    const auto it = m_tiles.find(cell);
    return it != m_tiles.end() && it->second.away ? &*it->second.away : nullptr;
}

void GroundDamage::drop_away(CellCoord cell) {
    const auto it = m_tiles.find(cell);
    if (it != m_tiles.end() && it->second.away) m_tiles.erase(it);
}

std::vector<CellCoord> GroundDamage::away_cells() const {
    std::vector<CellCoord> out;
    for (const auto& [c, t] : m_tiles)
        if (t.away) out.push_back(c);
    std::sort(out.begin(), out.end(), [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    return out;
}

usize GroundDamage::away_tiles() const {
    return static_cast<usize>(std::count_if(m_tiles.begin(), m_tiles.end(), [](const auto& e) { return e.second.away.has_value(); }));
}

} // namespace giant::world
