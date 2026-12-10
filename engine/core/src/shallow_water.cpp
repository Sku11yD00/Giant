#include "giant/core/shallow_water.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

namespace giant {

namespace {
// A face's speed moved towards its upwind neighbours' by the shares of a
// cell the water brings from each (behind, ahead, across): an upwind step.
// Shares past a whole cell between them are scaled down to one, so the new
// speed is always between the old ones and nothing overshoots or rings.
float carried(float speed, float behind, float ahead, float across, float from_behind,
              float from_ahead, float from_across) {
    const float total = from_behind + from_ahead + from_across;
    const float scale = total > 1.0f ? 1.0f / total : 1.0f;
    return speed + scale * (from_behind * (behind - speed) + from_ahead * (ahead - speed) +
                            from_across * (across - speed));
}
} // namespace

ShallowWater::ShallowWater(u32 width, u32 height, float spacing, ShallowWaterSettings settings)
    : m_width(width), m_height(height), m_spacing(spacing), m_settings(settings) {
    GIANT_ASSERT(width > 0 && height > 0, "a water grid has cells");
    GIANT_ASSERT(spacing > 0.0f && std::isfinite(spacing), "a water grid's cells have a size");
    GIANT_ASSERT(settings.gravity > 0.0f && std::isfinite(settings.gravity), "water falls");
    GIANT_ASSERT(settings.roughness >= 0.0f && std::isfinite(settings.roughness),
                 "a bed's roughness is 0 or more");
    GIANT_ASSERT(settings.min_depth >= 1.0e-6f && std::isfinite(settings.min_depth),
                 "a dry cell is one under a micrometre of water at least");
    GIANT_ASSERT(settings.max_courant > 0.0f && settings.max_courant <= 0.5f,
                 "water crosses at most half a cell a step");
    GIANT_ASSERT((u64{width} + 1) * (u64{height} + 1) <= (u64{1} << 31), "at most 2^31 cells");
    m_bed.assign(cells(), 0.0f);
    m_lift.assign(cells(), 0.0f);
    m_depth.assign(cells(), 0.0f);
    m_hold.assign(cells(), std::numeric_limits<float>::quiet_NaN());
    m_hold_rate.assign(cells(), 0.0f);
    m_u.assign(static_cast<usize>(width + 1) * height, 0.0f);
    m_w.assign(static_cast<usize>(width) * (height + 1), 0.0f);
    m_u_carried = m_u;
    m_w_carried = m_w;
    m_qx = m_u;
    m_qz = m_w;
    m_hold_u = m_u;
    m_hold_w = m_w;
    m_share.assign(cells(), 1.0f);
}

float ShallowWater::velocity_x(usize c) const {
    const u32 i = static_cast<u32>(c % m_width), j = static_cast<u32>(c / m_width);
    return 0.5f * (m_u[face_x(i, j)] + m_u[face_x(i + 1, j)]);
}

float ShallowWater::velocity_z(usize c) const {
    const u32 i = static_cast<u32>(c % m_width), j = static_cast<u32>(c / m_width);
    return 0.5f * (m_w[face_z(i, j)] + m_w[face_z(i, j + 1)]);
}

void ShallowWater::set_velocity(std::span<const float> vx, std::span<const float> vz) {
    GIANT_ASSERT(vx.size() == cells() && vz.size() == cells(), "a velocity for each cell");
    if (vx.size() != cells() || vz.size() != cells()) {
        return;
    }
    const float dry = m_settings.min_depth;
    const auto mean = [&](std::span<const float> v, usize a, usize b) {
        if (!(m_depth[a] > dry) || !(m_depth[b] > dry)) {
            return 0.0f;
        }
        const float m = 0.5f * (v[a] + v[b]);
        return std::isfinite(m) ? m : 0.0f;
    };
    std::fill(m_u.begin(), m_u.end(), 0.0f);
    std::fill(m_w.begin(), m_w.end(), 0.0f);
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 1; i < m_width; ++i) {
            m_u[face_x(i, j)] = mean(vx, cell(i - 1, j), cell(i, j));
        }
    }
    for (u32 j = 1; j < m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            m_w[face_z(i, j)] = mean(vz, cell(i, j - 1), cell(i, j));
        }
    }
}

void ShallowWater::set_held_velocity(std::span<const float> vx, std::span<const float> vz) {
    GIANT_ASSERT(vx.size() == cells() && vz.size() == cells(), "a velocity for each cell");
    if (vx.size() != cells() || vz.size() != cells()) {
        return;
    }
    const float dry = m_settings.min_depth;
    const auto one = [&](std::span<const float> v, usize c) {
        return m_depth[c] > dry && std::isfinite(v[c]) ? v[c] : 0.0f;
    };
    const auto mean = [&](std::span<const float> v, usize a, usize b) {
        return m_depth[a] > dry && m_depth[b] > dry ? 0.5f * (one(v, a) + one(v, b)) : 0.0f;
    };
    for (u32 j = 0; j < m_height; ++j) {
        m_hold_u[face_x(0, j)] = one(vx, cell(0, j));
        for (u32 i = 1; i < m_width; ++i) {
            m_hold_u[face_x(i, j)] = mean(vx, cell(i - 1, j), cell(i, j));
        }
        m_hold_u[face_x(m_width, j)] = one(vx, cell(m_width - 1, j));
    }
    for (u32 i = 0; i < m_width; ++i) {
        m_hold_w[face_z(i, 0)] = one(vz, cell(i, 0));
        for (u32 j = 1; j < m_height; ++j) {
            m_hold_w[face_z(i, j)] = mean(vz, cell(i, j - 1), cell(i, j));
        }
        m_hold_w[face_z(i, m_height)] = one(vz, cell(i, m_height - 1));
    }
}

void ShallowWater::set_roughness(float roughness) {
    m_settings.roughness = std::isfinite(roughness) ? std::clamp(roughness, 0.0f, 1.0f) : m_settings.roughness;
}

void ShallowWater::set_lift(std::span<const float> lift) {
    GIANT_ASSERT(lift.size() == cells(), "a lift for each cell");
    if (lift.size() != cells()) {
        return;
    }
    const auto rise = [&](usize c) {
        const float next = std::isfinite(lift[c]) ? std::max(lift[c], 0.0f) : m_lift[c];
        return next - m_lift[c];
    };
    // The water a cell's rise takes off it, and the cells beside it (of
    // eight) not rising that take a share each: none, and it stays on top.
    const auto beside = [&](u32 i, u32 j, auto&& each) {
        for (u32 b = (j == 0 ? 0 : j - 1); b <= std::min(j + 1, m_height - 1); ++b) {
            for (u32 a = (i == 0 ? 0 : i - 1); a <= std::min(i + 1, m_width - 1); ++a) {
                if (a != i || b != j) {
                    each(a, b);
                }
            }
        }
    };
    const auto takes = [&](u32 i, u32 j, u32& shares) {
        const usize c = cell(i, j);
        const float r = rise(c);
        shares = 0;
        if (!(r > 0.0f)) {
            return 0.0f;
        }
        beside(i, j, [&](u32 a, u32 b) { shares += rise(cell(a, b)) > 0.0f ? 0u : 1u; });
        return shares > 0 ? std::min(m_depth[c], r) : 0.0f;
    };
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            u32 shares = 0;
            float depth = m_depth[cell(i, j)] - takes(i, j, shares);
            if (!(rise(cell(i, j)) > 0.0f)) {
                beside(i, j, [&](u32 a, u32 b) {
                    u32 their = 0;
                    const float given = takes(a, b, their);
                    if (their > 0) {
                        depth += given / static_cast<float>(their);
                    }
                });
            }
            m_share[cell(i, j)] = depth; // (scratch: the step rewrites it)
        }
    }
    for (usize c = 0; c < cells(); ++c) {
        m_lift[c] += rise(c);
        m_depth[c] = std::max(m_share[c], 0.0f);
    }
}

void ShallowWater::step(float seconds) {
    if (!(seconds > 0.0f) || !std::isfinite(seconds)) {
        return;
    }
    carry(seconds);
    accelerate(seconds);
    move(seconds);
}

// 1. Each face's speed carried along with the water, in the form that
// keeps momentum (Stelling and Duinmeijer 2003): along a face's own axis
// the water flowing in through the cell behind it (last step's flow over
// the face's depth) brings that cell's speed; across, the speed is taken
// from upwind. At a front, little water carrying much speed into a thin
// film speeds the film up as it should, so a dam break runs out at the
// speed it does in a river and not at the crawl a plain upwind or
// semi-Lagrangian carry gives it.
void ShallowWater::carry(float dt) {
    const float k = dt / m_spacing;
    const float min_depth = m_settings.min_depth;
    // Along x, at u face (i, j): cells i - 1 (behind) and i (ahead).
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 0; i <= m_width; ++i) {
            const usize f = face_x(i, j);
            const float u = m_u[f];
            if (i == 0 || i == m_width) {
                m_u_carried[f] = u;
                continue;
            }
            const usize a = cell(i - 1, j), b = cell(i, j);
            const float h = 0.5f * (m_depth[a] + m_depth[b]);
            if (h <= min_depth) {
                m_u_carried[f] = u;
                continue;
            }
            // The flow through the middles of the cells behind and ahead.
            const float q_behind = 0.5f * (m_qx[face_x(i - 1, j)] + m_qx[f]);
            const float q_ahead = 0.5f * (m_qx[f] + m_qx[face_x(i + 1, j)]);
            const float u_behind = m_u[face_x(i - 1, j)];
            const float u_ahead = m_u[face_x(i + 1, j)];
            // Across: w at this face from the four round it, upwind.
            const float w = 0.25f * (m_w[face_z(i - 1, j)] + m_w[face_z(i, j)] +
                                     m_w[face_z(i - 1, j + 1)] + m_w[face_z(i, j + 1)]);
            float across = u;
            if (w > 0.0f && j > 0) {
                across = m_u[face_x(i, j - 1)];
            } else if (w < 0.0f && j + 1 < m_height) {
                across = m_u[face_x(i, j + 1)];
            }
            m_u_carried[f] = carried(u, u_behind, u_ahead, across, k * std::max(q_behind, 0.0f) / h,
                                     k * std::max(-q_ahead, 0.0f) / h, k * std::abs(w));
        }
    }
    // Along z, at w face (i, j): cells (i, j - 1) (behind) and (i, j) (ahead).
    for (u32 j = 0; j <= m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            const usize f = face_z(i, j);
            const float w = m_w[f];
            if (j == 0 || j == m_height) {
                m_w_carried[f] = w;
                continue;
            }
            const usize a = cell(i, j - 1), b = cell(i, j);
            const float h = 0.5f * (m_depth[a] + m_depth[b]);
            if (h <= min_depth) {
                m_w_carried[f] = w;
                continue;
            }
            const float q_behind = 0.5f * (m_qz[face_z(i, j - 1)] + m_qz[f]);
            const float q_ahead = 0.5f * (m_qz[f] + m_qz[face_z(i, j + 1)]);
            const float w_behind = m_w[face_z(i, j - 1)];
            const float w_ahead = m_w[face_z(i, j + 1)];
            const float u = 0.25f * (m_u[face_x(i, j - 1)] + m_u[face_x(i + 1, j - 1)] +
                                     m_u[face_x(i, j)] + m_u[face_x(i + 1, j)]);
            float across = w;
            if (u > 0.0f && i > 0) {
                across = m_w[face_z(i - 1, j)];
            } else if (u < 0.0f && i + 1 < m_width) {
                across = m_w[face_z(i + 1, j)];
            }
            m_w_carried[f] = carried(w, w_behind, w_ahead, across, k * std::max(q_behind, 0.0f) / h,
                                     k * std::max(-q_ahead, 0.0f) / h, k * std::abs(u));
        }
    }
    m_u.swap(m_u_carried);
    m_w.swap(m_w_carried);
}

// 2. Down the surface's slope, slowed by the bed, within the step's reach.
void ShallowWater::accelerate(float dt) {
    const ShallowWaterSettings& s = m_settings;
    const float dx = m_spacing;
    const float most = s.max_courant * dx / dt;
    const float friction = s.gravity * s.roughness * s.roughness;
    // A face between cells a (behind) and b (ahead along + x or + z).
    const auto face = [&](float speed, usize a, usize b) {
        speed -= s.gravity * dt * (level(b) - level(a)) / dx;
        const float upwind = speed > 0.0f ? m_depth[a] : m_depth[b];
        if (upwind <= s.min_depth) {
            return 0.0f; // nothing comes out of a dry cell
        }
        speed /= 1.0f + dt * friction * std::abs(speed) / std::pow(upwind, 4.0f / 3.0f);
        return std::clamp(speed, -most, most);
    };
    // In held cells (a sponge round the window) the water is calmed as it
    // is pulled to its level, so waves running out die there and do not
    // come back off the window's edge.
    const auto calm = [&](float speed, usize a, usize b, float held) {
        const float pull = std::min(std::max(m_hold_rate[a], m_hold_rate[b]) * dt, 1.0f);
        if (!(pull > 0.0f)) {
            return speed; // (not held: whatever speed is kept for the face is not looked at)
        }
        return speed + pull * (std::clamp(held, -most, most) - speed);
    };
    // At the edge: a wall stops it; an open edge lets it out at the speed
    // of the face inside it (never in).
    // (A wall's cell held at a level with a speed: the water beyond runs
    // through it at that speed, in or out, as the river does there.)
    const auto edge = [&](GridSide side, float inside, usize c, float out_sign, float held) {
        if (m_edges[static_cast<usize>(side)] == WaterEdge::wall) {
            return m_hold_rate[c] > 0.0f && m_depth[c] > s.min_depth ? std::clamp(held, -most, most) : 0.0f;
        }
        if (m_depth[c] <= s.min_depth) {
            return 0.0f;
        }
        const float out = std::max(inside * out_sign, 0.0f);
        return std::min(out, most) * out_sign;
    };
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 1; i < m_width; ++i) {
            m_u[face_x(i, j)] = calm(face(m_u[face_x(i, j)], cell(i - 1, j), cell(i, j)),
                                     cell(i - 1, j), cell(i, j), m_hold_u[face_x(i, j)]);
        }
        m_u[face_x(0, j)] =
            edge(GridSide::west, m_width > 1 ? m_u[face_x(1, j)] : 0.0f, cell(0, j), -1.0f,
                 m_hold_u[face_x(0, j)]);
        m_u[face_x(m_width, j)] =
            edge(GridSide::east, m_width > 1 ? m_u[face_x(m_width - 1, j)] : 0.0f,
                 cell(m_width - 1, j), 1.0f, m_hold_u[face_x(m_width, j)]);
    }
    for (u32 j = 1; j < m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            m_w[face_z(i, j)] = calm(face(m_w[face_z(i, j)], cell(i, j - 1), cell(i, j)),
                                     cell(i, j - 1), cell(i, j), m_hold_w[face_z(i, j)]);
        }
    }
    for (u32 i = 0; i < m_width; ++i) {
        m_w[face_z(i, 0)] =
            edge(GridSide::south, m_height > 1 ? m_w[face_z(i, 1)] : 0.0f, cell(i, 0), -1.0f,
                 m_hold_w[face_z(i, 0)]);
        m_w[face_z(i, m_height)] =
            edge(GridSide::north, m_height > 1 ? m_w[face_z(i, m_height - 1)] : 0.0f,
                 cell(i, m_height - 1), 1.0f, m_hold_w[face_z(i, m_height)]);
    }
}

// 3 and 4. Water across each face from its upwind side, no cell giving
// more than it holds.
void ShallowWater::move(float dt) {
    const float dx = m_spacing;
    const float area = dx * dx;
    const float k = dt / dx;
    // What would cross each face (m^2/s), off the grid's edge too.
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 0; i <= m_width; ++i) {
            const float u = m_u[face_x(i, j)];
            const usize from =
                u > 0.0f ? cell(i == 0 ? 0 : i - 1, j) : cell(i == m_width ? m_width - 1 : i, j);
            m_qx[face_x(i, j)] = u * m_depth[from];
        }
    }
    for (u32 j = 0; j <= m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            const float w = m_w[face_z(i, j)];
            const usize from =
                w > 0.0f ? cell(i, j == 0 ? 0 : j - 1) : cell(i, j == m_height ? m_height - 1 : j);
            m_qz[face_z(i, j)] = w * m_depth[from];
        }
    }
    // The share of its outflow each cell can give.
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            const float out =
                k * (std::max(m_qx[face_x(i + 1, j)], 0.0f) + std::max(-m_qx[face_x(i, j)], 0.0f) +
                     std::max(m_qz[face_z(i, j + 1)], 0.0f) + std::max(-m_qz[face_z(i, j)], 0.0f));
            const usize c = cell(i, j);
            m_share[c] = out > m_depth[c] ? m_depth[c] / out : 1.0f;
        }
    }
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 0; i <= m_width; ++i) {
            const usize f = face_x(i, j);
            const usize from = m_qx[f] > 0.0f ? cell(i == 0 ? 0 : i - 1, j)
                                              : cell(i == m_width ? m_width - 1 : i, j);
            m_qx[f] *= m_share[from];
        }
    }
    for (u32 j = 0; j <= m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            const usize f = face_z(i, j);
            const usize from = m_qz[f] > 0.0f ? cell(i, j == 0 ? 0 : j - 1)
                                              : cell(i, j == m_height ? m_height - 1 : j);
            m_qz[f] *= m_share[from];
        }
    }
    // What left by the edges.
    double out = 0.0;
    for (u32 j = 0; j < m_height; ++j) {
        // (Less what came in: only held water running through a wall's cell does.)
        out += static_cast<double>(m_qx[face_x(m_width, j)]) - static_cast<double>(m_qx[face_x(0, j)]);
    }
    for (u32 i = 0; i < m_width; ++i) {
        out += static_cast<double>(m_qz[face_z(i, m_height)]) - static_cast<double>(m_qz[face_z(i, 0)]);
    }
    m_drained += out * static_cast<double>(dt) * static_cast<double>(dx);
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            const usize c = cell(i, j);
            const float net = m_qx[face_x(i, j)] - m_qx[face_x(i + 1, j)] + m_qz[face_z(i, j)] -
                              m_qz[face_z(i, j + 1)];
            m_depth[c] = std::max(m_depth[c] + k * net, 0.0f);
            // A held cell: back at its level, whatever came or went.
            const float hold = m_hold[c];
            const float pull = std::min(m_hold_rate[c] * dt, 1.0f);
            if (std::isfinite(hold) && pull > 0.0f) {
                const float held = std::max(hold - m_bed[c] - m_lift[c], 0.0f);
                const float now = m_depth[c] + pull * (held - m_depth[c]);
                m_drained += static_cast<double>(m_depth[c] - now) * area;
                m_depth[c] = now;
            }
        }
    }
    // Sources last: what pours in this step, or as much as is there to take.
    for (const Source& source : m_sources) {
        if (source.cell >= cells() || !std::isfinite(source.flow)) {
            continue;
        }
        const float change = source.flow * dt / area;
        const float before = m_depth[source.cell];
        m_depth[source.cell] = std::max(before + change, 0.0f);
        if (change < 0.0f) {
            m_drained += static_cast<double>(before - m_depth[source.cell]) * area;
        }
    }
}

float ShallowWater::stable_step() const {
    float fastest = 0.0f;
    for (usize c = 0; c < cells(); ++c) {
        fastest = std::max(fastest, std::sqrt(m_settings.gravity * m_depth[c]));
    }
    fastest += this->fastest();
    return fastest > 0.0f ? m_settings.max_courant * m_spacing / fastest : 1.0f;
}

double ShallowWater::volume() const {
    double v = 0.0;
    for (const float d : m_depth) {
        v += d;
    }
    return v * static_cast<double>(m_spacing) * m_spacing;
}

float ShallowWater::fastest() const {
    float most = 0.0f;
    for (const float u : m_u) {
        most = std::max(most, std::abs(u));
    }
    for (const float w : m_w) {
        most = std::max(most, std::abs(w));
    }
    return most;
}

} // namespace giant
