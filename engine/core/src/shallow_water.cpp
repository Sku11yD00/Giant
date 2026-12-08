#include "giant/core/shallow_water.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>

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
    m_u.assign(static_cast<usize>(width + 1) * height, 0.0f);
    m_w.assign(static_cast<usize>(width) * (height + 1), 0.0f);
    m_u_carried = m_u;
    m_w_carried = m_w;
    m_qx = m_u;
    m_qz = m_w;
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
    // At the edge: a wall stops it; an open edge lets it out at the speed
    // of the face inside it (never in).
    const auto edge = [&](GridSide side, float inside, usize c, float out_sign) {
        if (m_edges[static_cast<usize>(side)] == WaterEdge::wall || m_depth[c] <= s.min_depth) {
            return 0.0f;
        }
        const float out = std::max(inside * out_sign, 0.0f);
        return std::min(out, most) * out_sign;
    };
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 1; i < m_width; ++i) {
            m_u[face_x(i, j)] = face(m_u[face_x(i, j)], cell(i - 1, j), cell(i, j));
        }
        m_u[face_x(0, j)] =
            edge(GridSide::west, m_width > 1 ? m_u[face_x(1, j)] : 0.0f, cell(0, j), -1.0f);
        m_u[face_x(m_width, j)] =
            edge(GridSide::east, m_width > 1 ? m_u[face_x(m_width - 1, j)] : 0.0f,
                 cell(m_width - 1, j), 1.0f);
    }
    for (u32 j = 1; j < m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            m_w[face_z(i, j)] = face(m_w[face_z(i, j)], cell(i, j - 1), cell(i, j));
        }
    }
    for (u32 i = 0; i < m_width; ++i) {
        m_w[face_z(i, 0)] =
            edge(GridSide::south, m_height > 1 ? m_w[face_z(i, 1)] : 0.0f, cell(i, 0), -1.0f);
        m_w[face_z(i, m_height)] =
            edge(GridSide::north, m_height > 1 ? m_w[face_z(i, m_height - 1)] : 0.0f,
                 cell(i, m_height - 1), 1.0f);
    }
}

// 3 and 4. Water across each face from its upwind side, no cell giving
// more than it holds.
void ShallowWater::move(float dt) {
    const float dx = m_spacing;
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
        out += static_cast<double>(std::max(-m_qx[face_x(0, j)], 0.0f)) +
               static_cast<double>(std::max(m_qx[face_x(m_width, j)], 0.0f));
    }
    for (u32 i = 0; i < m_width; ++i) {
        out += static_cast<double>(std::max(-m_qz[face_z(i, 0)], 0.0f)) +
               static_cast<double>(std::max(m_qz[face_z(i, m_height)], 0.0f));
    }
    m_drained += out * static_cast<double>(dt) * static_cast<double>(dx);
    for (u32 j = 0; j < m_height; ++j) {
        for (u32 i = 0; i < m_width; ++i) {
            const usize c = cell(i, j);
            const float net = m_qx[face_x(i, j)] - m_qx[face_x(i + 1, j)] + m_qz[face_z(i, j)] -
                              m_qz[face_z(i, j + 1)];
            m_depth[c] = std::max(m_depth[c] + k * net, 0.0f);
        }
    }
    // Sources last: what pours in this step, or as much as is there to take.
    const float area = dx * dx;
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
