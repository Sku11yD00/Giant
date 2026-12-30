// Sounds: made here (a gunshot's report, a bullet's crack, a click, a
// tone) until there are recorded ones, and WAV files read and written.
#pragma once

#include "giant/audio/mixer.h"
#include "giant/core/types.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace giant::audio {

// A rifle's report at the muzzle: the blast (a sharp edge, then noise
// that dies in about 0.2 s) over a low thump. Peak about 1.
Sound synth_gunshot(u32 seed = 1);
// A supersonic bullet's crack as it passes: an N-wave about half a millisecond long.
Sound synth_crack();
// A short tick (for tests and timing: its edge is one sample).
Sound synth_click();
// A bullet striking: a short knock of noise (about 40 ms).
Sound synth_impact(u32 seed = 7);
// A person's foot put down hard (0.35 s; peak 1): the thud of the weight landing (a tone falling
// from 170 Hz to 75 Hz and its octave), the slap of the sole, the ground giving (noise at 250 to
// 900 Hz) and the grit under it. Played slower for something larger (Play::rate): a giant's is
// lower and longer by as much, and at 0.4 still within what ordinary speakers play.
Sound synth_footfall(u32 seed = 23);
// A giant's growth pulse (3 s; peak 1): a surge (a tone falling from 260 Hz to 55 Hz over a
// third of a second, with its octave and fifth), a throb under it (34 and 47 Hz, fading over
// two seconds), the body stretching (a creak: rough noise in a narrow band gliding from 160 to
// 620 Hz), a rush of air, a crackle that thins out, and a wavering ring at 1.1 kHz that rises
// as the rest fades. Played slower for something larger (Play::rate), as a footfall.
Sound synth_growth_pulse(u32 seed = 41);
// Something going into water (water plan W5e; peak 1): a splash (1.2 s:
// the slap on the surface, the spray falling back, the low thump of the
// hole closing and a run of bubbles) for anything big, a plop (0.25 s: a
// small click and one rising bubble) for something small.
Sound synth_splash(u32 seed = 13);
Sound synth_plop(u32 seed = 17);
// Things breaking (each peak 1; played slower for something bigger, Play::rate):
// masonry coming apart (1.1 s: the crack, a low jolt, then bits knocking
// down, fewer and fewer), wood snapping (0.6 s: a sharp crack and fibres
// tearing after it), glass shattering (1.2 s: a bright burst, then shards
// ringing as they land), metal struck and torn (1.4 s: partials of no one
// pitch, with a buzz at first), something heavy landing (0.9 s: a low boom
// and what it shakes loose), and a joint groaning under its load (1 s:
// rough stick and slip, rising).
Sound synth_crumble(u32 seed = 51);
Sound synth_snap(u32 seed = 53);
Sound synth_shatter(u32 seed = 57);
Sound synth_clang(u32 seed = 59);
Sound synth_thud(u32 seed = 61);
Sound synth_creak(u32 seed = 67);
// A limb swung through the air (0.45 s; peak 1): a breath of wind that rises and falls, no knock
// in it. Played slower for something bigger, it is a longer and lower rush.
Sound synth_swing(u32 seed = 73);
// An explosion near (2.4 s; peak 1): the front's edge, the blast's low roar falling away, and what
// it threw up coming down. Far off the air has taken all but the roar (the mixer's lowpass).
Sound synth_explosion(u32 seed = 71);
// Made into a loop (how the water's loops are): `made` holds `n` samples
// and `fade` more, which are cross-faded (equal power) into its start, so
// played round and round there is no seam; then set to `rms` (no peak past
// 0.95). Too short a `made`: `n` and `fade` cut to what there is.
Sound make_loop(std::vector<float> made, usize n, usize fade, float rms);
// Water, made to be played round and round (Ambience: their ends
// cross-faded into their starts; RMS about 0.12 to 0.15):
// little waves lapping at a shore (8 s), a river running (6 s: rushing
// noise and bubbles), and under water (6 s: a low rumble, a bubble now
// and then).
Sound synth_lapping(u32 seed = 3);
Sound synth_river(u32 seed = 5);
Sound synth_underwater(u32 seed = 9);
Sound synth_fire(u32 seed = 21); // a fire near: a low roar that comes and goes, and crackling
// The weather, played round and round the same way (RMS about 0.12):
// rain falling in the open (8 s: a hiss of many small drops, 1.5 to 9 kHz,
// and nearer drops heard one by one, some 45 a second), rain on a
// roof overhead (8 s: duller, 200 Hz to 2.5 kHz, each drop a short knock),
// and the wind (12 s: low noise whose pitch and loudness rise and fall as
// it gusts, a faint whistle on the stronger gusts).
Sound synth_rain(u32 seed = 21);
// Thunder, played once (9 s): the crack of the strike (a burst of noise, its highs gone in a
// tenth of a second), claps after it as the rest of the channel is heard, and the long roll
// dying away under 150 Hz. Heard far off the air has taken the crack (the mixer's lowpass):
// only the roll is left. Peak 1.
Sound synth_thunder(u32 seed = 31);
Sound synth_rain_roof(u32 seed = 23);
Sound synth_wind(u32 seed = 27);
// A sine of `hz` for `seconds`, faded in and out over 5 ms.
Sound synth_tone(float hz, float seconds, float level = 0.5f);

// 16-bit PCM or 32-bit float WAV, mono or stereo (mixed to mono), any rate
// (resampled to k_sample_rate). nullopt: not one it reads.
std::optional<Sound> decode_wav(std::span<const u8> bytes);
std::optional<Sound> load_wav(const std::string& path);
// Interleaved float frames as 16-bit PCM at k_sample_rate (1 to 8 channels; else empty).
std::vector<u8> encode_wav(std::span<const float> interleaved, u32 channels);
// Its parts, for a WAV written a piece at a time (a long sound track never
// held whole): the 44-byte header for `data_bytes` of 16-bit PCM at
// k_sample_rate (1 to 8 channels; else empty), the most frames one holds
// (a RIFF size is 32 bits), and samples appended as 16-bit PCM (clamped to
// -1..1, NaN as 0).
std::vector<u8> wav_header(u32 data_bytes, u32 channels);
u32 wav_most_frames(u32 channels);
void append_pcm16(std::vector<u8>& out, std::span<const float> samples);
bool save_wav(const std::string& path, std::span<const float> interleaved, u32 channels);

} // namespace giant::audio
