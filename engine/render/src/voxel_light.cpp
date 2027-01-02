#include "voxel_light.h"

#include "gpu_layout.h"
#include "voxel_scene.h"

#include <algorithm>

namespace giant::render {

u32 VoxelLightBudget::bricks(u32 most, float target_ms) const {
    if (!(target_ms > 0.0f) || !(ms_per_brick() > 0.0f || fixed_ms() > 0.0f)) {
        return most;
    }
    const u32 least = std::min(most, k_voxel_light_least);
    const float per = ms_per_brick();
    // (A quarter of the time is the bricks' whatever the fixed part takes: in a dense wood it takes
    // nearly all, and a few bricks a frame saved little and left the light seconds behind.)
    const float left = std::max(target_ms - fixed_ms(), 0.25f * target_ms);
    if (!(per > 1e-7f)) {
        return most; // (bricks cost nothing past the fixed part)
    }
    const float fits = left / per;
    if (!(fits < static_cast<float>(most))) {
        return most;
    }
    return std::max(least, static_cast<u32>(fits));
}

u32 VoxelLightBudget::vary(u32 allowed) {
    // 4 frames in every 64 (the timing comes a frame or two late: the
    // middle ones paired with their own counts).
    const bool now = m_samples > 0 && (m_frame++ % 64u) >= 60u;
    if (!now) {
        return allowed;
    }
    return std::max(allowed / 2u, 1u); // (half: never over the time, as twice would be)
}

void VoxelLightBudget::measured(float ms, u32 lit) {
    if (lit < 8 || !(ms >= 0.0f) || !(ms < 1000.0f)) {
        return;
    }
    const float sample = ms / static_cast<float>(lit);
    if (!(m_per_brick > 0.0f)) {
        m_per_brick = sample;
    } else {
        // Quicker up than down: a dearer stretch (into a forest) is caught
        // within a few frames, a cheaper one is trusted more slowly.
        const float rate = sample > m_per_brick ? 0.3f : 0.1f;
        m_per_brick += (sample - m_per_brick) * rate;
    }
    // The fit: over about the last 70 frames (a round of vary() or more).
    const double n = lit;
    const double t = ms;
    if (m_fitted) {
        // Dearer than the fit has it (into a forest): the bricks take the
        // difference at once, as the fit itself takes tens of frames.
        const double expected = static_cast<double>(m_fixed) + static_cast<double>(m_slope) * n;
        // (Three frames running: one long frame says nothing, and held the bricks down for a second.)
        m_dearer = t > 1.25 * expected ? m_dearer + 1 : 0;
        if (m_dearer >= 3) {
            m_dearer = 0;
            m_slope = static_cast<float>((t - static_cast<double>(m_fixed)) / n);
            // (And the fit starts again: the old frames and the new
            // together would fit neither, a slope down even.)
            m_fresh = 0;
        }
    }
    const double w = m_fresh == 0 ? 1.0 : std::max(1.0 / static_cast<double>(m_fresh + 1), 0.015);
    m_n += (n - m_n) * w;
    m_t += (t - m_t) * w;
    m_nn += (n * n - m_nn) * w;
    m_nt += (n * t - m_nt) * w;
    ++m_samples;
    ++m_fresh;
    const double spread = m_nn - m_n * m_n;
    // (Only from counts that differ enough: else the last fit stands.)
    // (The halved frames alone, a few in a hundred, are enough: about 0.012.)
    if (m_fresh >= 8 && spread > 0.005 * m_n * m_n) {
        const double slope = std::max((m_nt - m_n * m_t) / spread, 0.0);
        m_slope = static_cast<float>(slope);
        m_fixed = static_cast<float>(std::max(m_t - slope * m_n, 0.0));
        m_fitted = true;
    }
}

bool light_jumped(const Lighting& before, const Lighting& now) {
    const auto sum = [](const Vec3& c) { return std::max(c.x, 0.0f) + std::max(c.y, 0.0f) + std::max(c.z, 0.0f); };
    const auto apart = [](const Vec3& a, const Vec3& b) { return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z); };
    const Vec3 sun_was = before.sun_light * std::max(before.sun_direction.y, 0.0f);
    const Vec3 sun_is = now.sun_light * std::max(now.sun_direction.y, 0.0f);
    // Of all the light there was or is, whichever is more: a tenth of it come, gone or changed colour.
    const float most = std::max(sum(sun_was) + sum(before.sky_light), sum(sun_is) + sum(now.sky_light));
    if (!(most > 1e-7f)) return false;
    if (apart(sun_was, sun_is) + apart(before.sky_light, now.sky_light) > 0.1f * most) return true;
    // Or the sky's alone, by a seventh (at noon clouds closing over: the sun's light is given without
    // them), while it is a twentieth of it.
    const float sky = std::max(sum(before.sky_light), sum(now.sky_light));
    if (sky > 0.05f * most && apart(before.sky_light, now.sky_light) > 0.15f * sky) return true;
    // Or the sun another way (3 degrees), while it is a tenth of it.
    return std::min(sum(before.sun_light), sum(now.sun_light)) > 0.1f * most &&
           dot(normalize_or_zero(before.sun_direction), normalize_or_zero(now.sun_direction)) < 0.99863f;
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

void VoxelLight::touched(const VoxelScene& scene) {
    std::erase_if(m_touched, [this](const VoxelBodyChange& c) { return c.until < m_frame; });
    std::erase_if(m_glowed, [this](const VoxelBodyChange& c) { return c.until < m_frame; });
    m_rebuilt_lately = m_rebuilt_lately * 0.95f + static_cast<float>(scene.rebuilt().size());
    if (m_rebuilt_lately > static_cast<float>(k_voxel_light_touched_most)) {
        return;
    }
    const voxel::Clipmap& clipmap = scene.clipmap();
    u32 level = 0;
    voxel::BrickCoord brick;
    for (const u32 i : scene.rebuilt()) {
        if (!scene.pool_brick(i, level, brick)) {
            continue;
        }
        const double size = clipmap.brick_size(level);
        if (size / 8.0 > k_voxel_light_touched_voxel) {
            continue;
        }
        const DVec3 at = clipmap.brick_min(level, brick);
        constexpr double reach = k_voxel_light_touched_reach;
        VoxelBodyChange here;
        here.lo = {at.x - reach, at.y - reach, at.z - reach};
        here.hi = {at.x + size + reach, at.y + size + reach, at.z + size + reach};
        here.voxel = k_voxel_light_touched_voxel;
        here.first = k_voxel_light_touched_voxel * 0.5;
        here.until = m_frame + k_voxel_light_touched_frames;
        touch(here);
    }
}

// Among the boxes of changes: into one it overlaps, while that stays a place's size.
void VoxelLight::touch(const VoxelBodyChange& here) {
    if (!joined(m_touched, here)) {
        if (m_touched.size() >= k_voxel_light_touched_boxes) {
            m_touched.erase(std::min_element(m_touched.begin(), m_touched.end(),
                                             [](const VoxelBodyChange& a, const VoxelBodyChange& b) { return a.until < b.until; }));
        }
        m_touched.push_back(here);
    }
}

bool VoxelLight::joined(std::vector<VoxelBodyChange>& boxes, const VoxelBodyChange& here) {
    for (VoxelBodyChange& into : boxes) {
        const DVec3 lo{std::min(into.lo.x, here.lo.x), std::min(into.lo.y, here.lo.y), std::min(into.lo.z, here.lo.z)};
        const DVec3 hi{std::max(into.hi.x, here.hi.x), std::max(into.hi.y, here.hi.y), std::max(into.hi.z, here.hi.z)};
        const bool apart = here.lo.x > into.hi.x || here.hi.x < into.lo.x || here.lo.y > into.hi.y ||
                           here.hi.y < into.lo.y || here.lo.z > into.hi.z || here.hi.z < into.lo.z;
        if (!apart && std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z}) <= k_voxel_light_touched_box) {
            into.lo = lo;
            into.hi = hi;
            into.until = here.until;
            return true;
        }
    }
    return false;
}

void VoxelLight::changed(const DVec3& lo, const DVec3& hi) {
    VoxelBodyChange here;
    here.lo = lo;
    here.hi = hi;
    here.voxel = k_voxel_light_touched_voxel;
    here.first = k_voxel_light_touched_voxel * 0.5;
    here.until = m_frame + k_voxel_light_touched_frames;
    // (In a list of their own: hundreds of signs that flicker never push out a door that opened. Those that
    // matter most come first: a later one takes the place only of one not renewed this frame.)
    if (joined(m_glowed, here)) return;
    if (m_glowed.size() < k_voxel_light_glowed_boxes) {
        m_glowed.push_back(here);
        return;
    }
    const auto oldest = std::min_element(m_glowed.begin(), m_glowed.end(),
                                         [](const VoxelBodyChange& a, const VoxelBodyChange& b) { return a.until < b.until; });
    if (oldest->until < here.until) *oldest = here;
}

void VoxelLight::drop(std::deque<u32>& soon, u8 as) {
    for (const u32 i : soon) {
        if (m_queued[i] == as) m_queued[i] = 0;
    }
    soon.clear();
}

void VoxelLight::jumped(const DVec3& eye) {
    // (Cut to elsewhere while the light had jumped here: not here first.)
    if (eye.x < m_jump.lo.x || eye.x > m_jump.hi.x || eye.y < m_jump.lo.y || eye.y > m_jump.hi.y || eye.z < m_jump.lo.z ||
        eye.z > m_jump.hi.z) {
        drop(m_world, 3);
    }
    constexpr double reach = k_voxel_light_jump_reach;
    m_jump.lo = {eye.x - reach, eye.y - reach, eye.z - reach};
    m_jump.hi = {eye.x + reach, eye.y + reach, eye.z + reach};
    m_jump.voxel = k_voxel_light_touched_voxel;
    m_jump.first = k_voxel_light_touched_voxel * 0.5;
    m_jump.until = m_frame + k_voxel_light_jump_frames;
    m_behind = m_capacity;
}

void VoxelLight::off() {
    m_touched.clear();
    m_glowed.clear();
    m_jump = {};
    m_jumping = false;
    drop(m_world, 3);
    m_catch_up = true;
    m_clears.clear();
    m_unseen.clear();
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

void VoxelLight::plan(const VoxelScene& scene, u32 budget, std::span<const VoxelBodyChange> body_changes) {
    m_clears.clear();
    m_unseen.clear();
    m_jobs.clear();
    m_stats = {};
    ++m_frame;
    if (m_frame == 0) { // wrapped: no stamp may match by accident
        std::fill(m_stamp.begin(), m_stamp.end(), 0u);
        std::fill(m_cleared.begin(), m_cleared.end(), 0u);
        m_touched.clear();
        m_glowed.clear();
        m_jump = {};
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
        m_behind = m_capacity; // (and what was built again in place, or lit by another hour, is not known)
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
        if (i < capacity) m_unseen.push_back(i | 0x80000000u); // (voxel_gi.slang's k_clear_seen)
    }
    touched(scene);
    // Where bodies changed, then where the world or the light did (from `world` on).
    const bool jump = m_frame <= m_jump.until;
    m_changes.assign(body_changes.begin(), body_changes.end());
    const usize world = m_changes.size();
    m_changes.insert(m_changes.end(), m_touched.begin(), m_touched.end());
    m_changes.insert(m_changes.end(), m_glowed.begin(), m_glowed.end());
    if (jump) m_changes.push_back(m_jump);
    const std::span<const VoxelBodyChange> changes = m_changes;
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
    // Where bodies or the world changed: a slice of the pool looked through for bricks in
    // their boxes (with voxels the bodies count on) not lit for a few frames.
    const auto rested = [&](u32 i) { return m_stamp[i] == 0 || m_frame - m_stamp[i] > k_voxel_light_rest; };
    // Theirs of the budget, the bodies' and the world's each (under four: none, they are the
    // round's); while the light jumped the world's and what the bodies leave are three quarters.
    const u32 share = limit / 4;
    if (!changes.empty() && share > 0) {
        const voxel::Clipmap& clipmap = scene.clipmap();
        double most = 0.0;
        for (const VoxelBodyChange& c : changes) most = std::max(most, c.voxel);
        for (u32 looked = 0; looked < std::min(capacity, k_voxel_light_scan); ++looked) {
            const u32 i = m_scan;
            m_scan = m_scan + 1 < capacity ? m_scan + 1 : 0;
            // (One waiting as the world's is a body's once she comes.)
            if ((m_queued[i] != 0 && !(m_queued[i] == 3 && world > 0)) || !rested(i) || !scene.pool_brick(i, level, brick)) continue;
            const double size = clipmap.brick_size(level);
            if (size / 8.0 > most) continue;
            const DVec3 lo = clipmap.brick_min(level, brick);
            // In a box, and coarse for any box it is in (a person's bricks are, whatever giant's box they are in too).
            bool in_box = false, coarse = false;
            bool body = false; // (one of a body's: its queue comes first)
            for (usize k = 0; k < changes.size(); ++k) {
                const VoxelBodyChange& c = changes[k];
                if (k >= world && body) break;
                if (size / 8.0 <= c.voxel && lo.x <= c.hi.x && lo.y <= c.hi.y && lo.z <= c.hi.z && lo.x + size >= c.lo.x &&
                    lo.y + size >= c.lo.y && lo.z + size >= c.lo.z) {
                    in_box = true;
                    if (k >= world) break;
                    body = true;
                    if (size / 8.0 >= c.first) {
                        coarse = true;
                        break;
                    }
                }
            }
            if (body) {
                m_queued[i] = 2;
                (coarse ? m_soon_first : m_soon).push_back(i);
            } else if (in_box && m_queued[i] == 0) {
                m_queued[i] = 3;
                m_world.push_back(i);
            }
        }
    }
    // Nothing changing there any more: the round's.
    if (world == 0 || share == 0) {
        drop(m_soon_first, 2);
        drop(m_soon, 2);
    }
    // (A jump over: its many are not left before a hole's.)
    if (world == changes.size() || share == 0 || (!jump && m_jumping)) drop(m_world, 3);
    m_jumping = jump;
    // Those next: up to a quarter of the budget (three while the light outside jumped), the round left half of its own at least.
    {
        const usize start = m_jobs.size();
        const usize ceiling = limit - std::min(limit, std::max(1u, reserve / 2));
        usize upto = std::min<usize>(start + share, ceiling);
        const auto take = [&](std::deque<u32>& soon, usize most, u8 as = 2) {
            for (usize taken = 0; m_jobs.size() < upto && taken < most && !soon.empty();) {
                const u32 i = soon.front();
                soon.pop_front();
                if (m_queued[i] != as) continue; // new or rebuilt since: lit as that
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
        // Where the world or the light changed: after them, so a walker's shade never waits for a room's.
        upto = std::min<usize>(jump ? start + share * 3 : m_jobs.size() + share, ceiling);
        take(m_world, limit, 3);
    }
    // The round: one look at each pool index at most per frame, stopping
    // once every brick in the pool has been looked at.
    const u32 bricks = scene.stats().bricks;
    u32 found = 0;
    for (u32 looked = 0; looked < capacity && found < bricks && m_jobs.size() < limit; ++looked) {
        const u32 i = m_cursor;
        m_cursor = m_cursor + 1 < capacity ? m_cursor + 1 : 0;
        if (m_behind > 0) --m_behind;
        if (!scene.pool_brick(i, level, brick)) {
            continue;
        }
        ++found;
        if (m_queued[i] != 1) {
            add(i);
        }
    }
    if (found == bricks) m_behind = 0; // (all there are, in one frame)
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
