#include "giant/world/wake_field.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace giant::world {

namespace {

constexpr u32 n = k_wake_size;
constexpr usize k_count = static_cast<usize>(n) * n;
constexpr double k_two_pi = 2.0 * std::numbers::pi;
constexpr double k_gravity = 9.81;
constexpr double k_dim = 0.1;        // of a wave lost a second whatever its length
constexpr double k_dim_short = 4e-4; // m^2/s: and by its length (times 2 k^2): short ripples die first
constexpr float k_edge = 0.14f;      // of a square's half side: waves are put out over this at its edge
constexpr float k_edge_put = 0.12f;  // of a wave put out a step at the very edge
constexpr float k_least_wave = 1.5e-4f; // metres: lower is still water
constexpr float k_least_foam = 0.01f;
constexpr float k_reach = 1.5f;      // of its half width: how deep under the surface a thing still pushes waves up
constexpr float k_dent = 0.8f;       // of that dent the water answers to (it runs round a blunt thing as well as piling up on it)
constexpr float k_plunge = 0.4f;     // of its reach times its speed in waves of that length: the hole a falling thing opens
constexpr float k_plunge_from = 0.5f; // m/s: let in slower it opens none
constexpr float k_plunge_lasts = 1.2f; // times sqrt(reach / g): how long it stays open (0.25 s for a crate; two of the longest updates at least)
constexpr float k_plunge_most = 2.5f; // (those speeds at most: faster only throws more spray)
constexpr float k_plunge_wide = 2.2f; // times as wide as the thing
constexpr float k_plunge_reached = 1.5f; // times as deep as what fell in has gone: the hole at most (a puddle opens none)
constexpr float k_plunge_foam = 0.6f; // of that speed counted as speed through the water, for the foam it churns up
constexpr usize k_most_holes = 64;
constexpr float k_steepest = 0.6f;  // metres a metre: a face steeper than this breaks, losing its height over
constexpr float k_break = 12.0f;     // 1 / this seconds (times how much steeper)
constexpr float k_foam_from = 1.1f;  // m/s through the water: foam is churned up from here,
constexpr float k_foam_full = 5.0f;  // and all it can from here
constexpr float k_foam_rate = 6.0f;  // a second

static_assert(std::has_single_bit(n));

// Sample `i` of a transform as the forward one leaves it (its bits the other way round).
u32 turned_bits(u32 i) {
    u32 out = 0;
    for (u32 bit = 1; bit < n; bit <<= 1) out = (out << 1) | ((i & bit) != 0 ? 1u : 0u);
    return out;
}

double wave_number(u32 i, float side) {
    const int m = i < n / 2 ? static_cast<int>(i) : static_cast<int>(i) - static_cast<int>(n);
    return k_two_pi * m / static_cast<double>(side);
}

u32 wrapped(long long i) { return static_cast<u32>(i & static_cast<long long>(n - 1)); }

// The transform down every column at once, row by whole row (each inner loop runs along a row: the compiler
// makes it four or eight samples at a time). Forward: samples in, waves out in turned_bits' order.
void columns_forward(float* re, float* im, const float* c, const float* s) {
    for (u32 half = n / 2; half > 0; half /= 2) {
        for (u32 start = 0; start < n; start += 2 * half) {
            for (u32 j = 0; j < half; ++j) {
                const float wr = c[j * (n / 2 / half)];
                const float wi = -s[j * (n / 2 / half)];
                float* __restrict ar = re + static_cast<usize>(start + j) * n;
                float* __restrict ai = im + static_cast<usize>(start + j) * n;
                float* __restrict br = re + static_cast<usize>(start + j + half) * n;
                float* __restrict bi = im + static_cast<usize>(start + j + half) * n;
                for (u32 i = 0; i < n; ++i) {
                    const float dr = ar[i] - br[i];
                    const float di = ai[i] - bi[i];
                    ar[i] += br[i];
                    ai[i] += bi[i];
                    br[i] = dr * wr - di * wi;
                    bi[i] = dr * wi + di * wr;
                }
            }
        }
    }
}

// And back: waves in turned_bits' order in, samples (times n) out.
void columns_back(float* re, float* im, const float* c, const float* s) {
    for (u32 half = 1; half < n; half *= 2) {
        for (u32 start = 0; start < n; start += 2 * half) {
            for (u32 j = 0; j < half; ++j) {
                const float wr = c[j * (n / 2 / half)];
                const float wi = s[j * (n / 2 / half)];
                float* __restrict ar = re + static_cast<usize>(start + j) * n;
                float* __restrict ai = im + static_cast<usize>(start + j) * n;
                float* __restrict br = re + static_cast<usize>(start + j + half) * n;
                float* __restrict bi = im + static_cast<usize>(start + j + half) * n;
                for (u32 i = 0; i < n; ++i) {
                    const float tr = br[i] * wr - bi[i] * wi;
                    const float ti = br[i] * wi + bi[i] * wr;
                    br[i] = ar[i] - tr;
                    bi[i] = ai[i] - ti;
                    ar[i] += tr;
                    ai[i] += ti;
                }
            }
        }
    }
}

// The square turned over its diagonal, a small block at a time.
void turn_over(std::vector<float>& a, std::vector<float>& scratch) {
    constexpr u32 block = 16;
    for (u32 j0 = 0; j0 < n; j0 += block) {
        for (u32 i0 = 0; i0 < n; i0 += block) {
            for (u32 j = j0; j < j0 + block; ++j) {
                for (u32 i = i0; i < i0 + block; ++i) scratch[static_cast<usize>(i) * n + j] = a[static_cast<usize>(j) * n + i];
            }
        }
    }
    a.swap(scratch);
}

// A half float (what is under its least: 0; the values here never near its most).
u16 half_of(float f) {
    const u32 bits = std::bit_cast<u32>(f);
    const u32 sign = (bits >> 16) & 0x8000u;
    const u32 rounded = (bits & 0x7fffffffu) + 0x1000u;
    if (rounded < 0x38800000u) return static_cast<u16>(sign);
    return static_cast<u16>(sign | (std::min(rounded, 0x477fe000u) - 0x38000000u) >> 13);
}

// How far down a thing's middle presses the surface.
float dent_of(const WakeSource& s) {
    const float reach = k_reach * std::min(s.half_along, s.half_across);
    return k_dent * reach * (std::exp(-s.under / reach) - std::exp(-s.depth / reach));
}

bool sound(const WakeSource& s) {
    return std::isfinite(s.fall) && std::isfinite(s.x) && std::isfinite(s.z) && std::isfinite(s.yaw) && std::isfinite(s.half_along) &&
           std::isfinite(s.half_across) && std::isfinite(s.depth) && std::isfinite(s.under) && s.under >= 0.0f && s.half_along > 0.0f && s.half_across > 0.0f &&
           s.depth > s.under && std::fabs(s.x) < 1e9 && std::fabs(s.z) < 1e9;
}

// `each(sample, r2)` over the samples of the square whose first is at (low_x, low_z) under an oval: r2 is 0 at
// its middle, 1 at its rim.
template <typename Each>
void under_oval(double x, double z, float along, float across, float yaw, float cell, long long low_x, long long low_z, Each&& each) {
    const float ax = std::sin(yaw), az = std::cos(yaw);
    const double reach_x = std::hypot(ax * along, az * across);
    const double reach_z = std::hypot(az * along, ax * across);
    const auto sample = [cell](double at) { return static_cast<long long>(std::floor(at / static_cast<double>(cell))); };
    const long long i0 = std::max(sample(x - reach_x), low_x), i1 = std::min(sample(x + reach_x) + 1, low_x + n - 1);
    const long long j0 = std::max(sample(z - reach_z), low_z), j1 = std::min(sample(z + reach_z) + 1, low_z + n - 1);
    for (long long j = j0; j <= j1; ++j) {
        const float dz = static_cast<float>(static_cast<double>(j) * cell - z);
        for (long long i = i0; i <= i1; ++i) {
            const float dx = static_cast<float>(static_cast<double>(i) * cell - x);
            const float a = (dx * ax + dz * az) / along;
            const float b = (dx * az - dz * ax) / across;
            const float r2 = a * a + b * b;
            if (r2 < 1.0f) each(static_cast<usize>(wrapped(j)) * n + wrapped(i), r2);
        }
    }
}

} // namespace

WakeField::WakeField() {
    m_cos.resize(n);
    m_sin.resize(n);
    for (u32 i = 0; i < n; ++i) {
        m_cos[i] = static_cast<float>(std::cos(k_two_pi * i / n));
        m_sin[i] = static_cast<float>(std::sin(k_two_pi * i / n));
    }
    usize samples = 0;
    for (u32 size = n; size > 0; size /= 2) samples += static_cast<usize>(size) * size;
    for (u32 q = 0; q < k_wake_fields; ++q) {
        Square& s = m_squares[q];
        s.re.assign(k_count, 0.0f);
        s.im.assign(k_count, 0.0f);
        s.turned.assign(k_count, 0.0f);
        s.foam.assign(k_count, 0.0f);
        s.turn_re.assign(k_count, 0.0f);
        s.turn_im.assign(k_count, 0.0f);
        s.out.assign(samples * 4, 0);
        s.levels.assign(samples * 4, 0.0f);
        const float side = WakeField::side(q);
        for (u32 row = 0; row < n; ++row) { // (turned over: rows are x's waves)
            for (u32 col = 0; col < n; ++col) {
                const u32 i = turned_bits(row), j = turned_bits(col);
                const double k = std::hypot(wave_number(i, side), wave_number(j, side));
                // (Not the shortest a sample can hold, which has no way to run.)
                if (!(k > 0.0) || i == n / 2 || j == n / 2) continue;
                const double lost = std::exp(-(k_dim + 2.0 * k_dim_short * k * k) * k_wake_step);
                const double turn = std::sqrt(k_gravity * k) * k_wake_step;
                s.turn_re[static_cast<usize>(row) * n + col] = static_cast<float>(lost * std::cos(turn));
                s.turn_im[static_cast<usize>(row) * n + col] = static_cast<float>(lost * std::sin(turn));
            }
        }
    }
}

void WakeField::clear() {
    for (Square& s : m_squares) {
        if (!s.placed) continue; // (still water as it is)
        std::fill(s.re.begin(), s.re.end(), 0.0f);
        std::fill(s.im.begin(), s.im.end(), 0.0f);
        std::fill(s.foam.begin(), s.foam.end(), 0.0f);
        s.most = 0.0f;
        s.most_foam = 0.0f;
        s.placed = false;
    }
    m_before.clear();
    m_known.clear();
    m_holes.clear();
    m_first = true;
    m_awake = false;
}

bool WakeField::ready(double x, double z, float current_x, float current_z, std::span<const WakeSource> sources, u32 steps) {
    if (!std::isfinite(x) || !std::isfinite(z) || std::fabs(x) > 1e9 || std::fabs(z) > 1e9) return false;
    if (!std::isfinite(current_x) || !std::isfinite(current_z)) current_x = current_z = 0.0f;
    const float speed = std::hypot(current_x, current_z);
    if (speed > 15.0f) {
        current_x *= 15.0f / speed;
        current_z *= 15.0f / speed;
    }
    if (steps == 0) return false;
    const auto by_key = [](const WakeSource& a, const WakeSource& b) { return a.key < b.key; };
    const auto find = [&by_key](const std::vector<WakeSource>& in, u64 key) -> const WakeSource* {
        const auto at = std::lower_bound(in.begin(), in.end(), WakeSource{key}, by_key);
        return at != in.end() && at->key == key ? &*at : nullptr;
    };
    m_given.clear();
    for (const WakeSource& s : sources) {
        if (sound(s)) m_given.push_back(s);
    }
    std::stable_sort(m_given.begin(), m_given.end(), by_key);
    m_given.erase(std::unique(m_given.begin(), m_given.end(), [](const WakeSource& a, const WakeSource& b) { return a.key == b.key; }), m_given.end());
    // Those the squares can show, the nearest of them (one followed so far keeps its place against one a little
    // nearer: two at the same distance don't change places back and forth).
    m_ranked.clear();
    for (u32 i = 0; i < m_given.size(); ++i) {
        const WakeSource& s = m_given[i];
        const double off = std::max(std::fabs(s.x - x), std::fabs(s.z - z));
        const double most = static_cast<double>(0.5f * side(k_wake_fields - 1) + std::max(s.half_along, s.half_across));
        const bool followed = find(m_before, s.key) != nullptr;
        if (off < most + (followed ? 1.0 : 0.0)) m_ranked.push_back({off * (followed ? 0.8 : 1.0), i});
    }
    if (m_ranked.size() > k_wake_sources) {
        std::nth_element(m_ranked.begin(), m_ranked.begin() + k_wake_sources, m_ranked.end());
        m_ranked.resize(k_wake_sources);
    }
    m_now.clear();
    for (const auto& [off, i] : m_ranked) m_now.push_back(m_given[i]);
    std::sort(m_now.begin(), m_now.end(), by_key);
    // One followed from now that was in the water all along did not fall in, nor was one no longer followed
    // taken out: neither moves any water.
    std::erase_if(m_before, [&](const WakeSource& s) { return find(m_now, s.key) == nullptr && find(m_given, s.key) != nullptr; });
    const usize followed = m_before.size();
    for (const WakeSource& s : m_now) {
        const auto end = m_before.begin() + static_cast<std::ptrdiff_t>(followed);
        const auto at = std::lower_bound(m_before.begin(), end, s, by_key);
        if (at != end && at->key == s.key) continue;
        if (m_first) {
            m_before.push_back(s);
        } else if (const WakeSource* was = find(m_known, s.key)) {
            m_before.push_back(*was);
        } else if (s.fall > k_plunge_from && m_holes.size() < k_most_holes) {
            const float reach = k_reach * std::min(s.half_along, s.half_across);
            Hole hole;
            hole.by = s;
            // (It is there after this update: the water it opens in comes down to it.)
            const double passing = std::min(steps, k_wake_most_steps) * k_wake_step;
            hole.by.x -= static_cast<double>(current_x) * passing;
            hole.by.z -= static_cast<double>(current_z) * passing;
            hole.speed = s.fall - k_plunge_from;
            hole.deep = k_plunge * reach * std::min(hole.speed / std::sqrt(static_cast<float>(k_gravity) * reach), k_plunge_most);
            hole.lasts = std::max(static_cast<double>(k_plunge_lasts * std::sqrt(reach / static_cast<float>(k_gravity))), 2.0 * k_wake_most_steps * k_wake_step);
            m_holes.push_back(hole);
        }
    }
    std::sort(m_before.begin(), m_before.end(), by_key);
    m_known.swap(m_given);
    m_first = false;
    // Asleep, and nothing in the water has moved nor the water past it: as it was.
    const bool running = speed > 0.02f && !m_now.empty();
    if (!m_awake && !running && m_holes.empty() && m_now == m_before) return false;
    m_work.x = x;
    m_work.z = z;
    m_work.current_x = current_x;
    m_work.current_z = current_z;
    m_work.steps = std::min(steps, k_wake_most_steps);
    m_work.moved_in = static_cast<double>(steps) * k_wake_step;
    const double passed = m_work.steps * k_wake_step;
    m_drift_x += static_cast<double>(current_x) * passed;
    m_drift_z += static_cast<double>(current_z) * passed;
    std::erase_if(m_holes, [](const Hole& h) { return h.age >= h.lasts && h.now == 0.0f; });
    for (Hole& h : m_holes) {
        if (const WakeSource* by = find(m_now, h.by.key)) h.reached = std::max(h.reached, by->depth);
        h.age += passed;
        h.was = h.now;
        h.now = h.age < h.lasts ? std::min(h.deep, k_plunge_reached * h.reached) * static_cast<float>(std::sin(0.5 * k_two_pi * h.age / h.lasts)) : 0.0f;
    }
    m_work.drift_x = m_drift_x;
    m_work.drift_z = m_drift_z;
    m_x = x;
    m_z = z;
    return true;
}

void WakeField::build(u32 square) {
    Square& q = m_squares[square];
    const float cell = k_wake_cells[square];
    const float side = WakeField::side(square);
    const Work& w = m_work;
    const auto new_ones = [](long long from, long long to, auto&& each) {
        if (std::abs(to - from) >= static_cast<long long>(n)) from = to + n;
        if (to > from) for (long long i = from + n; i < to + static_cast<long long>(n); ++i) each(wrapped(i));
        if (to < from) for (long long i = to; i < from; ++i) each(wrapped(i));
    };
    // The square moved with the view: what comes in on one side is still.
    const auto low = [cell](double at) { return static_cast<long long>(std::floor(at / static_cast<double>(cell))) - static_cast<long long>(n / 2); };
    const long long to_x = low(w.x), to_z = low(w.z);
    if (!q.placed || std::abs(to_x - q.low_x) >= static_cast<long long>(n) || std::abs(to_z - q.low_z) >= static_cast<long long>(n)) {
        std::fill(q.re.begin(), q.re.end(), 0.0f);
        std::fill(q.im.begin(), q.im.end(), 0.0f);
        std::fill(q.foam.begin(), q.foam.end(), 0.0f);
        q.placed = true;
    } else {
        new_ones(q.low_z, to_z, [&q](u32 row) {
            std::fill_n(q.re.begin() + static_cast<std::ptrdiff_t>(row) * n, n, 0.0f);
            std::fill_n(q.im.begin() + static_cast<std::ptrdiff_t>(row) * n, n, 0.0f);
        });
        new_ones(q.low_x, to_x, [&q](u32 col) {
            for (u32 row = 0; row < n; ++row) q.re[static_cast<usize>(row) * n + col] = q.im[static_cast<usize>(row) * n + col] = 0.0f;
        });
    }
    q.low_x = to_x;
    q.low_z = to_z;

    // What was in the water leaves its dent to fill; what is in it now presses its own (up the current by as
    // far as the step below carries it).
    const double passed = w.steps * k_wake_step;
    // The coarser square is given it smoothed over k_wake_split, the finer what that leaves out: between them the
    // whole dent, and neither a hard cut in its waves' lengths (which rang: a hatching all over the water).
    const auto dent = [&](double x, double z, float yaw, float half_along, float half_across, float deep) {
        const auto press = [&](float as_along, float as_across, float by) {
            const float along = std::max(as_along, 2.0f * cell), across = std::max(as_across, 2.0f * cell);
            const float down = by * (half_along / along) * (half_across / across); // (as much water in all)
            under_oval(x, z, along, across, yaw, cell, q.low_x, q.low_z,
                       [&q, down](usize at, float r2) { q.re[at] += down * (1.0f - r2) * (1.0f - r2); });
        };
        press(std::hypot(half_along, k_wake_split), std::hypot(half_across, k_wake_split), square == 0 ? -deep : deep);
        if (square == 0) press(half_along, half_across, deep);
    };
    for (const WakeSource& s : m_before) dent(s.x, s.z, s.yaw, s.half_along, s.half_across, dent_of(s));
    for (const WakeSource& s : m_now) {
        dent(s.x - static_cast<double>(w.current_x) * passed, s.z - static_cast<double>(w.current_z) * passed, s.yaw, s.half_along,
             s.half_across, -dent_of(s));
    }
    for (const Hole& h : m_holes) { // (carried with the water: as deep as it has come by where it lay)
        if (h.was != h.now)
            dent(h.by.x, h.by.z, h.by.yaw, k_plunge_wide * h.by.half_along, k_plunge_wide * h.by.half_across, h.was - h.now);
    }

    // Every wave on by its own speed.
    columns_forward(q.re.data(), q.im.data(), m_cos.data(), m_sin.data());
    turn_over(q.re, q.turned);
    turn_over(q.im, q.turned);
    columns_forward(q.re.data(), q.im.data(), m_cos.data(), m_sin.data());
    {
        // The current's: every wave turned back by how far it is carried, x's part times z's.
        std::array<float, n> zr{}, zi{};
        for (u32 col = 0; col < n; ++col) {
            const double a = -wave_number(turned_bits(col), side) * static_cast<double>(w.current_z) * passed;
            zr[col] = static_cast<float>(std::cos(a) / static_cast<double>(k_count));
            zi[col] = static_cast<float>(std::sin(a) / static_cast<double>(k_count));
        }
        for (u32 row = 0; row < n; ++row) {
            const double a = -wave_number(turned_bits(row), side) * static_cast<double>(w.current_x) * passed;
            const float xr = static_cast<float>(std::cos(a)), xi = static_cast<float>(std::sin(a));
            float* __restrict re = q.re.data() + static_cast<usize>(row) * n;
            float* __restrict im = q.im.data() + static_cast<usize>(row) * n;
            const float* __restrict tr = q.turn_re.data() + static_cast<usize>(row) * n;
            const float* __restrict ti = q.turn_im.data() + static_cast<usize>(row) * n;
            for (u32 step = 0; step < w.steps; ++step) {
                for (u32 i = 0; i < n; ++i) {
                    const float r = re[i] * tr[i] - im[i] * ti[i];
                    im[i] = re[i] * ti[i] + im[i] * tr[i];
                    re[i] = r;
                }
            }
            for (u32 i = 0; i < n; ++i) {
                const float cr = xr * zr[i] - xi * zi[i];
                const float ci = xr * zi[i] + xi * zr[i];
                const float r = re[i] * cr - im[i] * ci;
                im[i] = re[i] * ci + im[i] * cr;
                re[i] = r;
            }
        }
    }
    columns_back(q.re.data(), q.im.data(), m_cos.data(), m_sin.data());
    turn_over(q.re, q.turned);
    turn_over(q.im, q.turned);
    columns_back(q.re.data(), q.im.data(), m_cos.data(), m_sin.data());

    // Waves reaching the square's edge are put out over its rim (or they would come in again on the other
    // side: it repeats).
    std::array<float, n> keep_x{}, keep_z{};
    for (u32 i = 0; i < n; ++i) {
        const float in = 1.0f - std::fabs((static_cast<float>(i) + 0.5f) / (0.5f * n) - 1.0f); // 0 at the edge
        const float out = std::clamp(1.0f - in / k_edge, 0.0f, 1.0f);
        const float keep = std::pow(1.0f - k_edge_put * out * out, static_cast<float>(w.steps));
        keep_x[wrapped(q.low_x + i)] = keep;
        keep_z[wrapped(q.low_z + i)] = keep;
    }
    // Foam: churned up where something is driven through the water, fading, lying in the water that carries it.
    const float left = static_cast<float>(std::exp(-passed / static_cast<double>(k_wake_foam_life)));
    const auto foam_low = [cell](long long at, double drift) { return at - static_cast<long long>(std::floor(drift / static_cast<double>(cell))); };
    const long long foam_x = foam_low(q.low_x, w.drift_x), foam_z = foam_low(q.low_z, w.drift_z);
    new_ones(q.foam_z, foam_z, [&q](u32 row) { std::fill_n(q.foam.begin() + static_cast<std::ptrdiff_t>(row) * n, n, 0.0f); });
    new_ones(q.foam_x, foam_x, [&q](u32 col) {
        for (u32 row = 0; row < n; ++row) q.foam[static_cast<usize>(row) * n + col] = 0.0f;
    });
    q.foam_x = foam_x;
    q.foam_z = foam_z;
    for (u32 j = 0; j < n; ++j) {
        const float z_kept = std::min(1.0f, keep_z[wrapped(q.low_z + j)]);
        float* __restrict f = q.foam.data() + static_cast<usize>(wrapped(foam_z + j)) * n;
        const bool rim = j < 2 || j >= n - 2;
        for (u32 i = 0; i < n; ++i) f[i] *= rim ? 0.0f : left * z_kept;
        for (const u32 i : {0u, 1u, n - 2u, n - 1u}) f[wrapped(foam_x + i)] = 0.0f;
    }
    const auto lay = [&](double x, double z, float yaw, float half_along, float half_across, float laid, float churn) {
        const float along = std::max(half_along, 2.0f * cell), across = std::max(half_across, 2.0f * cell);
        const float thin = (half_along / along) * (half_across / across); // (wider than it is: as much foam in all)
        under_oval(x - w.drift_x, z - w.drift_z, along, across, yaw, cell, foam_x, foam_z, [&q, laid, churn, thin](usize at, float r2) {
            q.foam[at] = std::max(q.foam[at], std::min(q.foam[at] + thin * laid * (1.0f - r2), thin * (0.35f + 0.65f * churn)));
        });
    };
    usize before = 0;
    for (const WakeSource& s : m_now) {
        while (before < m_before.size() && m_before[before].key < s.key) ++before;
        if (before >= m_before.size() || m_before[before].key != s.key) continue;
        const WakeSource& was = m_before[before];
        const double through = std::hypot(s.x - was.x - static_cast<double>(w.current_x) * passed, s.z - was.z - static_cast<double>(w.current_z) * passed) / w.moved_in;
        const float churn = std::clamp((static_cast<float>(through) - k_foam_from) / (k_foam_full - k_foam_from), 0.0f, 1.0f);
        if (!(churn > 0.0f) || through > 60.0) continue; // (put somewhere else: not driven there)
        const float laid = std::exp(-2.0f * s.under / std::min(s.half_along, s.half_across)) * churn * k_foam_rate * static_cast<float>(passed);
        lay(s.x, s.z, s.yaw, 1.15f * s.half_along, 1.15f * s.half_across, laid, churn);
    }
    for (const Hole& h : m_holes) {
        const float churn = std::clamp((k_plunge_foam * h.speed - k_foam_from) / (k_foam_full - k_foam_from), 0.0f, 1.0f);
        if (!(churn > 0.0f) || !(h.now > 0.0f)) continue;
        lay(h.by.x + static_cast<double>(w.current_x) * passed, h.by.z + static_cast<double>(w.current_z) * passed, h.by.yaw,
            0.7f * k_plunge_wide * h.by.half_along, 0.7f * k_plunge_wide * h.by.half_across,
            churn * k_foam_rate * static_cast<float>(passed), churn);
    }

    // What the renderer reads.
    const float per = 1.0f / (2.0f * cell);
    float most = 0.0f, most_foam = 0.0f;
    // (Between the foam's samples as far as the water has carried them.)
    const double cells_x = w.drift_x / static_cast<double>(cell), cells_z = w.drift_z / static_cast<double>(cell);
    const float tx = static_cast<float>(cells_x - std::floor(cells_x)), tz = static_cast<float>(cells_z - std::floor(cells_z));
    const u32 back_x = wrapped(static_cast<long long>(std::floor(cells_x))), back_z = wrapped(static_cast<long long>(std::floor(cells_z)));
    for (u32 j = 0; j < n; ++j) {
        float* re = q.re.data() + static_cast<usize>(j) * n;
        float* im = q.im.data() + static_cast<usize>(j) * n;
        for (u32 i = 0; i < n; ++i) {
            const float keep = keep_x[i] * keep_z[j];
            re[i] *= keep;
            im[i] *= keep;
            most = std::max(most, std::fabs(re[i]) + std::fabs(im[i]));
        }
    }
    for (u32 j = 0; j < n; ++j) {
        const float* row = q.re.data() + static_cast<usize>(j) * n;
        const float* up = q.re.data() + static_cast<usize>((j + 1) & (n - 1)) * n;
        const float* down = q.re.data() + static_cast<usize>((j + n - 1) & (n - 1)) * n;
        const float* f1 = q.foam.data() + static_cast<usize>((j + n - back_z) & (n - 1)) * n;
        const float* f0 = q.foam.data() + static_cast<usize>((j + n - back_z + n - 1) & (n - 1)) * n;
        float* o = q.levels.data() + static_cast<usize>(j) * n * 4;
        for (u32 i = 0; i < n; ++i, o += 4) {
            const u32 a = (i + n - back_x) & (n - 1), b = (i + n - back_x + n - 1) & (n - 1);
            const float foam = (f1[a] * (1.0f - tx) + f1[b] * tx) * (1.0f - tz) + (f0[a] * (1.0f - tx) + f0[b] * tx) * tz;
            o[0] = (row[(i + 1) & (n - 1)] - row[(i + n - 1) & (n - 1)]) * per;
            o[1] = (up[i] - down[i]) * per;
            o[2] = foam;
            o[3] = row[i];
            most_foam = std::max(most_foam, foam);
        }
    }
    // Faces too steep to stand break (after what is seen of them).
    for (u32 j = 0; j < n; ++j) {
        float* re = q.re.data() + static_cast<usize>(j) * n;
        float* im = q.im.data() + static_cast<usize>(j) * n;
        const float* was = q.levels.data() + static_cast<usize>(j) * n * 4;
        for (u32 i = 0; i < n; ++i) {
            const float steep2 = was[i * 4] * was[i * 4] + was[i * 4 + 1] * was[i * 4 + 1];
            if (steep2 <= k_steepest * k_steepest) continue;
            const float keep = std::exp(-k_break * static_cast<float>(passed) * (std::sqrt(steep2) / k_steepest - 1.0f));
            re[i] *= keep;
            im[i] *= keep;
        }
    }
    const float* above = q.levels.data();
    float* o = q.levels.data() + k_count * 4;
    for (u32 size = n; size > 1; size /= 2) {
        const float* next = o;
        for (u32 j = 0; j < size / 2; ++j) {
            const float* a = above + static_cast<usize>(2 * j) * size * 4;
            const float* b = a + static_cast<usize>(size) * 4;
            for (u32 i = 0; i < size / 2; ++i, a += 8, b += 8, o += 4) {
                for (u32 c = 0; c < 4; ++c) o[c] = 0.25f * (a[c] + a[c + 4] + b[c] + b[c + 4]);
            }
        }
        above = next;
    }
    for (usize i = 0; i < q.levels.size(); ++i) q.out[i] = half_of(q.levels[i]);
    q.most = most;
    q.most_foam = most_foam;
}

void WakeField::settle() {
    m_before = m_now;
    for (Hole& h : m_holes) {
        h.by.x += static_cast<double>(m_work.current_x) * m_work.steps * k_wake_step;
        h.by.z += static_cast<double>(m_work.current_z) * m_work.steps * k_wake_step;
    }
    float most = 0.0f, foam = 0.0f;
    for (const Square& q : m_squares) {
        most = std::max(most, q.most);
        foam = std::max(foam, q.most_foam);
    }
    m_awake = most > k_least_wave || foam > k_least_foam;
    ++m_version;
}

void WakeField::update(double x, double z, float current_x, float current_z, std::span<const WakeSource> sources, u32 steps) {
    if (!ready(x, z, current_x, current_z, sources, steps)) return;
    for (u32 q = 0; q < k_wake_fields; ++q) build(q);
    settle();
}

void WakeField::begin(double x, double z, float current_x, float current_z, std::span<const WakeSource> sources, u32 steps, JobSystem& jobs) {
    if (!ready(x, z, current_x, current_z, sources, steps)) return;
    m_building = true;
    for (u32 q = 0; q < k_wake_fields; ++q) jobs.submit(m_making, [this, q] { build(q); });
}

void WakeField::finish(JobSystem& jobs) {
    if (!m_building) return;
    jobs.wait(m_making);
    m_building = false;
    settle();
}

float WakeField::height(double x, double z) const {
    float sum = 0.0f;
    for (u32 square = 0; square < k_wake_fields; ++square) {
        const Square& q = m_squares[square];
        const double cell = k_wake_cells[square];
        const double u = x / cell, v = z / cell;
        const long long i = static_cast<long long>(std::floor(u)), j = static_cast<long long>(std::floor(v));
        if (!q.placed || i < q.low_x || j < q.low_z || i + 1 >= q.low_x + n || j + 1 >= q.low_z + n) continue;
        const float fu = static_cast<float>(u - std::floor(u)), fv = static_cast<float>(v - std::floor(v));
        const auto h = [&q](long long a, long long b) { return q.re[static_cast<usize>(wrapped(b)) * n + wrapped(a)]; };
        sum += (h(i, j) * (1.0f - fu) + h(i + 1, j) * fu) * (1.0f - fv) + (h(i, j + 1) * (1.0f - fu) + h(i + 1, j + 1) * fu) * fv;
    }
    return sum;
}

} // namespace giant::world
