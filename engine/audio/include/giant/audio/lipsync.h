// Lip sync baked from a voice line's sound (no text needed, any language):
// the mouth shapes it moves through, worked out once (in the editor, or by
// a game's tools) and stored beside the sound, then played back with it at
// next to no cost (a lookup and a lerp a frame).
//
// The sound is read 100 times a second, 30 ms at a time: how loud it is,
// how much of it hisses (fricatives: s, sh, f), and, where it is voiced,
// its first two formants (from a linear prediction of the frame, order 12
// at 16 kHz: its spectral envelope's two lowest peaks), which say the vowel
// (an open "aa", a wide "e" or "ih", a round "oh" or "ou"). Short silences
// before a sudden start are lips pressed shut (m, b, p). Each shape then
// eases in over k_viseme_attack and out over k_viseme_release, as lips do
// (they move ahead of the sound and cannot snap shut).
//
// Subtitles go with it: lines of text, each shown while its part of the
// line is spoken (given the text, its sentences are spread over the spoken
// stretches by their length, each starting at a pause where one falls
// near).
#pragma once

#include "giant/audio/mixer.h"
#include "giant/core/types.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::audio {

// The mouth shapes (visemes). Names as in the saved file and the commands.
enum class Viseme : u8 {
    rest, // closed and still (silence)
    mbp,  // lips pressed together (m, b, p)
    fv,   // lower lip under the top teeth (f, v)
    ss,   // teeth nearly together, lips a little apart (s, z, t, d)
    ch,   // lips pushed out a little, teeth near (sh, ch, j)
    aa,   // jaw open (a as in "father")
    e,    // jaw half open, mouth wide (e as in "bed")
    ih,   // jaw a little open, mouth wide (ee, i)
    oh,   // jaw half open, lips round (o)
    ou,   // lips round and pushed out (oo, w)
};
inline constexpr usize k_viseme_count = 10;
const char* to_string(Viseme v);
std::optional<Viseme> viseme_from_string(std::string_view name);

inline constexpr u32 k_lipsync_rate = 100;           // frames a second
inline constexpr float k_viseme_attack = 0.04f;      // seconds a shape takes to come
inline constexpr float k_viseme_release = 0.08f;     // and to go
inline constexpr double k_max_line_seconds = 600.0;  // a longer sound is cut there
inline constexpr usize k_max_subtitle_lines = 256;
inline constexpr usize k_max_subtitle_bytes = 1024;  // a line's text, UTF-8
inline constexpr usize k_max_speaker_bytes = 128;

// A line of subtitle: shown from `start` to `end` (seconds into the sound).
struct SubtitleLine {
    double start = 0.0;
    double end = 0.0;
    std::string text;
    bool operator==(const SubtitleLine&) const = default;
};

// A voice line's baked lip sync and subtitles.
struct LipSync {
    // Frame f (at f / k_lipsync_rate seconds) holds each shape's weight, 0 to 255.
    std::vector<std::array<u8, k_viseme_count>> frames;
    std::string speaker;              // who says it (shown before the text; may be empty)
    std::vector<SubtitleLine> lines;  // in order, not overlapping
    double seconds() const { return static_cast<double>(frames.size()) / k_lipsync_rate; }
    bool operator==(const LipSync&) const = default;
};

// The lip sync of `sound`; `text` (may be empty: no subtitles) split into
// lines at sentence ends (. ! ? and new lines), a sentence longer than
// k_subtitle_chars split again at its words.
inline constexpr usize k_subtitle_chars = 84;
LipSync bake_lipsync(const Sound& sound, std::string_view text = {}, std::string_view speaker = {});

// The shapes' weights (0 to 1) at `seconds` into the line (between its
// frames; past its end or before its start: all 0).
std::array<float, k_viseme_count> sample_visemes(const LipSync& sync, double seconds);
// The subtitle line showing at `seconds` (null: none).
const SubtitleLine* subtitle_at(const LipSync& sync, double seconds);

// Saved beside the sound (`line.wav` -> `line.lipsync`): JSON, the frames
// base64 (k_viseme_count bytes each). nullopt and `error` for a file that
// is not one, or out of its limits.
std::string save_lipsync(const LipSync& sync);
std::optional<LipSync> load_lipsync(std::string_view text, std::string& error);
// `path` with its extension changed to .lipsync.
std::string lipsync_path_for(std::string_view sound_path);

} // namespace giant::audio
