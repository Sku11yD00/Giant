// Lip sync: made voices (a pulse train through formant resonators, and hiss)
// read back as the mouth shapes they are; subtitles spread over the speech;
// the file saved and read back exactly.
#include "giant/audio/lipsync.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace giant;
using namespace giant::audio;

namespace {

constexpr float k_pi = 3.14159265358979f;

// A vowel: a pulse train (`pitch` Hz) through resonators at f1, f2 and 2.6 kHz.
void add_vowel(std::vector<float>& out, float seconds, float f1, float f2, float level = 0.3f, u32 pitch = 120) {
    const usize n = static_cast<usize>(seconds * k_sample_rate);
    const float rate = static_cast<float>(k_sample_rate);
    struct Resonator {
        float a1, a2, gain, y1 = 0.0f, y2 = 0.0f;
    };
    const auto make = [&](float hz, float bandwidth) {
        const float r = std::exp(-k_pi * bandwidth / rate);
        return Resonator{2.0f * r * std::cos(2.0f * k_pi * hz / rate), -r * r, 1.0f - r};
    };
    Resonator stages[3] = {make(f1, 80.0f), make(f2, 100.0f), make(2600.0f, 140.0f)};
    std::vector<float> made(n);
    float peak = 0.0f;
    for (usize i = 0; i < n; ++i) {
        float x = i % (k_sample_rate / pitch) == 0 ? 1.0f : 0.0f;
        for (Resonator& s : stages) {
            const float y = s.gain * x + s.a1 * s.y1 + s.a2 * s.y2;
            s.y2 = s.y1;
            s.y1 = y;
            x = y;
        }
        made[i] = x;
        peak = std::max(peak, std::fabs(x));
    }
    for (float& v : made) out.push_back(v / std::max(peak, 1e-9f) * level);
}

void add_silence(std::vector<float>& out, float seconds) {
    out.insert(out.end(), static_cast<usize>(seconds * k_sample_rate), 0.0f);
}

// A hiss (an "s"): white noise, its lows taken off.
void add_hiss(std::vector<float>& out, float seconds, float level = 0.08f) {
    std::mt19937 random(5);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    float previous = 0.0f;
    for (usize i = 0; i < static_cast<usize>(seconds * k_sample_rate); ++i) {
        const float v = noise(random);
        out.push_back((v - previous) * 0.5f * level);
        previous = v;
    }
}

Viseme strongest(const LipSync& s, double seconds) {
    const auto w = sample_visemes(s, seconds);
    usize best = 0;
    for (usize i = 1; i < k_viseme_count; ++i) {
        if (w[i] > w[best]) best = i;
    }
    return static_cast<Viseme>(best);
}

} // namespace

GIANT_TEST("lipsync: made vowels and hiss read as their mouth shapes, lips shut before a sudden start") {
    Sound sound;
    add_silence(sound.samples, 0.3f);     // 0.0 to 0.3
    add_vowel(sound.samples, 0.35f, 760.0f, 1300.0f); // "aa" 0.3 to 0.65
    add_silence(sound.samples, 0.1f);     // 0.65 to 0.75: lips shut for the next
    add_vowel(sound.samples, 0.35f, 330.0f, 850.0f);  // "ou" 0.75 to 1.1
    add_hiss(sound.samples, 0.25f);       // "s" 1.1 to 1.35
    add_vowel(sound.samples, 0.35f, 340.0f, 2300.0f); // "ih" 1.35 to 1.7
    add_vowel(sound.samples, 0.35f, 520.0f, 950.0f);  // "oh" 1.7 to 2.05
    add_vowel(sound.samples, 0.35f, 560.0f, 1900.0f); // "e" 2.05 to 2.4
    add_silence(sound.samples, 0.5f);
    const LipSync s = bake_lipsync(sound);
    GIANT_CHECK(s.frames.size() == static_cast<usize>(std::ceil(sound.seconds() * k_lipsync_rate)));
    const double at[] = {0.15, 0.5, 0.72, 0.95, 1.25, 1.55, 1.9, 2.25, 2.8};
    const Viseme want[] = {Viseme::rest, Viseme::aa, Viseme::mbp, Viseme::ou, Viseme::ss,
                           Viseme::ih,   Viseme::oh, Viseme::e,   Viseme::rest};
    for (usize i = 0; i < std::size(at); ++i) {
        const Viseme got = strongest(s, at[i]);
        std::printf("    %.2f s: %s (want %s)\n", at[i], to_string(got), to_string(want[i]));
        GIANT_CHECK(got == want[i]);
    }
    // Eased: no shape jumps from nothing to full in one frame.
    for (usize f = 1; f < s.frames.size(); ++f) {
        for (usize v = 1; v < k_viseme_count; ++v) {
            GIANT_CHECK(std::abs(int(s.frames[f][v]) - int(s.frames[f - 1][v])) < 255 * 3 / 4);
        }
    }
    // Lips move ahead of the sound: open before the first vowel is heard.
    GIANT_CHECK(sample_visemes(s, 0.29)[static_cast<usize>(Viseme::aa)] > 0.05f);
    // Outside the line: nothing.
    GIANT_CHECK(sample_visemes(s, -1.0)[0] == 0.0f && sample_visemes(s, 10.0)[0] == 0.0f);
    // A quiet recording reads the same as a loud one.
    Sound quiet = sound;
    for (float& v : quiet.samples) v *= 0.05f;
    const LipSync q = bake_lipsync(quiet);
    for (usize i = 0; i < std::size(at); ++i) GIANT_CHECK(strongest(q, at[i]) == want[i]);
    // A higher voice (200 Hz, a woman's formants some 15% higher): the open,
    // the wide and the round still tell apart.
    Sound high;
    add_silence(high.samples, 0.3f);
    add_vowel(high.samples, 0.35f, 870.0f, 1500.0f, 0.3f, 200);  // aa
    add_vowel(high.samples, 0.35f, 390.0f, 2650.0f, 0.3f, 200);  // ih
    add_vowel(high.samples, 0.35f, 380.0f, 980.0f, 0.3f, 200);   // ou
    add_silence(high.samples, 0.3f);
    const LipSync h = bake_lipsync(high);
    const auto group = [](Viseme v) { return v == Viseme::aa ? 0 : v == Viseme::e || v == Viseme::ih ? 1 : v == Viseme::oh || v == Viseme::ou ? 2 : 3; };
    std::printf("    higher voice: %s %s %s\n", to_string(strongest(h, 0.5)), to_string(strongest(h, 0.85)), to_string(strongest(h, 1.2)));
    GIANT_CHECK(group(strongest(h, 0.5)) == 0 && group(strongest(h, 0.85)) == 1 && group(strongest(h, 1.2)) == 2);
    // Nothing to read: no frames, no crash.
    GIANT_CHECK(bake_lipsync(Sound{}).frames.empty());
    Sound nan_sound;
    nan_sound.samples.assign(4800, 0.0f);
    GIANT_CHECK(bake_lipsync(nan_sound).frames.size() == 10);
}

GIANT_TEST("lipsync: subtitles are the text's sentences, each shown while its share is spoken, starting at a pause") {
    Sound sound;
    add_silence(sound.samples, 0.2f);
    add_vowel(sound.samples, 1.0f, 760.0f, 1300.0f); // first sentence: 0.2 to 1.2
    add_silence(sound.samples, 0.5f);                // a pause: 1.2 to 1.7
    add_vowel(sound.samples, 1.0f, 560.0f, 1900.0f); // second: 1.7 to 2.7
    add_silence(sound.samples, 0.3f);
    const LipSync s = bake_lipsync(sound, "Hold the gate. They come at dusk!", "Captain");
    GIANT_CHECK(s.speaker == "Captain");
    GIANT_CHECK(s.lines.size() == 2);
    if (s.lines.size() == 2) {
        std::printf("    lines: %.2f-%.2f '%s', %.2f-%.2f '%s'\n", s.lines[0].start, s.lines[0].end, s.lines[0].text.c_str(),
                    s.lines[1].start, s.lines[1].end, s.lines[1].text.c_str());
        GIANT_CHECK(s.lines[0].text == "Hold the gate." && s.lines[1].text == "They come at dusk!");
        GIANT_CHECK(std::fabs(s.lines[0].start - 0.2) < 0.1);
        GIANT_CHECK(s.lines[1].start > 1.15 && s.lines[1].start < 1.75); // in the pause
        GIANT_CHECK(s.lines[0].end <= s.lines[1].start && s.lines[1].end > 2.6);
        GIANT_CHECK(subtitle_at(s, 0.5) == &s.lines[0] && subtitle_at(s, 2.0) == &s.lines[1]);
        GIANT_CHECK(subtitle_at(s, 0.05) == nullptr);
    }
    // A long sentence is cut at a word; a new line ends one too.
    const std::string long_text(60, 'a');
    const LipSync cut = bake_lipsync(sound, long_text + " " + long_text + "\nshort");
    GIANT_CHECK(cut.lines.size() == 3);
    for (const SubtitleLine& l : cut.lines) GIANT_CHECK(l.text.size() <= k_subtitle_chars && !l.text.empty());
    // No text: no subtitles.
    GIANT_CHECK(bake_lipsync(sound).lines.empty());
}

GIANT_TEST("lipsync: the file saves and loads exactly; bad ones are refused with a reason") {
    Sound sound;
    add_vowel(sound.samples, 0.43f, 760.0f, 1300.0f);
    const LipSync s = bake_lipsync(sound, "Over here.", "Mara \"Fox\" Lind");
    const std::string text = save_lipsync(s);
    std::string error;
    const auto back = load_lipsync(text, error);
    GIANT_CHECK(back.has_value() && *back == s);
    GIANT_CHECK(save_lipsync(*back) == text);
    for (usize n = 0; n < 4; ++n) { // every base64 padding case
        LipSync small;
        small.frames.resize(n);
        for (usize f = 0; f < n; ++f) small.frames[f].fill(static_cast<u8>(f * 37 + 200));
        const auto again = load_lipsync(save_lipsync(small), error);
        GIANT_CHECK(again.has_value() && *again == small);
    }
    for (const char* bad : {"", "[]", R"({"format": "giant-scene"})",
                            R"({"format": "giant-lipsync", "version": 2, "rate": 100})",
                            R"({"format": "giant-lipsync", "version": 1, "rate": 60})"}) {
        error.clear();
        GIANT_CHECK(!load_lipsync(bad, error).has_value() && !error.empty());
    }
    std::string broken = text;
    broken.replace(broken.find("\"frames\": \"") + 11, 1, "*");
    GIANT_CHECK(!load_lipsync(broken, error).has_value());
    std::string overlapping = save_lipsync(LipSync{{}, "", {{0.0, 2.0, "a"}, {1.0, 3.0, "b"}}});
    GIANT_CHECK(!load_lipsync(overlapping, error).has_value());
    GIANT_CHECK(lipsync_path_for("voices/guard.line1.wav") == "voices/guard.line1.lipsync");
    GIANT_CHECK(lipsync_path_for("voices.d/line") == "voices.d/line.lipsync");
    GIANT_CHECK(viseme_from_string("oh") == Viseme::oh && !viseme_from_string("ee"));
}

GIANT_TEST("lipsync: odd input still bakes a file that loads (many lines on a short sound, broken text, noise alone, the last instant)") {
    // More sentences than frames: the extra ones join the last line that has a frame.
    Sound tiny;
    add_vowel(tiny.samples, 0.1f, 760.0f, 1300.0f);
    std::string many;
    for (int i = 0; i < 30; ++i) many += "Hi. ";
    const LipSync crowded = bake_lipsync(tiny, many, "\xC3\xA9\xC3\xA9");
    std::string error;
    GIANT_CHECK(!crowded.lines.empty() && crowded.lines.size() <= crowded.frames.size());
    GIANT_CHECK(load_lipsync(save_lipsync(crowded), error).has_value());
    // Text that is not UTF-8 (no letter starts in it) still splits and ends.
    const LipSync broken = bake_lipsync(tiny, std::string(300, '\x80'));
    GIANT_CHECK(!broken.lines.empty());
    // A speaker cut at 128 bytes is cut between letters, so the file still saves.
    std::string name;
    for (int i = 0; i < 100; ++i) name += "\xC3\xA9";
    const LipSync named = bake_lipsync(tiny, "Hi.", name);
    GIANT_CHECK(named.speaker.size() <= k_max_speaker_bytes && named.speaker.size() % 2 == 0);
    GIANT_CHECK(load_lipsync(save_lipsync(named), error).has_value());
    // Faint hiss alone (-60 dBFS) is not speech: the mouth stays shut.
    Sound noise;
    std::mt19937 random(7);
    std::uniform_real_distribution<float> spread(-0.001f, 0.001f);
    noise.samples.resize(k_sample_rate);
    for (float& x : noise.samples) x = spread(random);
    const LipSync hush = bake_lipsync(noise, "");
    float most = 0.0f;
    for (const auto& f : hush.frames) {
        for (usize v = 1; v < k_viseme_count; ++v) most = std::max(most, f[v] / 255.0f);
    }
    GIANT_CHECK(most < 0.05f);
    // Every frame count, sampled just before its end, stays inside.
    for (usize n = 1; n < 2000; ++n) {
        LipSync s;
        s.frames.resize(n);
        (void)sample_visemes(s, std::nextafter(s.seconds(), 0.0));
    }
    // A format that is not text is refused, not thrown.
    GIANT_CHECK(!load_lipsync(R"({"format": 5})", error).has_value());
}
