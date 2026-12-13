#include "giant/world/crush_map.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::world {

namespace {

constexpr usize k_texels = usize{k_crush_side} * k_crush_side;

// The texel holding x (along one axis): its cell and index in it.
void texel_of(double x, i64& cell, i64& index) {
    const double t = std::floor(x / k_crush_texel);
    const i64 n = static_cast<i64>(t);
    cell = n >= 0 ? n / k_crush_side : -((-n + k_crush_side - 1) / k_crush_side);
    index = n - cell * k_crush_side;
}

bool in_i32(i64 v) { return v >= std::numeric_limits<i32>::min() && v <= std::numeric_limits<i32>::max(); }

constexpr u32 k_gone_bit = 1u << 16;

u32 wrap(u64 tick) { return static_cast<u32>(tick % k_crush_ticks) + 1; }

} // namespace

float crush_bent(u32 up, u32 now) {
    up &= 0xFFFFu;
    if (up == 0 || now == 0) return 0.0f;
    // Ticks until it is up, round the wrap (past it, or long past: standing).
    const u32 left = (up + k_crush_ticks - now) % k_crush_ticks;
    if (left > k_stand_ticks) return 0.0f;
    return static_cast<float>(left) / static_cast<float>(k_stand_ticks);
}

u32 CrushMap::now() const { return wrap(m_tick); }

CrushTile& CrushMap::tile(CellCoord cell, std::vector<CellCoord>& changed,
                          std::unordered_set<CellCoord, CellCoordHash>& seen) {
    auto it = m_tiles.find(cell);
    if (it == m_tiles.end()) {
        if (m_tiles.size() >= k_max_crush_tiles) {
            // The one pressed longest ago goes (its foliage whole again).
            auto oldest = m_tiles.begin();
            for (auto o = m_tiles.begin(); o != m_tiles.end(); ++o) {
                if (o->second.pressed < oldest->second.pressed) oldest = o;
            }
            if (seen.insert(oldest->first).second) changed.push_back(oldest->first);
            m_bent.erase(oldest->first);
            m_tiles.erase(oldest);
        }
        CrushTile t;
        t.texels.assign(k_texels, 0);
        t.swept = m_tick;
        it = m_tiles.emplace(cell, std::move(t)).first;
    }
    if (seen.insert(cell).second) changed.push_back(cell);
    return it->second;
}

void CrushMap::press(const Dent& dent, double x, double z, std::vector<CellCoord>& changed) {
    const double reach = dent_reach(dent);
    if (!(reach > 0.0) || !std::isfinite(x) || !std::isfinite(z) || std::abs(x) > 1.0e9 || std::abs(z) > 1.0e9 ||
        !std::isfinite(dent.yaw) || !std::isfinite(dent.depth)) {
        return;
    }
    const double stretch = std::isfinite(dent.stretch) ? std::max(1.0, static_cast<double>(dent.stretch)) : 1.0;
    const double cu = std::cos(static_cast<double>(dent.yaw)), su = std::sin(static_cast<double>(dent.yaw));
    i64 cx0 = 0, ix0 = 0, cz0 = 0, iz0 = 0, cx1 = 0, ix1 = 0, cz1 = 0, iz1 = 0;
    texel_of(x - reach, cx0, ix0);
    texel_of(z - reach, cz0, iz0);
    texel_of(x + reach, cx1, ix1);
    texel_of(z + reach, cz1, iz1);
    if (!in_i32(cx0) || !in_i32(cx1) || !in_i32(cz0) || !in_i32(cz1)) return;
    // (A dent wider than k_max_crush_cells cells across leaves the foliage as it is.)
    if ((cx1 - cx0 + 1) * (cz1 - cz0 + 1) > static_cast<i64>(k_max_crush_cells)) return;
    ++m_presses;
    std::unordered_set<CellCoord, CellCoordHash> seen;
    for (i64 cz = cz0; cz <= cz1; ++cz) {
        for (i64 cx = cx0; cx <= cx1; ++cx) {
            const CellCoord cell{static_cast<i32>(cx), static_cast<i32>(cz)};
            const i64 i0 = cx == cx0 ? ix0 : 0, i1 = cx == cx1 ? ix1 : k_crush_side - 1;
            const i64 j0 = cz == cz0 ? iz0 : 0, j1 = cz == cz1 ? iz1 : k_crush_side - 1;
            CrushTile* t = nullptr;
            bool moved = false;
            for (i64 j = j0; j <= j1; ++j) {
                const double tz = (static_cast<double>(cz * k_crush_side + j) + 0.5) * k_crush_texel - z;
                for (i64 i = i0; i <= i1; ++i) {
                    const double tx = (static_cast<double>(cx * k_crush_side + i) + 0.5) * k_crush_texel - x;
                    const double du = tx * cu + tz * su, dv = tz * cu - tx * su;
                    const double a = du / (dent.radius * stretch), b = dv / dent.radius;
                    const double e = std::sqrt(a * a + b * b);
                    if (e >= 1.5) continue;
                    // Flat to 1.25 of the radius (the rim's crest), then less to its edge.
                    const double s = e <= 1.25 ? 1.0 : (1.5 - e) / 0.25;
                    const u32 bend = static_cast<u32>(std::lround(k_stand_ticks * s)); // ticks until up
                    const bool torn = -dent_offset(dent, du, dv) >= k_crush_gone_depth;
                    if (bend == 0 && !torn) continue;
                    if (t == nullptr) {
                        t = &tile(cell, changed, seen);
                        t->pressed = m_presses;
                    }
                    u32& texel = t->texels[static_cast<usize>(j) * k_crush_side + static_cast<usize>(i)];
                    const u32 left = static_cast<u32>(std::lround(crush_bent(texel, now()) * k_stand_ticks));
                    if (bend > left) {
                        texel = (texel & k_gone_bit) | wrap(m_tick + bend);
                        t->up_until = std::max(t->up_until, m_tick + bend);
                        moved = true;
                    }
                    if (torn && (texel & k_gone_bit) == 0) {
                        texel |= k_gone_bit;
                        t->any_gone = true;
                        moved = true;
                    }
                }
            }
            if (t != nullptr) {
                if (moved) t->version = ++m_versions;
                m_bent.insert(cell);
            }
        }
    }
    // (A tile only touched, nothing in it moved, still counts as changed: it was pressed.)
}

void CrushMap::stand(float seconds, std::vector<CellCoord>& changed) {
    if (!(seconds > 0.0f) || !std::isfinite(seconds)) return;
    m_waiting = std::min(m_waiting + seconds, 3600.0f);
    const u64 ticks = static_cast<u64>(m_waiting / k_crush_tick);
    if (ticks == 0) return;
    m_waiting -= static_cast<float>(ticks) * k_crush_tick;
    m_tick += ticks;
    // Tiles all up again: their ticks back to 0 (a wrapped clock never reads one as fresh), and
    // let go when nothing in them is gone.
    std::vector<CellCoord> up;
    for (const CellCoord cell : m_bent) {
        CrushTile& t = m_tiles.at(cell);
        if (t.up_until <= m_tick) {
            up.push_back(cell);
        } else if (m_tick - t.swept >= k_crush_sweep_ticks) {
            // Still bent in part: the texels long up set back to 0 (they read the same now).
            t.swept = m_tick;
            const u32 at = now();
            for (u32& texel : t.texels) {
                if ((texel & 0xFFFFu) != 0 && crush_bent(texel, at) == 0.0f) texel &= k_gone_bit;
            }
        }
    }
    for (const CellCoord cell : up) {
        m_bent.erase(cell);
        changed.push_back(cell);
        CrushTile& t = m_tiles.at(cell);
        if (!t.any_gone) {
            m_tiles.erase(cell);
            continue;
        }
        for (u32& texel : t.texels) texel &= k_gone_bit;
        t.swept = m_tick;
        t.version = ++m_versions;
    }
}

const CrushTile* CrushMap::find(CellCoord cell) const {
    const auto it = m_tiles.find(cell);
    return it == m_tiles.end() ? nullptr : &it->second;
}

float CrushMap::bent_at(double x, double z) const {
    i64 cx = 0, i = 0, cz = 0, j = 0;
    texel_of(x, cx, i);
    texel_of(z, cz, j);
    if (!in_i32(cx) || !in_i32(cz)) return 0.0f;
    const CrushTile* t = find({static_cast<i32>(cx), static_cast<i32>(cz)});
    return t == nullptr ? 0.0f : crush_bent(t->texels[static_cast<usize>(j) * k_crush_side + static_cast<usize>(i)], now());
}

bool CrushMap::gone_at(double x, double z) const {
    i64 cx = 0, i = 0, cz = 0, j = 0;
    texel_of(x, cx, i);
    texel_of(z, cz, j);
    if (!in_i32(cx) || !in_i32(cz)) return false;
    const CrushTile* t = find({static_cast<i32>(cx), static_cast<i32>(cz)});
    return t != nullptr && (t->texels[static_cast<usize>(j) * k_crush_side + static_cast<usize>(i)] & k_gone_bit) != 0;
}

void CrushMap::clear(std::vector<CellCoord>& changed) {
    for (const auto& [cell, t] : m_tiles) changed.push_back(cell);
    m_tiles.clear();
    m_bent.clear();
}

} // namespace giant::world
