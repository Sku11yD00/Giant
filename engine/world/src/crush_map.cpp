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

void CrushMap::press(const Dent& dent, double x, double z, std::vector<CellCoord>& changed, JobSystem* jobs) {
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
    // A texel at (tx, tz) from the dent's centre lies at e^2 = (du / a)^2 + (dv / b)^2 in the dent's
    // own measure (as dent_offset), with du = tx cu + tz su and dv = tz cu - tx su: along a row (tz
    // fixed) a quadratic in tx, so each row's texels within reach (e < 1.5) are one run, found
    // without looking at the rest (a big crater's square holds a fifth more texels than its round).
    const double a = dent.radius * stretch, b = dent.radius;
    const double ia = 1.0 / (a * a), ib = 1.0 / (b * b);
    const double p = cu * cu * ia + su * su * ib;          // tx^2's factor (> 0)
    const double q2 = 2.0 * cu * su * (ia - ib);           // tx tz's
    const double r2 = su * su * ia + cu * cu * ib;         // tz^2's
    constexpr double k_reach2 = 2.25;                      // e < 1.5
    // The run of global texel columns within reach on global texel row `row` (first > last: none).
    const auto run = [&](i64 row, i64& first, i64& last) {
        const double tz = (static_cast<double>(row) + 0.5) * k_crush_texel - z;
        const double qq = q2 * tz, rr = r2 * tz * tz - k_reach2;
        const double disc = qq * qq - 4.0 * p * rr;
        if (!(disc > 0.0)) {
            first = 1;
            last = 0;
            return;
        }
        const double root = std::sqrt(disc);
        const double lo = (-qq - root) / (2.0 * p) + x, hi = (-qq + root) / (2.0 * p) + x;
        // Texel i's centre is (i + 0.5) * texel: one a texel either side, the loop checks each.
        first = static_cast<i64>(std::floor(lo / k_crush_texel - 0.5)) - 1;
        last = static_cast<i64>(std::ceil(hi / k_crush_texel - 0.5)) + 1;
    };
    // The tiles the dent reaches, each with its texels' bounds: found and made here, in order (a
    // new tile may let the oldest go), then filled apart (on `jobs`, a tile each).
    struct Part {
        CrushTile* tile = nullptr;
        i64 cx = 0, cz = 0, i0 = 0, i1 = 0, j0 = 0, j1 = 0;
        bool moved = false;
    };
    std::vector<Part> parts;
    std::unordered_set<CellCoord, CellCoordHash> seen;
    std::vector<i64> firsts, lasts; // per row of the dent's rows
    const i64 row0 = cz0 * k_crush_side + iz0, row1 = cz1 * k_crush_side + iz1;
    firsts.resize(static_cast<usize>(row1 - row0 + 1));
    lasts.resize(firsts.size());
    for (i64 row = row0; row <= row1; ++row) run(row, firsts[static_cast<usize>(row - row0)], lasts[static_cast<usize>(row - row0)]);
    for (i64 cz = cz0; cz <= cz1; ++cz) {
        for (i64 cx = cx0; cx <= cx1; ++cx) {
            Part part;
            part.cx = cx;
            part.cz = cz;
            part.i0 = cx == cx0 ? ix0 : 0;
            part.i1 = cx == cx1 ? ix1 : k_crush_side - 1;
            part.j0 = cz == cz0 ? iz0 : 0;
            part.j1 = cz == cz1 ? iz1 : k_crush_side - 1;
            bool reached = false;
            for (i64 j = part.j0; j <= part.j1 && !reached; ++j) {
                const usize r = static_cast<usize>(cz * k_crush_side + j - row0);
                reached = std::max(firsts[r], cx * k_crush_side + part.i0) <= std::min(lasts[r], cx * k_crush_side + part.i1);
            }
            if (!reached) continue;
            part.tile = &tile({static_cast<i32>(cx), static_cast<i32>(cz)}, changed, seen);
            part.tile->pressed = m_presses;
            parts.push_back(part);
        }
    }
    const u32 now_tick = now();
    const u64 tick = m_tick;
    const auto fill = [&](Part& part) {
        CrushTile& t = *part.tile;
        for (i64 j = part.j0; j <= part.j1; ++j) {
            const i64 row = part.cz * k_crush_side + j;
            const usize r = static_cast<usize>(row - row0);
            const i64 i0 = std::max(part.i0, firsts[r] - part.cx * k_crush_side);
            const i64 i1 = std::min(part.i1, lasts[r] - part.cx * k_crush_side);
            const double tz = (static_cast<double>(row) + 0.5) * k_crush_texel - z;
            for (i64 i = i0; i <= i1; ++i) {
                const double tx = (static_cast<double>(part.cx * k_crush_side + i) + 0.5) * k_crush_texel - x;
                const double du = tx * cu + tz * su, dv = tz * cu - tx * su;
                const double ea = du / a, eb = dv / b;
                const double e2 = ea * ea + eb * eb;
                if (e2 >= k_reach2) continue;
                // Flat to 1.25 of the radius (the rim's crest), then less to its edge.
                // Ticks until up.
                const u32 bend = e2 <= 1.5625 ? k_stand_ticks
                                              : static_cast<u32>(std::lround(k_stand_ticks * ((1.5 - std::sqrt(e2)) / 0.25)));
                // Torn where the bowl lowers the ground enough (dent_offset's bowl; the rim raises it).
                bool torn = false;
                if (e2 < 1.0) {
                    const double qe = 1.0 - e2;
                    torn = -static_cast<float>(-dent.depth * qe * qe) >= k_crush_gone_depth;
                }
                if (bend == 0 && !torn) continue;
                u32& texel = t.texels[static_cast<usize>(j) * k_crush_side + static_cast<usize>(i)];
                // (Standing, as most are: nothing left to bend.)
                const u32 left = texel & 0xFFFFu ? static_cast<u32>(std::lround(crush_bent(texel, now_tick) * k_stand_ticks)) : 0u;
                if (bend > left) {
                    texel = (texel & k_gone_bit) | wrap(tick + bend);
                    t.up_until = std::max(t.up_until, tick + bend);
                    part.moved = true;
                }
                if (torn && (texel & k_gone_bit) == 0) {
                    texel |= k_gone_bit;
                    t.any_gone = true;
                    part.moved = true;
                }
            }
        }
    };
    if (jobs != nullptr && parts.size() > 1) {
        jobs->parallel_for(parts.size(), 1, [&](usize begin, usize end) {
            for (usize k = begin; k < end; ++k) fill(parts[k]);
        });
    } else {
        for (Part& part : parts) fill(part);
    }
    for (const Part& part : parts) {
        if (part.moved) part.tile->version = ++m_versions;
        m_bent.insert({static_cast<i32>(part.cx), static_cast<i32>(part.cz)});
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
