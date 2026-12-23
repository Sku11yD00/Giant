#include "giant/world/chop.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace giant::world {

namespace {

constexpr double k_gravity = 9.81;
constexpr double k_alpha = 0.0081;      // Pierson-Moskowitz's constant
constexpr double k_two_pi = 2.0 * std::numbers::pi;
constexpr float k_calm = 0.3f;          // m/s: under it the wind raises nothing
constexpr float k_most_wind = 40.0f;    // m/s the spectrum is worked for at most
constexpr float k_respectrum = 0.01f;   // the spectrum is made again once the eased wind is this share off (or 2 cm/s)
constexpr double k_wide = 0.25;         // the share of the short waves running every way (the rest with the wind)

u32 hash(u32 x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

// Two numbers from a bell curve (mean 0, deviation 1), the same for the same wave always.
std::complex<float> bell(u32 cascade, u32 i, u32 j) {
    const u32 a = hash(cascade * 0x9e3779b9U + i * 0x85ebca6bU + j * 0xc2b2ae35U + 1U);
    const u32 b = hash(a ^ 0x27d4eb2fU);
    const double u = (static_cast<double>(a) + 1.0) / 4294967297.0; // (0, 1)
    const double v = static_cast<double>(b) / 4294967296.0;
    const double r = std::sqrt(-2.0 * std::log(u));
    return {static_cast<float>(r * std::cos(k_two_pi * v)), static_cast<float>(r * std::sin(k_two_pi * v))};
}

// The wave number of sample `i` along a side of `tile` metres (radians a metre).
double wave_number(u32 i, float tile) {
    const int m = i < k_chop_size / 2 ? static_cast<int>(i) : static_cast<int>(i) - static_cast<int>(k_chop_size);
    return k_two_pi * m / static_cast<double>(tile);
}

// The band of wave numbers cascade `c` holds: [low, high).
void band(u32 c, double& low, double& high) {
    const auto shortest = [](u32 at) { return 4.0 * k_chop_tiles[at] / k_chop_size; };
    low = k_two_pi / (c == 0 ? static_cast<double>(k_chop_longest) : shortest(c - 1));
    high = k_two_pi / shortest(c);
}

} // namespace

namespace {

// The turns each stage steps by, stage after stage (1, 2, 4... of them: each stage reads straight on),
// and the sample each swaps with first, for one size: made once and kept.
struct Turns {
    u32 size = 0;
    std::vector<std::complex<float>> turn;
    std::vector<u32> swap_with;
};
Turns make_turns(u32 size) {
    Turns t;
    t.size = size;
    u32 bits = 0;
    while ((1U << bits) < size) ++bits;
    t.turn.resize(size);
    for (u32 half = 1; half < size; half *= 2) {
        for (u32 i = 0; i < half; ++i) {
            const double a = k_two_pi * i / (2.0 * half);
            t.turn[half + i] = {static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))};
        }
    }
    t.swap_with.resize(size);
    for (u32 i = 0; i < size; ++i) {
        u32 r = 0;
        for (u32 b = 0; b < bits; ++b) r |= ((i >> b) & 1U) << (bits - 1 - b);
        t.swap_with[i] = r;
    }
    return t;
}

} // namespace

void chop_transform(std::span<std::complex<float>> data, u32 size) {
    if (size < 2 || (size & (size - 1)) != 0 || data.size() < static_cast<usize>(size) * size) return;
    // (The chop's own size from a table made once; another size's made for the call.)
    static const Turns chops = make_turns(k_chop_size);
    Turns other;
    if (size != k_chop_size) other = make_turns(size);
    const std::vector<std::complex<float>>& turn = size == k_chop_size ? chops.turn : other.turn;
    const std::vector<u32>& swap_with = size == k_chop_size ? chops.swap_with : other.swap_with;
    const auto line = [&](std::complex<float>* at) {
        for (u32 i = 0; i < size; ++i) {
            if (swap_with[i] > i) std::swap(at[i], at[swap_with[i]]);
        }
        for (u32 half = 1; half < size; half *= 2) {
            const std::complex<float>* w = &turn[half];
            for (u32 start = 0; start < size; start += 2 * half) {
                std::complex<float>* lo = at + start;
                std::complex<float>* hi = lo + half;
                for (u32 n = 0; n < half; ++n) {
                    const float tr = hi[n].real() * w[n].real() - hi[n].imag() * w[n].imag();
                    const float ti = hi[n].real() * w[n].imag() + hi[n].imag() * w[n].real();
                    const float lr = lo[n].real();
                    const float li = lo[n].imag();
                    hi[n] = {lr - tr, li - ti};
                    lo[n] = {lr + tr, li + ti};
                }
            }
        }
    };
    // Rows, then columns as rows of the square turned over (a column's samples lie a row apart: slow to walk).
    const auto turn_over = [&] {
        for (u32 j = 0; j < size; ++j) {
            for (u32 i = j + 1; i < size; ++i) {
                std::swap(data[static_cast<usize>(j) * size + i], data[static_cast<usize>(i) * size + j]);
            }
        }
    };
    for (u32 row = 0; row < size; ++row) line(data.data() + static_cast<usize>(row) * size);
    turn_over();
    for (u32 row = 0; row < size; ++row) line(data.data() + static_cast<usize>(row) * size);
    turn_over();
}

Chop::Chop() {
    const usize count = static_cast<usize>(k_chop_size) * k_chop_size;
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        m_seed[c].resize(count);
        m_start[c].assign(count, {});
        m_turn[c].assign(count, 0.0f);
        m_work[c].assign(count, {});
        m_work2[c].assign(count, {});
        m_fields[c].move.assign(count * 4, 0.0f);
        m_fields[c].lean.assign(count * 4, 0.0f);
        m_fields[c].tile = k_chop_tiles[c];
        double low = 0.0;
        double high = 0.0;
        band(c, low, high);
        for (u32 j = 0; j < k_chop_size; ++j) {
            for (u32 i = 0; i < k_chop_size; ++i) {
                m_seed[c][static_cast<usize>(j) * k_chop_size + i] = bell(c, i, j);
                const double kx = wave_number(i, k_chop_tiles[c]);
                const double kz = wave_number(j, k_chop_tiles[c]);
                const double k = std::hypot(kx, kz);
                // Deep water: a wave of k radians a metre turns sqrt(g k) radians a second.
                m_turn[c][static_cast<usize>(j) * k_chop_size + i] =
                    k >= low && k < high ? static_cast<float>(std::sqrt(k_gravity * k)) : 0.0f;
                if (k >= low && k < high && i != k_chop_size / 2 && j != k_chop_size / 2) {
                    m_waves[c].push_back(static_cast<u32>(j * k_chop_size + i));
                }
            }
        }
    }
}

// Each wave's height at 0 seconds under the wind the chop stands at: its
// fixed random part times the root of half the spectrum's share for it.
void Chop::spectrum() {
    m_spectrum_x = m_wind_x;
    m_spectrum_z = m_wind_z;
    const double speed = std::min(std::hypot(static_cast<double>(m_wind_x), static_cast<double>(m_wind_z)),
                                  static_cast<double>(k_most_wind));
    m_fold = std::min(k_chop_fold_calm + k_chop_fold_wind * static_cast<float>(speed), k_chop_fold_most);
    double variance = 0.0;
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        std::fill(m_start[c].begin(), m_start[c].end(), std::complex<float>{});
        m_steep[c] = 0.0f;
        double steep = 0.0;
        if (!(speed > k_calm)) continue;
        const double wx = m_wind_x / std::hypot(static_cast<double>(m_wind_x), static_cast<double>(m_wind_z));
        const double wz = m_wind_z / std::hypot(static_cast<double>(m_wind_x), static_cast<double>(m_wind_z));
        // The spectrum's peak: 0.855 g / U radians a second.
        const double peak = 0.855 * k_gravity / speed;
        const double dk = k_two_pi / static_cast<double>(k_chop_tiles[c]);
        // A light wind's waves come up gently from the calm.
        const double grown = std::clamp((speed - k_calm) / 1.5, 0.0, 1.0);
        for (u32 j = 0; j < k_chop_size; ++j) {
            for (u32 i = 0; i < k_chop_size; ++i) {
                const usize at = static_cast<usize>(j) * k_chop_size + i;
                if (!(m_turn[c][at] > 0.0f)) continue;
                const double kx = wave_number(i, k_chop_tiles[c]);
                const double kz = wave_number(j, k_chop_tiles[c]);
                const double k = std::hypot(kx, kz);
                const double omega = m_turn[c][at];
                // S(omega) = alpha g^2 / omega^5 exp(-1.25 (peak / omega)^4), by wave number: times g / (2 omega).
                const double by_number = k_alpha * k_gravity * k_gravity / std::pow(omega, 5.0) *
                                         std::exp(-1.25 * std::pow(peak / omega, 4.0)) * k_gravity / (2.0 * omega);
                // Spread about the wind: cos squared ahead of it, the short waves partly every way.
                const double along = (kx * wx + kz * wz) / k;
                const double ahead = along > 0.0 ? (2.0 / std::numbers::pi) * along * along : 0.0;
                const double spread = (1.0 - k_wide) * ahead + k_wide / k_two_pi;
                const double share = by_number * spread / k * dk * dk * grown * grown;
                variance += share;
                steep += share * k * k;
                const float size = static_cast<float>(std::sqrt(share) * 0.5);
                m_start[c][at] = m_seed[c][at] * size;
            }
        }
        m_steep[c] = static_cast<float>(std::sqrt(steep));
    }
    m_rough = static_cast<float>(std::sqrt(variance));
}

void Chop::build(u32 c, double seconds, double passed) {
    const u32 n = k_chop_size;
    const float tile = k_chop_tiles[c];
    std::vector<std::complex<float>>& a = m_work[c];  // the height, and x's move as its imaginary part
    std::vector<std::complex<float>>& b = m_work2[c]; // z's move
    std::fill(a.begin(), a.end(), std::complex<float>{});
    std::fill(b.begin(), b.end(), std::complex<float>{});
    for (const u32 at : m_waves[c]) {
        const u32 i = at % n;
        const u32 j = at / n;
        const usize mirror = static_cast<usize>((n - j) % n) * n + (n - i) % n;
        const float turn = m_turn[c][at];
        // The phase in double (hours in, a float's would stumble), within one turn.
        const float phase = static_cast<float>(std::fmod(static_cast<double>(turn) * seconds, k_two_pi));
        const float co = std::cos(phase);
        const float si = std::sin(phase);
        // This wave running its way, and the one running the other way seen from here:
        // start(k) e^(-i w t) + conj(start(-k)) e^(+i w t).
        const std::complex<float> s = m_start[c][at];
        const std::complex<float> m = std::conj(m_start[c][mirror]);
        const std::complex<float> h{s.real() * co + s.imag() * si + m.real() * co - m.imag() * si,
                                    s.imag() * co - s.real() * si + m.imag() * co + m.real() * si};
        const float kx = static_cast<float>(wave_number(i, tile));
        const float kz = static_cast<float>(wave_number(j, tile));
        const float k = std::sqrt(kx * kx + kz * kz);
        // The water moves toward the crests: i k / |k| h (for h = A cos kx: -A sin kx).
        const std::complex<float> ih{-h.imag(), h.real()};
        const std::complex<float> dx = ih * (k_chop_pinch * kx / k);
        const std::complex<float> dz = ih * (k_chop_pinch * kz / k);
        // h + i dx: both come out real, so one transform carries the two.
        a[at] = {h.real() - dx.imag(), h.imag() + dx.real()};
        b[at] = dz;
    }
    chop_transform(a, n);
    chop_transform(b, n);
    ChopField& f = m_fields[c];
    const float per = static_cast<float>(n) / (2.0f * tile); // central differences: 1 / (2 samples)
    const float fade = static_cast<float>(std::exp(-std::clamp(passed, 0.0, 60.0) / k_chop_foam_life));
    const float steep = m_steep[c];
    float most = 0.0f;
    // (The longest waves break, the next a little less readily, ripples not at all.)
    const float fold = c == 0 ? m_fold : c == 1 ? m_fold - 0.03f : -1.0f;
    for (u32 j = 0; j < n; ++j) {
        const u32 j0 = (j + n - 1) % n;
        const u32 j1 = (j + 1) % n;
        for (u32 i = 0; i < n; ++i) {
            const u32 i0 = (i + n - 1) % n;
            const u32 i1 = (i + 1) % n;
            const usize at = static_cast<usize>(j) * n + i;
            const usize west = static_cast<usize>(j) * n + i0;
            const usize east = static_cast<usize>(j) * n + i1;
            const usize south = static_cast<usize>(j0) * n + i;
            const usize north = static_cast<usize>(j1) * n + i;
            float* move = &f.move[at * 4];
            float* lean = &f.lean[at * 4];
            move[0] = a[at].imag();
            move[1] = a[at].real();
            move[2] = b[at].real();
            const float xx = (a[east].imag() - a[west].imag()) * per;
            const float zz = (b[north].real() - b[south].real()) * per;
            const float xz = (a[north].imag() - a[south].imag()) * per;
            // The share of its still area the surface here is drawn together to: under the fold it breaks,
            // and the foam it leaves lies where it was laid, fading.
            const float area = (1.0f + xx) * (1.0f + zz) - xz * xz;
            const float laid = std::clamp((fold - area) / k_chop_fold_soft, 0.0f, 1.0f);
            move[3] = std::max(move[3] * fade, laid);
            most = std::max(most, move[3]);
            lean[0] = (a[east].real() - a[west].real()) * per;
            lean[1] = (a[north].real() - a[south].real()) * per;
            lean[2] = xx + zz;
            lean[3] = steep;
        }
    }
    m_foam[c] = most;
}

// The wind eased on to `seconds` and the spectrum made for it: false when there is nothing new to build.
bool Chop::ready(const Vec3& velocity, double seconds, double& passed) {
    passed = 0.0;
    if (!std::isfinite(velocity.x) || !std::isfinite(velocity.z) || !std::isfinite(seconds)) return false;
    if (m_started && seconds == m_seconds) return false;
    if (!m_started) {
        m_started = true;
        m_wind_x = velocity.x;
        m_wind_z = velocity.z;
        spectrum();
    } else {
        // (The wind eases and foam fades whichever way the clock went.)
        const double dt = std::clamp(std::fabs(seconds - m_seconds), 0.0, 60.0);
        passed = dt;
        const float ease = static_cast<float>(1.0 - std::exp(-dt * 3.0 / k_chop_ease));
        m_wind_x += (velocity.x - m_wind_x) * ease;
        m_wind_z += (velocity.z - m_wind_z) * ease;
        const float off = std::hypot(m_wind_x - m_spectrum_x, m_wind_z - m_spectrum_z);
        if (off > std::max(0.02f, k_respectrum * std::hypot(m_spectrum_x, m_spectrum_z))) spectrum();
    }
    m_seconds = seconds;
    ++m_version;
    return true;
}

void Chop::update(const Vec3& velocity, double seconds) {
    double passed = 0.0;
    if (!ready(velocity, seconds, passed)) return;
    for (u32 c = 0; c < k_chop_cascades; ++c) build(c, seconds, passed);
}

void Chop::begin(const Vec3& velocity, double seconds, JobSystem& jobs) {
    double passed = 0.0;
    if (!ready(velocity, seconds, passed)) return;
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        jobs.submit(m_making, [this, c, seconds, passed] { build(c, seconds, passed); });
    }
}

void Chop::finish(JobSystem& jobs) { jobs.wait(m_making); }

float Chop::height(double x, double z) const {
    if (!std::isfinite(x) || !std::isfinite(z)) return 0.0f;
    float sum = 0.0f;
    for (u32 c = 0; c < k_chop_cascades; ++c) {
        const double tile = k_chop_tiles[c];
        const double u = (x / tile - std::floor(x / tile)) * k_chop_size;
        const double v = (z / tile - std::floor(z / tile)) * k_chop_size;
        const u32 i0 = static_cast<u32>(u) % k_chop_size;
        const u32 j0 = static_cast<u32>(v) % k_chop_size;
        const u32 i1 = (i0 + 1) % k_chop_size;
        const u32 j1 = (j0 + 1) % k_chop_size;
        const float fu = static_cast<float>(u - std::floor(u));
        const float fv = static_cast<float>(v - std::floor(v));
        const auto h = [&](u32 i, u32 j) { return m_fields[c].move[(static_cast<usize>(j) * k_chop_size + i) * 4 + 1]; };
        sum += (h(i0, j0) * (1.0f - fu) + h(i1, j0) * fu) * (1.0f - fv) + (h(i0, j1) * (1.0f - fu) + h(i1, j1) * fu) * fv;
    }
    return sum;
}

std::array<ChopField, k_ripple_fields> chop_ripples() {
    Chop along, across;
    along.update({k_ripple_wind, 0.0f, 0.0f}, 0.0);
    across.update({0.0f, 0.0f, k_ripple_wind}, 0.0);
    // (Eased in from a calm: asked again a minute on, the wind has all but arrived.)
    along.update({k_ripple_wind, 0.0f, 0.0f}, 60.0);
    across.update({0.0f, 0.0f, k_ripple_wind}, 77.0);
    std::array<ChopField, k_ripple_fields> out;
    for (u32 r = 0; r < k_ripple_fields; ++r) {
        const ChopField& a = along.field(r + 1);
        const ChopField& b = across.field(r + 1);
        ChopField& f = out[r];
        f.tile = a.tile;
        f.lean.assign(a.lean.size(), 0.0f);
        double squares = 0.0;
        for (usize i = 0; i < f.lean.size(); i += 4) {
            f.lean[i] = a.lean[i] + b.lean[i];
            f.lean[i + 1] = a.lean[i + 1] + b.lean[i + 1];
            squares += static_cast<double>(f.lean[i]) * f.lean[i] + static_cast<double>(f.lean[i + 1]) * f.lean[i + 1];
        }
        const float steep = static_cast<float>(std::sqrt(squares / static_cast<double>(f.lean.size() / 4)));
        for (usize i = 3; i < f.lean.size(); i += 4) f.lean[i] = steep;
    }
    return out;
}

} // namespace giant::world
