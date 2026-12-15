#include "giant/audio/lipsync.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>

namespace giant::audio {

namespace {

// At most `bytes` of `text`, cut at a UTF-8 character's start (never inside a letter).
std::string_view utf8_prefix(std::string_view text, usize bytes) {
    if (text.size() <= bytes) return text;
    while (bytes > 0 && (static_cast<u8>(text[bytes]) & 0xC0u) == 0x80u) --bytes;
    return text.substr(0, bytes);
}


using Json = nlohmann::json;

constexpr float k_pi = 3.14159265358979f;
constexpr const char* k_names[k_viseme_count] = {"rest", "mbp", "fv", "ss", "ch", "aa", "e", "ih", "oh", "ou"};

// The analysis: 16 kHz for the formants (voices' first two lie under 3.5 kHz),
// frames 30 ms long, one every 10 ms.
constexpr u32 k_low_rate = 16000;
constexpr u32 k_decimate = k_sample_rate / k_low_rate;
constexpr usize k_hop = k_sample_rate / k_lipsync_rate;     // 480 samples
constexpr usize k_window = k_hop * 3;                       // 30 ms
constexpr usize k_low_window = k_window / k_decimate;       // 480 at 16 kHz
constexpr int k_order = 12;                                 // linear prediction
constexpr float k_silent_db = -38.0f;                       // under the line's loud frames
constexpr float k_quietest_voice = 0.001f;                  // RMS (-60 dBFS): quieter frames are silence
constexpr float k_lead_seconds = 0.03f;                     // lips move this far ahead of the sound

// A vowel's mouth by its formants (Hz) as this analysis reads them: adult
// averages (aa 760/1300, e 560/1900, ih 340/2300, oh 520/950, ou 330/850),
// each read back from a voice made with them (the prediction puts a first
// formant some 50 to 100 Hz high between a voice's harmonics).
struct Vowel {
    Viseme shape;
    float f1, f2;
};
constexpr Vowel k_vowels[] = {
    {Viseme::aa, 810.0f, 1330.0f}, {Viseme::e, 630.0f, 1910.0f}, {Viseme::ih, 410.0f, 2290.0f},
    {Viseme::oh, 590.0f, 970.0f},  {Viseme::ou, 430.0f, 870.0f},
};

// The sound at 16 kHz, through a windowed-sinc low-pass at 7 kHz first.
std::vector<float> to_low_rate(std::span<const float> in) {
    constexpr int k_taps = 31;
    std::array<float, k_taps> h{};
    float sum = 0.0f;
    const float cutoff = 7000.0f / static_cast<float>(k_sample_rate);
    for (int i = 0; i < k_taps; ++i) {
        const float n = static_cast<float>(i - k_taps / 2);
        const float sinc = n == 0.0f ? 2.0f * cutoff : std::sin(2.0f * k_pi * cutoff * n) / (k_pi * n);
        const float window = 0.54f - 0.46f * std::cos(2.0f * k_pi * static_cast<float>(i) / (k_taps - 1));
        h[static_cast<usize>(i)] = sinc * window;
        sum += h[static_cast<usize>(i)];
    }
    for (float& v : h) v /= sum;
    std::vector<float> out(in.size() / k_decimate);
    for (usize o = 0; o < out.size(); ++o) {
        const i64 centre = static_cast<i64>(o * k_decimate);
        float acc = 0.0f;
        for (int i = 0; i < k_taps; ++i) {
            const i64 at = centre + i - k_taps / 2;
            if (at >= 0 && at < static_cast<i64>(in.size())) acc += in[static_cast<usize>(at)] * h[static_cast<usize>(i)];
        }
        out[o] = acc;
    }
    return out;
}

// The first two formants of a voiced frame (16 kHz): the two lowest peaks of
// its linear prediction envelope. False: none found (noise, a flat frame).
bool formants(std::span<const float> frame, float& f1, float& f2) {
    std::array<float, k_low_window> x{};
    float previous = 0.0f;
    for (usize i = 0; i < frame.size() && i < x.size(); ++i) {
        const float window = 0.54f - 0.46f * std::cos(2.0f * k_pi * static_cast<float>(i) / (k_low_window - 1));
        x[i] = (frame[i] - 0.97f * previous) * window; // pre-emphasis: the formants' heights evened
        previous = frame[i];
    }
    std::array<double, k_order + 1> r{};
    for (int k = 0; k <= k_order; ++k) {
        double acc = 0.0;
        for (usize i = static_cast<usize>(k); i < x.size(); ++i) acc += double(x[i]) * double(x[i - static_cast<usize>(k)]);
        r[static_cast<usize>(k)] = acc;
    }
    if (!(r[0] > 1e-12)) return false;
    r[0] *= 1.0001; // (a little white noise: keeps it stable)
    // Levinson-Durbin.
    std::array<double, k_order + 1> a{};
    std::array<double, k_order + 1> next{};
    a[0] = 1.0;
    double error = r[0];
    for (int i = 1; i <= k_order; ++i) {
        double acc = r[static_cast<usize>(i)];
        for (int j = 1; j < i; ++j) acc += a[static_cast<usize>(j)] * r[static_cast<usize>(i - j)];
        const double k = -acc / error;
        next = a;
        for (int j = 1; j < i; ++j) next[static_cast<usize>(j)] = a[static_cast<usize>(j)] + k * a[static_cast<usize>(i - j)];
        next[static_cast<usize>(i)] = k;
        a = next;
        error *= 1.0 - k * k;
        if (!(error > 0.0)) return false;
    }
    // The envelope 1 / |A|^2 every 20 Hz from 150 Hz to 3.6 kHz; its peaks.
    constexpr int k_bins = 173;
    std::array<double, k_bins> envelope{};
    for (int b = 0; b < k_bins; ++b) {
        const double w = 2.0 * 3.14159265358979 * (150.0 + 20.0 * b) / k_low_rate;
        double re = 0.0, im = 0.0;
        for (int j = 0; j <= k_order; ++j) {
            re += a[static_cast<usize>(j)] * std::cos(w * j);
            im -= a[static_cast<usize>(j)] * std::sin(w * j);
        }
        envelope[static_cast<usize>(b)] = 1.0 / std::max(re * re + im * im, 1e-12);
    }
    float found[2] = {0.0f, 0.0f};
    int count = 0;
    for (int b = 1; b + 1 < k_bins && count < 2; ++b) {
        const double v = envelope[static_cast<usize>(b)];
        if (v > envelope[static_cast<usize>(b - 1)] && v >= envelope[static_cast<usize>(b + 1)]) {
            const float hz = 150.0f + 20.0f * static_cast<float>(b);
            if (count == 0 && hz > 1100.0f) {
                // No first formant under 1.1 kHz: the low one merged with the second (a
                // back vowel's F1 and F2 near together): take it as both, the second just over.
                found[0] = std::max(hz - 400.0f, 250.0f);
                found[1] = hz;
                count = 2;
                break;
            }
            if (count == 1 && hz < found[0] + 150.0f) continue;
            found[count++] = hz;
        }
    }
    if (count < 2) return false;
    f1 = found[0];
    f2 = found[1];
    return true;
}

// What one frame says, before easing: each shape's weight, 0 to 1.
using Weights = std::array<float, k_viseme_count>;

struct FrameRead {
    float db = -120.0f;   // loudness under the line's loud frames
    float centre = 0.0f;  // Hz: where its energy lies (from its slope's energy)
    bool f_found = false;
    float f1 = 0.0f, f2 = 0.0f;
};

std::string base64(std::span<const u8> bytes) {
    static constexpr char k_abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (usize i = 0; i < bytes.size(); i += 3) {
        const u32 b0 = bytes[i];
        const u32 b1 = i + 1 < bytes.size() ? bytes[i + 1] : 0u;
        const u32 b2 = i + 2 < bytes.size() ? bytes[i + 2] : 0u;
        const u32 v = (b0 << 16) | (b1 << 8) | b2;
        out += k_abc[(v >> 18) & 63u];
        out += k_abc[(v >> 12) & 63u];
        out += i + 1 < bytes.size() ? k_abc[(v >> 6) & 63u] : '=';
        out += i + 2 < bytes.size() ? k_abc[v & 63u] : '=';
    }
    return out;
}

std::optional<std::vector<u8>> from_base64(std::string_view text) {
    const auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    if (text.size() % 4 != 0) return std::nullopt;
    std::vector<u8> out;
    out.reserve(text.size() / 4 * 3);
    for (usize i = 0; i < text.size(); i += 4) {
        int v[4];
        int pad = 0;
        for (usize k = 0; k < 4; ++k) {
            const char c = text[i + k];
            if (c == '=' && i + 4 == text.size() && k >= 2) {
                v[k] = 0;
                ++pad;
                continue;
            }
            if (pad > 0) return std::nullopt;
            v[k] = value(c);
            if (v[k] < 0) return std::nullopt;
        }
        const u32 bits = (u32(v[0]) << 18) | (u32(v[1]) << 12) | (u32(v[2]) << 6) | u32(v[3]);
        out.push_back(static_cast<u8>(bits >> 16));
        if (pad < 2) out.push_back(static_cast<u8>((bits >> 8) & 255u));
        if (pad < 1) out.push_back(static_cast<u8>(bits & 255u));
    }
    return out;
}

// The text's lines: sentences (ended by . ! ? or a new line), any longer
// than k_subtitle_chars cut at a word near its middle (again until short).
std::vector<std::string> split_lines(std::string_view text) {
    std::vector<std::string> sentences;
    std::string current;
    const auto flush = [&] {
        const usize a = current.find_first_not_of(" \t\r\n");
        if (a != std::string::npos) {
            const usize b = current.find_last_not_of(" \t\r\n");
            sentences.push_back(current.substr(a, b - a + 1));
        }
        current.clear();
    };
    for (usize i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\n') {
            flush();
            continue;
        }
        current += c == '\t' || c == '\r' ? ' ' : c;
        if ((c == '.' || c == '!' || c == '?') && (i + 1 == text.size() || text[i + 1] == ' ' || text[i + 1] == '\n')) {
            flush();
        }
    }
    flush();
    std::vector<std::string> out;
    for (std::string& s : sentences) {
        std::vector<std::string> pending{std::move(s)};
        while (!pending.empty()) {
            std::string part = std::move(pending.back());
            pending.pop_back();
            if (part.size() <= k_subtitle_chars) {
                out.push_back(std::move(part));
                continue;
            }
            // The space nearest its middle (none: cut at a UTF-8 character's start).
            const usize middle = part.size() / 2;
            usize cut = std::string::npos;
            for (usize d = 0; d < middle; ++d) {
                if (part[middle - d] == ' ') { cut = middle - d; break; }
                if (middle + d < part.size() && part[middle + d] == ' ') { cut = middle + d; break; }
            }
            usize next = cut + 1;
            if (cut == std::string::npos) {
                next = middle;
                while (next > 0 && (static_cast<u8>(part[next]) & 0xC0u) == 0x80u) --next;
                if (next == 0) { // (no character start before the middle: the next after it, else the middle)
                    next = middle;
                    while (next < part.size() && (static_cast<u8>(part[next]) & 0xC0u) == 0x80u) ++next;
                    if (next == part.size()) next = middle;
                }
                cut = next;
            }
            std::string second = part.substr(next);
            part.resize(cut);
            pending.push_back(std::move(second)); // (popped last: kept in order)
            pending.push_back(std::move(part));
        }
    }
    for (std::string& line : out) {
        if (line.size() > k_max_subtitle_bytes) line.resize(utf8_prefix(line, k_max_subtitle_bytes).size());
    }
    if (out.size() > k_max_subtitle_lines) out.resize(k_max_subtitle_lines);
    return out;
}

} // namespace

const char* to_string(Viseme v) {
    const auto i = static_cast<usize>(v);
    return i < k_viseme_count ? k_names[i] : "rest";
}

std::optional<Viseme> viseme_from_string(std::string_view name) {
    for (usize i = 0; i < k_viseme_count; ++i) {
        if (name == k_names[i]) return static_cast<Viseme>(i);
    }
    return std::nullopt;
}

LipSync bake_lipsync(const Sound& sound, std::string_view text, std::string_view speaker) {
    LipSync out;
    out.speaker = std::string(utf8_prefix(speaker, k_max_speaker_bytes));
    const usize length = std::min(sound.samples.size(), static_cast<usize>(k_max_line_seconds * k_sample_rate));
    const std::span<const float> samples(sound.samples.data(), length);
    const usize count = (length + k_hop - 1) / k_hop;
    if (count == 0) return out;
    const std::vector<float> low = to_low_rate(samples);

    // Each frame read: loudness, where its energy lies, its formants.
    std::vector<FrameRead> reads(count);
    std::vector<float> rms(count, 0.0f);
    for (usize f = 0; f < count; ++f) {
        const usize centre = f * k_hop;
        const usize begin = centre >= k_window / 2 ? centre - k_window / 2 : 0;
        const usize end = std::min(begin + k_window, length);
        double energy = 0.0, slope = 0.0;
        for (usize i = begin; i < end; ++i) {
            const double v = samples[i];
            energy += v * v;
            if (i > begin) {
                const double d = v - double(samples[i - 1]);
                slope += d * d;
            }
        }
        const double n = double(std::max<usize>(end - begin, 1));
        rms[f] = static_cast<float>(std::sqrt(energy / n));
        // A sine's slope holds 4 sin^2(pi f / rate) of its energy: so its centre, roughly.
        const double share = energy > 1e-12 ? std::clamp(slope / (4.0 * energy), 0.0, 1.0) : 0.0;
        reads[f].centre = static_cast<float>(double(k_sample_rate) / 3.14159265358979 * std::asin(std::sqrt(share)));
        const usize lb = begin / k_decimate;
        const usize le = std::min(lb + k_low_window, low.size());
        if (le > lb + k_low_window / 2) {
            reads[f].f_found = formants(std::span<const float>(low.data() + lb, le - lb), reads[f].f1, reads[f].f2);
        }
    }
    // Loudness under the line's loud frames (its 95th in order), so a quiet
    // recording reads as a loud one.
    std::vector<float> sorted = rms;
    std::sort(sorted.begin(), sorted.end());
    // (Frames under -60 dBFS are silence, so a line of room tone or hiss alone stays shut.)
    const float reference = std::max(sorted[std::min(sorted.size() - 1, sorted.size() * 95 / 100)], k_quietest_voice);
    for (usize f = 0; f < count; ++f) {
        reads[f].db = rms[f] >= k_quietest_voice ? 20.0f * std::log10(rms[f] / reference) : -120.0f;
    }
    const auto silent = [&](usize f) { return reads[f].db < k_silent_db; };

    // What each frame says.
    std::vector<Weights> raw(count, Weights{});
    for (usize f = 0; f < count; ++f) {
        Weights& w = raw[f];
        const FrameRead& r = reads[f];
        if (silent(f)) {
            w[static_cast<usize>(Viseme::rest)] = 1.0f;
            continue;
        }
        const float open = std::clamp((r.db - k_silent_db) / 30.0f, 0.0f, 1.0f);
        if (r.centre > 2600.0f) {
            // A hiss: s high, sh lower and louder, f weak and broad.
            if (r.centre > 5000.0f) {
                w[static_cast<usize>(Viseme::ss)] = 1.0f;
            } else if (r.db > -16.0f) {
                w[static_cast<usize>(Viseme::ch)] = 1.0f;
            } else {
                w[static_cast<usize>(Viseme::fv)] = 1.0f;
            }
            continue;
        }
        if (!r.f_found) {
            w[static_cast<usize>(Viseme::aa)] = 0.5f * open; // voiced, but its shape not read: half open
            continue;
        }
        // The vowels near its formants, each by how near (in steps a listener hears alike).
        float total = 0.0f;
        Weights v{};
        for (const Vowel& p : k_vowels) {
            const float d1 = (r.f1 - p.f1) / 150.0f;
            const float d2 = (r.f2 - p.f2) / 350.0f;
            const float near = std::exp(-0.5f * (d1 * d1 + d2 * d2));
            v[static_cast<usize>(p.shape)] = near;
            total += near;
        }
        // (A frame far from every vowel opens less: the nearness is not scaled up past a floor.)
        const float scale = (0.35f + 0.65f * open) / std::max(total, 0.25f);
        for (usize i = 0; i < k_viseme_count; ++i) w[i] = v[i] * scale;
    }
    // Lips pressed shut in a short silence before a sudden start (m, b, p).
    for (usize f = 0; f < count;) {
        if (!silent(f)) {
            ++f;
            continue;
        }
        usize end = f;
        while (end < count && silent(end)) ++end;
        const usize run = end - f;
        if (f > 0 && end < count && run >= 2 && run <= 25 && reads[end].db > -12.0f) {
            for (usize k = end - std::min<usize>(run, 6); k < end; ++k) {
                raw[k] = Weights{};
                raw[k][static_cast<usize>(Viseme::mbp)] = 1.0f;
            }
        }
        f = end;
    }
    // Eased in and out, a little ahead of the sound.
    const usize lead = static_cast<usize>(k_lead_seconds * k_lipsync_rate + 0.5f);
    const float dt = 1.0f / k_lipsync_rate;
    const float attack = 1.0f - std::exp(-dt / k_viseme_attack);
    const float release = 1.0f - std::exp(-dt / k_viseme_release);
    Weights eased{};
    eased[static_cast<usize>(Viseme::rest)] = 1.0f;
    out.frames.resize(count);
    for (usize f = 0; f < count; ++f) {
        const Weights& target = raw[std::min(f + lead, count - 1)];
        for (usize i = 0; i < k_viseme_count; ++i) {
            const float k = target[i] > eased[i] ? attack : release;
            eased[i] += (target[i] - eased[i]) * k;
            out.frames[f][i] = static_cast<u8>(std::clamp(eased[i], 0.0f, 1.0f) * 255.0f + 0.5f);
        }
    }

    // Subtitles: the lines spread over the spoken stretches by their length.
    std::vector<std::string> lines = split_lines(text);
    if (!lines.empty()) {
        // Spoken time, frame by frame (pauses under 0.3 s count as spoken).
        std::vector<bool> spoken(count);
        for (usize f = 0; f < count; ++f) spoken[f] = !silent(f);
        for (usize f = 0; f < count;) {
            if (spoken[f]) {
                ++f;
                continue;
            }
            usize end = f;
            while (end < count && !spoken[end]) ++end;
            if (f > 0 && end < count && end - f < 30) std::fill(spoken.begin() + static_cast<i64>(f), spoken.begin() + static_cast<i64>(end), true);
            f = end;
        }
        std::vector<usize> spoken_frames; // the frames spoken, in order
        for (usize f = 0; f < count; ++f) if (spoken[f]) spoken_frames.push_back(f);
        if (spoken_frames.empty()) {
            for (usize f = 0; f < count; ++f) spoken_frames.push_back(f);
        }
        usize chars = 0;
        for (const std::string& l : lines) chars += std::max<usize>(l.size(), 1);
        // Where each line starts in spoken time, moved to a pause (a silent frame) within 0.6 s.
        std::vector<usize> starts;
        std::vector<std::string> kept; // (a line with no frame of its own left joins the one before)
        usize before = 0;
        for (std::string& l : lines) {
            if (!starts.empty() && starts.back() + 1 >= count) {
                std::string& joined = kept.back();
                joined += ' ';
                joined += l;
                if (joined.size() > k_max_subtitle_bytes) joined.resize(utf8_prefix(joined, k_max_subtitle_bytes).size());
                continue;
            }
            const usize at = std::min(spoken_frames.size() - 1, before * spoken_frames.size() / chars);
            usize frame = spoken_frames[at];
            if (!starts.empty()) {
                for (usize d = 0; d <= 60; ++d) {
                    if (frame >= d && silent(frame - d)) { frame -= d; break; }
                    if (frame + d < count && silent(frame + d)) { frame += d; break; }
                }
            } else {
                frame = spoken_frames.front();
            }
            if (!starts.empty()) frame = std::max(frame, starts.back() + 1);
            starts.push_back(std::min(frame, count - 1));
            before += std::max<usize>(l.size(), 1);
            kept.push_back(std::move(l));
        }
        lines = std::move(kept);
        const usize last = spoken_frames.back() + 1;
        for (usize i = 0; i < lines.size(); ++i) {
            SubtitleLine line;
            line.start = static_cast<double>(starts[i]) / k_lipsync_rate;
            const usize end = i + 1 < lines.size() ? starts[i + 1] : std::max(last, starts[i] + 1);
            // Held a little past the last word (half a second), never past the next line.
            const double held = static_cast<double>(end) / k_lipsync_rate + (i + 1 < lines.size() ? 0.0 : 0.5);
            line.end = std::min(held, std::max(out.seconds(), line.start + 0.01));
            line.text = lines[i];
            out.lines.push_back(std::move(line));
        }
    }
    return out;
}

std::array<float, k_viseme_count> sample_visemes(const LipSync& sync, double seconds) {
    std::array<float, k_viseme_count> out{};
    if (sync.frames.empty() || !(seconds >= 0.0) || seconds >= sync.seconds()) return out;
    const double at = seconds * k_lipsync_rate;
    const usize i = std::min(static_cast<usize>(at), sync.frames.size() - 1); // (rounding can reach the end)
    const usize j = std::min(i + 1, sync.frames.size() - 1);
    const float t = static_cast<float>(at - static_cast<double>(i));
    for (usize v = 0; v < k_viseme_count; ++v) {
        out[v] = (static_cast<float>(sync.frames[i][v]) * (1.0f - t) + static_cast<float>(sync.frames[j][v]) * t) / 255.0f;
    }
    return out;
}

const SubtitleLine* subtitle_at(const LipSync& sync, double seconds) {
    for (const SubtitleLine& l : sync.lines) {
        if (seconds >= l.start && seconds < l.end) return &l;
    }
    return nullptr;
}

std::string save_lipsync(const LipSync& sync) {
    std::vector<u8> bytes;
    bytes.reserve(sync.frames.size() * k_viseme_count);
    for (const auto& f : sync.frames) bytes.insert(bytes.end(), f.begin(), f.end());
    Json names = Json::array();
    for (const char* n : k_names) names.push_back(n);
    Json lines = Json::array();
    for (const SubtitleLine& l : sync.lines) lines.push_back({{"start", l.start}, {"end", l.end}, {"text", l.text}});
    const Json j = {{"format", "giant-lipsync"}, {"version", 1}, {"rate", k_lipsync_rate},
                    {"visemes", names},          {"speaker", sync.speaker}, {"lines", lines},
                    {"frames", base64(bytes)}};
    return j.dump(2) + "\n";
}

std::optional<LipSync> load_lipsync(std::string_view text, std::string& error) {
    const Json j = Json::parse(text.begin(), text.end(), nullptr, false);
    const auto fail = [&](const char* why) -> std::optional<LipSync> {
        error = why;
        return std::nullopt;
    };
    if (j.is_discarded() || !j.is_object()) return fail("not JSON");
    if (!j.contains("format") || !j["format"].is_string() || j["format"].get<std::string>() != "giant-lipsync") return fail("format is not giant-lipsync");
    if (!j.contains("version") || !j["version"].is_number_integer() || j["version"].get<i64>() != 1) return fail("version must be 1");
    if (!j.contains("rate") || !j["rate"].is_number_integer() || j["rate"].get<i64>() != k_lipsync_rate) return fail("rate must be 100");
    if (!j.contains("visemes") || !j["visemes"].is_array() || j["visemes"].size() != k_viseme_count) return fail("visemes must list the 10 shapes");
    for (usize i = 0; i < k_viseme_count; ++i) {
        if (!j["visemes"][i].is_string() || j["visemes"][i].get<std::string>() != k_names[i]) return fail("visemes are not the 10 shapes in order");
    }
    LipSync out;
    if (j.contains("speaker")) {
        if (!j["speaker"].is_string() || j["speaker"].get<std::string>().size() > k_max_speaker_bytes) return fail("speaker must be text of at most 128 bytes");
        out.speaker = j["speaker"].get<std::string>();
    }
    if (!j.contains("frames") || !j["frames"].is_string()) return fail("frames must be base64 text");
    const auto bytes = from_base64(j["frames"].get<std::string>());
    if (!bytes || bytes->size() % k_viseme_count != 0) return fail("frames are not whole frames of base64");
    if (bytes->size() / k_viseme_count > static_cast<usize>(k_max_line_seconds * k_lipsync_rate)) return fail("longer than 600 s");
    out.frames.resize(bytes->size() / k_viseme_count);
    for (usize f = 0; f < out.frames.size(); ++f) {
        std::copy_n(bytes->begin() + static_cast<i64>(f * k_viseme_count), k_viseme_count, out.frames[f].begin());
    }
    if (j.contains("lines")) {
        if (!j["lines"].is_array() || j["lines"].size() > k_max_subtitle_lines) return fail("lines must be a list of at most 256");
        double previous = 0.0;
        for (const Json& l : j["lines"]) {
            if (!l.is_object() || !l.contains("start") || !l.contains("end") || !l.contains("text") ||
                !l["start"].is_number() || !l["end"].is_number() || !l["text"].is_string()) {
                return fail("a line needs start, end (seconds) and text");
            }
            SubtitleLine line{l["start"].get<double>(), l["end"].get<double>(), l["text"].get<std::string>()};
            if (!std::isfinite(line.start) || !std::isfinite(line.end) || line.start < previous || line.end <= line.start ||
                line.end > k_max_line_seconds) {
                return fail("lines must be in order, not overlapping, each ending after it starts");
            }
            if (line.text.size() > k_max_subtitle_bytes) return fail("a line's text is over 1024 bytes");
            previous = line.end;
            out.lines.push_back(std::move(line));
        }
    }
    return out;
}

std::string lipsync_path_for(std::string_view sound_path) {
    const usize slash = sound_path.find_last_of("/\\");
    const usize dot = sound_path.find_last_of('.');
    const bool has = dot != std::string_view::npos && (slash == std::string_view::npos || dot > slash);
    return std::string(has ? sound_path.substr(0, dot) : sound_path) + ".lipsync";
}

} // namespace giant::audio
