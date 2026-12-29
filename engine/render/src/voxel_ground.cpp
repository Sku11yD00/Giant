#include "voxel_ground.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::render {

namespace {

constexpr usize k_columns = 4096; // kept (a power of two)
constexpr double k_hole_reach = 64.0; // metres looked round a hole for land

// The height at a point; in a hole, the lowest of the nearest land round
// it. False: no land there.
bool height_or_round(const GroundHeights& ground, double x, double z, double& height, u64& asked, bool* hole = nullptr) {
    ++asked;
    const GroundHeights::At at = ground.height(x, z, height);
    if (at == GroundHeights::At::land) return std::isfinite(height);
    if (at != GroundHeights::At::hole) return false;
    if (hole != nullptr) *hole = true;
    constexpr double ways[8][2] = {{1, 0}, {0.7, 0.7}, {0, 1}, {-0.7, 0.7}, {-1, 0}, {-0.7, -0.7}, {0, -1}, {0.7, -0.7}};
    for (double reach = 2.0; reach <= k_hole_reach; reach *= 2.0) {
        double low = std::numeric_limits<double>::infinity();
        for (const auto& way : ways) {
            double h = 0.0;
            ++asked;
            if (ground.height(x + way[0] * reach, z + way[1] * reach, h) == GroundHeights::At::land) low = std::min(low, h);
        }
        if (std::isfinite(low)) {
            height = low;
            return true;
        }
    }
    return false;
}

} // namespace

void VoxelGround::make(Column& c, double min_x, double min_z, double size, const GroundHeights& ground) {
    // A grid over the brick's footprint, finer over coarse bricks (more land between their corners).
    const u32 n = c.level == 0 ? 3u : c.level == 1 ? 5u : 9u;
    double h[81];
    c.holes = false;
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const double x = min_x + size * i / (n - 1);
            const double z = min_z + size * j / (n - 1);
            if (!height_or_round(ground, x, z, h[j * n + i], m_asked, &c.holes)) {
                for (double& a : c.at) a = -std::numeric_limits<double>::infinity(); // (past the land's edge)
                return;
            }
        }
    }
    const u32 e = n - 1;
    const double corner[4] = {h[0], h[e], h[e * n], h[e * n + e]};
    double over = 0.0; // the most the corners' blend lies over the land
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const double u = static_cast<double>(i) / e;
            const double v = static_cast<double>(j) / e;
            const double blend = (corner[0] * (1.0 - u) + corner[1] * u) * (1.0 - v) + (corner[2] * (1.0 - u) + corner[3] * u) * v;
            over = std::max(over, blend - h[j * n + i]);
        }
    }
    for (u32 k = 0; k < 4; ++k) c.at[k] = corner[k] - over;
}

void VoxelGround::fill(std::span<gpu::LightJob> jobs, const voxel::Clipmap& clipmap, const GroundHeights* ground) {
    if (ground == nullptr) {
        for (gpu::LightJob& job : jobs) std::fill(std::begin(job.ground), std::end(job.ground), k_none);
        return;
    }
    const u64 version = ground->version();
    if (m_columns.empty() || ground != m_of) {
        m_columns.assign(k_columns, Column{});
        m_of = ground;
    }
    u32 again = 0;
    for (gpu::LightJob& job : jobs) {
        job.level = gpu::light_job_level(job);
        const u32 hash = static_cast<u32>(job.brick[0]) * 73856093u ^ static_cast<u32>(job.brick[2]) * 19349663u ^ job.level * 83492791u;
        Column& c = m_columns[(hash ^ (hash >> 15)) & (k_columns - 1)];
        const DVec3 lo = clipmap.brick_min(job.level, {job.brick[0], job.brick[1], job.brick[2]});
        const bool other = c.level != job.level || c.x != job.brick[0] || c.z != job.brick[2];
        if (other || (c.version != version && again < k_again)) {
            if (!other) ++again;
            c.version = version;
            c.x = job.brick[0];
            c.z = job.brick[2];
            c.level = job.level;
            make(c, lo.x, lo.z, clipmap.brick_size(job.level), *ground);
        }
        for (u32 k = 0; k < 4; ++k) {
            job.ground[k] = std::isfinite(c.at[k]) ? static_cast<float>(c.at[k] - lo.y) : k_none;
        }
        if (c.holes && job.level >= k_holes_from) job.level |= gpu::k_light_job_holes;
    }
}

usize LandMap::slot(i64 x, i64 z) {
    static_assert((k_side & (k_side - 1)) == 0);
    return static_cast<usize>(z & (k_side - 1)) * k_side + static_cast<usize>(x & (k_side - 1));
}

void LandMap::update(const GroundHeights* ground, const DVec3& eye) {
    const double far = std::max(std::abs(eye.x), std::abs(eye.z));
    if (ground == nullptr || !(far < 1.0e12)) {
        m_given = false;
        return;
    }
    m_given = true;
    const u64 version = ground->version();
    const i64 x = static_cast<i64>(std::floor(eye.x / k_cell)) - i64{k_side / 2};
    const i64 z = static_cast<i64>(std::floor(eye.z / k_cell)) - i64{k_side / 2};
    if (ground != m_of || m_cells.empty()) {
        m_cells.assign(usize{k_side} * k_side, Cell{});
        m_of = ground;
        m_done = false;
        m_known = false;
    }
    if (x != m_x || z != m_z || version != m_version) m_done = false;
    m_x = x;
    m_z = z;
    m_version = version;
    if (m_done) return;
    u32 left = k_a_frame;
    // Cells of another place first, then those of an older land, from where the last frame stopped.
    for (const bool older : {false, true}) {
        for (usize k = 0; k < m_cells.size(); ++k) {
            const usize at = older ? (m_cursor + k) % m_cells.size() : k;
            Cell& c = m_cells[at];
            const i64 cx = x + ((static_cast<i64>(at % k_side) - x) & (k_side - 1));
            const i64 cz = z + ((static_cast<i64>(at / k_side) - z) & (k_side - 1));
            const bool stale = older ? c.version != version : c.x != cx || c.z != cz;
            if (!stale) continue;
            if (left == 0) {
                if (older) m_cursor = at;
                return;
            }
            --left;
            c.x = cx;
            c.z = cz;
            c.version = version;
            c.hole = false;
            if (!height_or_round(*ground, static_cast<double>(cx) * k_cell, static_cast<double>(cz) * k_cell, c.height, m_asked, &c.hole)) {
                c.height = std::numeric_limits<double>::infinity();
            } else {
                m_known = true;
            }
        }
    }
    m_done = true;
}

void LandMap::write(const DVec3& eye, std::span<float> out) const {
    for (u32 j = 0; j < k_side; ++j) {
        for (u32 i = 0; i < k_side && usize{j} * k_side + i < out.size(); ++i) {
            const Cell& c = m_cells[slot(m_x + i, m_z + j)];
            const bool known = c.x == m_x + i && c.z == m_z + j && std::isfinite(c.height);
            out[usize{j} * k_side + i] = known ? static_cast<float>(c.height - eye.y) + (c.hole ? k_hole : 0.0f) : k_unknown;
        }
    }
}

void LandMap::corner(const DVec3& eye, float& x, float& z) const {
    x = static_cast<float>(static_cast<double>(m_x) * k_cell - eye.x);
    z = static_cast<float>(static_cast<double>(m_z) * k_cell - eye.z);
}

bool ground_low(const GroundHeights& ground, double x, double z, double radius, double& height) {
    double low = std::numeric_limits<double>::infinity();
    u64 asked = 0;
    for (i32 j = -1; j <= 1; ++j) {
        for (i32 i = -1; i <= 1; ++i) {
            double h = 0.0;
            if (!height_or_round(ground, x + i * radius, z + j * radius, h, asked)) return false;
            low = std::min(low, h);
        }
    }
    height = low;
    return true;
}

float under_ground(const GroundHeights* ground, const DVec3& eye) {
    double low = 0.0;
    if (ground == nullptr || !ground_low(*ground, eye.x, eye.z, 1.0, low)) return 0.0f;
    return static_cast<float>(std::clamp((low - eye.y - 1.0) / 3.0, 0.0, 1.0));
}

} // namespace giant::render
