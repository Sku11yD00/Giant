#include "voxel_light.h"

#include "gpu_layout.h"
#include "voxel_scene.h"

#include <algorithm>

namespace giant::render {

u32 VoxelLightBudget::bricks(u32 most, float target_ms) const {
    if (!(target_ms > 0.0f) || !(m_per_brick > 0.0f)) {
        return most;
    }
    const float fits = target_ms / m_per_brick;
    const u32 least = std::min(most, k_voxel_light_least);
    if (!(fits < static_cast<float>(most))) {
        return most;
    }
    return std::max(least, static_cast<u32>(fits));
}

void VoxelLightBudget::measured(float ms, u32 lit) {
    if (lit < 8 || !(ms >= 0.0f) || !(ms < 1000.0f)) {
        return;
    }
    const float sample = ms / static_cast<float>(lit);
    if (!(m_per_brick > 0.0f)) {
        m_per_brick = sample;
        return;
    }
    // Quicker up than down: a dearer stretch (into a forest) is caught
    // within a few frames, a cheaper one is trusted more slowly.
    const float rate = sample > m_per_brick ? 0.3f : 0.1f;
    m_per_brick += (sample - m_per_brick) * rate;
}

VoxelLight::VoxelLight(u32 capacity)
    : m_capacity(capacity), m_queued(capacity, 0), m_stamp(capacity, 0), m_cleared(capacity, 0) {}

VoxelLight::~VoxelLight() = default;

void VoxelLight::queue(u32 index) {
    if (index < m_capacity && m_queued[index] != 1) {
        m_queued[index] = 1; // (one in m_soon is dropped there when reached)
        m_urgent.push_back(index);
    }
}

void VoxelLight::off() {
    m_catch_up = true;
    m_clears.clear();
    m_jobs.clear();
    m_stats = {};
}

void VoxelLight::lost() {
    m_catch_up = true;
    m_seen = m_seen_before;
    for (const gpu::LightJob& job : m_jobs) {
        queue(job.index); // lit next time, before the round
    }
}

void VoxelLight::plan(const VoxelScene& scene, u32 budget, std::span<const VoxelBodyChange> changes) {
    m_clears.clear();
    m_jobs.clear();
    m_stats = {};
    ++m_frame;
    if (m_frame == 0) { // wrapped: no stamp may match by accident
        std::fill(m_stamp.begin(), m_stamp.end(), 0u);
        std::fill(m_cleared.begin(), m_cleared.end(), 0u);
        m_frame = 1;
    }
    const u32 capacity = std::min(m_capacity, scene.capacity());
    u32 level = 0;
    voxel::BrickCoord brick;
    const auto clear = [&](u32 i) {
        if (m_cleared[i] != m_frame) {
            m_cleared[i] = m_frame;
            m_clears.push_back(i);
        }
        queue(i);
    };
    m_seen_before = m_seen;
    if (m_catch_up) {
        // Whatever was put in the pool since last time (everything, the
        // first time): this frame's placed() among them.
        m_catch_up = false;
        for (u32 i = 0; i < capacity; ++i) {
            if (scene.placed_at(i) > m_seen && scene.pool_brick(i, level, brick)) {
                clear(i);
            }
        }
    } else {
        for (const u32 i : scene.placed()) {
            if (i < capacity) {
                clear(i);
            }
        }
    }
    m_seen = scene.placements();
    for (const u32 i : scene.rebuilt()) {
        queue(i);
    }
    const auto add = [&](u32 i) {
        if (m_stamp[i] == m_frame || !scene.pool_brick(i, level, brick)) {
            return; // lit already this frame, or freed since
        }
        m_stamp[i] = m_frame;
        gpu::LightJob job{};
        job.index = i;
        job.level = level;
        job.brick[0] = brick.x;
        job.brick[1] = brick.y;
        job.brick[2] = brick.z;
        m_jobs.push_back(job);
    };
    const u32 limit = std::max(budget, 1u);
    const auto urgent = [&](usize upto) {
        while (m_jobs.size() < upto && !m_urgent.empty()) {
            const u32 i = m_urgent.front();
            m_urgent.pop_front();
            m_queued[i] = 0;
            add(i);
        }
    };
    // New and rebuilt bricks first, leaving a quarter for the round (at
    // least one; with a budget of one, every other frame).
    const u32 reserve = limit > 1 ? std::max(1u, limit / 4) : (m_frame & 1u);
    urgent(limit - reserve);
    // Where bodies changed: a slice of the pool looked through for bricks in
    // their boxes (with voxels the bodies count on) not lit for a few frames.
    const auto rested = [&](u32 i) { return m_stamp[i] == 0 || m_frame - m_stamp[i] > k_voxel_light_rest; };
    const u32 share = limit / 4; // theirs of the budget (under four: none, they are the round's)
    if (!changes.empty() && share > 0) {
        const voxel::Clipmap& clipmap = scene.clipmap();
        double most = 0.0;
        for (const VoxelBodyChange& c : changes) most = std::max(most, c.voxel);
        for (u32 looked = 0; looked < std::min(capacity, k_voxel_light_scan); ++looked) {
            const u32 i = m_scan;
            m_scan = m_scan + 1 < capacity ? m_scan + 1 : 0;
            if (m_queued[i] != 0 || !rested(i) || !scene.pool_brick(i, level, brick)) continue;
            const double size = clipmap.brick_size(level);
            if (size / 8.0 > most) continue;
            const DVec3 lo = clipmap.brick_min(level, brick);
            // In a box, and coarse for any box it is in (a person's bricks are, whatever giant's box they are in too).
            bool in_box = false, coarse = false;
            for (const VoxelBodyChange& c : changes) {
                if (size / 8.0 <= c.voxel && lo.x <= c.hi.x && lo.y <= c.hi.y && lo.z <= c.hi.z && lo.x + size >= c.lo.x &&
                    lo.y + size >= c.lo.y && lo.z + size >= c.lo.z) {
                    in_box = true;
                    if (size / 8.0 >= c.first) {
                        coarse = true;
                        break;
                    }
                }
            }
            if (in_box) {
                m_queued[i] = 2;
                (coarse ? m_soon_first : m_soon).push_back(i);
            }
        }
    } else if (!m_soon.empty() || !m_soon_first.empty()) {
        for (std::deque<u32>* soon : {&m_soon_first, &m_soon}) {
            for (const u32 i : *soon) {
                if (m_queued[i] == 2) m_queued[i] = 0;
            }
            soon->clear(); // nothing changing any more: the round's
        }
    }
    // Those next: up to a quarter of the budget, the round left half of its own at least.
    {
        const usize upto = std::min<usize>(m_jobs.size() + share, limit - std::min(limit, std::max(1u, reserve / 2)));
        const auto take = [&](std::deque<u32>& soon, usize most) {
            for (usize taken = 0; m_jobs.size() < upto && taken < most && !soon.empty();) {
                const u32 i = soon.front();
                soon.pop_front();
                if (m_queued[i] != 2) continue; // new or rebuilt since: lit as that
                m_queued[i] = 0;
                if (!rested(i)) continue; // the round came by
                const usize before = m_jobs.size();
                add(i);
                taken += m_jobs.size() - before;
                m_stats.again += static_cast<u32>(m_jobs.size() - before);
            }
        };
        // The coarse ones a quarter of it (they are few, and looked for again every few frames while a
        // box lasts, so more would leave the finer ones, what is seen near her, nothing): one at
        // least, and of room for one every other frame. The finer ones the rest, and either what the
        // other leaves.
        const usize room = upto > m_jobs.size() ? upto - m_jobs.size() : 0;
        take(m_soon_first, room >= 2 ? std::max<usize>(room / 4, 1) : (m_frame & 1u));
        take(m_soon, room);
        take(m_soon_first, room);
    }
    // The round: one look at each pool index at most per frame, stopping
    // once every brick in the pool has been looked at.
    const u32 bricks = scene.stats().bricks;
    u32 found = 0;
    for (u32 looked = 0; looked < capacity && found < bricks && m_jobs.size() < limit; ++looked) {
        const u32 i = m_cursor;
        m_cursor = m_cursor + 1 < capacity ? m_cursor + 1 : 0;
        if (!scene.pool_brick(i, level, brick)) {
            continue;
        }
        ++found;
        if (m_queued[i] != 1) {
            add(i);
        }
    }
    urgent(limit); // the round had no use for the rest
    // Freed ones still queued are dropped when reached; not counted.
    u32 waiting = 0;
    for (const u32 i : m_urgent) {
        waiting += scene.pool_brick(i, level, brick) ? 1u : 0u;
    }
    m_stats.lit = static_cast<u32>(m_jobs.size());
    m_stats.cleared = static_cast<u32>(m_clears.size());
    m_stats.waiting = waiting;
}

} // namespace giant::render
