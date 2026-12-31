#include "giant/sim/rope.h"

#include <algorithm>
#include <cmath>

namespace giant::sim {

namespace {

constexpr float k_drag = 1.1f;            // a cylinder across the wind
constexpr float k_damping = 0.012f;       // share of the speed lost a step (besides the air)
constexpr u32 k_tire_from = 600;          // steps awake in calm air before a line tires (ten seconds),
constexpr u32 k_tire_over = 600;          // and the steps over which it tires all the way,
constexpr float k_tired_damping = 0.15f;  // to losing this share of its speed a step;
constexpr float k_worn_damping = 0.6f;    // this share by the time it has been awake in calm air for
constexpr u32 k_let_out = 120;          // steps after a solid near a line changed in which what it covers goes out through others
constexpr u32 k_low_look = 60;          // every so many steps a tiring line's height is looked at: still going down, it is not tired
constexpr float k_low_drop = 0.01f;     // (its points' mean height, a centimetre under the lowest it has been)
constexpr u32 k_rest_steps = 3600;        // this many steps (a minute): then it rests where it is, whatever still twitches in it
constexpr float k_still = 1e-4f;          // metres a step: not moving
constexpr u32 k_still_steps = 60;         // steps that still before it sleeps
constexpr float k_slow = 6e-4f;           // metres a step: all but still
constexpr u32 k_slow_steps = 240;         // steps that slow before it sleeps anyway
constexpr float k_calm = 0.05f;           // m/s: wind this light lets it sleep
constexpr float k_stretch = 1.002f;       // no piece ends a step longer than this, if it can be helped
constexpr u32 k_reach_rounds = 32;        // passes along and back that see to it
constexpr float k_max_blast_speed = 30.0f; // m/s a blast gives a line at most
constexpr float k_ground_grip = 0.5f;     // share of its slide a point on the ground loses a step
constexpr float k_ground_hold = 0.6f;     // how hard it holds still on the ground (of its weight)
constexpr float k_body_hair = 0.002f;     // metres: a point this far inside a body's capsule or less lies on it
constexpr u32 k_body_rounds = 4;          // more passes of the bodies as a step ends, while one still moves a point
constexpr float k_body_lying = 0.02f;     // metres over the ground or less, a piece a limb meets is lying on it
constexpr float k_body_stood = 0.5f;      // of the way from a limb's middle to a lying piece, squared: more of it downward, the limb stands on it
constexpr float k_body_side = 0.25f;      // of a limb's reach, squared: a piece that began a step this far from its middle or more keeps that side of it
constexpr float k_body_tight = 0.97f;     // of its length taken by the straight runs between all it touches: a line that has no more to give a body
constexpr float k_body_whole = 1.25f;     // of its whole length a line is never left, whatever holds it
constexpr u32 k_body_last = 6;            // passes of the bodies' last word
constexpr float k_body_by = 0.01f;        // metres from a limb's skin a piece still counts as touching it
constexpr float k_body_stretch = 1.1f;    // of its length a piece may be left as a step ends, laid round a body, before it is taken through it
constexpr float k_body_carry = 0.25f;     // metres: pushed further by a body in a step, it gains no speed from it
constexpr float k_lift = 0.005f;          // metres: lifted further by the ground in a step, it gains no speed from it
constexpr u32 k_look_steps[2] = {97, 61}; // steps between looks at where it lies (two spans, so no swing keeps time with both)
constexpr float k_look_still = 0.01f;     // metres: no point further from where it lay at the last look: it rests
constexpr float k_ground_change = 0.01f;  // metres: the ground under a sleeping line moved this much: it wakes
constexpr float k_no_floor = -1.0e30f;
constexpr float k_seam = 1.0e-3f;         // metres: deeper than this in a solid after all of them had their say, it is in a seam between two
constexpr float k_mover_last = 1.25f;     // and none leaves a piece this much too long as a step ends: the line goes through it instead
constexpr u32 k_mover_rounds = 40;
constexpr float k_drawn_gain = 2.0e-4f; // metres a step: what a point drawn so may gain in a step by rounding
constexpr float k_moved_little = 0.6f; // metres: a line whose holds are moved no further than this at once stays as it lay; further, it is judged as one made
constexpr float k_drawn_pace = 0.5f; // of a piece's length a step: how fast a kept line's holds are walked to where they are held
constexpr float k_most_tied = 1.0e5f; // metres from its entity an end may be tied
constexpr u32 k_long_steps = 30; // a tied line with a piece long for so many steps runs through what holds it off
constexpr float k_tied_gather = 2.0f; // metres: a tied line's solids are gathered for its first end up to this far from there
constexpr u32 k_drawn_steps = 90; // at most, its holds where they are held: a line kept where it lay is drawn after them without speed
constexpr float k_came_along = 1.0e-3f; // metres: a solid no further than this from where it was in a moved line's space moved with it
constexpr float k_corner = 0.01f;         // metres: a point lying on one face this little under another, and drawn on, leaves by that one
constexpr float k_round_pace = 1.5f;     // of a piece's length a step: how fast a loose line's point is drawn round a box between it and the one before it
constexpr float k_round_pace_held = 0.5f; // and a held line's piece brought to its own length round a box
constexpr u8 k_over_edge = 1, k_drawn_in = 2; // `m_round`: a piece taken round a box; one come from there still long
constexpr float k_torn = 1.5f;            // of a piece's length: a line's piece left longer for `k_cut_steps` has its far side laid back, too
constexpr u32 k_cut_steps = 60;           // steps a loose line may be left through a box before its far side is laid back along the near one
constexpr float k_drawn_long = 1.25f;     // of a piece's length: one longer is drawn long: no grip holds the points beside it, and it is pushed out of a box it runs through
constexpr float k_hang_clear = 0.5f; // m of free rope over a solid from which one made hanging lands on it
constexpr float k_lay_in = 5.0e-3f; // metres: a moved line's point whose way grazes a solid no deeper than this did not go through it
constexpr float k_calm_from = 24.0f, k_calm_whole = 32.0f; // points: from where a line's length pass may add less speed, and none
constexpr float k_mover_stretch = 1.05f;  // a solid that moves neither holds nor carries a point where a piece would be this much too long
constexpr float k_skin = 1.0e-4f;         // metres: this little inside a solid's face is on it

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

float clamp_or(float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; }

// The shortest turn that takes unit `from` to unit `to`.
Quat turn_between(const Vec3& from, const Vec3& to) {
    const float d = dot(from, to);
    if (d > 0.999999f) return {};
    if (d < -0.999999f) {
        // Opposite: half a turn about anything square to it.
        Vec3 axis = cross(Vec3{1.0f, 0.0f, 0.0f}, from);
        if (length_squared(axis) < 1e-6f) axis = cross(Vec3{0.0f, 1.0f, 0.0f}, from);
        return quat_from_axis_angle(normalize_or_zero(axis), 3.14159265358979f);
    }
    const Vec3 c = cross(from, to);
    return normalize(Quat{c.x, c.y, c.z, 1.0f + d});
}

// Where two segments (p0 to p1, a to b) come nearest each other: how far along each, 0 to 1.
void nearest_on(const Vec3& p0, const Vec3& p1, const Vec3& a, const Vec3& b, float& s, float& t) {
    const Vec3 d1 = p1 - p0, d2 = b - a, w = p0 - a;
    const float aa = dot(d1, d1), ee = dot(d2, d2), f = dot(d2, w);
    s = 0.0f;
    t = 0.0f;
    if (aa <= 1e-12f && ee <= 1e-12f) return;
    if (aa <= 1e-12f) {
        t = std::clamp(f / ee, 0.0f, 1.0f);
        return;
    }
    const float c1 = dot(d1, w);
    if (ee <= 1e-12f) {
        s = std::clamp(-c1 / aa, 0.0f, 1.0f);
        return;
    }
    const float bb = dot(d1, d2), denom = aa * ee - bb * bb;
    s = denom > 1e-12f ? std::clamp((bb * f - c1 * ee) / denom, 0.0f, 1.0f) : 0.0f;
    t = (bb * s + f) / ee;
    if (t < 0.0f) {
        t = 0.0f;
        s = std::clamp(-c1 / aa, 0.0f, 1.0f);
    } else if (t > 1.0f) {
        t = 1.0f;
        s = std::clamp((bb - c1) / aa, 0.0f, 1.0f);
    }
}

} // namespace

world::RopeSettings clean(const world::RopeSettings& s) {
    const world::RopeSettings d;
    world::RopeSettings c = s;
    if (!finite(s.end)) c.end = d.end;
    float span = length(c.end);
    if (span < 1e-6f) {
        c.end = d.end;
        span = length(c.end);
    }
    const float wanted = std::clamp(span, 0.05f, world::k_max_rope_span);
    if (wanted != span) c.end = c.end * (wanted / span);
    c.slack = clamp_or(s.slack, 1.0f, 3.0f, d.slack);
    c.thickness = clamp_or(s.thickness, 0.005f, 0.5f, d.thickness);
    c.weight = clamp_or(s.weight, 0.01f, 50.0f, d.weight);
    if (c.look != world::RopeLook::rope && c.look != world::RopeLook::chain && c.look != world::RopeLook::cable) c.look = d.look;
    return c;
}

float rope_length(const world::RopeSettings& settings) {
    const world::RopeSettings c = clean(settings);
    return length(c.end) * c.slack;
}

u32 rope_points(const world::RopeSettings& settings) {
    const float n = std::ceil(rope_length(settings) / k_rope_spacing) + 1.0f;
    return static_cast<u32>(std::clamp(n, 3.0f, static_cast<float>(k_max_rope_points)));
}

void rope_at_rest(const world::RopeSettings& settings, const Vec3& down_in, std::span<Vec3> out) {
    const world::RopeSettings s = clean(settings);
    const Vec3 down = finite(down_in) && length_squared(down_in) > 1e-6f ? normalize_or_zero(down_in) : Vec3{0.0f, -1.0f, 0.0f};
    const usize n = out.size();
    const float span = length(s.end);
    // A parabola about as long as the rope (the first steps settle it into its true curve).
    const float sag = span * std::sqrt(0.375f * std::max(s.slack - 1.0f, 0.0f));
    // A slight wave to one side (none at a held end), so that what comes to
    // lie on the ground spreads over it and does not fold back along itself.
    Vec3 side = cross(down, s.end);
    if (length_squared(side) < 1e-8f * span * span) side = cross(down, Vec3{1.0f, 0.0f, 0.0f});
    if (length_squared(side) < 1e-8f) side = cross(down, Vec3{0.0f, 0.0f, 1.0f});
    side = normalize_or_zero(side) * (0.01f * span * s.slack * std::min(s.hold_end ? (s.slack - 1.0f) * 4.0f : 1.0f, 1.0f));
    for (usize i = 0; i < n; ++i) {
        const float t = n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 0.0f;
        const Vec3 wave = i == 0 || (s.hold_end && i + 1 == n) ? Vec3{} : side * std::sin(t * 6.0f * 3.14159265f);
        out[i] = (s.hold_end ? s.end * t + down * (4.0f * sag * t * (1.0f - t)) : down * (span * s.slack * t)) + wave;
    }
}

Ropes::Line::Line(const world::RopeSettings& settings, const Vec3& down) : m_settings(clean(settings)) {
    const u32 n = rope_points(m_settings);
    m_length = length(m_settings.end) * m_settings.slack;
    m_spacing = m_length / static_cast<float>(n - 1);
    m_rest.resize(n);
    m_snapshot.resize(n);
    m_scratch.resize(n);
    m_shift.resize(n);
    m_safe.resize(n);
    m_passed.resize(n);
    m_round.assign(n, 0);
    m_ways.resize(n);
    m_drawn_speed.assign(n, 0.0f);
    m_pressed_at.assign(n, 0);
    m_pressed_out.assign(n, Vec3{});
    m_laid.assign(n, Vec3{});
    m_capsules.reserve(k_max_line_capsules);
    m_movers.reserve(k_max_line_movers);
    m_inverse_mass.assign(n, 1.0f / (m_settings.weight * m_spacing));
    m_floor.assign(n, k_no_floor);
    for (u32 i = 0; i < n; ++i) m_rest[i] = Vec3{m_spacing * static_cast<float>(i), 0.0f, 0.0f};
    m_inverse_mass[0] = 0.0f;
    m_holds_end = m_settings.hold_end;
    m_hold[1] = m_settings.end;
    if (m_holds_end) m_inverse_mass[n - 1] = 0.0f;
    reset(down);
}

void Ropes::Line::reset(const Vec3& down_in) {
    std::fill(m_round.begin(), m_round.end(), u8{0});
    m_cut = 0;
    m_fresh = true; // (as made again: hanging)
    m_points.resize(m_rest.size());
    if (tied()) {
        hang(down_in);
    } else {
        rope_at_rest(m_settings, down_in, m_points);
    }
    m_previous = m_points;
    m_asleep = false;
    m_still_steps = 0;
    m_slow_steps = 0;
    m_look_steps = 0;
    m_looks_still = 0;
    m_calm_steps = 0;
    m_low = k_no_low;
    m_grounded = 0;
    m_drawn = 0;
    m_touching = 0;
    m_pressed = 0;
    m_tight = false;
    m_placed = true;
    m_moved = false;
    m_solids_stale = true;
    m_run = {1.0f, 0.0f, 0.0f};
    m_turn = {};
    bound();
}

void Ropes::Line::hang(const Vec3& down) {
    world::RopeSettings s = m_settings;
    s.hold_end = m_holds_end;
    const Vec3 span = m_hold[1] - m_hold[0];
    const float across = length(span);
    if (!m_holds_end) {
        s.slack = 1.0f; // (as long as it is, straight down)
        s.end = Vec3{1.0f, 0.0f, 0.0f} * m_length;
    } else if (across > 0.3f * m_length) {
        s.end = span;
        s.slack = std::max(m_length / across, 1.0f);
    } else { // (its ends nearly together: a loop straight down, half of it each way)
        const Vec3 under = finite(down) && length_squared(down) > 1e-6f ? normalize_or_zero(down) : Vec3{0.0f, -1.0f, 0.0f};
        const u32 n = static_cast<u32>(m_points.size());
        const float deep = 0.5f * std::sqrt(std::max(m_length * m_length - across * across, 0.0f));
        for (u32 i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n - 1);
            m_points[i] = m_hold[0] + span * t + under * (deep * (1.0f - std::fabs(2.0f * t - 1.0f)));
        }
        return;
    }
    if (length(s.end) > world::k_max_rope_span) s.end = s.end * (world::k_max_rope_span / length(s.end)); // (its passes bring it home)
    rope_at_rest(s, down, m_points);
    for (Vec3& p : m_points) p = p + m_hold[0];
    if (m_holds_end) m_points.back() = m_hold[1];
}

void Ropes::Line::measure() {
    const float across = m_holds_end && tied() ? length(m_hold[1] - m_hold[0]) * 1.0005f : 0.0f;
    m_spacing = std::max(m_length, across) / static_cast<float>(m_points.size() - 1);
}

void Ropes::Line::bound() {
    Vec3 lo = m_points[0], hi = m_points[0];
    for (const Vec3& p : m_points) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    m_center = (lo + hi) * 0.5f;
    m_radius = 0.5f * length(hi - lo) + 2.0f * m_settings.thickness;
    // The frame its pose starts from, carried on from where it was by the
    // shortest turn (kept between poses: made afresh from the straight rope
    // each time, it would spin where the rope runs back along itself).
    Vec3 run = m_points[1] - m_points[0];
    const float len = length(run);
    if (len > 1e-6f) {
        run = run * (1.0f / len);
        m_turn = normalize(turn_between(m_run, run) * m_turn);
        m_run = run;
    }
}

float Ropes::Line::advance(float dt, const Vec3& gravity, const Vec3& wind, const Vec3& up, float air_density, u32 iterations) {
    const u32 n = static_cast<u32>(m_points.size());
    const float half = 0.5f * m_settings.thickness;
    // The air's push on a piece: half rho Cd d l |v| v over its mass (weight l), so the piece's length drops out.
    const float air = 0.5f * air_density * k_drag * m_settings.thickness / m_settings.weight;
    const float most = 3.0f * m_spacing; // a point moves at most three pieces' length a step
    float moved = 0.0f;
    // In calm air a line that nothing has stirred for a while tires: it loses more of its speed each step,
    // so slack caught between two holds (the ground and an eave) comes to rest and does not thrash on for good.
    // Drawn after its holds (see `Ropes::lay_moved`): they are walked to where they are held, part of a piece a step.
    bool home = true;
    if (tied()) { // (its ends go where what they are tied to has gone)
        m_points[0] = m_previous[0] = m_hold[0];
        if (m_holds_end) m_points[n - 1] = m_previous[n - 1] = m_hold[1];
    } else if (m_drawn > 0) {
        const auto walk = [&](u32 i, const Vec3& to) {
            const Vec3 d = to - m_points[i];
            const float far = length(d);
            const float pace = k_drawn_pace * m_spacing;
            m_points[i] = far > pace ? m_points[i] + d * (pace / far) : to;
            m_previous[i] = m_points[i];
            home = home && far <= pace;
        };
        walk(0, m_hold[0]);
        if (m_holds_end) walk(n - 1, m_hold[1]);
    }
    m_safe = m_points; // where the last step left each point: out of every solid
    m_passed = m_points; // (and where the step's passes over the solids last left it clear of them)
    if (m_let_out > 0) --m_let_out;
    const bool calm = length(wind) <= k_calm;
    m_calm_steps = calm ? std::min(m_calm_steps + 1, k_rest_steps) : 0;
    const float tired = std::min(static_cast<float>(m_calm_steps > k_tire_from ? m_calm_steps - k_tire_from : 0u) / static_cast<float>(k_tire_over), 1.0f);
    // (And past that, all the way to its rest at k_rest_steps, it loses most of it.)
    const u32 worn_from = k_tire_from + k_tire_over;
    const float worn = static_cast<float>(m_calm_steps > worn_from ? m_calm_steps - worn_from : 0u) / static_cast<float>(k_rest_steps - worn_from);
    const float damping = k_damping + (k_tired_damping - k_damping) * tired + (k_worn_damping - k_tired_damping) * worn;
    for (u32 i = 0; i < n; ++i) {
        if (m_inverse_mass[i] == 0.0f) {
            m_previous[i] = m_points[i];
            continue;
        }
        Vec3 v = (m_points[i] - m_previous[i]) * ((1.0f - damping) / dt); // m/s
        // The wind across the rope here (along it the air slips by).
        const Vec3 run = m_points[std::min(i + 1, n - 1)] - m_points[i > 0 ? i - 1 : 0];
        const float run2 = length_squared(run);
        Vec3 across = wind - v;
        if (run2 > 1e-12f) across = across - run * (dot(across, run) / run2);
        // (Never more than all of the difference in a step: the air cannot overshoot.)
        v = v + across * std::min(air * length(across) * dt, 1.0f) + gravity * dt;
        Vec3 step = v * dt;
        const float far = length(step);
        if (far > most) step = step * (most / far);
        m_previous[i] = m_points[i];
        m_points[i] = m_points[i] + step;
    }
    // (Drawn after its holds, see `Ropes::lay_moved`: how fast each point is with its weight and the wind, before
    // anything draws it anywhere.)
    if (m_drawn > 0) {
        for (u32 i = 0; i < n; ++i) m_drawn_speed[i] = length(m_points[i] - m_previous[i]) + k_drawn_gain;
    }
    // What a point lying on the ground slides in a step without breaking its hold: its weight's press times the grip.
    const float stick = k_ground_hold * length(gravity) * dt * dt;
    const auto on_ground = [&](bool grips) {
        u32 lying = 0;
        for (u32 i = 0; i < n; ++i) {
            if (m_inverse_mass[i] == 0.0f || m_floor[i] <= 0.5f * k_no_floor) continue;
            const float under = m_floor[i] + half - dot(m_points[i], up);
            if (under <= -0.002f) continue; // clear of it
            ++lying;                        // on it, or all but
            if (under > 0.0f) m_points[i] = m_points[i] + up * under;
            // (Lifted far, by ground that rose or a ledge it met: it gains no speed from that.)
            if (under > k_lift) m_previous[i] = m_previous[i] + up * under;
            if (!grips) continue;
            // It grips: what it slid along the ground this step is partly lost.
            const Vec3 slid = m_points[i] - m_previous[i];
            const Vec3 level = slid - up * dot(slid, up);
            if (length_squared(level) <= stick * stick) {
                m_points[i] = m_points[i] - level; // too little to break its hold: it stays where it lay
            } else {
                m_previous[i] = m_previous[i] + level * k_ground_grip;
            }
        }
        return lying;
    };
    // The solids: a point that came in from outside stops at the face it
    // came through (found along its step, so a thin wall or a small ball
    // is not jumped) and keeps its slide along it; one lying on a face
    // stays on that face (so it slides over the seam onto a box set flush
    // beside); one that began inside (a solid put over it) leaves by the
    // nearest face, gaining no speed. Against a solid it grips as on the ground.
    // (Those its points could meet this step: within the sphere round them as
    // they lie now, and as far again as a step may move one.)
    m_active.clear();
    const u32 standing = static_cast<u32>(m_solids.size()), solids = standing + static_cast<u32>(m_movers.size());
    const auto solid_at = [&](u32 k) -> const Solid& { return k < standing ? m_solids[k] : m_movers[k - standing]; };
    if (solids != 0) {
        Vec3 lo = m_points[0], hi = m_points[0];
        for (const Vec3& p : m_points) {
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
        const Vec3 middle = (lo + hi) * 0.5f;
        const float round_it = 0.5f * length(hi - lo) + half + 2.0f * most;
        for (u32 k = 0; k < solids; ++k) {
            const Solid& solid = solid_at(k);
            // (One that moves: as far as it has come, too.)
            const float far = round_it + solid.reach + (k < standing ? 0.0f : length(solid.center - solid.was_center));
            if (length_squared(solid.center - middle) < far * far) m_active.push_back(k);
        }
    }
    // Is `b` in a solid near (deeper than a seam's worth), or does the straight way to it from `a` pass through
    // one? (A solid `a` is itself in does not count: out of that one is the way it must go.)
    // (`through`: which.)
    u32 through = 0;
    const auto went_through = [&](const Vec3& a, const Vec3& b, bool standing_only = false) {
        // (While a solid has just come over it, what began in one goes out as it is put, through whatever
        // stands in that one: a house set down on a rope lifts it onto its roof.)
        if (m_let_out > 0) {
            for (const u32 k : m_active) {
                const Solid& solid = solid_at(k);
                const Vec3 from = rotate(solid.was_to_box, a - solid.was_center);
                const float r = solid.half.x + half - k_seam;
                if (solid.round ? length_squared(from) < r * r
                                : std::fabs(from.x) < r && std::fabs(from.y) < solid.half.y + half - k_seam && std::fabs(from.z) < solid.half.z + half - k_seam) {
                    return false;
                }
            }
        }
        for (const u32 k : m_active) {
            if (standing_only && k >= standing) continue;
            const Solid& solid = solid_at(k);
            const Vec3 to_b = b - solid.center;
            // (`a` as the step began, the solid where it was then: the way is the one it came by the solid's own lights.)
            const Vec3 end = rotate(solid.to_box, to_b), from = rotate(solid.was_to_box, a - solid.was_center), way = end - from;
            const float far = solid.reach + half + length(way);
            if (length_squared(to_b) >= far * far) continue; // neither in it nor come through it
            const float moved2 = length_squared(way);
            if (solid.round) {
                const float r = solid.half.x + half - k_seam;
                if (r <= 0.0f || length_squared(from) < r * r) continue;
                if (length_squared(end) < r * r) return through = k, true;
                if (moved2 <= 0.0f) continue;
                const float t = std::clamp(-dot(from, way) / moved2, 0.0f, 1.0f);
                // (Round a ball the straight way between two places on it dips under its skin: only well in counts.)
                if (k >= standing) continue; // (one that moves: what passes through it is met along its way, each pass)
                if (length_squared(from + way * t) < 0.5f * r * r) return through = k, true;
                continue;
            }
            const float e[3] = {solid.half.x + half - k_seam, solid.half.y + half - k_seam, solid.half.z + half - k_seam};
            if (std::fabs(from.x) < e[0] && std::fabs(from.y) < e[1] && std::fabs(from.z) < e[2]) continue;
            if (std::fabs(end.x) < e[0] && std::fabs(end.y) < e[1] && std::fabs(end.z) < e[2]) return through = k, true;
            if (moved2 <= 0.0f || k >= standing) continue;
            const float at[3] = {from.x, from.y, from.z}, by[3] = {way.x, way.y, way.z};
            float enter = 0.0f, leave = 1.0f;
            bool misses = false;
            for (u32 axis = 0; axis < 3 && !misses; ++axis) {
                if (std::fabs(by[axis]) < 1.0e-9f) {
                    misses = at[axis] <= -e[axis] || at[axis] >= e[axis];
                    continue;
                }
                float t0 = (-e[axis] - at[axis]) / by[axis], t1 = (e[axis] - at[axis]) / by[axis];
                if (t0 > t1) std::swap(t0, t1);
                enter = std::max(enter, t0);
                leave = std::min(leave, t1);
            }
            if (!misses && enter < leave) return through = k, true;
        }
        return false;
    };
    // Would point `i` at `p` leave a piece of the line stretched? (What a solid that moves may not do to it: hold
    // it by its grip, or carry it along, against the pull of the line's own length.)
    const auto strains = [&](u32 i, const Vec3& p) {
        const float most_long = m_spacing * k_mover_stretch;
        return (i > 0 && length_squared(p - m_points[i - 1]) > most_long * most_long) || (i + 1 < n && length_squared(p - m_points[i + 1]) > most_long * most_long);
    };
    // Is `p` in one of the solids near (deeper than a seam)?
    const auto in_one = [&](const Vec3& p) {
        for (const u32 k : m_active) {
            const Solid& solid = solid_at(k);
            const Vec3 q = rotate(solid.to_box, p - solid.center);
            const float r = solid.half.x + half - k_seam;
            if (solid.round ? length_squared(q) < r * r : std::fabs(q.x) < r && std::fabs(q.y) < solid.half.y + half - k_seam && std::fabs(q.z) < solid.half.z + half - k_seam) return true;
        }
        return false;
    };
    // Is point `i`, where the step found it, beside a piece left long? (The line's own length draws it on.)
    const auto drawn_on = [&](u32 i) {
        const float most_long = m_spacing * k_drawn_long;
        return (i > 0 && length_squared(m_safe[i] - m_points[i - 1]) > most_long * most_long) || (i + 1 < n && length_squared(m_safe[i] - m_points[i + 1]) > most_long * most_long);
    };
    // Is point `i` beside a piece so long that no grip on what it lies on would hold it?
    const auto hauled = [&](u32 i) {
        const float most_long = m_spacing * k_drawn_long;
        return (i > 0 && length_squared(m_points[i] - m_points[i - 1]) > most_long * most_long) || (i + 1 < n && length_squared(m_points[i] - m_points[i + 1]) > most_long * most_long);
    };
    const bool loose = !m_holds_end;
    // How long a piece may be this step: as made, or what is left it on its way round a box. (Its ends may have
    // been pulled apart since that was set, and all its pieces made longer than it.)
    const auto made_long = [&](u32 i) { return !loose && m_round[i + 1] != 0 ? std::max(m_spacing, m_ways[i + 1].goal) : m_spacing; };
    // A line held at both ends with a piece through a box: how much too long that piece is the way it has to go,
    // up the one side, over and down the other, and its two ends brought together that way (as over a pulley),
    // each as far as its share or to the edge.
    const auto over_edge = [&](u32 i, float share_a, float share_b) {
        const Round& by = m_ways[i + 1];
        const Vec3 to_a = by.edge_a - m_points[i], to_b = by.edge_b - m_points[i + 1];
        const float a = length(to_a), b = length(to_b), over = a + b + by.across - made_long(i);
        if (over <= 0.0f || share_a + share_b <= 0.0f) return false;
        if (a > 1.0e-6f) m_points[i] = m_points[i] + to_a * (std::min(over * share_a / (share_a + share_b), a) / a);
        if (b > 1.0e-6f) m_points[i + 1] = m_points[i + 1] + to_b * (std::min(over * share_b / (share_a + share_b), b) / b);
        return true;
    };
    bool mover_met = false; // a solid that moves put a point out this step
    const auto on_solids = [&](bool grips) {
        u32 against = 0;
        if (m_active.empty()) return against;
        m_exit.assign(m_active.size(), -1);
        for (u32 i = 0; i < n; ++i) {
            if (m_inverse_mass[i] == 0.0f) continue;
            bool met = false, near_one = false, by_mover = false, lies = false;
            // (How far it has come this step, the pieces' pull on it too.)
            const float came = length(m_points[i] - m_previous[i]);
            for (u32 active = 0; active < static_cast<u32>(m_active.size()); ++active) {
                const Solid& solid = solid_at(m_active[active]);
                const Vec3 from_centre = m_points[i] - solid.center;
                const bool moves = m_active[active] >= standing;
                if (!moves) {
                    const float near_by = solid.reach + half + came;
                    if (length_squared(from_centre) >= near_by * near_by) continue; // (most of them: before any turning)
                }
                // (What it has come by the solid's own lights: its own way and the solid's.)
                // (Against one that moves, from where the step began: what the passes before this one took from
                // its speed, moving where it "was", would have it miss the edge it lay on as the solid comes on.)
                const Vec3& began = moves ? m_safe[i] : m_previous[i];
                const Vec3 began_at = rotate(solid.was_to_box, began - solid.was_center);
                const Quat from_box = conjugate(solid.to_box);
                // Where the solid has carried the place the point began at (one that stands: nowhere).
                const Vec3 carried = solid.center + rotate(from_box, began_at) - began;
                const float most_far = solid.reach + half + came + length(carried);
                if (length_squared(from_centre) >= most_far * most_far) continue; // neither in it nor come through it
                near_one = true;
                Vec3 normal{}; // in the line's space, out of the solid
                if (solid.round) {
                    const float r = solid.half.x + half;
                    const Vec3 was = began - solid.was_center;
                    const bool was_in = length_squared(was) < r * r;
                    Vec3 from = from_centre;
                    if (length_squared(from) >= r * r) {
                        // (At rest on it, put there by the step before and not come in since: against it still.)
                        lies = lies || length_squared(from) < (r + k_skin) * (r + k_skin);
                        // Outside it now: did its step pass through?
                        const Vec3 d = from_centre - was;
                        const float came2 = length_squared(d);
                        if (was_in || came2 < 1e-18f) continue;
                        const float t = std::clamp(-dot(was, d) / came2, 0.0f, 1.0f);
                        from = was + d * t; // where it came nearest the middle
                        if (length_squared(from) >= r * r) continue;
                    } else if (!was_in) {
                        // In it now, come from outside: by the side it came in at, if it is past the middle
                        // from there (a ball that came further in a step than it is wide, over the point).
                        const Vec3 d = from_centre - was;
                        const float a2 = length_squared(d), b1 = dot(was, d), c0 = length_squared(was) - r * r;
                        const float root = b1 * b1 - a2 * c0;
                        if (a2 > 1e-18f && root > 0.0f) {
                            const Vec3 came_in = was + d * std::clamp((-b1 - std::sqrt(root)) / a2, 0.0f, 1.0f);
                            if (dot(from, came_in) <= 0.0f) from = came_in;
                        }
                    }
                    const float d1 = length(from);
                    normal = d1 > 1e-6f ? from * (1.0f / d1) : up;
                    const Vec3 out = solid.center + normal * r;
                    if (was_in) m_previous[i] = m_previous[i] + (out - m_points[i]);
                    m_points[i] = out;
                } else {
                    const Vec3 q = rotate(solid.to_box, from_centre);
                    const Vec3& q0 = began_at;
                    const float e[3] = {solid.half.x + half, solid.half.y + half, solid.half.z + half};
                    const float now[3] = {q.x, q.y, q.z};
                    float was[3] = {q0.x, q0.y, q0.z};
                    bool beside = false, in = true, was_in = true;
                    bool lay[3] = {false, false, false}; // it lay against that face as the step began
                    for (int a = 0; a < 3; ++a) {
                        // (A hair inside a face by rounding, it is on it.)
                        if (std::fabs(was[a]) >= e[a] - k_skin && std::fabs(was[a]) <= e[a] + k_skin) {
                            was[a] = was[a] < 0.0f ? -e[a] : e[a];
                            lay[a] = true;
                        }
                        if (std::fabs(was[a]) >= e[a]) was_in = false;
                        if (std::fabs(now[a]) >= e[a]) in = false;
                        if ((was[a] >= e[a] && now[a] >= e[a]) || (was[a] <= -e[a] && now[a] <= -e[a])) beside = true;
                    }
                    if (beside) {
                        // Past one of its faces all the way. Lying right on that face (put there
                        // by an earlier pass of this step, say), it is against the solid all the same.
                        u32 on = 0, within = 0;
                        for (int a = 0; a < 3; ++a) {
                            if (std::fabs(std::fabs(now[a]) - e[a]) <= k_skin) ++on;
                            else if (std::fabs(now[a]) < e[a]) ++within;
                        }
                        if (on >= 1 && on + within == 3) met = true;
                        continue;
                    }
                    int face = -1;
                    if (was_in) {
                        if (!in) continue; // on its way out
                        // All of the rope that is in this box leaves by one face, the one that
                        // moves the deepest of its points least (each by its own nearest, a rope
                        // made hanging through a box would be torn between two sides of it).
                        if (m_exit[active] < 0) {
                            float worst[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}; // -x +x -y +y -z +z
                            for (u32 j = 0; j < n; ++j) {
                                const Vec3 p = rotate(solid.to_box, m_points[j] - solid.center);
                                const float at[3] = {p.x, p.y, p.z};
                                if (std::fabs(at[0]) >= e[0] || std::fabs(at[1]) >= e[1] || std::fabs(at[2]) >= e[2]) continue;
                                for (int a = 0; a < 3; ++a) {
                                    worst[2 * a] = std::max(worst[2 * a], at[a] + e[a]);
                                    worst[2 * a + 1] = std::max(worst[2 * a + 1], e[a] - at[a]);
                                }
                            }
                            int least = 0;
                            for (int f = 1; f < 6; ++f) {
                                if (worst[f] < worst[least]) least = f;
                            }
                            m_exit[active] = least;
                        }
                        face = m_exit[active] / 2;
                    } else {
                        // Where its step first enters the box (grown by half its thickness), if it does.
                        float enter = -1.0f, leave = 1.0f;
                        int lying_on = -1;
                        for (int a = 0; a < 3; ++a) {
                            const float d = now[a] - was[a];
                            if (std::fabs(was[a]) < e[a]) {
                                // Within this pair of faces as it began: it may leave by one.
                                if (std::fabs(d) > 1e-9f) leave = std::min(leave, ((d > 0.0f ? e[a] : -e[a]) - was[a]) / d);
                                continue;
                            }
                            // Outside this pair (or on one): moving in, it enters here at t.
                            // (`beside` saw to it that it does move in.)
                            const float t = ((was[a] < 0.0f ? -e[a] : e[a]) - was[a]) / d;
                            const float out_at = ((was[a] < 0.0f ? e[a] : -e[a]) - was[a]) / d;
                            leave = std::min(leave, out_at);
                            if (lay[a] && lying_on < 0) lying_on = a;
                            if (t > enter) {
                                enter = t;
                                face = a;
                            }
                        }
                        if (face < 0 || enter > leave) continue; // it misses
                        // Lying on a face and pressed into it: that face holds it, whichever it would cross last.
                        const int face_crossed = face;
                        if (lying_on >= 0 && in) {
                            face = lying_on;
                            // (Unless the line's length draws it on, a piece beside it stretched, and where it
                            // is drawn to is only a corner's depth under another face: out by that one. A point
                            // against the end of a roof slab a millimetre under its top, drawn in over the
                            // slab, was held by the end for good.)
                            if (drawn_on(i)) {
                                // (Or it was past that other face as it began, over the slab's top while against
                                // its end: it comes in by the top.)
                                const int last = face_crossed;
                                float least = k_corner;
                                for (int a = 0; a < 3; ++a) {
                                    const float under = e[a] - std::fabs(now[a]);
                                    if (a != lying_on && under < least && (was[a] < 0.0f) == (now[a] < 0.0f)) {
                                        least = under;
                                        face = a;
                                    }
                                }
                                if (last != lying_on && std::fabs(was[last]) > e[last]) face = last;
                            }
                        }
                    }
                    float put[3] = {now[0], now[1], now[2]};
                    const float side = was_in ? ((m_exit[active] & 1) != 0 ? 1.0f : -1.0f) : (was[face] < 0.0f ? -1.0f : 1.0f);
                    put[face] = side * e[face];
                    if (was_in) {
                        Vec3 push{};
                        (face == 0 ? push.x : face == 1 ? push.y : push.z) = put[face] - now[face];
                        m_previous[i] = m_previous[i] + rotate(from_box, push);
                    } else if (!in) {
                        // Come right through: back where it crossed that face, and its slide from there.
                        for (int a = 0; a < 3; ++a) {
                            if (a == face) continue;
                            put[a] = std::clamp(put[a], -e[a], e[a]);
                        }
                    }
                    Vec3 out_of{};
                    (face == 0 ? out_of.x : face == 1 ? out_of.y : out_of.z) = side;
                    normal = rotate(from_box, out_of);
                    m_points[i] = solid.center + rotate(from_box, Vec3{put[0], put[1], put[2]});
                }
                met = true;
                if (moves) mover_met = by_mover = true;
                if (!grips) continue;
                // (Its slide over the solid: on one that moves, what it has come more than the solid under it.)
                const Vec3 slid = m_points[i] - m_previous[i] - carried;
                const Vec3 along = slid - normal * dot(slid, normal);
                // (Not beside a piece drawn long: a roof's grip held a point against a piece twice its length.)
                if (length_squared(along) <= stick * stick && dot(normal, up) > 0.7f && !hauled(i) && !(m_active[active] >= standing && strains(i, m_points[i] - along))) {
                    m_points[i] = m_points[i] - along; // lying on top of it: held as on the ground (and riding on it)
                } else {
                    m_previous[i] = m_previous[i] + along * k_ground_grip;
                }
            }
            if (met || lies) ++against;
            // Put out of one solid into another that stands in it (a roof's slab sunk into the wall under
            // it: the seam between them), it would be handed through: it stays where the step found it, free.
            // (Or through and out the far side of one, by the pieces' pull after the solids had their say: the same.)
            if (near_one && went_through(m_safe[i], m_points[i])) {
                if (through >= standing) {
                    // (Through one that moves: where that one has carried the place it was, and at its speed.)
                    // (Unless that leaves the line stretched: its length has the word then, and it is let out of
                    // the solid by the nearest way at the next step.)
                    const Solid& mover = solid_at(through);
                    const Vec3 with_it = mover.center + rotate(conjugate(mover.to_box), rotate(mover.was_to_box, m_safe[i] - mover.was_center));
                    if (!strains(i, with_it)) {
                        m_points[i] = with_it;
                        m_previous[i] = m_safe[i];
                        m_shift[i] = Vec3{}; // (its speed is set here: the length pass's leftover is not taken from it)
                    }
                } else if (by_mover) {
                    // (Put by one that moves through one that stands, a crate come down on it over a floor:
                    // as far that way as is short of the one that stands, and no speed. It lies on the floor
                    // with the crate on it.)
                    const Vec3 way = m_points[i] - m_safe[i];
                    float clear = 0.0f, not_clear = 1.0f;
                    for (int halve = 0; halve < 6; ++halve) {
                        const float mid = 0.5f * (clear + not_clear);
                        (went_through(m_safe[i], m_safe[i] + way * mid, true) ? not_clear : clear) = mid;
                    }
                    m_points[i] = m_safe[i] + way * clear;
                    m_previous[i] = m_points[i];
                    m_shift[i] = Vec3{};
                } else {
                    // (Back where the step's last pass left it clear, not where the step began: one that had
                    // climbed a slab's end to its edge in the passes before, and was then taken a piece's
                    // length on over the corner by the length pass, is at the edge again, not at the foot of
                    // the end it climbs every step.)
                    m_points[i] = m_passed[i];
                    m_previous[i] = m_passed[i];
                    m_shift[i] = Vec3{};
                }
            }
            m_passed[i] = m_points[i];
        }
        // Then its pieces: only its points are kept out of solids above, and a piece between two points that are
        // both out of a box can run through the box's corner, or right through a slab. Drawn that way, the pull
        // on its ends is into the box's faces and nothing slides them round its edge: a rope hanging off an eave
        // and drawn up the roof stayed against the slab's lower end, one drawn across a ridge against the end of
        // the slab that stands over the other, the piece between several times its length for good. Where a
        // piece left long runs through a box that stands, the middle of its way through is pushed out by the nearest
        // face (in by one face and out by the one across, through a slab: by the nearest of the faces between
        // them, toward the edge it has to go round), its ends moved by how near each is to that place, half a
        // piece a pass at most and with no speed. An end that would come into a solid by it, or through one,
        // stays.
        for (u32 i = 0; i + 1 < n; ++i) {
            const float wa = m_inverse_mass[i], wb = m_inverse_mass[i + 1];
            if (wa + wb == 0.0f) continue;
            const Vec3 middle = (m_points[i] + m_points[i + 1]) * 0.5f;
            const float span = 0.5f * length(m_points[i + 1] - m_points[i]);
            if (span * 2.0f <= m_spacing * k_drawn_long) continue; // (not drawn long: it lies over a corner as it lies)
            if (!loose && m_round[i + 1] == k_over_edge) continue; // (its length is taken round the box: see `over_edge`)
            for (const u32 k : m_active) {
                if (k >= standing) continue;
                const Solid& solid = solid_at(k);
                if (solid.round) continue;
                const float near_by = solid.reach + half + span;
                if (length_squared(middle - solid.center) >= near_by * near_by) continue;
                const Vec3 a = rotate(solid.to_box, m_points[i] - solid.center), b = rotate(solid.to_box, m_points[i + 1] - solid.center);
                const float e[3] = {solid.half.x + half, solid.half.y + half, solid.half.z + half};
                const float at[3] = {a.x, a.y, a.z}, by[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
                float enter = 0.0f, leave = 1.0f;
                u32 enters_by = 3, leaves_by = 3;
                bool misses = false;
                for (u32 axis = 0; axis < 3 && !misses; ++axis) {
                    const float in = e[axis] - 3.0f * k_seam; // (a point lies up to a seam's depth in a face)
                    if (std::fabs(by[axis]) < 1.0e-9f) {
                        misses = at[axis] <= -in || at[axis] >= in;
                        continue;
                    }
                    float t0 = (-in - at[axis]) / by[axis], t1 = (in - at[axis]) / by[axis];
                    if (t0 > t1) std::swap(t0, t1);
                    if (t0 > enter) enter = t0, enters_by = axis;
                    if (t1 < leave) leave = t1, leaves_by = axis;
                }
                // (An end in the box is the points' business.)
                if (misses || enter >= leave || enter <= 0.0f || leave >= 1.0f) continue;
                const bool pierces = enters_by == leaves_by;
                const float t = 0.5f * (enter + leave);
                u32 face = 0;
                float depth = 1.0e9f;
                for (u32 axis = 0; axis < 3; ++axis) {
                    if (axis == enters_by && axis == leaves_by) continue;
                    const float under = e[axis] - std::fabs(at[axis] + by[axis] * t);
                    if (under < depth) depth = under, face = axis;
                }
                const float share = wa * (1.0f - t) * (1.0f - t) + wb * t * t;
                if (share <= 0.0f) continue;
                const float side = at[face] + by[face] * t < 0.0f ? -1.0f : 1.0f;
                const float most_out = 0.5f * m_spacing;
                // (Through a slab, the whole of its way through goes clear of that face, both ends alike: pushed
                // by its middle only, half of it stayed in, the pull drew its ends back, and a line taut under and
                // over a slab's end that stands over the other never came round the end.)
                if (pierces) depth = e[face] - side * (at[face] + by[face] * (side * by[face] < 0.0f ? leave : enter));
                Vec3 out{};
                (face == 0 ? out.x : face == 1 ? out.y : out.z) = side * (depth + k_skin);
                out = rotate(conjugate(solid.to_box), out);
                const float far_out = most_out / (depth + k_skin);
                const Vec3 shove_a = out * std::min(pierces ? (wa > 0.0f ? 1.0f : 0.0f) : wa * (1.0f - t) / share, far_out);
                const Vec3 shove_b = out * std::min(pierces ? (wb > 0.0f ? 1.0f : 0.0f) : wb * t / share, far_out);
                Vec3 slide_a{}, slide_b{};
                if (!pierces) {
                    // (Across a corner, each end also goes along the face it is on toward the edge between the
                    // two, half the way: where a rope turns right round a slab's end, top to end to underside,
                    // the point on the end is pushed up by the piece above it and down by the one below, and
                    // only the two beside it coming to the edges lets the turn close.)
                    const float in_side = at[enters_by] + by[enters_by] * enter < 0.0f ? -1.0f : 1.0f;
                    const float out_side = at[leaves_by] + by[leaves_by] * leave < 0.0f ? -1.0f : 1.0f;
                    const float a_to_edge = e[leaves_by] - out_side * at[leaves_by];
                    const float b_to_edge = e[enters_by] - in_side * (at[enters_by] + by[enters_by]);
                    Vec3 go_a{}, go_b{};
                    (leaves_by == 0 ? go_a.x : leaves_by == 1 ? go_a.y : go_a.z) = out_side * std::min(0.5f * a_to_edge, 0.5f * most_out);
                    (enters_by == 0 ? go_b.x : enters_by == 1 ? go_b.y : go_b.z) = in_side * std::min(0.5f * b_to_edge, 0.5f * most_out);
                    if (wa > 0.0f && a_to_edge > 0.0f) slide_a = rotate(conjugate(solid.to_box), go_a);
                    if (wb > 0.0f && b_to_edge > 0.0f) slide_b = rotate(conjugate(solid.to_box), go_b);
                }
                if (wa > 0.0f && !in_one(m_points[i] + slide_a) && !went_through(m_safe[i], m_points[i] + slide_a)) {
                    m_points[i] = m_points[i] + slide_a;
                    m_previous[i] = m_previous[i] + slide_a;
                    m_passed[i] = m_points[i];
                }
                if (wb > 0.0f && !in_one(m_points[i + 1] + slide_b) && !went_through(m_safe[i + 1], m_points[i + 1] + slide_b)) {
                    m_points[i + 1] = m_points[i + 1] + slide_b;
                    m_previous[i + 1] = m_previous[i + 1] + slide_b;
                    m_passed[i + 1] = m_points[i + 1];
                }
                if (wa > 0.0f && !in_one(m_points[i] + shove_a) && !went_through(m_safe[i], m_points[i] + shove_a)) {
                    m_points[i] = m_points[i] + shove_a;
                    m_previous[i] = m_previous[i] + shove_a;
                    m_passed[i] = m_points[i];
                }
                if (wb > 0.0f && !in_one(m_points[i + 1] + shove_b) && !went_through(m_safe[i + 1], m_points[i + 1] + shove_b)) {
                    m_points[i + 1] = m_points[i + 1] + shove_b;
                    m_previous[i + 1] = m_previous[i + 1] + shove_b;
                    m_passed[i + 1] = m_points[i + 1];
                }
            }
        }
        return against;
    };
    // Bodies' limbs (capsules) keep out the line's pieces, not only its points: an arm thinner than a piece is
    // long does not pass between two of them. Where a piece comes nearest a limb's middle line both its ends are
    // moved, by how near each is to that place, so the place itself ends on the limb's skin.
    float body_shove = 0.0f; // the farthest a pass of the bodies moved a point
    // A point pushed gains the speed of the push (a limb carries it along) unless the push is far (a capsule that
    // came down over it): then none. It does not grip them.
    // (`to`: how far along its way since the last step each limb is taken to be, 0 to 1: a limb that came far
    // is brought up in stages through a step's passes, the rope carried before it at each, as a slow limb
    // carries it.)
    const auto on_bodies = [&](float to) {
        u32 against = 0;
        body_shove = 0.0f;
        if (m_capsules.empty()) return against;
        m_pressed_at.assign(n, 0);
        for (const Capsule& given : m_capsules) {
            Capsule c = given;
            c.a = given.was_a + (given.a - given.was_a) * to;
            c.b = given.was_b + (given.b - given.was_b) * to;
            const float r = c.radius + half;
            for (u32 i = 0; i + 1 < n; ++i) {
                const float w0 = m_inverse_mass[i], w1 = m_inverse_mass[i + 1];
                if (w0 == 0.0f && w1 == 0.0f) continue;
                float along = 0.0f, on_limb = 0.0f;
                nearest_on(m_points[i], m_points[i + 1], c.a, c.b, along, on_limb);
                const Vec3 at = m_points[i] + (m_points[i + 1] - m_points[i]) * along;
                const Vec3 on = c.a + (c.b - c.a) * on_limb;
                const Vec3 gap = at - on;
                // Lying on the ground it cannot leave downward (the ground would lift it back into the limb, a foot
                // set on it): it leaves along the ground, and which side it began on is judged along the ground.
                const u32 low = dot(m_points[i], up) - m_floor[i] < dot(m_points[i + 1], up) - m_floor[i + 1] ? i : i + 1;
                const bool lying = m_floor[low] > 0.5f * k_no_floor && dot(m_points[low], up) - m_floor[low] - half < k_body_lying;
                const auto flat = [&](const Vec3& v) { return lying ? v - up * dot(v, up) : v; };
                // (And a limb set down on top of it stands on it, as a foot does on a rope: it is not ploughed
                // along, nor fetched back from behind a foot that stepped over it.)
                const float from2 = length_squared(gap);
                if (lying) {
                    const float above = dot(gap, up);
                    if (from2 >= r * r || (above < 0.0f && above * above > k_body_stood * from2)) continue;
                }
                Vec3 out = flat(gap);
                // The side of the limb that place of the piece was on as the step began: pulled across the
                // limb's middle by its own pieces (or right through and out) it is put back out on that side.
                // (Each as the step began: the limb where it was then. So a limb that moves further in a step than
                // it is thick still has the rope before it, and one that would step past a rope carries it.)
                const Vec3 began = flat(m_safe[i] + (m_safe[i + 1] - m_safe[i]) * along - (given.was_a + (given.was_b - given.was_a) * on_limb));
                const float began2 = length_squared(began);
                bool crossed = false;
                if (!lying && began2 > r * r * k_body_side && dot(out, began) <= 0.0f) {
                    // (Did it pass the limb's middle within its reach on the way? Not one that swung round it at a distance.)
                    const Vec3 way = out - began;
                    const float whole = length_squared(way);
                    const float t = whole > 1e-12f ? std::clamp(-dot(began, way) / whole, 0.0f, 1.0f) : 0.0f;
                    crossed = length_squared(began + way * t) < r * r;
                }
                if (crossed) {
                    out = began * (1.0f / std::sqrt(began2));
                } else if (from2 >= r * r) {
                    continue;
                } else if (length_squared(out) > 1e-8f) {
                    out = out * (1.0f / length(out));
                } else if (began2 > 1e-8f) {
                    out = began * (1.0f / std::sqrt(began2));
                } else {
                    // On the middle line itself: out the way it came (a step ago), else square to the limb, the same every time.
                    const Vec3 was = flat(m_previous[i] + (m_previous[i + 1] - m_previous[i]) * along - on);
                    const Vec3 axis = c.b - c.a;
                    out = length_squared(was) > 1e-10f ? was : flat(cross(axis, std::fabs(axis.x) < 0.9f * length(axis) ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f}));
                    const float size = length(out);
                    out = size > 1e-6f ? out * (1.0f / size) : (lying ? flat(Vec3{1.0f, 0.0f, 0.0f}) + flat(Vec3{0.0f, 0.0f, 1.0f}) * 0.001f : Vec3{0.0f, 1.0f, 0.0f});
                    const float sized = length(out);
                    if (sized > 1e-6f) out = out * (1.0f / sized);
                }
                // How far that way takes it clear of the whole limb (not only of the place on its middle line
                // nearest now: along a foot it is on, that is past the toe).
                float clear = 0.0f;
                const Vec3 axis = c.b - c.a;
                const float axis2 = length_squared(axis);
                for (u32 hop = 0; hop < 6; ++hop) {
                    const Vec3 q = at + out * clear;
                    const float t = axis2 > 1e-12f ? std::clamp(dot(q - c.a, axis) / axis2, 0.0f, 1.0f) : 0.0f;
                    const Vec3 g = q - (c.a + axis * t);
                    const float lead = dot(g, out), inside = r * r - length_squared(g);
                    if (inside <= 1e-9f) {
                        // (Out of it already, but on the far side from where it began: on to the skin on its own side.)
                        if (hop == 0 && lead < 0.0f) clear = r - lead;
                        break;
                    }
                    clear += -lead + std::sqrt(lead * lead + inside) + 1e-5f;
                }
                if (clear <= 0.0f) continue;
                // Each end's share (a held end takes none: the other takes it all, as far as it can).
                const float s0 = w0 == 0.0f ? 0.0f : 1.0f - along, s1 = w1 == 0.0f ? 0.0f : along;
                const float shares = (1.0f - along) * s0 + along * s1;
                if (shares <= 1e-6f) continue;
                const Vec3 push = out * (clear / shares);
                const u32 ends[2] = {i, i + 1};
                const float share[2] = {s0, s1};
                for (u32 e = 0; e < 2; ++e) {
                    if (share[e] <= 0.0f) continue;
                    Vec3 shove = push * share[e];
                    // (Met close by its held end, the free end's share is a long lever: no further than clears it and a piece more.)
                    const float far_shoved = length(shove), most_shoved = clear + m_spacing;
                    if (far_shoved > most_shoved) shove = shove * (most_shoved / far_shoved);
                    m_points[ends[e]] = m_points[ends[e]] + shove;
                    // (Pushed far in a step, a limb put through it at once, it gains no speed from that.)
                    if (length_squared(shove) > k_body_carry * k_body_carry) m_previous[ends[e]] = m_previous[ends[e]] + shove;
                    m_pressed_at[ends[e]] = 1;
                    m_pressed_out[ends[e]] = out;
                    body_shove = std::max(body_shove, length_squared(shove));
                }
            }
        }
        for (u32 i = 0; i < n; ++i) against += m_pressed_at[i];
        return against;
    };
    (void)on_solids(true);
    u32 stage = 0; // of the three its limbs are brought up in before the step's end
    (void)on_bodies(1.0f / 3.0f);
    (void)on_ground(true); // before the pieces pull on each other: a point pressed into it would push its neighbours along it
    for (u32 k = 0; k < iterations; ++k) {
        for (u32 i = 0; i + 1 < n; ++i) {
            const Vec3 d = m_points[i + 1] - m_points[i];
            const float len = length(d);
            const float wa = m_inverse_mass[i], wb = m_inverse_mass[i + 1];
            if (m_round[i + 1] == k_over_edge) {
                if (!loose) (void)over_edge(i, wa, wb);
                continue;
            }
            if (len < 1e-9f || wa + wb == 0.0f) continue;
            const float made = m_round[i + 1] == k_drawn_in ? std::clamp(len, m_spacing, made_long(i)) : m_spacing;
            const Vec3 fix = d * ((len - made) / (len * (wa + wb)));
            m_points[i] = m_points[i] + fix * wa;
            m_points[i + 1] = m_points[i + 1] - fix * wb;
        }
        if (k + 1 == iterations || (k & 3u) == 3u) {
            (void)on_solids(false);
            ++stage;
            (void)on_bodies(static_cast<float>(std::min(stage + 1, 3u)) / 3.0f);
            (void)on_ground(false);
        }
    }
    // No point farther from a held end than the rope between them is long
    // (so a taut rope is straight whatever the passes above left).
    // (A piece on its way round a box, or drawn in from there, may be longer still: with it left out of the
    // count, the whole side of the line beyond was brought up in the one step.)
    const Vec3 first = m_points[0], last = m_points[n - 1];
    float more = 0.0f, more_in_all = 0.0f; // than its pieces are made: up to a point, and all of the line
    for (u32 i = 1; i < n; ++i) more_in_all += made_long(i - 1) - m_spacing;
    for (u32 i = 1; i < n; ++i) {
        more += made_long(i - 1) - m_spacing;
        if (m_inverse_mass[i] == 0.0f) continue;
        const Vec3 d = m_points[i] - first;
        const float len = length(d), most_far = m_spacing * static_cast<float>(i) + more;
        if (len > most_far) m_points[i] = first + d * (most_far / len);
        if (!m_holds_end) continue;
        const Vec3 e = m_points[i] - last;
        const float from_end = length(e), most_end = m_spacing * static_cast<float>(n - 1 - i) + (more_in_all - more);
        if (from_end > most_end) m_points[i] = last + e * (most_end / from_end);
    }
    // No piece left stretched: reached along from the origin's end, then (an
    // end held) back from it and along again, until none is over (as
    // an arm reaching for a point is solved; it settles in a round or two).
    // (`round_bodies`: a point so brought up to its neighbour is put out of any limb it was brought into, on
    // the side of it nearest, and up to its neighbour again: so the line is laid round a body from its
    // held end, each point in its turn, and what it has beyond comes round after. The last time it is
    // not: its length has the last word.)
    const auto reach = [&](bool round_bodies, float most_long = k_stretch) {
        const auto brought = [&](u32 it, u32 to) {
            const u32 piece = std::min(it, to);
            if (m_round[piece + 1] == k_over_edge) return !loose && over_edge(piece, it == piece ? 1.0f : 0.0f, it == piece ? 0.0f : 1.0f);
            const Vec3 d = m_points[it] - m_points[to];
            const float len = length(d);
            const float made = made_long(piece);
            if (!(len > made * most_long)) return false;
            m_points[it] = m_points[to] + d * (made / len);
            if (!round_bodies) return true;
            for (u32 twice = 0; twice < 2; ++twice) {
                bool in = false;
                for (const Capsule& c : m_capsules) {
                    const Vec3 axis = c.b - c.a;
                    const float axis2 = length_squared(axis), r = c.radius + half;
                    const float t = axis2 > 1e-12f ? std::clamp(dot(m_points[it] - c.a, axis) / axis2, 0.0f, 1.0f) : 0.0f;
                    const Vec3 g = m_points[it] - (c.a + axis * t);
                    const float from2 = length_squared(g);
                    if (from2 >= r * r || from2 < 1e-10f) continue;
                    m_points[it] = m_points[it] + g * (r / std::sqrt(from2) - 1.0f);
                    in = true;
                }
                if (!in) break;
                // (Not past what its piece allows: round the limb toward its neighbour instead.)
                const Vec3 e = m_points[it] - m_points[to];
                const float far = length(e);
                if (far > made) m_points[it] = m_points[to] + e * (made / far);
            }
            return true;
        };
        for (u32 round = 0; round < k_reach_rounds; ++round) {
            bool over = false;
            for (u32 i = 0; i + 1 < n; ++i) {
                if (m_inverse_mass[i + 1] != 0.0f && brought(i + 1, i)) over = true;
            }
            if (!m_holds_end) break;
            for (u32 i = n - 1; i > 0; --i) {
                if (m_inverse_mass[i - 1] != 0.0f && brought(i - 1, i)) over = true;
            }
            if (!over) break;
        }
    };
    // (Of a long line (more points than its passes settle: wholly from k_calm_whole of them, not at all up to
    // k_calm_from, so a rope of up to 3.45 m is as it ever was) its reach makes the line as a whole no faster
    // (`each` false; in the rounds against a mover no point of it, `each`): it puts the length right, each point after the last all the way to the
    // end, and what that moved a long tail by would else be speed the tail never had. A long rope hung against a
    // ball was thrown about by it for good.)
    // (Where it "was" is moved for that only once the solids have had their word below: they judge a point
    // by the way it came.)
    const auto calm_reach = [&](float scale, float bounded, bool each) {
        if (bounded <= 0.0f) {
            reach(false, scale);
            for (u32 i = 0; i < n; ++i) m_shift[i] = Vec3{};
            return;
        }
        for (u32 i = 0; i < n; ++i) m_scratch[i] = m_points[i] - m_previous[i];
        reach(false, scale);
        if (!each) {
            // The line as a whole no faster (its points may hand their speed on to one another through it:
            // a push at its middle still whips its end).
            float fast = 0.0f, was_fast = 0.0f;
            for (u32 i = 0; i < n; ++i) {
                if (m_inverse_mass[i] == 0.0f) continue;
                fast += length_squared(m_points[i] - m_previous[i]);
                was_fast += length_squared(m_scratch[i]);
            }
            const float less = fast > was_fast && fast > 1e-12f ? bounded * (1.0f - std::sqrt(was_fast / fast)) : 0.0f;
            for (u32 i = 0; i < n; ++i) m_shift[i] = m_inverse_mass[i] != 0.0f ? (m_points[i] - m_previous[i]) * less : Vec3{};
            return;
        }
        for (u32 i = 0; i < n; ++i) {
            m_shift[i] = Vec3{};
            if (m_inverse_mass[i] == 0.0f) continue;
            const Vec3 v = m_points[i] - m_previous[i];
            const float fast = length_squared(v), was_fast = length_squared(m_scratch[i]);
            if (fast > was_fast && fast > 1e-12f) m_shift[i] = v * (bounded * (1.0f - std::sqrt(was_fast / fast)));
        }
    };
    const auto calmed = [&] {
        for (u32 i = 0; i < n; ++i) m_previous[i] = m_previous[i] + m_shift[i];
    };
    calm_reach(k_stretch, std::clamp((static_cast<float>(n) - k_calm_from) / (k_calm_whole - k_calm_from), 0.0f, 1.0f), false);
    // Held at both ends and all but taut, the passes can end with what is left
    // over at the first piece: shared among them all instead (reached along
    // from the origin's end once more, and each point put between the two
    // answers by how far along it is).
    // (Not with a piece on its way round a box: that one is long for a while, and the line is not taut.)
    if (m_holds_end && more_in_all <= 0.0f && length(m_points[1] - m_points[0]) > m_spacing * k_stretch) {
        m_scratch = m_points;
        for (u32 i = 0; i + 2 < n; ++i) {
            const Vec3 d = m_scratch[i + 1] - m_scratch[i];
            const float len = length(d);
            if (len > m_spacing) m_scratch[i + 1] = m_scratch[i] + d * (m_spacing / len);
        }
        for (u32 i = 1; i + 1 < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n - 1);
            m_points[i] = m_scratch[i] * (1.0f - t) + m_points[i] * t;
        }
    }
    m_touching = on_solids(m_capsules.empty()); // (its grip once a step: with bodies near, after their word below)
    calmed();
    // A line whose holds were moved from it while it stayed where it lay is drawn after them by its length
    // alone, and that is no speed of its own: no point of it leaves the pass faster than it came (the first
    // pieces, a nudge's length too long, were else thrown up over the hold). Until no piece is too long.
    // (After the solids' word: what they refused of the pass is not speed either.)
    if (m_drawn > 0) {
        for (u32 i = 0; i < n; ++i) {
            if (m_inverse_mass[i] == 0.0f) continue;
            const Vec3 v = m_points[i] - m_previous[i];
            const float fast = length(v);
            if (fast > m_drawn_speed[i] && fast > 1e-6f) m_previous[i] = m_points[i] - v * (m_drawn_speed[i] / fast);
        }
    }
    // A piece pushed clear of a limb can carry its neighbour into it or into the next limb, and can be left
    // stretched: its length given back and the limbs again, a few times, until none moves. The length has
    // the last word: a line with no more to give is not stretched round a limb, it goes through (nothing
    // here stops the body that walked into it).
    // (Given back along the line and back again. A point against a limb is not drawn back into it: it gives
    // only along the limb's skin, so the slack the line has beyond the limb slides round it to the side
    // that is short.)
    const auto ease = [&](u32 i) {
        const Vec3 d = m_points[i + 1] - m_points[i];
        const float len = length(d);
        const float wa = m_inverse_mass[i], wb = m_inverse_mass[i + 1];
        const float made = made_long(i);
        if (len <= made || wa + wb == 0.0f) return;
        const Vec3 fix = d * ((len - made) / (len * (wa + wb)));
        Vec3 da = fix * wa, db = fix * -wb;
        if (m_pressed_at[i] != 0) da = da - m_pressed_out[i] * std::min(dot(da, m_pressed_out[i]), 0.0f);
        if (m_pressed_at[i + 1] != 0) db = db - m_pressed_out[i + 1] * std::min(dot(db, m_pressed_out[i + 1]), 0.0f);
        m_points[i] = m_points[i] + da;
        m_points[i + 1] = m_points[i + 1] + db;
    };
    m_pressed = on_bodies(1.0f);
    for (u32 again = 0; again < k_body_rounds && body_shove > k_body_hair * k_body_hair; ++again) {
        // Out from each point against a limb toward both ends, the next point drawn up to it whole (the slack
        // the line has, hanging or lying beyond, is drawn to the limb; only with none left does the held end
        // keep its piece stretched, and the length's pass below takes the line through).
        bool drawn = false;
        for (u32 i = 0; i + 1 < n; ++i) {
            drawn = (drawn || m_pressed_at[i] != 0) && m_inverse_mass[i + 1] != 0.0f && m_pressed_at[i + 1] == 0;
            if (!drawn) {
                ease(i);
                continue;
            }
            const Vec3 d = m_points[i + 1] - m_points[i];
            const float len = length(d);
            if (len > made_long(i)) m_points[i + 1] = m_points[i] + d * (made_long(i) / len);
        }
        drawn = false;
        for (u32 i = n - 1; i > 0; --i) {
            drawn = (drawn || m_pressed_at[i] != 0) && m_inverse_mass[i - 1] != 0.0f && m_pressed_at[i - 1] == 0;
            if (!drawn) {
                ease(i - 1);
                continue;
            }
            const Vec3 d = m_points[i - 1] - m_points[i];
            const float len = length(d);
            if (len > made_long(i - 1)) m_points[i - 1] = m_points[i] + d * (made_long(i - 1) / len);
        }
        reach(true);
        m_pressed = std::max(m_pressed, on_bodies(1.0f));
    }
    m_tight = false;
    if (m_pressed > 0) {
        reach(false, k_body_stretch);
        // The length has had its word piece by piece; the body has the last one while the line has length left
        // to give (a piece or two by the limb is left long for a step, and the passes of the next even it out).
        // Only a line with none left, pulled tight by a body that walks on, is taken through it: one that runs
        // straight from each thing it touches to the next (its held ends, the limbs) for all its length.
        m_laid.assign(m_points.begin(), m_points.end());
        // (A few times: out of one limb may be into the next, at a hip or under an arm.)
        for (u32 again = 0; again < k_body_last; ++again) {
            (void)on_bodies(1.0f);
            if (body_shove <= k_body_hair * k_body_hair) break;
        }
        for (const Capsule& c : m_capsules) {
            const float r = c.radius + half + k_body_by;
            for (u32 i = 0; i + 1 < n; ++i) {
                float along = 0.0f, on_limb = 0.0f;
                nearest_on(m_points[i], m_points[i + 1], c.a, c.b, along, on_limb);
                if (length_squared(m_points[i] + (m_points[i + 1] - m_points[i]) * along - (c.a + (c.b - c.a) * on_limb)) < r * r) m_pressed_at[i] = m_pressed_at[i + 1] = 1;
            }
        }
        float whole = 0.0f, straight = 0.0f;
        u32 last_touch = 0;
        for (u32 i = 1; i < n; ++i) {
            whole += length(m_points[i] - m_points[i - 1]);
            if (m_pressed_at[i] == 0 && m_inverse_mass[i] != 0.0f) continue;
            straight += length(m_points[i] - m_points[last_touch]);
            last_touch = i;
        }
        const float rest = m_spacing * static_cast<float>(n - 1);
        // (A line with a free end is never tight by its runs: its tail has itself to give.)
        m_tight = (m_inverse_mass[n - 1] == 0.0f && straight > k_body_tight * rest) || whole > k_body_whole * rest;
        if (m_tight) std::copy(m_laid.begin(), m_laid.end(), m_points.begin());
    }
    if (!m_capsules.empty()) {
        // (And a limb pushes it through no wall: the solids have the word over the bodies.)
        m_touching = on_solids(true);
        // What lies against a body as the step ends, pushed this step or only resting there: it does not sleep
        // on a body, which may move from under it at any time. (Not what a foot stands on, lying on the ground.)
        m_pressed_at.assign(n, 0);
        for (const Capsule& c : m_capsules) {
            const float r = c.radius + half + k_body_by;
            for (u32 i = 0; i + 1 < n; ++i) {
                float along = 0.0f, on_limb = 0.0f;
                nearest_on(m_points[i], m_points[i + 1], c.a, c.b, along, on_limb);
                const Vec3 gap = m_points[i] + (m_points[i + 1] - m_points[i]) * along - (c.a + (c.b - c.a) * on_limb);
                const float from2 = length_squared(gap);
                if (from2 >= r * r) continue;
                const u32 low = dot(m_points[i], up) - m_floor[i] < dot(m_points[i + 1], up) - m_floor[i + 1] ? i : i + 1;
                const float above = dot(gap, up);
                if (m_floor[low] > 0.5f * k_no_floor && dot(m_points[low], up) - m_floor[low] - half < k_body_lying && above < 0.0f && above * above > k_body_stood * from2) continue;
                m_pressed_at[i] = m_pressed_at[i + 1] = 1;
            }
        }
        u32 lies_on = 0;
        for (u32 i = 0; i < n; ++i) lies_on += m_pressed_at[i];
        m_pressed = std::max(m_pressed, lies_on);
    }

    // A solid that moves faster than the line can get out of its way would leave it stretched before it: its
    // length has the last word (what that takes into the solid is let out of it by the nearest way, from the
    // next step on).
    if (mover_met) {
        // (First a few times its length and the solids by turns: drawn over one's edge, it comes round it.)
        const auto longest_piece = [&] {
            float most2 = 0.0f;
            for (u32 i = 0; i + 1 < n; ++i) most2 = std::max(most2, length_squared(m_points[i + 1] - m_points[i]));
            return std::sqrt(most2);
        };
        float longest = longest_piece();
        for (u32 again = 0; again < k_mover_rounds && longest > m_spacing * k_mover_stretch; ++again) {
            calm_reach(k_stretch, 1.0f, true);
            (void)on_solids(false);
            calmed();
            longest = longest_piece();
        }
        calm_reach(k_mover_last, 1.0f, true);
        calmed();
    }
    for (Capsule& c : m_capsules) c.was_a = c.a, c.was_b = c.b; // (a second step this frame: they have not moved again)
    for (Solid& s : m_movers) s.was_center = s.center, s.was_to_box = s.to_box;
    m_touching += m_pressed;
    m_grounded = on_ground(true); // (its grip as it lands and as it ends the step, not at each pass between)
    // A loose line drawn back over a wall or off a roof can leave two points either side of it, the piece between
    // them through the box. The straight pull of that piece is into the box's faces, never up over its edge: the
    // two slid down their sides, the piece as long as the box is thick, for good. The far one is drawn after the
    // near one the way it has to go instead, over the nearest edge, its tail after it, and until it is round the
    // piece between them does not pull (`m_round`).
    // (Come round, or left to the pushes, with metres of a held line still in the one piece: that is drawn in a
    // part of it a step, too. All at once it snapped the line's points along at 90 m/s.)
    const auto come_round = [&](u32 i) {
        const float len = length(m_points[i + 1] - m_points[i]);
        if (len <= m_spacing * k_drawn_long) return;
        m_round[i + 1] = k_drawn_in;
        m_ways[i + 1].goal = std::max(m_spacing, len - k_round_pace_held * m_spacing);
    };
    if (m_active.empty()) {
        for (u32 i = 0; i + 1 < n; ++i) { // (what it was drawn round is gone)
            const bool was_round = m_round[i + 1] != 0;
            m_round[i + 1] = 0;
            if (!loose && was_round) come_round(i);
        }
        m_cut = 0;
    } else {
        u32 cut = n; // the first point left on the other side
        for (u32 i = 0; i + 1 < n; ++i) {
            const bool was_round = m_round[i + 1] != 0, was_drawn = m_round[i + 1] == k_drawn_in;
            m_round[i + 1] = 0;
            const Vec3 middle = (m_points[i] + m_points[i + 1]) * 0.5f;
            const float span = 0.5f * length(m_points[i + 1] - m_points[i]);
            // (Held long by whatever it is by, a point pinned on a box's very edge: counted, too. Not the first
            // piece, whose hold may stand in a wall, nor by a body, which has its own say.)
            const bool given_up = !loose && m_cut >= k_cut_steps;
            if ((!loose || i > 0) && span * 2.0f > m_spacing * (given_up ? k_drawn_long : k_torn) && (m_capsules.empty() || given_up || (!loose && was_round))) cut = std::min(cut, i + 1);
            // (Of a line held at both ends: left long for a second all the same, too short to go round or a point
            // caught between two boxes, it is left to the pushes of `on_solids` until no piece of it is long. Drawn
            // round on and on, a line too short had all it lacks in the one piece, and came apart there.)
            if (!loose && (was_round || given_up)) {
                // (Given up, by less each step whatever it is drawn to: at last with all its pull, as any piece.)
                const float before = m_ways[i + 1].goal;
                come_round(i);
                if (given_up && was_drawn) m_ways[i + 1].goal = std::max(m_spacing, std::min(m_ways[i + 1].goal, before - k_round_pace_held * m_spacing));
            }
            if (given_up) continue;
            for (const u32 k : m_active) {
                if (k >= standing) continue;
                const Solid& solid = solid_at(k);
                if (solid.round) continue;
                const float near_by = solid.reach + half + span;
                if (length_squared(middle - solid.center) >= near_by * near_by) continue;
                const Vec3 a = rotate(solid.to_box, m_points[i] - solid.center), b = rotate(solid.to_box, m_points[i + 1] - solid.center);
                const float e[3] = {solid.half.x + half, solid.half.y + half, solid.half.z + half};
                const float at[3] = {a.x, a.y, a.z}, to[3] = {b.x, b.y, b.z};
                float enter = 0.0f, leave = 1.0f;
                u32 enters_by = 3, leaves_by = 3;
                bool misses = false;
                for (u32 axis = 0; axis < 3 && !misses; ++axis) {
                    const float in = e[axis] - 3.0f * k_seam, by = to[axis] - at[axis];
                    if (std::fabs(by) < 1.0e-9f) {
                        misses = at[axis] <= -in || at[axis] >= in;
                        continue;
                    }
                    float t0 = (-in - at[axis]) / by, t1 = (in - at[axis]) / by;
                    if (t0 > t1) std::swap(t0, t1);
                    if (t0 > enter) enter = t0, enters_by = axis;
                    if (t1 < leave) leave = t1, leaves_by = axis;
                }
                if (misses || enter >= leave || enter <= 0.0f || leave >= 1.0f) continue;
                if (!loose) come_round(i); // (unless a way round is found below)
                // The way round: to an edge of the side it is on, over, and down to the near one (right through),
                // or along its side to the edge it shares with the near one's.
                const float near_side = at[enters_by] < 0.0f ? -1.0f : 1.0f;
                float way = 1.0e9f, left = 0.0f, side = 1.0f;
                bool barred = false;
                u32 along = enters_by;
                if (enters_by == leaves_by) {
                    for (u32 axis = 0; axis < 3; ++axis) {
                        if (axis == enters_by) continue;
                        for (const float s : {-1.0f, 1.0f}) {
                            const float up_far = std::max(e[axis] - s * to[axis], 0.0f), whole = up_far + std::max(e[axis] - s * at[axis], 0.0f) + 2.0f * e[enters_by];
                            if (whole >= way) continue;
                            // (Not over an edge another solid stands against, the next panel of the wall, or the ground.)
                            float past[3] = {to[0], to[1], to[2]};
                            past[enters_by] = 0.0f;
                            past[axis] = s * (e[axis] + 2.0f * k_skin);
                            const Vec3 spot = solid.center + rotate(conjugate(solid.to_box), Vec3{past[0], past[1], past[2]});
                            if (in_one(spot) || dot(spot, up) < m_floor[i + 1]) continue;
                            // (Nor, held at both ends, one the line is too short to go round by: the near lower edge
                            // of a wall set down across it held it there, metres of it in the one piece.)
                            if (!loose && length(spot - m_points[0]) + length(spot - m_points[n - 1]) > m_spacing * static_cast<float>(n - 1)) continue;
                            way = whole, left = up_far, side = s, along = axis;
                        }
                    }
                    barred = way >= 1.0e9f;
                    if (loose && way <= m_spacing * k_drawn_long) continue;
                } else {
                    if (loose && span * 2.0f <= m_spacing * k_drawn_long) continue;
                    const float out_side = to[leaves_by] < 0.0f ? -1.0f : 1.0f;
                    side = near_side;
                    left = std::max(e[enters_by] - near_side * to[enters_by], 0.0f);
                    way = left + std::max(e[leaves_by] - out_side * at[leaves_by], 0.0f);
                }
                if (loose) cut = std::min(cut, i + 1);
                if (barred && loose) break;
                if (barred) continue; // (the taller panel beside this one may have its edge clear)
                if (!loose) {
                    // (Round by the nearest edges, crossing them where the way laid flat is straight.)
                    Round& by = m_ways[i + 1];
                    float one[3] = {at[0], at[1], at[2]}, other[3] = {to[0], to[1], to[2]};
                    one[enters_by] = near_side * (e[enters_by] + k_skin);
                    if (enters_by == leaves_by) {
                        other[enters_by] = -one[enters_by];
                        one[along] = other[along] = side * (e[along] + k_skin);
                    } else {
                        one[leaves_by] = (to[leaves_by] < 0.0f ? -1.0f : 1.0f) * (e[leaves_by] + k_skin);
                        other[leaves_by] = one[leaves_by];
                        other[enters_by] = one[enters_by];
                    }
                    const auto from_to = [](const float* p, const float* q) { return length(Vec3{q[0] - p[0], q[1] - p[1], q[2] - p[2]}); };
                    const u32 third = enters_by == leaves_by ? 3u - enters_by - along : 3u - enters_by - leaves_by;
                    const float slant = to[third] - at[third];
                    one[third] = other[third] = 0.0f;
                    float a_flat[3] = {at[0], at[1], at[2]}, b_flat[3] = {to[0], to[1], to[2]};
                    a_flat[third] = b_flat[third] = 0.0f;
                    const float up_a = from_to(a_flat, one), across = from_to(one, other), down_b = from_to(other, b_flat), whole = std::max(up_a + across + down_b, 1.0e-6f);
                    one[third] = at[third] + slant * up_a / whole;
                    other[third] = at[third] + slant * (up_a + across) / whole;
                    // (An edge another solid stands against is no way round.)
                    const auto taken = [&](const float* p) { return in_one(solid.center + rotate(conjugate(solid.to_box), Vec3{p[0], p[1], p[2]})); };
                    if (taken(one) || taken(other)) continue;
                    by.across = from_to(one, other);
                    // (A piece a long way round, a wall set down across the line, is drawn over a part of it a step:
                    // brought there at once, the line was thrown.)
                    by.goal = std::max(m_spacing, from_to(at, one) + by.across + from_to(other, to) - k_round_pace_held * m_spacing);
                    by.edge_a = solid.center + rotate(conjugate(solid.to_box), Vec3{one[0], one[1], one[2]});
                    by.edge_b = solid.center + rotate(conjugate(solid.to_box), Vec3{other[0], other[1], other[2]});
                    m_round[i + 1] = k_over_edge;
                    break;
                }
                const float go = std::min(left + 2.0f * k_skin, std::min(std::max(way - m_spacing, 0.0f), k_round_pace * m_spacing));
                if (go <= 0.0f) continue;
                Vec3 step{};
                (along == 0 ? step.x : along == 1 ? step.y : step.z) = side * go;
                step = rotate(conjugate(solid.to_box), step);
                if (in_one(m_points[i + 1] + step)) continue; // (something else is in its way)
                m_points[i + 1] = m_points[i + 1] + step;
                m_previous[i + 1] = m_previous[i + 1] + step;
                m_round[i + 1] = k_over_edge;
                moved = std::max(moved, go);
                break;
            }
        }
        for (u32 i = 1; i < n && !loose; ++i) m_touching += m_round[i] == k_over_edge ? 1u : 0u; // (a piece lies against the box's edge, neither of its points on it)
        // No way round found in a second (a wall of many panels, a corner of two): what is on the other side is
        // laid back along the line it hangs from, where the line is already, and falls from there. A rope
        // that is seen to slip through a wall once, not one stretched through it for good.
        // (Held at both ends it has nothing to lay back: too short to go round, it is left as its length has it.)
        m_cut = cut < n ? std::min(m_cut + 1, k_cut_steps) : 0;
        if (loose && m_cut >= k_cut_steps) {
            for (u32 i = cut; i < n; ++i) {
                const u32 back = (i - cut) % std::max(2 * (cut - 1), 1u); // (to the held end and down again, as often as it is long)
                m_points[i] = m_points[back < cut ? cut - 1 - back : back - (cut - 1)];
                m_previous[i] = m_points[i];
                m_round[i] = 0;
            }
            m_cut = 0;
            moved = std::max(moved, m_spacing);
        }
    }
    float height = 0.0f;
    for (u32 i = 0; i < n; ++i) {
        if (!finite(m_points[i])) return -1.0f;
        moved = std::max(moved, length(m_points[i] - m_previous[i]));
        height += dot(m_points[i], up);
    }
    // A line still on its way down (sliding off a roof, the ground dug from under it) is not one thrashing in
    // place: lower than it has been since it was stirred, it is as fresh as then. (What thrashes in place finds
    // no new low for long: the ground is under it.)
    if (m_calm_steps > 0 && m_calm_steps % k_low_look == 0) {
        height /= static_cast<float>(n);
        if (height < m_low - k_low_drop) {
            m_low = height;
            m_calm_steps = 0;
        }
    }
    // Drawn after its holds: done once they are where they are held and no piece is left long (as the step
    // ends: what the solids refused of the length's pass is refused), or after a second and a half there (caught
    // on what it lies over, it is left to its length as any line is).
    if (m_drawn > 0 && home) {
        float longest = 0.0f;
        for (u32 i = 0; i + 1 < n; ++i) longest = std::max(longest, length_squared(m_points[i + 1] - m_points[i]));
        m_drawn = longest <= m_spacing * m_spacing * k_mover_last * k_mover_last ? 0 : m_drawn - 1;
    }
    return moved;
}

void Ropes::Line::skin(std::vector<Mat4>& out) const {
    const u32 n = static_cast<u32>(m_points.size());
    out.resize(n);
    // The straight rope lies along x; its first point's frame is kept (bound()).
    Quat turn = m_turn;
    Vec3 before = m_run;
    for (u32 i = 0; i < n; ++i) {
        if (i > 0) {
            // The way the rope runs here: between its neighbours.
            Vec3 run = m_points[std::min(i + 1, n - 1)] - m_points[i - 1];
            const float len = length(run);
            run = len > 1e-6f ? run * (1.0f / len) : before;
            // Carried on from the point before by the shortest turn: no twist comes in.
            turn = normalize(turn_between(before, run) * turn);
            before = run;
        }
        const Vec3 x = rotate(turn, Vec3{1.0f, 0.0f, 0.0f});
        const Vec3 y = rotate(turn, Vec3{0.0f, 1.0f, 0.0f});
        const Vec3 z = rotate(turn, Vec3{0.0f, 0.0f, 1.0f});
        Mat4 m;
        const Vec3 cols[3] = {x, y, z};
        for (int k = 0; k < 3; ++k) {
            m.at(0, k) = cols[k].x;
            m.at(1, k) = cols[k].y;
            m.at(2, k) = cols[k].z;
        }
        // p = R * rest + t.
        const Vec3 rest = m_rest[i];
        const Vec3 turned = x * rest.x + y * rest.y + z * rest.z;
        m.at(0, 3) = m_points[i].x - turned.x;
        m.at(1, 3) = m_points[i].y - turned.y;
        m.at(2, 3) = m_points[i].z - turned.z;
        out[i] = m;
    }
}

void Ropes::set(world::EntityId id, const world::RopeSettings& settings, const world::Transform& place) {
    world::Transform t = place;
    if (!std::isfinite(t.position.x) || !std::isfinite(t.position.y) || !std::isfinite(t.position.z)) t.position = {};
    t.rotation = normalize(t.rotation);
    if (!std::isfinite(t.rotation.w) || !std::isfinite(t.rotation.x) || !std::isfinite(t.rotation.y) || !std::isfinite(t.rotation.z)) {
        t.rotation = {};
    }
    const world::RopeSettings s = clean(settings);
    auto it = m_lines.find(id);
    if (it == m_lines.end() || !(it->second.settings() == s)) {
        Line fresh(s, rotate(conjugate(t.rotation), Vec3{0.0f, -1.0f, 0.0f}));
        // Its version moves on from the line it replaces: never the same twice.
        if (it != m_lines.end()) fresh.m_version = it->second.m_version + 1;
        m_lines.insert_or_assign(id, std::move(fresh));
        it = m_lines.find(id);
        it->second.m_placed = true;
        it->second.m_moved = false;
        m_places.erase(id); // (not a move of the one it replaces)
    }
    auto p = m_places.find(id);
    if (p == m_places.end() || !(p->second.position == t.position && p->second.rotation == t.rotation)) {
        // (Moved: from where its solids were last gathered, if it is moved more than once before a step.)
        if (p != m_places.end() && !it->second.m_placed && !it->second.m_moved) {
            it->second.m_moved = true;
            it->second.m_moved_from = p->second;
        }
        m_places[id] = t;
        it->second.wake();
        it->second.m_placed = true;
    }
    if (it->second.m_placed) it->second.m_solids_stale = true; // made again or moved: its solids gathered afresh
}

void Ropes::tie(world::EntityId id, const Tie& start, const Tie& end) {
    const auto it = m_lines.find(id);
    if (it == m_lines.end()) return;
    Line& line = it->second;
    const Tie* const ties[2] = {&start, &end};
    if (!start.at && !end.at && !line.tied()) return;
    const world::Transform& place = m_places.at(id);
    const Quat back = conjugate(place.rotation);
    Vec3 hold[2] = {Vec3{}, line.m_settings.end};
    bool tied[2] = {false, false};
    for (u32 k = 0; k < 2; ++k) {
        if (!ties[k]->at) continue;
        const DVec3 d = *ties[k]->at - place.position;
        const Vec3 local = rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
        if (!finite(local) || length_squared(local) > k_most_tied * k_most_tied) continue; // (no number, or no place a rope can be: as if not tied)
        hold[k] = local;
        tied[k] = true;
    }
    const bool holds_end = line.m_settings.hold_end || tied[1];
    const world::EntityId to[2] = {tied[0] ? start.to : 0, tied[1] ? end.to : 0};
    const float leap = std::max(length(hold[0] - line.m_hold[0]), holds_end && line.m_holds_end ? length(hold[1] - line.m_hold[1]) : 0.0f);
    const bool as_before = tied[0] == line.m_tied[0] && tied[1] == line.m_tied[1] && holds_end == line.m_holds_end;
    const bool same_things = to[0] == line.m_tied_to[0] && to[1] == line.m_tied_to[1];
    if (as_before && same_things && leap < 1e-4f) return;
    for (u32 k = 0; k < 2; ++k) {
        line.m_hold[k] = hold[k];
        line.m_tied[k] = tied[k];
        line.m_tied_to[k] = to[k];
    }
    line.m_holds_end = holds_end;
    line.m_inverse_mass.back() = holds_end ? 0.0f : 1.0f / (line.m_settings.weight * line.m_length / static_cast<float>(line.m_points.size() - 1));
    line.measure();
    line.wake();
    if (!as_before && !line.tied()) line.m_drawn = k_drawn_steps; // (let go: its ends are walked back to where its settings hold them)
    if (!same_things) line.m_solids_stale = true;
    // (Its entity moved since its last step: `leap` is that move's too. Only its own then judges it.)
    if (line.m_fresh || (leap > k_rope_tie_leap && !line.m_moved)) {
        const bool fresh = line.m_fresh;
        line.reset(rotate(back, Vec3{0.0f, -1.0f, 0.0f}));
        line.m_fresh = fresh || line.m_fresh;
        ++line.m_version;
        return;
    }
    if (length_squared(line.m_hold[0] - line.m_gathered_at) > 0.64f * k_tied_gather * k_tied_gather && !line.m_solids_stale) {
        line.m_solids_stale = true;
        line.m_solids_far = true;
    }
}

void Ropes::remove(world::EntityId id) {
    m_lines.erase(id);
    m_places.erase(id);
}

void Ropes::clear() {
    m_lines.clear();
    m_places.clear();
}

void Ropes::wake_near(const RopeSolid& solid) {
    if (m_solids_all_stale) return; // every line gathers afresh at the next step anyway
    const float reach = solid.round ? solid.half.x : length(solid.half);
    // (The lines and their places are kept under the same ids: walked side by side.)
    auto place = m_places.begin();
    for (auto& [id, line] : m_lines) {
        while (place != m_places.end() && place->first < id) ++place;
        if (place == m_places.end() || place->first != id) continue;
        const DVec3 d = solid.center - place->second.position;
        const double most = static_cast<double>(reach + line.m_length + length(line.m_hold[0])) + 1.0;
        if (d.x * d.x + d.y * d.y + d.z * d.z > most * most) continue;
        line.wake();
        line.m_solids_stale = true;
    }
}

usize Ropes::set_solids(world::EntityId id, std::span<const SolidPart> parts) {
    // Those no longer among them go. (Given in rising order of part, as a kit's pieces are, both are walked
    // side by side: a kit of thousands of pieces is one pass.)
    const bool rising = std::is_sorted(parts.begin(), parts.end(), [](const SolidPart& a, const SolidPart& b) { return a.part < b.part; });
    usize at = 0;
    for (auto it = m_solid_list.lower_bound({id, 0}); it != m_solid_list.end() && it->first.first == id;) {
        const u32 part = it->first.second;
        bool stays = false;
        if (rising) {
            while (at < parts.size() && parts[at].part < part) ++at;
            stays = at < parts.size() && parts[at].part == part;
        } else {
            stays = std::any_of(parts.begin(), parts.end(), [&](const SolidPart& p) { return p.part == part; });
        }
        if (stays) {
            ++it;
            continue;
        }
        wake_near(it->second);
        it = m_solid_list.erase(it);
    }
    usize refused = 0;
    for (const SolidPart& p : parts) refused += set_solid(id, p.solid, p.part) ? 0u : 1u;
    return refused;
}

void Ropes::forget_threaded(world::EntityId id) {
    for (auto& [line_id, line] : m_lines) {
        const bool through = std::any_of(line.m_threaded.begin(), line.m_threaded.end(), [&](const auto& key) { return key.first == id; });
        if (!through) continue;
        // Judged anew where it lies, as one just made: what it runs through now is found again.
        line.m_placed = true;
        line.m_moved = false; // (not as one only moved, which keeps what it runs through)
        line.m_solids_stale = true;
        line.wake();
    }
}

bool Ropes::set_solid(world::EntityId id, const RopeSolid& solid, u32 part) {
    RopeSolid s = solid;
    s.rotation = normalize(s.rotation);
    s.half = {std::fabs(s.half.x), std::fabs(s.half.y), std::fabs(s.half.z)};
    const bool good = std::isfinite(s.center.x) && std::isfinite(s.center.y) && std::isfinite(s.center.z) && finite(s.half) &&
                      std::isfinite(s.rotation.w) && std::isfinite(s.rotation.x) && std::isfinite(s.rotation.y) &&
                      std::isfinite(s.rotation.z) && std::max({s.half.x, s.half.y, s.half.z}) <= 1.0e6f;
    const auto it = m_solid_list.find({id, part});
    if (!good || (it == m_solid_list.end() && m_solid_list.size() >= k_max_rope_solids)) {
        if (it != m_solid_list.end()) {
            wake_near(it->second);
            m_solid_list.erase(it);
        }
        return false;
    }
    if (it != m_solid_list.end()) {
        const RopeSolid& was = it->second;
        if (was.center == s.center && was.rotation == s.rotation && was.half == s.half && was.round == s.round) return true;
        wake_near(was); // what leant on it where it was
        it->second = s;
    } else {
        m_solid_list.emplace(std::pair{id, part}, s);
    }
    wake_near(s);
    return true;
}

void Ropes::remove_solid(world::EntityId id) {
    for (auto it = m_solid_list.lower_bound({id, 0}); it != m_solid_list.end() && it->first.first == id;) {
        wake_near(it->second);
        it = m_solid_list.erase(it);
    }
}

void Ropes::clear_solids() {
    if (m_solid_list.empty()) return;
    m_solid_list.clear();
    m_solids_all_stale = true;
    for (auto& [id, line] : m_lines) {
        line.wake();
        line.m_solids_stale = true;
    }
}

Ropes::Line::Solid Ropes::local_of(const RopeSolid& solid, const world::Transform& place) {
    const DVec3 d = solid.center - place.position;
    Line::Solid local;
    local.center = rotate(conjugate(place.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
    local.to_box = normalize(conjugate(solid.rotation) * place.rotation);
    local.half = solid.half;
    local.round = solid.round;
    local.reach = solid.round ? solid.half.x : length(solid.half);
    local.was_center = local.center;
    local.was_to_box = local.to_box;
    return local;
}

bool Ropes::Line::runs_through(const Solid& solid) const {
    const float half = 0.5f * m_settings.thickness;
    for (usize i = 0; i + 1 < m_points.size(); ++i) {
        // (Any of the piece in it: it runs through it still.)
        const Vec3 p = rotate(solid.to_box, m_points[i] - solid.center), d = rotate(solid.to_box, m_points[i + 1] - solid.center) - p;
        if (solid.round) {
            const float along = length_squared(d) > 0.0f ? std::clamp(-dot(p, d) / length_squared(d), 0.0f, 1.0f) : 0.0f;
            if (length_squared(p + d * along) < (solid.half.x + half) * (solid.half.x + half)) return true;
            continue;
        }
        float enter = 0.0f, leave = 1.0f;
        const float from[3] = {p.x, p.y, p.z}, way[3] = {d.x, d.y, d.z}, e[3] = {solid.half.x + half, solid.half.y + half, solid.half.z + half};
        for (u32 axis = 0; axis < 3 && enter <= leave; ++axis) {
            if (std::fabs(way[axis]) < 1.0e-9f) {
                if (std::fabs(from[axis]) >= e[axis]) enter = 2.0f;
                continue;
            }
            const float one = (-e[axis] - from[axis]) / way[axis], other = (e[axis] - from[axis]) / way[axis];
            enter = std::max(enter, std::min(one, other));
            leave = std::min(leave, std::max(one, other));
        }
        if (enter <= leave) return true;
    }
    return false;
}

bool Ropes::unthread(Line& line, const world::Transform& place) {
    return std::erase_if(line.m_threaded, [&](const std::pair<world::EntityId, u32>& id) {
               const auto found = m_solid_list.find(id);
               return found == m_solid_list.end() || !line.runs_through(local_of(found->second, place));
           }) != 0;
}

void Ropes::let_through(Line& line, const world::Transform& place) {
    const Vec3 lies = rotate(place.rotation, line.m_center);
    const DVec3 middle = place.position + DVec3{static_cast<double>(lies.x), static_cast<double>(lies.y), static_cast<double>(lies.z)};
    for (const auto& [id, solid] : m_solid_list) {
        const DVec3 d = solid.center - middle;
        const double far = static_cast<double>(line.m_radius + (solid.round ? solid.half.x : length(solid.half)));
        if (d.x * d.x + d.y * d.y + d.z * d.z > far * far) continue;
        if (std::find(line.m_threaded.begin(), line.m_threaded.end(), id) != line.m_threaded.end()) continue;
        if (!line.runs_through(local_of(solid, place))) continue;
        line.m_threaded.push_back(id);
        line.m_solids_stale = true;
    }
}

void Ropes::gather(Line& line, const world::Transform& place) {
    const bool placed = line.m_placed;
    const bool moved = placed && line.m_moved;
    line.m_solids_stale = false;
    line.m_placed = false;
    line.m_moved = false;
    if (!line.m_solids_far || placed) line.m_let_out = k_let_out;
    const bool moved_on = line.m_solids_far;
    line.m_solids_far = false;
    line.m_gathered_at = line.m_hold[0];
    // (What it had near it before, in its space as it was: a solid that moved with it is known by that.)
    m_solids_before.clear();
    if (moved) m_solids_before.assign(line.m_solids.begin(), line.m_solids.end());
    line.m_solids.clear();
    // (One only moved runs through what it ran through, until it is judged anew.)
    if (placed && !moved) line.m_threaded.clear();
    // What a point of it can reach: no further from its first than it is long.
    // The nearest to where it lies now are minded first.
    // (And as far again as its holds may be from where they are held, while it is drawn after them.)
    // (Tied: as far again as its first end may go before they are gathered anew.)
    const float length_of = line.m_spacing * static_cast<float>(line.m_points.size() - 1) + line.m_settings.thickness + (line.tied() ? k_tied_gather : k_moved_little);
    const Vec3 held_at = rotate(place.rotation, line.m_hold[0]);
    const DVec3 first_end = place.position + DVec3{static_cast<double>(held_at.x), static_cast<double>(held_at.y), static_cast<double>(held_at.z)};
    const Quat back = conjugate(place.rotation);
    const auto collect = [&] {
        m_solids_near.clear();
        m_solids_local.clear();
        const Vec3 lies = rotate(place.rotation, line.m_center);
        const DVec3 middle = place.position + DVec3{static_cast<double>(lies.x), static_cast<double>(lies.y), static_cast<double>(lies.z)};
        for (const auto& [id, solid] : m_solid_list) {
            const float reach = solid.round ? solid.half.x : length(solid.half);
            const DVec3 d = solid.center - first_end;
            if (static_cast<float>(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z)) - reach > length_of) continue;
            if (id.first == line.m_tied_to[0] || id.first == line.m_tied_to[1]) continue;
            if (std::find(line.m_threaded.begin(), line.m_threaded.end(), id) != line.m_threaded.end()) continue;
            const DVec3 from = solid.center - middle;
            m_solids_near.push_back({static_cast<float>(std::sqrt(from.x * from.x + from.y * from.y + from.z * from.z)) - reach, id,
                                     static_cast<u32>(m_solids_local.size())});
            m_solids_local.push_back(local_of(solid, place));
        }
    };
    // (Only once its end has moved on: let through and kept out by turns, a line at rest never slept.)
    if (!placed && moved_on) (void)unthread(line, place);
    collect();
    const Vec3 up = rotate(back, Vec3{0.0f, 1.0f, 0.0f});
    u32 lay = 0;
    if (moved) {
        lay = lay_moved(line, place);
        if (lay == 0) {
            // Moved far: judged as one made, among all there is here. (Its holds where they are held, if
            // they were still being walked there.)
            line.m_drawn = 0;
            line.m_points[0] = line.m_previous[0] = line.m_hold[0];
            if (line.m_holds_end) line.m_points.back() = line.m_previous.back() = line.m_hold[1];
            line.m_threaded.clear();
            collect();
        } else if (lay == 1) {
            if (!m_solids_near.empty()) lift(line, up); // (as `thread` did for it: among solids only)
            // Carried whole: what it ran through and was carried out of keeps it out again (from the next
            // step: it is in none of it now).
            if (unthread(line, place)) line.m_solids_stale = true;
        } else {
            line.m_kept = true; // (the ground under it is asked for again where it lies: see `Ropes::step`)
            // (Its points changed, step this frame or none: what draws it sees that.)
            ++line.m_version;
            line.bound();
        }
    }
    if (placed && lay == 0 && !m_solids_near.empty()) thread(line, up, line.m_fresh && !moved);
    if (placed) line.m_fresh = false;
    std::erase_if(m_solids_near, [&](const NearSolid& near) {
        return std::find(line.m_threaded.begin(), line.m_threaded.end(), near.id) != line.m_threaded.end();
    });
    if (m_solids_near.size() > k_max_line_solids) {
        std::partial_sort(m_solids_near.begin(), m_solids_near.begin() + k_max_line_solids, m_solids_near.end());
        m_solids_near.resize(k_max_line_solids);
    }
    for (const NearSolid& near : m_solids_near) line.m_solids.push_back(m_solids_local[near.local]);
}

void Ropes::set_bodies(std::span<const RopeBody> bodies, std::span<const RopeCapsule> capsules) {
    m_bodies.clear();
    m_body_capsules.clear();
    m_body_was.clear();
    const auto good = [](const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
    for (const RopeBody& body : bodies) {
        if (!good(body.center) || !std::isfinite(body.radius) || !(body.radius > 0.0f) || body.radius > 1.0e6f || body.count == 0 ||
            body.first > capsules.size() || body.count > capsules.size() - body.first) {
            continue;
        }
        RopeBody kept = body;
        kept.first = static_cast<u32>(m_body_capsules.size());
        kept.count = 0;
        for (u32 k = 0; k < body.count; ++k) {
            const RopeCapsule& c = capsules[body.first + k];
            if (!good(c.a) || !good(c.b) || !std::isfinite(c.radius) || !(c.radius > 0.0f) || c.radius > body.radius) continue;
            // (Within the body's sphere, as said: all but, a limb reaching out of it by its own length.)
            const DVec3 da = c.a - body.center, db = c.b - body.center;
            const double most_out = 4.0 * static_cast<double>(body.radius) * 4.0 * static_cast<double>(body.radius);
            if (da.x * da.x + da.y * da.y + da.z * da.z > most_out || db.x * db.x + db.y * db.y + db.z * db.z > most_out) continue;
            m_body_capsules.push_back(c);
            ++kept.count;
        }
        if (kept.count == 0) continue;
        m_bodies.push_back(kept);
        // Where each of its capsules was given last: the same body then (looked for where it stood in the list first).
        const usize at = m_bodies.size() - 1;
        const RopeBody* before = nullptr;
        if (kept.id != 0) {
            if (at < m_stepped_bodies.size() && m_stepped_bodies[at].id == kept.id) {
                before = &m_stepped_bodies[at];
            } else {
                for (const RopeBody& last : m_stepped_bodies) {
                    if (last.id == kept.id) {
                        before = &last;
                        break;
                    }
                }
            }
        }
        for (u32 k = 0; k < kept.count; ++k) {
            const RopeCapsule& now = m_body_capsules[kept.first + k];
            RopeCapsule was = now;
            if (before != nullptr && before->count == kept.count) {
                const RopeCapsule& then = m_stepped_capsules[before->first + k];
                const DVec3 da = now.a - then.a, db = now.b - then.b;
                const double leap = static_cast<double>(k_rope_body_leap) * static_cast<double>(k_rope_body_leap);
                if (da.x * da.x + da.y * da.y + da.z * da.z <= leap && db.x * db.x + db.y * db.y + db.z * db.z <= leap) was = then;
            }
            m_body_was.push_back(was);
        }
    }
}

usize Ropes::set_movers(std::span<const RopeMover> movers) {
    m_movers.clear();
    m_given_movers.clear();
    m_mover_order.clear();
    m_mover_was.clear();
    m_mover_stirs.clear();
    usize left_out = 0;
    for (const RopeMover& given : movers) {
        RopeMover m = given;
        RopeSolid& s = m.solid;
        s.half = {std::fabs(s.half.x), std::fabs(s.half.y), std::fabs(s.half.z)};
        const float turned = s.rotation.w * s.rotation.w + s.rotation.x * s.rotation.x + s.rotation.y * s.rotation.y + s.rotation.z * s.rotation.z;
        const bool good = std::isfinite(s.center.x) && std::isfinite(s.center.y) && std::isfinite(s.center.z) && finite(s.half) &&
                          std::isfinite(turned) && turned > 1e-12f && std::max({s.half.x, s.half.y, s.half.z}) <= 1.0e6f;
        if (!good || m_given_movers.size() >= k_max_rope_movers) {
            ++left_out;
            continue;
        }
        s.rotation = normalize(s.rotation);
        m_mover_order.emplace_back(m.id, static_cast<u32>(m_given_movers.size()));
        m_given_movers.push_back(m);
    }
    // (By id, those of one id in the order given: each is found among the last step's at once.)
    std::sort(m_mover_order.begin(), m_mover_order.end());
    for (const std::pair<u64, u32>& next : m_mover_order) m_movers.push_back(m_given_movers[next.second]);
    usize at = 0, nth = 0;
    for (usize k = 0; k < m_movers.size(); ++k) {
        const RopeMover& m = m_movers[k];
        // (The n-th given of an id is the n-th of it then.)
        nth = k > 0 && m_movers[k - 1].id == m.id ? nth + 1 : 0;
        while (at < m_stepped_movers.size() && m_stepped_movers[at].id < m.id) ++at;
        const RopeSolid* then = nullptr;
        if (m.id != 0 && at + nth < m_stepped_movers.size() && m_stepped_movers[at + nth].id == m.id) then = &m_stepped_movers[at + nth].solid;
        bool known = then != nullptr && then->round == m.solid.round && then->half == m.solid.half;
        if (known) {
            const DVec3 d = m.solid.center - then->center;
            known = d.x * d.x + d.y * d.y + d.z * d.z <= static_cast<double>(k_rope_body_leap) * static_cast<double>(k_rope_body_leap);
        }
        // (Come by a leap, or another size: what lay on it where it was has nothing under it now.)
        if (then != nullptr && !known) wake_lying_on(*then);
        m_mover_was.push_back(known ? *then : m.solid);
        m_mover_stirs.push_back(!known || !(then->center == m.solid.center) || !(then->rotation == m.solid.rotation) ? u8{1} : u8{0});
    }
    // One known at the last step and gone now (broken up, taken away): what lay on it wakes.
    at = 0;
    for (const RopeMover& then : m_stepped_movers) {
        while (at < m_movers.size() && m_movers[at].id < then.id) ++at;
        if (then.id != 0 && at < m_movers.size() && m_movers[at].id == then.id) continue;
        wake_lying_on(then.solid);
    }
    return left_out;
}

void Ropes::wake_lying_on(const RopeSolid& solid) {
    const float reach = solid.round ? solid.half.x : length(solid.half);
    auto place = m_places.begin();
    for (auto& [id, line] : m_lines) {
        while (place != m_places.end() && place->first < id) ++place;
        if (place == m_places.end() || place->first != id || !line.m_asleep) continue;
        const Vec3 lies = rotate(place->second.rotation, line.m_center);
        const DVec3 d = solid.center - (place->second.position + DVec3{static_cast<double>(lies.x), static_cast<double>(lies.y), static_cast<double>(lies.z)});
        const double most = static_cast<double>(reach + line.m_radius) + 0.5;
        if (d.x * d.x + d.y * d.y + d.z * d.z <= most * most) line.wake();
    }
}

bool Ropes::gather_movers(Line& line, const world::Transform& place) {
    line.m_movers.clear();
    if (m_movers.empty()) return false;
    const float half = 0.5f * line.m_settings.thickness;
    // (As far as a frame's steps may move a point, too.)
    const float round_it = line.m_radius + half + 3.0f * line.m_spacing * static_cast<float>(std::max(m_settings.max_steps, 1u));
    const Vec3 lies = rotate(place.rotation, line.m_center);
    const DVec3 middle = place.position + DVec3{static_cast<double>(lies.x), static_cast<double>(lies.y), static_cast<double>(lies.z)};
    const Quat back = conjugate(place.rotation);
    const auto local = [&](const DVec3& p) {
        const DVec3 d = p - place.position;
        return rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
    };
    bool stirred = false;
    float gaps[k_max_line_movers] = {}; // how far off each one kept is: the nearest are kept
    for (usize k = 0; k < m_movers.size(); ++k) {
        if (m_movers[k].id != 0 && (m_movers[k].id == line.m_tied_to[0] || m_movers[k].id == line.m_tied_to[1])) continue;
        const RopeSolid& now = m_movers[k].solid;
        const RopeSolid& was = m_mover_was[k];
        const float reach = now.round ? now.half.x : length(now.half);
        const DVec3 d = now.center - middle, came = now.center - was.center;
        const double beyond = static_cast<double>(round_it + reach) + std::sqrt(came.x * came.x + came.y * came.y + came.z * came.z);
        const double off2 = d.x * d.x + d.y * d.y + d.z * d.z;
        if (off2 >= beyond * beyond) continue;
        const float gap = static_cast<float>(std::sqrt(off2)) - reach;
        Line::Solid mine;
        mine.center = local(now.center);
        mine.to_box = normalize(conjugate(now.rotation) * place.rotation);
        mine.half = now.half;
        mine.round = now.round;
        mine.reach = reach;
        mine.was_center = local(was.center);
        mine.was_to_box = normalize(conjugate(was.rotation) * place.rotation);
        usize slot = line.m_movers.size();
        if (slot >= k_max_line_movers) {
            slot = 0;
            for (usize other = 1; other < k_max_line_movers; ++other) {
                if (gaps[other] > gaps[slot]) slot = other;
            }
        }
        if (slot >= line.m_movers.size()) {
            gaps[slot] = gap;
            line.m_movers.push_back(mine);
        } else if (gaps[slot] > gap) {
            gaps[slot] = gap;
            line.m_movers[slot] = mine;
        }
        // (One not kept wakes a sleeper it touches all the same.)
        if (stirred || !line.m_asleep || m_mover_stirs[k] == 0) continue; // (asked only of a sleeper: is it to wake?)
        // Is a point of the line in it, or at it (where it is or where it was: one that lay on it, too)?
        const float by = half + 0.02f;
        for (const Vec3& p : line.m_points) {
            const Vec3 q = rotate(mine.to_box, p - mine.center), q0 = rotate(mine.was_to_box, p - mine.was_center);
            const auto at_it = [&](const Vec3& v) {
                if (mine.round) return length_squared(v) < (mine.half.x + by) * (mine.half.x + by);
                return std::fabs(v.x) < mine.half.x + by && std::fabs(v.y) < mine.half.y + by && std::fabs(v.z) < mine.half.z + by;
            };
            if (at_it(q) || at_it(q0)) {
                stirred = true;
                break;
            }
        }
    }
    return stirred;
}

bool Ropes::gather_capsules(Line& line, const world::Transform& place) {
    line.m_capsules.clear();
    if (m_bodies.empty()) return false;
    const float half = 0.5f * line.m_settings.thickness;
    // (As far as a frame's steps may move a point, too.)
    // (As far as a frame's steps may move a point, and a limb may have come since the last step.)
    const float round_it = line.m_radius + half + 3.0f * line.m_spacing * static_cast<float>(std::max(m_settings.max_steps, 1u)) + k_rope_body_leap;
    const Vec3 lies = rotate(place.rotation, line.m_center);
    const DVec3 middle = place.position + DVec3{static_cast<double>(lies.x), static_cast<double>(lies.y), static_cast<double>(lies.z)};
    const Quat back = conjugate(place.rotation);
    const Vec3 up = rotate(back, Vec3{0.0f, 1.0f, 0.0f});
    const auto local = [&](const DVec3& p) {
        const DVec3 d = p - place.position;
        return rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
    };
    bool holds = false;
    for (const RopeBody& body : m_bodies) {
        if (body.id != 0 && (body.id == line.m_tied_to[0] || body.id == line.m_tied_to[1])) continue;
        const DVec3 d = body.center - middle;
        const double beyond = static_cast<double>(round_it) + static_cast<double>(body.radius);
        if (d.x * d.x + d.y * d.y + d.z * d.z >= beyond * beyond) continue;
        for (u32 k = 0; k < body.count; ++k) {
            const RopeCapsule& c = m_body_capsules[body.first + k];
            const RopeCapsule& w = m_body_was[body.first + k];
            Line::Capsule mine{local(c.a), local(c.b), c.radius, local(w.a), local(w.b)};
            // Near the line's sphere at all?
            const Vec3 run = mine.b - mine.a, to = line.m_center - mine.a;
            const float whole = length_squared(run);
            const float t = whole > 1e-12f ? std::clamp(dot(to, run) / whole, 0.0f, 1.0f) : 0.0f;
            const float reach = round_it + mine.radius;
            if (length_squared(to - run * t) >= reach * reach) continue;
            if (line.m_capsules.size() >= k_max_line_capsules) return holds;
            line.m_capsules.push_back(mine);
            if (holds || !line.m_asleep) continue; // (asked only of a sleeper: is it to wake?)
            // Does it hold a piece of the line (by more than a hair: one that lies on it at rest does not count)?
            const float r = std::max(mine.radius + half - k_body_hair, 0.0f);
            for (usize i = 0; i + 1 < line.m_points.size(); ++i) {
                float along = 0.0f, on_limb = 0.0f;
                nearest_on(line.m_points[i], line.m_points[i + 1], mine.a, mine.b, along, on_limb);
                const Vec3 gap = line.m_points[i] + (line.m_points[i + 1] - line.m_points[i]) * along - (mine.a + run * on_limb);
                if (length_squared(gap) < r * r) {
                    // (Not a limb that stands on a piece lying on the ground, as advance() has it: that one is left to lie.)
                    const usize low = dot(line.m_points[i], up) - line.m_floor[i] < dot(line.m_points[i + 1], up) - line.m_floor[i + 1] ? i : i + 1;
                    const float above = dot(gap, up);
                    if (line.m_floor[low] > 0.5f * k_no_floor && dot(line.m_points[low], up) - line.m_floor[low] - half < k_body_lying && above < 0.0f &&
                        above * above > k_body_stood * length_squared(gap)) {
                        continue;
                    }
                    holds = true;
                    break;
                }
                // (Or has it gone by the piece since it was given last: its middle's way from there to here.)
                const Vec3 from = (mine.was_a + mine.was_b) * 0.5f, to_now = (mine.a + mine.b) * 0.5f;
                if (length_squared(to_now - from) <= r * r) continue;
                nearest_on(line.m_points[i], line.m_points[i + 1], from, to_now, along, on_limb);
                const Vec3 by = line.m_points[i] + (line.m_points[i + 1] - line.m_points[i]) * along - (from + (to_now - from) * on_limb);
                if (length_squared(by) < r * r) {
                    holds = true;
                    break;
                }
            }
        }
    }
    return holds;
}

void Ropes::lift(Line& line, const Vec3& up) {
    const u32 n = static_cast<u32>(line.m_points.size());
    const float half = 0.5f * line.m_settings.thickness;
    // First, what is made under the ground is on it (a long line's slack): the ground would lift it there at
    // the first step, into whatever stands on the ground above it.
    for (u32 i = 0; i < n; ++i) {
        if (line.m_inverse_mass[i] == 0.0f || line.m_floor[i] <= 0.5f * k_no_floor) continue;
        const float under = line.m_floor[i] + half - dot(line.m_points[i], up);
        if (under <= 0.0f) continue;
        line.m_points[i] = line.m_points[i] + up * under;
        line.m_previous[i] = line.m_points[i];
    }
}

// A line moved (not made; no further than it is long) is not judged anew as `thread` judges one made: a line
// lying on a roof and nudged three centimetres into it was taken to have its slack in the roof and laid over
// it anew, three metres into the air. Where the move as it is (the line carried whole with its entity) would
// put a point of it into a solid, carry one through a solid (a roof thinner than the nudge) or lay a piece
// across one, the whole line stays where it lay in the world instead: only its held points go with the move,
// and its length draws the rest after them over the next steps (`m_drawn`). A solid that moved with it (the
// deck it lies on, moved with its entity) is not in its way: it lies on that as it lay.
// 0: to be judged as one made (moved far). 1: carried whole, in nothing. 2: stays where it lay.
u32 Ropes::lay_moved(Line& line, const world::Transform& place) {
    const u32 n = static_cast<u32>(line.m_points.size());
    const float half = 0.5f * line.m_settings.thickness;
    const Quat back = conjugate(place.rotation);
    const DVec3 came = line.m_moved_from.position - place.position;
    if (came.x * came.x + came.y * came.y + came.z * came.z > static_cast<double>(k_moved_little) * static_cast<double>(k_moved_little) * 4.0) return 0; // (before the cast: far, it is far)
    const Vec3 from_at = rotate(back, Vec3{static_cast<float>(came.x), static_cast<float>(came.y), static_cast<float>(came.z)});
    const Quat from_turn = normalize(back * line.m_moved_from.rotation);
    // Which of the solids near came along with it: where it was in the line's space before, to a hair.
    m_came.assign(m_solids_local.size(), 0);
    for (usize k = 0; k < m_solids_local.size(); ++k) {
        const Line::Solid& now = m_solids_local[k];
        for (const Line::Solid& was : m_solids_before) {
            if (was.round != now.round || length_squared(was.center - now.center) > k_came_along * k_came_along || length_squared(was.half - now.half) > k_came_along * k_came_along) continue;
            if (!now.round && std::fabs(was.to_box.w * now.to_box.w + was.to_box.x * now.to_box.x + was.to_box.y * now.to_box.y + was.to_box.z * now.to_box.z) < 1.0f - 1.0e-6f) continue;
            m_came[k] = 1;
            break;
        }
    }
    // (`hair`: in one by no more than that is on it, as a point at rest against a face is by rounding.)
    const auto lies_free = [&](const Vec3& p, float hair) {
        for (const NearSolid& near : m_solids_near) {
            if (m_came[near.local] != 0) continue;
            const Line::Solid& solid = m_solids_local[near.local];
            const float out = solid.reach + half;
            if (length_squared(p - solid.center) >= out * out) continue;
            const Vec3 q = rotate(solid.to_box, p - solid.center);
            if (solid.round ? length_squared(q) < (solid.half.x + half - hair) * (solid.half.x + half - hair)
                            : std::fabs(q.x) < solid.half.x + half - hair && std::fabs(q.y) < solid.half.y + half - hair && std::fabs(q.z) < solid.half.z + half - hair) {
                return false;
            }
        }
        return true;
    };
    // Whether the straight way from `a` to `b` passes through a solid, deeper than a graze (a nudge can carry
    // a point clean through a thin roof, to lie free under it; a piece can come to lie across a wall's edge).
    const auto crosses = [&](const Vec3& a, const Vec3& b) {
        const float long_way = length(b - a);
        for (const NearSolid& near : m_solids_near) {
            if (m_came[near.local] != 0) continue;
            const Line::Solid& solid = m_solids_local[near.local];
            const float out = solid.reach + half + long_way;
            if (length_squared(a - solid.center) >= out * out) continue;
            const Vec3 p = rotate(solid.to_box, a - solid.center), d = rotate(solid.to_box, b - solid.center) - p;
            if (solid.round) {
                const float along = length_squared(d) > 0.0f ? std::clamp(-dot(p, d) / length_squared(d), 0.0f, 1.0f) : 0.0f;
                const float in = solid.half.x + half - k_lay_in;
                if (in > 0.0f && length_squared(p + d * along) < in * in) return true;
                continue;
            }
            float enter = 0.0f, leave = 1.0f;
            const float from[3] = {p.x, p.y, p.z}, way[3] = {d.x, d.y, d.z};
            const float e[3] = {solid.half.x + half - k_lay_in, solid.half.y + half - k_lay_in, solid.half.z + half - k_lay_in};
            if (e[0] <= 0.0f || e[1] <= 0.0f || e[2] <= 0.0f) continue; // (thinner than a graze)
            for (u32 axis = 0; axis < 3 && enter <= leave; ++axis) {
                if (std::fabs(way[axis]) < 1.0e-9f) {
                    if (std::fabs(from[axis]) >= e[axis]) enter = 2.0f;
                    continue;
                }
                const float one = (-e[axis] - from[axis]) / way[axis], other = (e[axis] - from[axis]) / way[axis];
                enter = std::max(enter, std::min(one, other));
                leave = std::min(leave, std::max(one, other));
            }
            if (enter <= leave) return true;
        }
        return false;
    };
    const auto lay = [&](const Vec3& p) { return from_at + rotate(from_turn, p); };
    // Moved a little only: no hold of it further than that from where it was (or from where it has been walked
    // to, still drawn after an earlier move). Further, it is judged as one made there.
    if (length_squared(lay(line.m_points[0]) - line.m_hold[0]) > k_moved_little * k_moved_little) return 0;
    if (line.m_holds_end && length_squared(lay(line.m_points[n - 1]) - line.m_hold[1]) > k_moved_little * k_moved_little) return 0;
    bool met = line.tied(); // (one tied is not carried by its entity: it stays where it is)
    for (u32 i = 0; i < n && !met; ++i) {
        const Vec3 was = lay(line.m_points[i]);
        // (A held point goes with the move wherever that takes it: into a wall it was not in, too.)
        if (line.m_inverse_mass[i] != 0.0f) met = !lies_free(line.m_points[i], 2.0f * k_skin) || crosses(was, line.m_points[i]);
        // (A piece across a solid it did not lie across before.)
        if (!met && i + 1 < n) met = crosses(line.m_points[i], line.m_points[i + 1]) && !crosses(was, lay(line.m_points[i + 1]));
    }
    if (!met) return 1;
    // (Its held points too: they are walked to where they are held from there, a part of a piece a step, see
    // `Line::advance`. Moved there at once, the length's pass would take the whole line after them in one
    // step, through whatever it lies on, and be refused: it stayed stretched between the two for good.)
    line.m_drawn = k_drawn_steps;
    for (u32 i = 0; i < n; ++i) {
        line.m_previous[i] = lay(line.m_previous[i]);
        line.m_points[i] = lay(line.m_points[i]);
    }
    for (Line::Round& by : line.m_ways) {
        by.edge_a = lay(by.edge_a);
        by.edge_b = lay(by.edge_b);
    }
    return 2;
}

// As a line is made or moved, where it lies in the solids gathered
// (m_solids_near, m_solids_local): a stretch of it inside one, with free
// rope (outside every solid) at both ends of the stretch that shares no
// face of the solid to be beyond, runs through it (a rope through a wall,
// a chain through a crate): it stays threaded, that solid keeping it out
// no more. A stretch that only dips in (both sides beyond one face, or an
// end dangling in) is put out by that face here, at rest, so it lies on it.
// Before either, slack that starts inside solids under a clear straight
// way is laid over them instead (see below).
void Ropes::thread(Line& line, const Vec3& up, bool made) {
    const u32 n = static_cast<u32>(line.m_points.size());
    const float half = 0.5f * line.m_settings.thickness;
    // Which faces of `solid` a point is beyond, as bits (-x +x -y +y -z +z); 0: inside it.
    const auto beyond = [&](const Line::Solid& solid, const Vec3& p) {
        const Vec3 q = rotate(solid.to_box, p - solid.center);
        if (solid.round) return length_squared(q) < (solid.half.x + half) * (solid.half.x + half) ? 0u : 64u;
        u32 bits = 0;
        const float at[3] = {q.x, q.y, q.z}, e[3] = {solid.half.x + half, solid.half.y + half, solid.half.z + half};
        for (u32 a = 0; a < 3; ++a) {
            if (at[a] <= -e[a]) bits |= 1u << (2 * a);
            if (at[a] >= e[a]) bits |= 2u << (2 * a);
        }
        return bits;
    };
    lift(line, up);
    // Free points: outside every solid (as it lay before any of it was moved here).
    m_free.assign(n, 1);
    for (u32 i = 0; i < n; ++i) {
        for (const NearSolid& near : m_solids_near) {
            const Line::Solid& solid = m_solids_local[near.local];
            const float far = solid.reach + half;
            if (length_squared(line.m_points[i] - solid.center) >= far * far) continue;
            if (beyond(solid, line.m_points[i]) == 0) {
                m_free[i] = 0;
                break;
            }
        }
    }
    // A stretch that sags into solids while the straight way between the free rope at both its ends is clear
    // of them all (a line strung over a roof, its slack hanging into it) is not through anything: it is laid
    // the other way up, mirrored in that straight way (each piece keeps its length), where that lies free, and
    // falls onto what is under it from there.
    const auto crossed = [&](const Line::Solid& solid, const Vec3& a, const Vec3& b) {
        // (Far from all of it: no turning into its space needed.)
        const Vec3 to = solid.center - a, span = b - a;
        const float whole = length_squared(span), out = solid.reach + half;
        const float nearest = whole > 0.0f ? std::clamp(dot(to, span) / whole, 0.0f, 1.0f) : 0.0f;
        if (length_squared(to - span * nearest) >= out * out) return false;
        const Vec3 from = rotate(solid.to_box, a - solid.center), way = rotate(solid.to_box, b - solid.center) - from;
        if (solid.round) {
            const float along = length_squared(way);
            const float t = along > 0.0f ? std::clamp(-dot(from, way) / along, 0.0f, 1.0f) : 0.0f;
            return length_squared(from + way * t) < (solid.half.x + half) * (solid.half.x + half);
        }
        const float at[3] = {from.x, from.y, from.z}, by[3] = {way.x, way.y, way.z};
        const float e[3] = {solid.half.x + half, solid.half.y + half, solid.half.z + half};
        float enter = 0.0f, leave = 1.0f;
        for (u32 axis = 0; axis < 3; ++axis) {
            if (std::fabs(by[axis]) < 1.0e-9f) {
                if (at[axis] <= -e[axis] || at[axis] >= e[axis]) return false;
                continue;
            }
            float t0 = (-e[axis] - at[axis]) / by[axis], t1 = (e[axis] - at[axis]) / by[axis];
            if (t0 > t1) std::swap(t0, t1);
            enter = std::max(enter, t0);
            leave = std::min(leave, t1);
        }
        return enter < leave;
    };
    const auto is_free = [&](const Vec3& p) {
        for (const NearSolid& near : m_solids_near) {
            const Line::Solid& solid = m_solids_local[near.local];
            const float out = solid.reach + half;
            if (length_squared(p - solid.center) < out * out && beyond(solid, p) == 0) return false;
        }
        return true;
    };
    // A piece between two free points can still lie across a box thinner than the piece is long (a roof's
    // slab): its far point is marked 2, free but come to through something.
    for (u32 i = 1; i < n; ++i) {
        if (m_free[i] == 0 || m_free[i - 1] == 0) continue;
        for (const NearSolid& near : m_solids_near) {
            const Line::Solid& solid = m_solids_local[near.local];
            if (solid.round || !crossed(solid, line.m_points[i - 1], line.m_points[i])) continue;
            m_free[i] = 2;
            break;
        }
    }
    m_scratch_points.resize(n);
    // A rope with a free end, made hanging with more than half a metre of it clear over something (dropped onto
    // a roof from the air), is not through it: from the last point clear above, the rest is folded back up along
    // itself (each piece keeps its length) where that lies free, else coiled about that point (a piece wide,
    // where that is free; a ceiling close over it), and falls onto what is under it from there. Only as it is
    // made, hanging: one judged anew where it lies (moved far, what it ran through renumbered) is not folded.
    // One made in or close over a solid (a lamp's chain out of a ceiling) still hangs through it.
    if (made && !line.m_holds_end && n > 1) {
        u32 first = 1;
        while (first < n && m_free[first] == 1) ++first;
        float above = 0.0f;
        for (u32 i = 1; i < first; ++i) above += length(line.m_points[i] - line.m_points[i - 1]);
        // (What is clear over it: the whole pieces, and on average half a piece and the rope's own half thickness more.)
        bool hangs = first < n && m_free[0] == 1 && above + 0.5f * line.m_spacing + half > k_hang_clear;
        const Vec3 at = line.m_points[first - 1];
        for (u32 k = first; k < n && hangs; ++k) hangs = dot(line.m_points[k] - at, up) < 0.0f && line.m_inverse_mass[k] != 0.0f;
        if (hangs) {
            bool clear = true;
            for (u32 k = first; k < n && clear; ++k) {
                m_scratch_points[k] = at * 2.0f - line.m_points[k];
                clear = is_free(m_scratch_points[k]);
                const Vec3 from = k == first ? at : m_scratch_points[k - 1];
                for (u32 q = 0; q < m_solids_near.size() && clear; ++q) clear = !crossed(m_solids_local[m_solids_near[q].local], from, m_scratch_points[k]);
            }
            if (!clear) {
                // The coil: round the point, level, six pieces a turn (each its length from the last, and
                // the first from the point); a point of it that would not lie free stays at the point.
                const Vec3 aside = std::fabs(up.x) < 0.9f ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
                const Vec3 level = aside - up * dot(aside, up);
                const Vec3 u = level * (1.0f / length(level)), v = cross(up, u);
                for (u32 k = first; k < n; ++k) {
                    const float turn = 1.0471976f * static_cast<float>(k - first);
                    const Vec3 round = at + (u * std::cos(turn) + v * std::sin(turn)) * line.m_spacing;
                    const Vec3 from = k == first ? at : m_scratch_points[k - 1];
                    bool free = is_free(round);
                    for (u32 q = 0; q < m_solids_near.size() && free; ++q) free = !crossed(m_solids_local[m_solids_near[q].local], from, round);
                    m_scratch_points[k] = free ? round : at;
                }
            }
            for (u32 k = first; k < n; ++k) {
                line.m_points[k] = m_scratch_points[k];
                line.m_previous[k] = line.m_points[k];
                m_free[k] = 1;
            }
            lift(line, up); // (none of it under the ground it was not asked about hanging: see `lift`)
        }
    }
    for (u32 i = 1; i < n; ++i) {
        if (m_free[i] == 1 || m_free[i - 1] != 1) continue;
        u32 j = i;
        while (j < n && m_free[j] != 1) ++j;
        if (j == n) break; // an end in a solid: no free rope after it
        // Only a stretch that would be taken to run through a box: one that dips in by a face both its sides
        // are beyond is put out by that face below, as it lies.
        bool through = false;
        for (u32 p = i; p < j && !through; ++p) through = m_free[p] == 2;
        // (Or one whose way in or out lies across a box no point of it is in: into the house through its roof.)
        for (u32 p = i; p <= j && !through; ++p) {
            for (u32 k = 0; k < m_solids_near.size() && !through; ++k) {
                const Line::Solid& solid = m_solids_local[m_solids_near[k].local];
                if (solid.round || beyond(solid, line.m_points[p - 1]) == 0 || beyond(solid, line.m_points[p]) == 0) continue;
                through = crossed(solid, line.m_points[p - 1], line.m_points[p]);
            }
        }
        for (u32 k = 0; k < m_solids_near.size() && !through; ++k) {
            const Line::Solid& solid = m_solids_local[m_solids_near[k].local];
            if (solid.round || (beyond(solid, line.m_points[i - 1]) & beyond(solid, line.m_points[j])) != 0) continue;
            for (u32 p = i; p < j && !through; ++p) through = beyond(solid, line.m_points[p]) == 0;
        }
        if (!through) {
            i = j;
            continue;
        }
        // Between the free points either side of the stretch first, then between ones further out along the
        // rope (twice as far each try: the rope beside a ridge is free and still under the straight way over it).
        // (Mirrored whole first; where that never lies free, something over the roof in its way, then flatter
        // onto the straight way, down to along it: its pieces pressed short spring out again from there, free.)
        bool laid = false;
        for (const float turn : {2.0f, 1.5f, 1.25f, 1.0f}) {
        u32 lo = i - 1, hi = j, grow = 0;
        for (;;) {
            bool clear = m_free[lo] != 0 && m_free[hi] != 0;
            const Vec3 a = line.m_points[lo], way = line.m_points[hi] - a;
            const float along = length_squared(way);
            clear = clear && along > 0.0f;
            for (u32 k = 0; k < m_solids_near.size() && clear; ++k) clear = !crossed(m_solids_local[m_solids_near[k].local], a, line.m_points[hi]);
            // (The mirrored stretch is kept in m_scratch_points until all of it is known to lie free.)
            for (u32 k = lo + 1; k < hi && clear; ++k) {
                const Vec3 on = a + way * (dot(line.m_points[k] - a, way) / along);
                m_scratch_points[k] = on * turn - line.m_points[k] * (turn - 1.0f);
                clear = line.m_inverse_mass[k] != 0.0f && is_free(m_scratch_points[k]);
            }
            // Nor may a piece of it lie across something thinner than a piece is long (a beam over the line).
            for (u32 k = lo; k < hi && clear; ++k) {
                const Vec3 from = k == lo ? a : m_scratch_points[k], to = k + 1 == hi ? line.m_points[hi] : m_scratch_points[k + 1];
                for (u32 q = 0; q < m_solids_near.size() && clear; ++q) clear = !crossed(m_solids_local[m_solids_near[q].local], from, to);
            }
            if (clear) {
                for (u32 k = lo + 1; k < hi; ++k) {
                    line.m_points[k] = m_scratch_points[k];
                    line.m_previous[k] = m_scratch_points[k];
                    m_free[k] = 1;
                }
                if (m_free[hi] == 2) m_free[hi] = 1; // (the piece into it lies clear now)
                j = hi;
                laid = true;
                break;
            }
            if (lo == 0 && hi == n - 1) break;
            grow = std::max(grow * 2, 1u);
            lo -= std::min(grow, lo);
            hi += std::min(grow, n - 1 - hi);
        }
        if (laid) break;
        }
        i = j;
    }
    m_scratch_points = line.m_points; // as it lay: what is asked of each solid does not depend on the order they come in
    for (const NearSolid& near : m_solids_near) {
        const Line::Solid& solid = m_solids_local[near.local];
        bool threaded = false;
        for (u32 i = 0; i < n && !threaded; ++i) {
            if (beyond(solid, m_scratch_points[i]) != 0) continue;
            // A stretch inside: from i to j - 1.
            u32 j = i + 1;
            while (j < n && beyond(solid, m_scratch_points[j]) == 0) ++j;
            // The free rope before and after it.
            int before = static_cast<int>(i) - 1, after = static_cast<int>(j);
            while (before >= 0 && m_free[static_cast<u32>(before)] == 0) --before;
            while (after < static_cast<int>(n) && m_free[static_cast<u32>(after)] == 0) ++after;
            const bool has_before = before >= 0, has_after = after < static_cast<int>(n);
            if (solid.round) {
                // Through a ball's middle there is no side to be lifted out by; else the steps push it out.
                if (has_before && has_after) {
                    const Vec3 between = (m_scratch_points[static_cast<u32>(before)] + m_scratch_points[static_cast<u32>(after)]) * 0.5f - solid.center;
                    threaded = length_squared(between) < 0.0625f * solid.half.x * solid.half.x;
                }
                i = j;
                continue;
            }
            u32 faces = 63u;
            if (has_before) faces &= beyond(solid, m_scratch_points[static_cast<u32>(before)]);
            if (has_after) faces &= beyond(solid, m_scratch_points[static_cast<u32>(after)]);
            if ((!has_before && !has_after) || faces == 0) {
                threaded = true; // all of it inside, or in by one face and out by another
                break;
            }
            // Out by the face, of those both sides are beyond, that moves the stretch least.
            const float e[3] = {solid.half.x + half, solid.half.y + half, solid.half.z + half};
            float least = 1.0e30f;
            u32 by = 0;
            for (u32 f = 0; f < 6; ++f) {
                if ((faces & (1u << f)) == 0) continue;
                float worst = 0.0f;
                for (u32 k = i; k < j; ++k) {
                    const Vec3 q = rotate(solid.to_box, m_scratch_points[k] - solid.center);
                    const float at = f / 2 == 0 ? q.x : f / 2 == 1 ? q.y : q.z;
                    worst = std::max(worst, (f & 1u) != 0 ? e[f / 2] - at : at + e[f / 2]);
                }
                if (worst < least) {
                    least = worst;
                    by = f;
                }
            }
            const Quat from_box = conjugate(solid.to_box);
            for (u32 k = i; k < j; ++k) {
                if (line.m_inverse_mass[k] == 0.0f) continue;
                // (From where it is now: another solid may have moved it already.)
                Vec3 q = rotate(solid.to_box, line.m_points[k] - solid.center);
                float& at = by / 2 == 0 ? q.x : by / 2 == 1 ? q.y : q.z;
                const float face = (by & 1u) != 0 ? e[by / 2] : -e[by / 2];
                if ((by & 1u) != 0 ? at >= face : at <= face) continue;
                at = face;
                line.m_points[k] = solid.center + rotate(from_box, q);
                line.m_previous[k] = line.m_points[k];
            }
            i = j;
        }
        if (threaded) line.m_threaded.push_back(near.id);
    }
}

void Ropes::step(double seconds, const WindState& wind, const DVec3& camera, const Ground* ground, JobSystem* jobs) {
    m_stats.simulated = 0;
    m_stats.asleep = 0;
    m_stats.steps = 0;
    m_stats.grounded = 0;
    m_stats.touching = 0;
    m_stats.pressed = 0;
    m_stats.tight = 0;
    m_stats.waiting = 0;
    if (!std::isfinite(seconds) || seconds <= 0.0) return;
    const float dt = clamp_or(m_settings.step_seconds, 1.0f / 480.0f, 1.0f / 15.0f, 1.0f / 60.0f);
    const float most = dt * static_cast<float>(std::max(m_settings.max_steps, 1u));
    const double reach = m_settings.distance;
    m_near.clear();
    for (const auto& [id, place] : m_places) {
        // (From the nearest of the line's sphere: a long rope's far end is still in reach.)
        Line& line = m_lines.at(id);
        const auto far_off = [&] {
            const Vec3 c = rotate(place.rotation, line.m_center);
            const DVec3 d = place.position + DVec3{static_cast<double>(c.x), static_cast<double>(c.y), static_cast<double>(c.z)} - camera;
            return std::max(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) - static_cast<double>(line.m_radius), 0.0);
        };
        double far_from = far_off();
        // Too far to swing, but tied to what goes about: hung anew where that is, once it is off by what can be
        // seen from here (a five hundredth of the way).
        if (far_from > reach && line.tied()) {
            float off = length(line.m_points.front() - line.m_hold[0]);
            if (line.m_holds_end) off = std::max(off, length(line.m_points.back() - line.m_hold[1]));
            if (static_cast<double>(off) > 0.002 * far_from) {
                line.reset(rotate(conjugate(place.rotation), Vec3{0.0f, -1.0f, 0.0f}));
                ++line.m_version;
                far_from = far_off();
            }
        }
        if (far_from <= reach) m_near.push_back({far_from, id});
    }
    std::sort(m_near.begin(), m_near.end());
    m_moving.clear();
    m_moving_ids.clear();
    m_wind.clear();
    m_down.clear();
    m_up.clear();
    u32 points = 0;
    const bool has_ground = ground != nullptr && static_cast<bool>(*ground);
    const float added = static_cast<float>(std::min(seconds, static_cast<double>(most)));
    // One clock for every line: all that move step together or none does (a body's way since the last step is
    // then the same for each of them, and is taken once).
    m_clock = std::min(m_clock + added, most);
    const u32 due = static_cast<u32>(m_clock / dt);
    m_clock -= static_cast<float>(due) * dt;
    u32 sleeping = 0; // in reach, so far
    // The budget (max_simulated lines, max_points points) when more lines are awake than it holds: the nearest
    // always move, up to half of it; the rest take turns at the other half, each as far from the camera as it
    // is: slower than the near ones, but none stands frozen where it was made (through a roof, as it hung
    // before it was laid on it) for as long as the camera stays.
    // (A budget of one line: it is the turn-takers'.)
    const u32 most_lines = m_settings.max_simulated, near_lines = most_lines / 2;
    const u32 near_points = m_settings.max_points / 2;
    bool near_full = false;
    m_waiting.clear();
    // One that moves this frame: the ground under it, the solids near it.
    const auto moves = [&](Line& s, world::EntityId id, const Vec3& local_wind) {
        const world::Transform& place = m_places.at(id);
        const Quat back = conjugate(place.rotation);
        const u32 count = static_cast<u32>(s.m_points.size());
        points += count;
        const Vec3 up = rotate(back, Vec3{0.0f, 1.0f, 0.0f});
        // The ground under each point as it lies now (a frame's move behind at most: it moves a piece's length a step).
        // (Not asked for on a frame too short for it to take a step.)
        // (But for a line about to be laid among its solids: what is made under the ground is lifted onto it then.)
        const auto floors = [&] {
            for (u32 i = 0; i < count; ++i) {
                float under = k_no_floor;
                if (has_ground) {
                    const Vec3 w = rotate(place.rotation, s.m_points[i]);
                    const std::optional<double> h = (*ground)(place.position.x + static_cast<double>(w.x), place.position.z + static_cast<double>(w.z));
                    if (h && std::isfinite(*h)) under = static_cast<float>(*h - place.position.y);
                }
                s.m_floor[i] = under;
            }
        };
        if (due > 0 || (s.m_solids_stale && s.m_placed)) floors();
        if (s.m_solids_stale) {
            gather(s, place);
            if (s.m_kept) {
                s.m_kept = false;
                floors();
            }
        }
        m_moving.push_back(&s);
        m_moving_ids.push_back(id);
        m_wind.push_back(local_wind);
        m_down.push_back(up * -clamp_or(m_settings.gravity, 0.0f, 100.0f, 9.81f));
        m_up.push_back(up);
    };
    for (const auto& [far, id] : m_near) {
        Line& s = m_lines.at(id);
        const world::Transform& place = m_places.at(id);
        const Quat back = conjugate(place.rotation);
        // The wind at the line's middle, in its space.
        const Vec3 middle = rotate(place.rotation, s.m_center);
        Vec3 local_wind = rotate(back, wind_at(wind, place.position + DVec3{static_cast<double>(middle.x), static_cast<double>(middle.y),
                                                                          static_cast<double>(middle.z)}));
        if (!finite(local_wind)) local_wind = {};
        if (length(local_wind) > k_calm) s.wake();
        const auto floor_under = [&](u32 i) {
            const Vec3 w = rotate(place.rotation, s.m_points[i]);
            const std::optional<double> h = (*ground)(place.position.x + static_cast<double>(w.x), place.position.z + static_cast<double>(w.z));
            return h && std::isfinite(*h) ? static_cast<float>(*h - place.position.y) : k_no_floor;
        };
        // The bodies near it now; one that has come into it wakes it.
        if (gather_capsules(s, place)) s.wake();
        if (gather_movers(s, place)) s.wake();
        if (s.m_asleep && has_ground && sleeping++ == m_looked) {
            // One sleeping line a frame, each in its turn: has the ground under it changed (dug, raised, only now loaded)?
            for (u32 i = 0; i < static_cast<u32>(s.m_points.size()); ++i) {
                const float now = floor_under(i), was = s.m_floor[i];
                const bool is = now > 0.5f * k_no_floor, had = was > 0.5f * k_no_floor;
                if (is != had || (is && std::fabs(now - was) > k_ground_change)) {
                    s.wake();
                    break;
                }
            }
        }
        if (s.m_asleep) {
            ++m_stats.asleep;
            m_stats.grounded += s.m_grounded;
            m_stats.touching += s.m_touching;
            continue;
        }
        const u32 count = static_cast<u32>(s.m_points.size());
        near_full = near_full || m_moving.size() >= near_lines || (!m_moving.empty() && points + count > near_points);
        if (most_lines == 0) continue;
        if (near_full) {
            m_waiting.push_back({id, local_wind});
            continue;
        }
        moves(s, id, local_wind);
    }
    if (!m_waiting.empty()) {
        const u32 near_moving = static_cast<u32>(m_moving.size()), near_took = points;
        // From where the last frame's turns ended, in order, until the next does not fit (in order: a long
        // line is not passed over for ever by shorter ones behind it). A frame too short for a step is no
        // turn: the same lines as at the last step stand in the list, and what was said of them stays.
        const u32 waiting = static_cast<u32>(m_waiting.size());
        const u32 first = (due > 0 ? m_turn : m_turn_was) % waiting;
        // (First those not yet laid among their solids, made or moved since: as they were made they may run
        // through a roof. Half the turns at most: ropes that are moved every frame do not keep the others out.)
        const u32 first_lines = near_moving + std::max((most_lines - std::min(most_lines, near_moving)) / 2, 1u);
        const u32 first_points = near_took + (m_settings.max_points - std::min(m_settings.max_points, near_took)) / 2;
        for (const auto& [id, local_wind] : m_waiting) {
            Line& s = m_lines.at(id);
            if (!(s.m_solids_stale && s.m_placed)) continue;
            if (m_moving.size() >= std::min(first_lines, most_lines) || points + static_cast<u32>(s.m_points.size()) > first_points) break;
            moves(s, id, local_wind);
            s.m_moves = true;
        }
        u32 took = 0, in_turn = 0;
        for (; took < waiting; ++took) {
            const auto& [id, local_wind] = m_waiting[(first + took) % waiting];
            Line& s = m_lines.at(id);
            if (s.m_moves) continue; // (laid just now: it has its turn)
            if (m_moving.size() >= most_lines) break;
            // (The first in turn always moves, as the nearest does: a line longer than what is left of the
            // budget is not left out for good.)
            if (in_turn > 0 && points + static_cast<u32>(s.m_points.size()) > m_settings.max_points) break;
            moves(s, id, local_wind);
            s.m_moves = true;
            ++in_turn;
        }
        if (due > 0) {
            m_turn_was = first;
            m_turn = (first + std::max(took, 1u)) % waiting;
        }
        m_stats.waiting = waiting - (static_cast<u32>(m_moving.size()) - near_moving);
        // (Those without a turn lie as they lay: what is on the ground or against a solid is there yet.)
        for (const auto& [id, local_wind] : m_waiting) {
            const Line& s = m_lines.at(id);
            if (s.m_moves) continue;
            m_stats.grounded += s.m_grounded;
            m_stats.touching += s.m_touching;
        }
    }
    m_looked = sleeping > 0 ? (m_looked + 1) % sleeping : 0;
    m_solids_all_stale = false;
    // A line that moved at the last step and does not now (asleep, out of reach, over the budget) holds its
    // pose, but not what was said of it then: nothing presses it that it answers, and it is not tight.
    for (Line* line : m_moving) line->m_moves = true;
    for (const world::EntityId id : m_moved) {
        const auto found = m_lines.find(id);
        if (found == m_lines.end() || found->second.m_moves) continue;
        found->second.m_touching -= std::min(found->second.m_touching, found->second.m_pressed);
        found->second.m_pressed = 0;
        found->second.m_tight = false;
    }
    m_moved.clear();
    for (Line* line : m_moving) line->m_moves = false;
    m_moved.assign(m_moving_ids.begin(), m_moving_ids.end());
    const u32 iterations = std::clamp(m_settings.iterations, 1u, 64u);
    const float air = clamp_or(m_settings.air_density, 0.0f, 10.0f, 1.2f);
    std::vector<u32>& steps = m_steps;
    std::vector<u8>& broke = m_broke;
    steps.assign(m_moving.size(), 0u);
    broke.assign(m_moving.size(), 0u);
    const auto run = [&](usize begin, usize end) {
        for (usize k = begin; k < end; ++k) {
            Line& s = *m_moving[k];
            float moved = 0.0f;
            u32 taken = 0;
            for (u32 turn = 0; turn < due; ++turn) {
                const float m = s.advance(dt, m_down[k], m_wind[k], m_up[k], air, iterations);
                ++taken;
                if (m < 0.0f) {
                    broke[k] = 1;
                    s.reset(m_down[k]);
                    break;
                }

                moved = std::max(moved, m);
                if (s.tied()) {
                    bool is_long = false;
                    const float most_long = 1.2f * s.m_spacing;
                    for (usize i = 0; i + 1 < s.m_points.size() && !is_long; ++i) is_long = length_squared(s.m_points[i + 1] - s.m_points[i]) > most_long * most_long;
                    s.m_long_for = is_long ? s.m_long_for + 1 : 0;
                }
                // Still, or (lying on the ground, its pieces pressing on
                // each other) all but still for much longer: it sleeps.
                s.m_still_steps = m < k_still ? s.m_still_steps + 1 : 0;
                s.m_slow_steps = m < k_slow ? s.m_slow_steps + 1 : 0;
                // Or (held up by ground its length cannot quite follow, trembling
                // on it) no further from where it lay two looks running.
                bool rests = false;
                if (s.m_look_steps == 0) s.m_snapshot = s.m_points;
                if (++s.m_look_steps >= k_look_steps[s.m_looks_still & 1u]) {
                    float far = 0.0f;
                    for (usize i = 0; i < s.m_points.size(); ++i) far = std::max(far, length_squared(s.m_points[i] - s.m_snapshot[i]));
                    s.m_looks_still = far < k_look_still * k_look_still ? s.m_looks_still + 1 : 0;
                    s.m_look_steps = 0;
                    rests = s.m_looks_still >= 2;
                }
                // (Never while it lies against a body: that may move from under it at any time.)
                // (Nor while it is drawn after holds moved from it: it is not where it will lie.)
                if (s.m_drawn == 0 && (s.m_still_steps >= k_still_steps || s.m_slow_steps >= k_slow_steps || rests || s.m_calm_steps >= k_rest_steps) &&
                    length(m_wind[k]) <= k_calm && s.m_pressed == 0) {
                    s.m_asleep = true;
                    break;
                }
            }
            steps[k] = taken;
            if (taken > 0) {
                s.bound();
                if (moved > 0.0f || broke[k] != 0) ++s.m_version;
            }
        }
    };
    if (jobs != nullptr && m_moving.size() > 1) {
        jobs->parallel_for(m_moving.size(), 1, run);
    } else {
        run(0, m_moving.size());
    }
    m_stats.simulated = static_cast<u32>(m_moving.size());
    const bool stepped = due > 0;
    for (usize k = 0; k < m_moving.size(); ++k) {
        if (m_moving[k]->m_long_for >= k_long_steps) {
            m_moving[k]->m_long_for = 0;
            let_through(*m_moving[k], m_places.at(m_moving_ids[k]));
        }
        m_stats.pressed += m_moving[k]->m_pressed;
        m_stats.tight += m_moving[k]->m_tight ? 1u : 0u;
        m_stats.steps += steps[k];
        m_stats.resets += broke[k];
        m_stats.grounded += m_moving[k]->m_grounded;
        m_stats.touching += m_moving[k]->m_touching;
    }
    // The bodies' way since they were given is taken: from here on they are followed from where they are now
    // (a frame too short for a step keeps the way it came, for the step that comes).
    if (stepped) {
        m_stepped_bodies = m_bodies;
        m_stepped_capsules = m_body_capsules;
        m_body_was = m_body_capsules;
        m_stepped_movers = m_movers;
        for (usize k = 0; k < m_movers.size(); ++k) m_mover_was[k] = m_movers[k].solid;
        std::fill(m_mover_stirs.begin(), m_mover_stirs.end(), u8{0});
    }
}

void Ropes::push(const DVec3& at, float radius, const Vec3& velocity) {
    if (!std::isfinite(radius) || radius <= 0.0f || !finite(velocity) || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) {
        return;
    }
    const float dt = clamp_or(m_settings.step_seconds, 1.0f / 480.0f, 1.0f / 15.0f, 1.0f / 60.0f);
    for (auto& [id, s] : m_lines) {
        const world::Transform& place = m_places.at(id);
        const Quat back = conjugate(place.rotation);
        const DVec3 d = at - place.position;
        const Vec3 local = rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
        if (length(local - s.m_center) > s.m_radius + radius) continue;
        const Vec3 dv = rotate(back, velocity);
        bool any = false;
        for (usize i = 0; i < s.m_points.size(); ++i) {
            if (s.m_inverse_mass[i] == 0.0f) continue;
            const float dist = length(s.m_points[i] - local);
            if (dist >= radius) continue;
            // A change of speed is a change of where it was a step ago.
            s.m_previous[i] = s.m_previous[i] - dv * ((1.0f - dist / radius) * dt);
            any = true;
        }
        if (any) s.wake();
    }
}

void Ropes::blast(const DVec3& at, float radius, float impulse) {
    if (!std::isfinite(radius) || radius <= 0.0f || !std::isfinite(impulse) || impulse <= 0.0f || !std::isfinite(at.x) || !std::isfinite(at.y) ||
        !std::isfinite(at.z)) {
        return;
    }
    const float dt = clamp_or(m_settings.step_seconds, 1.0f / 480.0f, 1.0f / 15.0f, 1.0f / 60.0f);
    for (auto& [id, s] : m_lines) {
        const world::Transform& place = m_places.at(id);
        const Quat back = conjugate(place.rotation);
        const DVec3 d = at - place.position;
        const Vec3 local = rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
        if (length(local - s.m_center) > s.m_radius + radius) continue;
        const Vec3 up = rotate(back, Vec3{0.0f, 1.0f, 0.0f}); // at the very centre: upwards
        const float speed = std::min(impulse / (s.m_settings.weight * s.m_length), k_max_blast_speed);
        bool any = false;
        for (usize i = 0; i < s.m_points.size(); ++i) {
            if (s.m_inverse_mass[i] == 0.0f) continue;
            const Vec3 away = s.m_points[i] - local;
            const float dist = length(away);
            if (dist >= radius) continue;
            const Vec3 dir = dist > 1e-4f ? away * (1.0f / dist) : up;
            s.m_previous[i] = s.m_previous[i] - dir * (speed * (1.0f - dist / radius) * dt);
            any = true;
        }
        if (any) s.wake();
    }
}

const Ropes::Line* Ropes::find(world::EntityId id) const {
    const auto it = m_lines.find(id);
    return it == m_lines.end() ? nullptr : &it->second;
}

const world::Transform* Ropes::place(world::EntityId id) const {
    const auto it = m_places.find(id);
    return it == m_places.end() ? nullptr : &it->second;
}

RopeStats Ropes::stats() const {
    RopeStats s = m_stats;
    s.lines = static_cast<u32>(m_lines.size());
    s.solids = static_cast<u32>(m_solid_list.size());
    s.bodies = static_cast<u32>(m_bodies.size());
    s.movers = static_cast<u32>(m_movers.size());
    return s;
}

} // namespace giant::sim
