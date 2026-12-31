// Made sounds and WAV files.
#include "giant/audio/sounds.h"

#include "giant/core/math.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace giant::audio {

namespace {

// Small deterministic noise, -1 to 1.
struct Noise {
    u32 state;
    explicit Noise(u32 seed) : state((seed * 747796405u + 2891336453u) | 1u) {} // never 0 (xorshift stays there)
    float next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state) / 2147483648.0f - 1.0f;
    }
};

void normalize(Sound& s, float peak) {
    float m = 0.0f;
    for (float x : s.samples) m = std::max(m, std::fabs(x));
    if (m > 0.0f)
        for (float& x : s.samples) x *= peak / m;
}

// Made `n` samples long with `fade` more, whose end is cross-faded (equal
// power) into its start: played round and round, no seam. Then set to
// `rms` (and no peak past 0.95).
Sound looped(std::vector<float> made, usize n, usize fade, float rms) {
    Sound s;
    s.samples.assign(made.begin(), made.begin() + static_cast<std::ptrdiff_t>(n));
    for (usize i = 0; i < fade; ++i) {
        const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(fade);
        s.samples[i] = s.samples[i] * std::sin(t * k_pi * 0.5f) + made[n + i] * std::cos(t * k_pi * 0.5f);
    }
    double sum = 0.0;
    for (const float x : s.samples) sum += static_cast<double>(x) * x;
    const float now = static_cast<float>(std::sqrt(sum / static_cast<double>(std::max<usize>(n, 1))));
    if (now > 0.0f)
        for (float& x : s.samples) x *= rms / now;
    float peak = 0.0f;
    for (const float x : s.samples) peak = std::max(peak, std::fabs(x));
    if (peak > 0.95f)
        for (float& x : s.samples) x *= 0.95f / peak;
    return s;
}

// A one-pole lowpass's coefficient at `hz`.
float pole(float hz) { return 1.0f - std::exp(-2.0f * k_pi * hz / static_cast<float>(k_sample_rate)); }

u32 read_u32(std::span<const u8> b, usize at) {
    return static_cast<u32>(b[at]) | static_cast<u32>(b[at + 1]) << 8 | static_cast<u32>(b[at + 2]) << 16 |
           static_cast<u32>(b[at + 3]) << 24;
}
u16 read_u16(std::span<const u8> b, usize at) { return static_cast<u16>(b[at] | b[at + 1] << 8); }
void put_u32(std::vector<u8>& b, u32 v) {
    for (int k = 0; k < 4; ++k) b.push_back(static_cast<u8>(v >> (8 * k)));
}
void put_u16(std::vector<u8>& b, u16 v) {
    b.push_back(static_cast<u8>(v));
    b.push_back(static_cast<u8>(v >> 8));
}

constexpr usize k_max_wav_frames = static_cast<usize>(k_sample_rate) * 600; // ten minutes

} // namespace

Sound synth_gunshot(u32 seed) {
    Sound s;
    const usize n = k_sample_rate * 6 / 10; // 0.6 s
    s.samples.resize(n);
    Noise noise(seed);
    float low = 0.0f, band = 0.0f;
    for (usize i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / k_sample_rate;
        // The blast: noise, its highs fading faster than its body.
        const float w = noise.next();
        low += 0.25f * (w - low);
        band += 0.6f * (w - band);
        const float blast = band * std::exp(-t / 0.012f) + low * 1.6f * std::exp(-t / 0.08f);
        // The thump: a falling low sine.
        const float thump = std::sin(2.0f * k_pi * (70.0f * t - 40.0f * t * t)) * std::exp(-t / 0.06f) * 0.8f;
        // The edge: the first half millisecond.
        const float edge = t < 0.0005f ? 1.0f - t / 0.0005f : 0.0f;
        s.samples[i] = blast + thump + edge * 2.0f;
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_crack() {
    Sound s;
    const usize n = k_sample_rate / 50; // 20 ms with its ring
    s.samples.assign(n, 0.0f);
    const usize wave = std::max<usize>(k_sample_rate / 2000, 4); // 0.5 ms
    for (usize i = 0; i <= wave && i < n; ++i) s.samples[i] = 1.0f - 2.0f * static_cast<float>(i) / wave;
    // A short ring after it (the ear and the ground), so it is heard as more than a tick.
    for (usize i = wave + 1; i < n; ++i) {
        const float t = static_cast<float>(i - wave) / k_sample_rate;
        s.samples[i] = 0.15f * std::sin(2.0f * k_pi * 3000.0f * t) * std::exp(-t / 0.003f);
    }
    return s;
}

Sound synth_impact(u32 seed) {
    Sound s;
    const usize n = k_sample_rate / 25; // 40 ms
    s.samples.resize(n);
    Noise noise(seed);
    float low = 0.0f;
    for (usize i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / k_sample_rate;
        low += 0.35f * (noise.next() - low);
        s.samples[i] = (low * 1.5f + std::sin(2.0f * k_pi * 180.0f * t) * 0.6f) * std::exp(-t / 0.008f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_footfall(u32 seed) {
    Sound s;
    const usize n = k_sample_rate * 7 / 20; // 0.35 s
    s.samples.resize(n);
    Noise noise(seed);
    float slap = 0.0f, grit = 0.0f, grit_low = 0.0f, crunch = 0.0f, crunch_low = 0.0f;
    const float a_slap = pole(2500.0f), a_grit = pole(6000.0f), a_grit_low = pole(1200.0f);
    const float a_crunch = pole(900.0f), a_crunch_low = pole(250.0f);
    float phase = 0.0f;
    for (usize i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        // The weight landing: a tone falling from 170 Hz to 75 Hz with its octave over it (so that
        // slowed to 0.4, a giant's, it is still at 30 to 140 Hz: heard, not only felt), in over
        // 4 ms, dying in a tenth of a second.
        const float hz = 75.0f + 95.0f * std::exp(-t / 0.03f);
        phase += 2.0f * k_pi * hz / static_cast<float>(k_sample_rate);
        const float thud = (std::sin(phase) + 0.6f * std::sin(2.0f * phase)) * std::min(t / 0.004f, 1.0f) * std::exp(-t / 0.09f);
        // The sole's slap (dull noise, gone in 20 ms), the ground giving under it (a band of noise at
        // 250 to 900 Hz, a tenth of a second) and the grit settling after (thin noise, a quarter second).
        const float x = noise.next();
        slap += a_slap * (x - slap);
        crunch += a_crunch * (x - crunch);
        crunch_low += a_crunch_low * (x - crunch_low);
        grit += a_grit * (x - grit);
        grit_low += a_grit_low * (x - grit_low);
        const float fade = std::min({t / 0.001f, (0.35f - t) / 0.02f, 1.0f}); // (from nothing, to nothing at its end)
        s.samples[i] = (thud * 0.8f + slap * 0.9f * std::exp(-t / 0.012f) + (crunch - crunch_low) * 1.6f * std::exp(-t / 0.06f) +
                        (grit - grit_low) * 0.3f * std::exp(-t / 0.07f)) * fade;
    }
    normalize(s, 1.0f);
    return s;
}

namespace {

// In over `in` seconds, out over the last `out` of `whole`: no click at either end.
float faded(float t, float whole, float in, float out) { return std::clamp(std::min(t / in, (whole - t) / out), 0.0f, 1.0f); }

// Many small things heard one by one after a break (bits knocking down, shards ringing): each a
// decaying tone with a click of noise, coming ever more seldom.
struct Bits {
    struct Bit {
        float start = -1.0f, pitch = 0.0f, level = 0.0f, dies = 0.01f, phase = 0.0f;
    };
    std::array<Bit, 12> bits{};
    usize at = 0;
    float next = 0.0f;
    Noise when;
    explicit Bits(u32 seed, float first) : next(first), when(seed) {}
    float unit() { return when.next() * 0.5f + 0.5f; }
    // `gap`: seconds between them at first; `thins`: how much longer each second makes it.
    float step(float t, float last, float gap, float thins, float low, float high, float dies, float noise) {
        while (t >= next && next < last) {
            Bit& b = bits[at];
            at = (at + 1) % bits.size();
            const float u = unit();
            b = {next, low * std::pow(high / low, u), (0.3f + 0.7f * unit()) * std::exp(-1.5f * next / last), dies * (1.4f - 0.8f * u), 0.0f};
            next += gap * (0.3f + 1.4f * unit()) * (1.0f + thins * next);
        }
        float sum = 0.0f;
        for (Bit& b : bits) {
            const float age = t - b.start;
            if (b.start < 0.0f || age > 7.0f * b.dies) continue;
            b.phase += 2.0f * k_pi * b.pitch / static_cast<float>(k_sample_rate);
            sum += b.level * std::exp(-age / b.dies) * std::min(age / 0.0004f, 1.0f) * (std::sin(b.phase) + 0.6f * std::exp(-age / 0.0015f) * noise);
        }
        return sum;
    }
};

} // namespace

Sound synth_crumble(u32 seed) {
    Sound s;
    constexpr float whole = 1.1f;
    s.samples.resize(static_cast<usize>(whole * k_sample_rate));
    Noise noise(seed);
    Bits bits(seed * 31u + 1u, 0.05f);
    float dull = 0.0f, low = 0.0f, grit = 0.0f, phase = 0.0f;
    const float a_dull = pole(1400.0f), a_low = pole(220.0f), a_grit = pole(5000.0f);
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        const float x = noise.next();
        dull += a_dull * (x - dull);
        low += a_low * (dull - low);
        grit += a_grit * (x - grit);
        phase += 2.0f * k_pi * (62.0f + 70.0f * std::exp(-t / 0.04f)) / static_cast<float>(k_sample_rate);
        const float crack = (grit - 0.4f * dull) * std::exp(-t / 0.012f);
        const float jolt = std::sin(phase) * std::exp(-t / 0.11f) * std::min(t / 0.003f, 1.0f);
        const float grinding = (dull - low) * 1.5f * std::exp(-t / 0.22f) + (grit - dull) * 0.18f * std::exp(-t / 0.35f);
        s.samples[i] = (crack + 0.7f * jolt + 0.8f * grinding + 0.45f * bits.step(t, 0.95f, 0.012f, 4.0f, 350.0f, 1900.0f, 0.009f, x)) *
                       faded(t, whole, 0.0008f, 0.08f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_snap(u32 seed) {
    Sound s;
    constexpr float whole = 0.6f;
    s.samples.resize(static_cast<usize>(whole * k_sample_rate));
    Noise noise(seed);
    Bits fibres(seed * 31u + 1u, 0.012f);
    float bright = 0.0f, dull = 0.0f, body = 0.0f;
    const float a_bright = pole(7000.0f), a_dull = pole(900.0f);
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        const float x = noise.next();
        bright += a_bright * (x - bright);
        dull += a_dull * (x - dull);
        body += 2.0f * k_pi * (240.0f + 160.0f * std::exp(-t / 0.02f)) / static_cast<float>(k_sample_rate);
        const float crack = (bright - dull) * std::exp(-t / 0.006f) * 1.4f;
        const float wood = (std::sin(body) + 0.5f * std::sin(2.7f * body)) * std::exp(-t / 0.028f);
        s.samples[i] = (crack + 0.7f * wood + 0.5f * fibres.step(t, 0.45f, 0.006f, 14.0f, 700.0f, 3200.0f, 0.0035f, x)) *
                       faded(t, whole, 0.0005f, 0.06f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_shatter(u32 seed) {
    Sound s;
    constexpr float whole = 1.2f;
    s.samples.resize(static_cast<usize>(whole * k_sample_rate));
    Noise noise(seed);
    Bits shards(seed * 31u + 1u, 0.004f), small(seed * 37u + 3u, 0.05f);
    float low = 0.0f;
    const float a_low = pole(2500.0f);
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        const float x = noise.next();
        low += a_low * (x - low);
        const float burst = (x - low) * (std::exp(-t / 0.018f) + 0.25f * std::exp(-t / 0.12f));
        s.samples[i] = (0.8f * burst + 0.55f * shards.step(t, 0.9f, 0.007f, 6.0f, 2200.0f, 7500.0f, 0.03f, x) +
                        0.35f * small.step(t, 1.05f, 0.011f, 3.0f, 4000.0f, 11000.0f, 0.014f, x)) *
                       faded(t, whole, 0.0005f, 0.1f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_clang(u32 seed) {
    Sound s;
    constexpr float whole = 1.4f;
    s.samples.resize(static_cast<usize>(whole * k_sample_rate));
    Noise noise(seed);
    // A plate's partials: in no simple ratio, the high ones gone first.
    constexpr std::array<float, 7> ratio{1.0f, 1.58f, 2.24f, 2.92f, 4.17f, 5.43f, 7.31f};
    std::array<float, 7> phase{};
    float buzz = 0.0f;
    const float a_buzz = pole(3500.0f);
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        const float x = noise.next();
        buzz += a_buzz * (x - buzz);
        float ring = 0.0f;
        for (usize k = 0; k < ratio.size(); ++k) {
            const float n = static_cast<float>(k);
            phase[k] += 2.0f * k_pi * 210.0f * ratio[k] * (1.0f + 0.006f * std::sin(2.0f * k_pi * (3.0f + n) * t)) / static_cast<float>(k_sample_rate);
            ring += std::sin(phase[k]) * std::exp(-t * (3.0f + 2.2f * n)) / (1.0f + 0.35f * n);
        }
        const float rasp = 0.35f * ring * std::sin(2.0f * k_pi * 47.0f * t) * std::exp(-t / 0.12f);
        s.samples[i] = (0.6f * ring + rasp + buzz * 1.2f * std::exp(-t / 0.01f)) * faded(t, whole, 0.0008f, 0.15f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_thud(u32 seed) {
    Sound s;
    constexpr float whole = 0.9f;
    s.samples.resize(static_cast<usize>(whole * k_sample_rate));
    Noise noise(seed);
    Bits bits(seed * 31u + 1u, 0.03f);
    float dull = 0.0f, low = 0.0f, phase = 0.0f;
    const float a_dull = pole(700.0f), a_low = pole(120.0f);
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        const float x = noise.next();
        dull += a_dull * (x - dull);
        low += a_low * (dull - low);
        phase += 2.0f * k_pi * (52.0f + 85.0f * std::exp(-t / 0.035f)) / static_cast<float>(k_sample_rate);
        const float boom = (std::sin(phase) + 0.35f * std::sin(2.0f * phase)) * std::exp(-t / 0.13f) * std::min(t / 0.002f, 1.0f);
        const float slap = (dull - low) * 2.2f * (std::exp(-t / 0.018f) + 0.3f * std::exp(-t / 0.16f));
        s.samples[i] = (boom + 0.7f * slap + 0.16f * bits.step(t, 0.6f, 0.03f, 5.0f, 300.0f, 1300.0f, 0.008f, x)) * faded(t, whole, 0.0008f, 0.12f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_swing(u32 seed) {
    Sound s;
    constexpr float whole = 0.45f;
    s.samples.resize(static_cast<usize>(whole * k_sample_rate));
    Noise noise(seed);
    float high = 0.0f, soft = 0.0f, softer = 0.0f, low = 0.0f;
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        // (Fastest two thirds through: there it is loudest and highest.)
        const float fast = std::sin(k_pi * std::pow(t / whole, 1.5f));
        const float x = noise.next();
        const float top = pole(350.0f + 1100.0f * fast * fast);
        high += top * (x - high); // (three poles: air, not hiss)
        soft += top * (high - soft);
        softer += top * (soft - softer);
        low += pole(120.0f + 250.0f * fast) * (softer - low);
        s.samples[i] = (softer - low) * fast * fast * faded(t, whole, 0.03f, 0.08f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_explosion(u32 seed) {
    Sound s;
    constexpr float whole = 2.4f;
    s.samples.resize(static_cast<usize>(whole * k_sample_rate));
    Noise noise(seed);
    Bits bits(seed * 31u + 1u, 0.35f);
    float bright = 0.0f, dull = 0.0f, low = 0.0f, deep = 0.0f, phase = 0.0f;
    const float a_bright = pole(6000.0f), a_dull = pole(900.0f), a_low = pole(180.0f), a_deep = pole(25.0f);
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        const float x = noise.next();
        bright += a_bright * (x - bright);
        dull += a_dull * (x - dull);
        low += a_low * (dull - low);
        deep += a_deep * (low - deep);
        phase += 2.0f * k_pi * (34.0f + 60.0f * std::exp(-t / 0.08f)) / static_cast<float>(k_sample_rate);
        const float edge = bright * 1.3f * std::exp(-t / 0.02f);
        const float roar = (dull - low) * 2.2f * std::exp(-t / 0.16f) + (low - deep) * 5.5f * std::exp(-t / 0.55f);
        const float thump = std::sin(phase) * std::exp(-t / 0.28f) * std::min(t / 0.003f, 1.0f) * 1.2f;
        s.samples[i] = std::tanh(1.4f * (edge + roar + thump)) * faded(t, whole, 0.0005f, 0.5f) +
                       0.05f * bits.step(t, 1.9f, 0.03f, 1.0f, 300.0f, 1600.0f, 0.009f, x) * faded(t, whole, 0.0005f, 0.3f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_creak(u32 seed) {
    Sound s;
    constexpr float whole = 1.0f;
    s.samples.resize(static_cast<usize>(whole * k_sample_rate));
    Noise noise(seed);
    // Stick and slip: clicks some 35 to 90 a second, each ringing what creaks at two pitches.
    float next = 0.02f, since = 1.0f, level = 0.0f, a = 0.0f, b = 0.0f;
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        since += 1.0f / static_cast<float>(k_sample_rate);
        if (t >= next) {
            since = 0.0f;
            level = 0.6f + 0.4f * noise.next();
            next += (1.0f + 0.35f * noise.next()) / (35.0f + 55.0f * std::sin(k_pi * std::min(t / whole, 1.0f)));
        }
        const float bend = 1.0f + 0.35f * t;
        a += 2.0f * k_pi * 310.0f * bend / static_cast<float>(k_sample_rate);
        b += 2.0f * k_pi * 745.0f * bend / static_cast<float>(k_sample_rate);
        const float ring = (std::sin(a) + 0.6f * std::sin(b)) * std::exp(-since / 0.007f) * std::min(since / 0.0005f, 1.0f);
        s.samples[i] = ring * level * std::sin(k_pi * std::min(t / whole, 1.0f)) * faded(t, whole, 0.02f, 0.1f);
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_splash(u32 seed) {
    Sound s;
    s.samples.resize(k_sample_rate * 6 / 5); // 1.2 s
    Noise noise(seed);
    Noise when(seed * 29u + 5u);
    float lo = 0.0f, hi = 0.0f, spray_lo = 0.0f;
    const float a_lo = pole(300.0f), a_hi = pole(8000.0f), a_spray = pole(1500.0f);
    // Bubbles: each a rising tone from silence (2 ms in), ringing down, gone smoothly by 50 ms; a few at once.
    struct Bubble {
        float start = -1.0f, pitch = 0.0f, phase = 0.0f;
    };
    std::array<Bubble, 4> bubbles{};
    usize next_bubble = 0;
    double next = 0.06;
    float thump = 0.0f;
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        const float x = noise.next();
        hi += a_hi * (x - hi);
        lo += a_lo * (hi - lo);
        spray_lo += a_spray * (hi - spray_lo);
        // The slap: broad noise, in over 3 ms, gone in about 60 ms.
        const float slap = (hi - 0.5f * lo) * std::min(t / 0.003f, 1.0f) * std::exp(-t / 0.06f);
        // The spray falling back: brighter noise, rising to 0.1 s, falling over 0.35 s.
        const float spray = (hi - spray_lo) * (t / 0.1f) * std::exp(1.0f - t / 0.1f) * std::exp(-t / 0.35f) * 1.8f;
        // The hole closing: a low thump at 60 ms (120 Hz falling to 70).
        const float since = t - 0.06f;
        if (since > 0.0f) thump += 2.0f * k_pi * (120.0f - 50.0f * std::min(since / 0.2f, 1.0f)) / k_sample_rate;
        const float low = since > 0.0f ? std::sin(thump) * std::min(since / 0.004f, 1.0f) * std::exp(-since / 0.09f) : 0.0f;
        // Bubbles: many at first, fewer later, none started after 0.9 s.
        if (static_cast<double>(t) >= next && t < 0.9f) {
            Bubble& b = bubbles[next_bubble];
            next_bubble = (next_bubble + 1) % bubbles.size();
            b.start = t;
            b.pitch = 400.0f + 1100.0f * (when.next() * 0.5f + 0.5f);
            b.phase = 0.0f;
            next += (0.015 + 0.06 * (when.next() * 0.5 + 0.5)) * (1.0 + 4.0 * static_cast<double>(t));
        }
        float bubble = 0.0f;
        for (Bubble& b : bubbles) {
            const float age = t - b.start;
            if (b.start < 0.0f || age >= 0.05f) continue;
            b.phase += 2.0f * k_pi * b.pitch * (1.0f + age * 15.0f) / static_cast<float>(k_sample_rate);
            const float shape = std::min(age / 0.002f, 1.0f) * std::exp(-age / 0.012f) * (1.0f - age / 0.05f);
            bubble += std::sin(b.phase) * shape * std::exp(-t / 0.5f);
        }
        s.samples[i] = slap * 1.2f + spray + low * 0.9f + bubble * 0.6f;
    }
    // The end let down to silence (no cut).
    const usize tail = k_sample_rate / 10;
    for (usize k = 0; k < tail; ++k) s.samples[s.samples.size() - 1 - k] *= static_cast<float>(k) / tail;
    normalize(s, 1.0f);
    return s;
}

Sound synth_plop(u32 seed) {
    Sound s;
    s.samples.resize(k_sample_rate / 4);
    Noise noise(seed);
    float hi = 0.0f, phase = 0.0f;
    const float a_hi = pole(6000.0f);
    const float pitch = 700.0f + 200.0f * noise.next();
    for (usize i = 0; i < s.samples.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        hi += a_hi * (noise.next() - hi);
        const float click = hi * std::min(t / 0.001f, 1.0f) * std::exp(-t / 0.004f);
        // The bubble: from 15 ms, rising an octave as it rings down.
        const float age = t - 0.015f;
        float bubble = 0.0f;
        if (age > 0.0f) {
            phase += 2.0f * k_pi * pitch * (1.0f + std::min(age / 0.06f, 1.0f)) / static_cast<float>(k_sample_rate);
            bubble = std::sin(phase) * std::min(age / 0.002f, 1.0f) * std::exp(-age / 0.05f);
        }
        s.samples[i] = click * 0.5f + bubble;
    }
    const usize tail = k_sample_rate / 20; // (let down to silence: no cut)
    for (usize k = 0; k < tail; ++k) s.samples[s.samples.size() - 1 - k] *= static_cast<float>(k) / tail;
    normalize(s, 1.0f);
    return s;
}

Sound make_loop(std::vector<float> made, usize n, usize fade, float rms) {
    n = std::min(n, made.size());
    fade = std::min({fade, made.size() - n, n});
    return looped(std::move(made), n, fade, std::isfinite(rms) ? std::max(rms, 0.0f) : 0.0f);
}

Sound synth_lapping(u32 seed) {
    // 8 s: a wavelet washing in every 0.7 to 1.9 s (a swell of dull noise,
    // in over 80 ms, back over about half a second, with a splash of
    // brighter noise at its top), over a low murmur.
    const usize n = k_sample_rate * 8, fade = k_sample_rate / 2;
    std::vector<float> out(n + fade, 0.0f);
    Noise noise(seed);
    Noise when(seed * 31u + 7u);
    float low = 0.0f, mid = 0.0f, murmur = 0.0f;
    const float a_low = pole(500.0f), a_mid = pole(2500.0f), a_murmur = pole(150.0f);
    double next = 0.2;
    double start = -10.0;
    float strength = 0.0f;
    for (usize i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / k_sample_rate;
        if (t >= next) {
            start = next;
            strength = 0.6f + 0.4f * (when.next() * 0.5f + 0.5f);
            next += 0.7 + 1.2 * (when.next() * 0.5 + 0.5);
        }
        const float x = noise.next();
        low += a_low * (x - low);
        mid += a_mid * (x - mid);
        murmur += a_murmur * (x - murmur);
        const float age = static_cast<float>(t - start);
        const float wash = age < 0.08f ? age / 0.08f : std::exp(-(age - 0.08f) / 0.25f);
        const float top = age > 0.05f && age < 0.25f ? std::sin((age - 0.05f) / 0.2f * k_pi) : 0.0f;
        out[i] = strength * (wash * low * 2.0f + top * mid * 0.6f) + murmur * 1.5f;
    }
    return looped(std::move(out), n, fade, 0.12f);
}

Sound synth_river(u32 seed) {
    // 6 s: rushing water (noise from 200 Hz to 6 kHz, its level wandering a
    // little) and bubbles (short rising tones, 300 to 1200 Hz, a few a second).
    const usize n = k_sample_rate * 6, fade = k_sample_rate / 2;
    std::vector<float> out(n + fade, 0.0f);
    Noise noise(seed);
    Noise when(seed * 17u + 3u);
    float lo = 0.0f, hi = 0.0f, drift = 0.0f;
    const float a_lo = pole(200.0f), a_hi = pole(6000.0f), a_drift = pole(1.5f);
    double next = 0.05, start = -10.0;
    float pitch = 600.0f, phase = 0.0f;
    for (usize i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / k_sample_rate;
        const float x = noise.next();
        hi += a_hi * (x - hi);
        lo += a_lo * (hi - lo);
        drift += a_drift * (noise.next() - drift);
        if (t >= next) {
            start = next;
            pitch = 300.0f + 900.0f * (when.next() * 0.5f + 0.5f);
            next += 0.05 + 0.3 * (when.next() * 0.5 + 0.5);
        }
        const float age = static_cast<float>(t - start);
        float bubble = 0.0f;
        if (age < 0.03f) {
            phase += 2.0f * k_pi * pitch * (1.0f + age * 20.0f) / static_cast<float>(k_sample_rate);
            bubble = std::sin(phase) * std::exp(-age / 0.008f);
        }
        out[i] = (hi - lo) * (1.0f + drift * 3.0f) + bubble * 0.15f;
    }
    return looped(std::move(out), n, fade, 0.12f);
}

Sound synth_fire(u32 seed) {
    // 7 s: a low roar (noise from 60 to 500 Hz, surging) and crackles (bursts of bright noise a few
    // milliseconds long, some 14 a second, uneven, now and then a loud pop).
    const usize n = k_sample_rate * 7, fade = k_sample_rate / 2;
    std::vector<float> out(n + fade, 0.0f);
    Noise noise(seed);
    Noise when(seed * 23u + 7u);
    float lo = 0.0f, mid = 0.0f, drift = 0.0f, tick_lo = 0.0f;
    const float a_lo = pole(60.0f), a_mid = pole(500.0f), a_drift = pole(1.2f), a_tick = pole(1800.0f);
    double next = 0.02, start = -10.0;
    float loud = 0.0f, dies = 0.004f;
    for (usize i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / k_sample_rate;
        const float x = noise.next();
        mid += a_mid * (x - mid);
        lo += a_lo * (mid - lo);
        drift += a_drift * (noise.next() - drift);
        tick_lo += a_tick * (x - tick_lo);
        if (t >= next) {
            start = next;
            const float r = when.next() * 0.5f + 0.5f;
            loud = 0.15f + 0.85f * r * r * r;
            dies = 0.0015f + 0.005f * (when.next() * 0.5f + 0.5f);
            next += 0.005 + 0.13 * static_cast<double>(when.next() * 0.5f + 0.5f);
        }
        const float age = static_cast<float>(t - start);
        const float crackle = age < 0.05f ? (x - tick_lo) * std::exp(-age / dies) * loud : 0.0f;
        out[i] = (mid - lo) * (1.0f + std::clamp(drift * 12.0f, -0.7f, 1.5f)) + crackle * 0.6f;
    }
    return looped(std::move(out), n, fade, 0.12f);
}

Sound synth_rain(u32 seed) {
    // 8 s: the hiss of the many drops landing all round (noise from 1.5 to
    // 9 kHz, steady: rain has no rhythm) and the nearer ones one by one (a
    // tick of bright noise a few milliseconds long, some 45 a second, as chance spaces them, each
    // its own loudness, well over the hiss: without them it is static).
    const usize n = k_sample_rate * 8, fade = k_sample_rate / 2;
    std::vector<float> out(n + fade, 0.0f);
    Noise noise(seed);
    Noise when(seed * 29u + 11u);
    float lo = 0.0f, hi = 0.0f, tick_lo = 0.0f;
    const float a_lo = pole(1500.0f), a_hi = pole(9000.0f), a_tick = pole(3000.0f);
    double next = 0.0, start = -1.0;
    float loud = 0.0f;
    for (usize i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / k_sample_rate;
        const float x = noise.next();
        hi += a_hi * (x - hi);
        lo += a_lo * (hi - lo);
        if (t >= next) {
            start = next;
            const float u = when.next() * 0.5f + 0.5f;
            loud = 0.3f + 0.4f * u * u; // (most faint, a few near; none so loud it sets the whole loop's level)
            // (Gaps as chance has them, some 45 a second: many close together, now and then a pause; evenly spaced they flutter.)
            const double chance = std::clamp(static_cast<double>(when.next()) * 0.5 + 0.5, 1e-4, 1.0);
            next += std::clamp(-std::log(chance) * 0.022, 0.003, 0.12);
        }
        const float age = static_cast<float>(t - start);
        const float y = noise.next();
        tick_lo += a_tick * (y - tick_lo);
        const float tick = age < 0.004f ? (y - tick_lo) * std::exp(-age / 0.0012f) * loud : 0.0f;
        out[i] = (hi - lo) * 0.6f + tick * 2.2f;
    }
    return looped(std::move(out), n, fade, 0.12f);
}

Sound synth_rain_roof(u32 seed) {
    // 8 s: rain drumming on a roof over the listener (each drop a knock: a
    // damped tone from 250 to 900 Hz a hundredth of a second long, a hundred
    // or two a second) over the dull rush of the rest (noise, 200 Hz to 2.5 kHz).
    const usize n = k_sample_rate * 8, fade = k_sample_rate / 2;
    std::vector<float> out(n + fade, 0.0f);
    Noise noise(seed);
    Noise when(seed * 37u + 5u);
    float lo = 0.0f, hi = 0.0f;
    const float a_lo = pole(200.0f), a_hi = pole(2500.0f);
    // (A few knocks ring at once: each its own phase and pitch.)
    struct Knock {
        double start = -1.0;
        float pitch = 500.0f, phase = 0.0f, loud = 0.0f;
    };
    Knock knocks[4];
    usize turn = 0;
    double next = 0.0;
    for (usize i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / k_sample_rate;
        const float x = noise.next();
        hi += a_hi * (x - hi);
        lo += a_lo * (hi - lo);
        if (t >= next) {
            Knock& k = knocks[turn++ % 4];
            k.start = next;
            k.pitch = 250.0f + 650.0f * (when.next() * 0.5f + 0.5f);
            const float u = when.next() * 0.5f + 0.5f;
            k.loud = u * u;
            k.phase = 0.0f;
            next += 0.003 + 0.012 * (when.next() * 0.5 + 0.5);
        }
        float knock = 0.0f;
        for (Knock& k : knocks) {
            const float age = static_cast<float>(t - k.start);
            if (age >= 0.0f && age < 0.03f) {
                k.phase += 2.0f * k_pi * k.pitch / static_cast<float>(k_sample_rate);
                knock += std::sin(k.phase) * std::exp(-age / 0.006f) * k.loud;
            }
        }
        out[i] = (hi - lo) * 0.7f + knock;
    }
    return looped(std::move(out), n, fade, 0.12f);
}

Sound synth_wind(u32 seed) {
    // 12 s: air rushing past (noise through a band whose middle wanders from
    // about 150 to 600 Hz as the gusts come and go, louder as it rises) and,
    // on the stronger gusts, a faint whistle (a narrow band near 1 kHz).
    const usize n = k_sample_rate * 12, fade = k_sample_rate;
    std::vector<float> out(n + fade, 0.0f);
    Noise noise(seed);
    Noise slow(seed * 41u + 13u);
    // The gusts: noise smoothed twice (no steps) at a quarter hertz, then
    // spread so most of the loop lies between a lull and a full gust.
    std::vector<float> gusts(out.size());
    {
        float gust = 0.0f, gust2 = 0.0f;
        const float a_gust = pole(0.25f);
        double sum = 0.0;
        for (usize i = 0; i < gusts.size(); ++i) {
            gust += a_gust * (slow.next() - gust);
            gust2 += a_gust * (gust - gust2);
            gusts[i] = gust2;
            sum += static_cast<double>(gust2) * gust2;
        }
        const float deviation = static_cast<float>(std::sqrt(sum / static_cast<double>(std::max<usize>(gusts.size(), 1))));
        const float scale = deviation > 0.0f ? 0.3f / deviation : 0.0f;
        for (float& g : gusts) g = std::clamp(0.5f + g * scale, 0.0f, 1.0f);
    }
    float lo = 0.0f, band = 0.0f; // a state variable filter: the rush
    float w_lo = 0.0f, w_band = 0.0f; // and the whistle's
    float dull = 0.0f, dull2 = 0.0f;
    const float a_dull = pole(700.0f);
    for (usize i = 0; i < out.size(); ++i) {
        const float g = gusts[i]; // 0 lull to 1 gust
        const float x = noise.next();
        const float f = 2.0f * std::sin(k_pi * (150.0f + 450.0f * g) / static_cast<float>(k_sample_rate));
        lo += f * band;
        band += f * (x - lo - 0.9f * band);
        const float fw = 2.0f * std::sin(k_pi * (900.0f + 300.0f * g) / static_cast<float>(k_sample_rate));
        w_lo += fw * w_band;
        w_band += fw * (x - w_lo - 0.08f * w_band);
        const float whistle = std::max(g - 0.6f, 0.0f) * 2.5f;
        // (The band's skirts fall slowly: its highs taken off twice more, or the rush hisses.)
        dull += a_dull * (band - dull);
        dull2 += a_dull * (dull - dull2);
        out[i] = dull2 * (0.35f + 0.65f * g) + w_band * 0.04f * whistle;
    }
    return looped(std::move(out), n, fade, 0.12f);
}

Sound synth_thunder(u32 seed) {
    Sound s;
    const usize n = k_sample_rate * 9;
    s.samples.resize(n);
    Noise noise(seed);
    Noise when(seed * 97u + 5u);
    // The claps: the strike itself, then a few more over the first two and a half seconds
    // (other lengths of the channel, heard later), each weaker than the first.
    struct Clap {
        float at, loud, length;
    };
    std::array<Clap, 6> claps{};
    claps[0] = {0.0f, 1.0f, 0.12f};
    for (usize c = 1; c < claps.size(); ++c) {
        const float u = when.next() * 0.5f + 0.5f, v = when.next() * 0.5f + 0.5f;
        claps[c] = {0.15f + 2.3f * (static_cast<float>(c) - 1.0f + u) / static_cast<float>(claps.size() - 1),
                    0.25f + 0.45f * v, 0.18f + 0.25f * u};
    }
    // The roll swells and sinks as it dies: slow noise, spread so it runs from a lull to a
    // full swell (as the wind's gusts are: unspread it hardly moves).
    std::vector<float> swells(n);
    {
        float swell = 0.0f, swell2 = 0.0f;
        const float a_swell = pole(1.2f);
        double sum = 0.0;
        for (usize i = 0; i < n; ++i) {
            swell += a_swell * (when.next() - swell);
            swell2 += a_swell * (swell - swell2);
            swells[i] = swell2;
            sum += static_cast<double>(swell2) * swell2;
        }
        const float deviation = static_cast<float>(std::sqrt(sum / static_cast<double>(n)));
        const float scale = deviation > 0.0f ? 0.35f / deviation : 0.0f;
        for (float& v : swells) v = std::clamp(0.65f + v * scale, 0.15f, 1.3f);
    }
    float crack = 0.0f, body = 0.0f, body2 = 0.0f, roll = 0.0f, roll2 = 0.0f, deep = 0.0f;
    const float a_crack = pole(5000.0f), a_body = pole(600.0f), a_roll = pole(110.0f), a_deep = pole(25.0f);
    for (usize i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_sample_rate);
        const float x = noise.next();
        float sharp = 0.0f, low = 0.0f;
        for (const Clap& c : claps) {
            const float d = t - c.at;
            if (d < 0.0f) continue;
            const float in = std::min(d / 0.002f, 1.0f);
            sharp += c.loud * in * std::exp(-d / (c.length * 0.35f));
            low += c.loud * in * std::exp(-d / (c.length * 2.5f));
        }
        crack += a_crack * (x - crack);
        body += a_body * (x - body);
        body2 += a_body * (body - body2);
        roll += a_roll * (x - roll);
        roll2 += a_roll * (roll - roll2);
        // (What lies under 25 Hz is taken off: no speaker plays it, it only eats the headroom.)
        deep += a_deep * (roll2 - deep);
        const float rolling = swells[i] * std::min(t / 0.25f, 1.0f) * std::exp(-t / 2.6f) * std::min((9.0f - t) / 1.0f, 1.0f);
        s.samples[i] = crack * 0.9f * sharp + body2 * 3.0f * low + (roll2 - deep) * 9.0f * rolling;
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_underwater(u32 seed) {
    // 6 s: the deep's low rumble (noise under 250 Hz, slowly swelling) and
    // now and then a bubble rising (a falling knock, low).
    const usize n = k_sample_rate * 6, fade = k_sample_rate / 2;
    std::vector<float> out(n + fade, 0.0f);
    Noise noise(seed);
    Noise when(seed * 13u + 5u);
    float lo = 0.0f, lo2 = 0.0f, swell = 0.0f;
    const float a_lo = pole(250.0f), a_swell = pole(0.3f);
    double next = 0.5, start = -10.0;
    float phase = 0.0f, pitch = 200.0f;
    for (usize i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / k_sample_rate;
        const float x = noise.next();
        lo += a_lo * (x - lo);
        lo2 += a_lo * (lo - lo2);
        swell += a_swell * (noise.next() - swell);
        if (t >= next) {
            start = next;
            pitch = 120.0f + 200.0f * (when.next() * 0.5f + 0.5f);
            next += 0.6 + 1.5 * (when.next() * 0.5 + 0.5);
        }
        const float age = static_cast<float>(t - start);
        float bubble = 0.0f;
        if (age < 0.06f) {
            phase += 2.0f * k_pi * pitch * (1.0f - age * 4.0f) / static_cast<float>(k_sample_rate);
            bubble = std::sin(phase) * std::exp(-age / 0.02f);
        }
        out[i] = lo2 * (1.0f + swell * 8.0f) + bubble * 0.3f;
    }
    return looped(std::move(out), n, fade, 0.15f);
}

Sound synth_click() {
    Sound s;
    s.samples.assign(k_sample_rate / 100, 0.0f); // 10 ms
    s.samples[0] = 1.0f;
    for (usize i = 1; i < s.samples.size(); ++i) s.samples[i] = s.samples[i - 1] * 0.7f;
    return s;
}

Sound synth_growth_pulse(u32 seed) {
    Sound s;
    const float length = 3.0f;
    const usize n = static_cast<usize>(static_cast<float>(k_sample_rate) * length);
    s.samples.resize(n);
    Noise noise(seed);
    Noise grains(seed * 31u + 7u);
    const float rate = static_cast<float>(k_sample_rate);
    // A resonant band (state-variable filter) whose middle glides: the body stretching.
    float band_low = 0.0f, band_mid = 0.0f;
    float hiss = 0.0f, hiss_low = 0.0f, rush = 0.0f, rush_low = 0.0f;
    const float a_hiss = pole(9000.0f), a_hiss_low = pole(2500.0f);
    const float a_rush = pole(5000.0f), a_rush_low = pole(900.0f);
    float surge_phase = 0.0f, sub_phase = 0.0f, sub2_phase = 0.0f;
    std::array<float, 3> ring_phase{};
    float grain = 0.0f;       // the creak's roughness: short swells of the band
    float crackle = 0.0f;     // a click's ringing, high
    float crackle_low = 0.0f;
    for (usize i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / rate;
        // The surge: a tone falling from 260 Hz to 55 Hz in about a third of a second, with its
        // octave and fifth, in over 5 ms, dying over half a second (slowed for a giant, still at
        // 25 Hz and over).
        const float surge_hz = 55.0f + 205.0f * std::exp(-t / 0.11f);
        surge_phase += 2.0f * k_pi * surge_hz / rate;
        const float surge = (std::sin(surge_phase) + 0.45f * std::sin(2.0f * surge_phase) + 0.2f * std::sin(1.5f * surge_phase)) *
                            std::min(t / 0.005f, 1.0f) * std::exp(-t / 0.45f);
        // The throb under it: 34 Hz and 47 Hz swelling in 80 ms, beating slowly, fading over two seconds.
        sub_phase += 2.0f * k_pi * 34.0f / rate;
        sub2_phase += 2.0f * k_pi * 47.0f / rate;
        const float throb = (std::sin(sub_phase) + 0.6f * std::sin(sub2_phase)) * (1.0f - std::exp(-t / 0.08f)) *
                            std::exp(-t / 0.9f) * (0.75f + 0.25f * std::sin(2.0f * k_pi * 5.0f * t));
        // The stretch: noise through a narrow band gliding from 160 Hz to 620 Hz over 1.3 s, in rough
        // grains (a creak), loudest at 0.3 s.
        const float x = noise.next();
        const float mid_hz = 160.0f + 460.0f * std::min(t / 1.3f, 1.0f);
        const float f = 2.0f * std::sin(k_pi * mid_hz / rate);
        const float q = 0.12f;
        band_low += f * band_mid;
        const float band_high = x - band_low - q * band_mid;
        band_mid += f * band_high;
        if (grains.next() > 0.9985f) grain = 1.0f; // about 35 swells a second
        grain *= 0.9992f;
        const float creak = band_mid * (0.35f + 0.65f * grain) * (t / 0.3f) * std::exp(1.0f - t / 0.3f) * std::exp(-t / 1.2f);
        // A rush of air: bright noise rising to 0.15 s, gone by a second.
        rush += a_rush * (x - rush);
        rush_low += a_rush_low * (x - rush_low);
        const float whoosh = (rush - rush_low) * (t / 0.15f) * std::exp(1.0f - t / 0.15f) * std::exp(-t / 0.5f);
        // Crackle: sparse high clicks, many at first, fewer by 1.5 s.
        const float density = 0.004f * std::exp(-t / 0.4f);
        if (grains.next() * 0.5f + 0.5f < density) crackle = (grains.next() > 0.0f ? 1.0f : -1.0f);
        hiss += a_hiss * (crackle - hiss);
        hiss_low += a_hiss_low * (crackle - hiss_low);
        crackle *= 0.97f;
        crackle_low = hiss - hiss_low;
        // The shimmer: a ring at 1.1 kHz with two partials a little off true, wavering, rising from
        // 0.4 s to its height at 1.4 s and gone by the end.
        const float ring_hz[3] = {1108.0f, 1663.0f, 2212.0f};
        float ring = 0.0f;
        for (usize k = 0; k < 3; ++k) {
            ring_phase[k] += 2.0f * k_pi * ring_hz[k] * (1.0f + 0.004f * std::sin(2.0f * k_pi * (5.5f + static_cast<float>(k)) * t)) / rate;
            ring += std::sin(ring_phase[k]) * (k == 0 ? 1.0f : 0.4f / static_cast<float>(k));
        }
        const float ring_t = std::max(t - 0.4f, 0.0f);
        const float shimmer = ring * (ring_t / 1.0f) * std::exp(1.0f - ring_t / 1.0f) * (0.7f + 0.3f * std::sin(2.0f * k_pi * 7.0f * t));
        const float fade = std::min({t / 0.001f, (length - t) / 0.05f, 1.0f});
        s.samples[i] = (surge * 0.9f + throb * 0.6f + creak * 1.4f + whoosh * 0.9f + crackle_low * 0.5f + shimmer * 0.06f) * fade;
    }
    normalize(s, 1.0f);
    return s;
}

Sound synth_tone(float hz, float seconds, float level) {
    Sound s;
    const double len = std::isfinite(seconds) ? std::clamp(static_cast<double>(seconds), 0.0, 60.0) : 0.0;
    const usize n = static_cast<usize>(len * k_sample_rate);
    s.samples.resize(n);
    const float f = std::isfinite(hz) ? std::clamp(hz, 1.0f, 20000.0f) : 440.0f;
    level = std::isfinite(level) ? std::clamp(level, -4.0f, 4.0f) : 0.0f;
    const usize fade = k_sample_rate / 200;
    for (usize i = 0; i < n; ++i) {
        const float ramp = std::min({1.0f, static_cast<float>(i) / fade, static_cast<float>(n - i) / fade});
        s.samples[i] = level * ramp * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * f * static_cast<double>(i) / k_sample_rate));
    }
    return s;
}

std::optional<Sound> decode_wav(std::span<const u8> b) {
    if (b.size() < 12 || std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WAVE", 4) != 0)
        return std::nullopt;
    u16 format = 0, channels = 0, bits = 0;
    u32 rate = 0;
    std::span<const u8> data;
    bool have_fmt = false, have_data = false;
    for (usize at = 12; at + 8 <= b.size();) {
        const u32 size = read_u32(b, at + 4);
        const usize body = at + 8;
        if (size > b.size() - body) {
            // A truncated last chunk: take what there is of the data.
            if (std::memcmp(b.data() + at, "data", 4) == 0) {
                data = b.subspan(body);
                have_data = true;
            }
            break;
        }
        if (std::memcmp(b.data() + at, "fmt ", 4) == 0 && size >= 16) {
            format = read_u16(b, body);
            channels = read_u16(b, body + 2);
            rate = read_u32(b, body + 4);
            bits = read_u16(b, body + 14);
            if (format == 0xFFFE && size >= 26) format = read_u16(b, body + 24); // extensible: its sub-format
            have_fmt = true;
        } else if (std::memcmp(b.data() + at, "data", 4) == 0) {
            data = b.subspan(body, size);
            have_data = true;
        }
        at = body + size + (size & 1u);
    }
    if (!have_fmt || !have_data || channels == 0 || channels > 8 || rate < 1000 || rate > 384000) return std::nullopt;
    const bool pcm16 = format == 1 && bits == 16, float32 = format == 3 && bits == 32;
    if (!pcm16 && !float32) return std::nullopt;
    const usize frame_bytes = static_cast<usize>(channels) * (bits / 8);
    // Past ten minutes (at its own rate) is never read: not allocated either.
    const usize cap = static_cast<usize>(std::ceil(static_cast<double>(k_max_wav_frames) * rate / k_sample_rate)) + 1;
    const usize frames = std::min(data.size() / frame_bytes, cap);
    std::vector<float> mono(frames);
    for (usize f = 0; f < frames; ++f) {
        float sum = 0.0f;
        for (u16 c = 0; c < channels; ++c) {
            const usize at = f * frame_bytes + c * (bits / 8);
            if (pcm16) {
                sum += static_cast<float>(static_cast<i16>(read_u16(data, at))) / 32768.0f;
            } else {
                const u32 raw = read_u32(data, at);
                float v;
                std::memcpy(&v, &raw, 4);
                sum += std::isfinite(v) ? std::clamp(v, -4.0f, 4.0f) : 0.0f;
            }
        }
        mono[f] = sum / channels;
    }
    Sound s;
    if (rate == k_sample_rate) {
        s.samples = std::move(mono);
    } else if (frames > 0) {
        const double step = static_cast<double>(rate) / k_sample_rate;
        const usize out = std::min(static_cast<usize>(static_cast<double>(frames) / step), k_max_wav_frames);
        s.samples.resize(out);
        for (usize i = 0; i < out; ++i) {
            const double p = static_cast<double>(i) * step;
            const usize a = std::min(static_cast<usize>(p), frames - 1), c = std::min(a + 1, frames - 1);
            const float t = static_cast<float>(p - static_cast<double>(a));
            s.samples[i] = mono[a] + (mono[c] - mono[a]) * t;
        }
    }
    if (s.samples.size() > k_max_wav_frames) s.samples.resize(k_max_wav_frames);
    return s;
}

std::optional<Sound> load_wav(const std::string& path) {
    const std::optional<std::vector<u8>> bytes = read_binary_file(path_from_utf8(path));
    if (!bytes) return std::nullopt;
    return decode_wav(*bytes);
}

std::vector<u8> wav_header(u32 data_bytes, u32 channels) {
    if (channels < 1 || channels > 8) return {};
    const u32 ch = channels;
    std::vector<u8> b;
    b.reserve(44);
    b.insert(b.end(), {'R', 'I', 'F', 'F'});
    put_u32(b, 36 + data_bytes);
    b.insert(b.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put_u32(b, 16);
    put_u16(b, 1);
    put_u16(b, static_cast<u16>(ch));
    put_u32(b, k_sample_rate);
    put_u32(b, k_sample_rate * ch * 2);
    put_u16(b, static_cast<u16>(ch * 2));
    put_u16(b, 16);
    b.insert(b.end(), {'d', 'a', 't', 'a'});
    put_u32(b, data_bytes);
    return b;
}

u32 wav_most_frames(u32 channels) {
    if (channels < 1 || channels > 8) return 0;
    return (0xFFFFFFFFu - 64) / (2 * channels);
}

void append_pcm16(std::vector<u8>& out, std::span<const float> samples) {
    const usize at = out.size();
    out.resize(at + 2 * samples.size());
    u8* b = out.data() + at;
    for (const float s : samples) {
        const float x = std::isfinite(s) ? std::clamp(s, -1.0f, 1.0f) : 0.0f;
        const u16 v = static_cast<u16>(static_cast<i16>(std::lround(x * 32767.0f)));
        *b++ = static_cast<u8>(v & 0xFF);
        *b++ = static_cast<u8>(v >> 8);
    }
}

std::vector<u8> encode_wav(std::span<const float> interleaved, u32 channels) {
    if (channels < 1 || channels > 8) return {};
    const usize frames = std::min<usize>(interleaved.size() / channels, wav_most_frames(channels));
    const u32 data_bytes = static_cast<u32>(frames * 2 * channels);
    std::vector<u8> b = wav_header(data_bytes, channels);
    b.reserve(44 + data_bytes);
    append_pcm16(b, interleaved.first(frames * channels));
    return b;
}

bool save_wav(const std::string& path, std::span<const float> interleaved, u32 channels) {
    const std::vector<u8> bytes = encode_wav(interleaved, channels);
    if (bytes.empty()) return false;
    std::ofstream out(path_from_utf8(path), std::ios::binary);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

} // namespace giant::audio
