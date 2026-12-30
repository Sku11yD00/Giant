// Auto exposure's arithmetic (RenderSettings::auto_exposure), on the CPU.
//
// post.slang's cs_histogram counts the lit pixels' brightness (luminance of
// the light before exposure) into k_exposure_bins bins: bin 0 for black and
// anything under 2^k_exposure_low, bins 1 on even in stops up to
// 2^k_exposure_high (the last also takes anything brighter). Read back a
// frame or two later, the middle of it (between two fractions of the
// pixels, darkest first) gives the scene's brightness in stops; the
// exposure that brings that to middle grey is eased towards, a few stops a
// second, as eyes adapt. Layout: the bins are u32 counts, in order.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <limits>
#include <span>

namespace giant::render {

inline constexpr u32 k_exposure_bins = 64;
inline constexpr float k_exposure_low = -16.0f; // stops (log2 of the light): bin 1 starts here
inline constexpr float k_exposure_high = 8.0f;  // and the last ends here
inline constexpr float k_middle_grey = 0.18f;

// The brightness in stops the bin stands for (its middle; bin 0: k_exposure_low).
float exposure_bin_stops(u32 bin);

// The average brightness in stops of the pixels from fraction `low` to
// `high` of them (0 to 1, darkest first), bin 0 (black) left out. False
// with nothing counted past it (all black: the exposure is held).
//
// `drop_below` (stops; 0 or less: none): pixels more than that under the
// brightness of the `reference` fraction of them (0 to 1, darkest first)
// are left out as bin 0 is. By day the black of space (a camera tens of
// km up) filled most of the view: metered with the lit planet, it pushed
// the exposure to its most and the planet's limb burnt white.
bool histogram_stops(std::span<const u32> bins, float low, float high, float& stops, float drop_below = 0.0f,
                     float reference = 0.85f);

// The exposure (in stops: log2 of the multiplier) that brings a scene
// `scene_stops` bright to middle grey, raised by `compensation` stops and
// kept within [min_stops, max_stops]; but a scene that asks for more than
// max_stops is left no more than `dark_stops` under middle grey (a wood's
// shade and a moonlit night stay darker than day at max_stops, and a
// moonless night, which asks for 7 stops more, is not left black). No
// dark_stops (not finite, or negative): max_stops is the end. `outside_stops`:
// the brightness of open ground outside (outside_stops(); not finite: not
// known). Past max_stops the exposure goes no further than the dark outside
// asks for: by day an unlit tunnel stays dark, as eyes used to the day see
// it, by a moonless night it is lifted as the land is.
float exposure_target(float scene_stops, float compensation, float min_stops, float max_stops, float dark_stops,
                      float outside_stops = -std::numeric_limits<float>::infinity());

// About how bright open ground is in this light (stops, as scene_stops): a
// grey of 0.2 under the whole sky, the sun or moon on it as if seen through
// thick cloud (k_outside_cloud: the limit gives way too early rather than
// leave a storm's land black). -infinity: no light at all.
inline constexpr float k_outside_cloud = 0.1f;
inline constexpr float k_outside_low = 0.13f; // of it at a sun on the horizon
float outside_stops(const Vec3& sun_direction, const Vec3& sun_light, const Vec3& sky_light);

// `scene_stops` (the view's metered brightness) raised, so that the exposure comes out lower, where the
// view's bright part (`bright_stops`: its 90th to 98th pixels of a hundred) would come out more than
// k_bright_over stops over middle grey: by what it is over, at most k_bright_most stops. In a wood the
// shade between the trunks is most of what is metered, and the sunlit ground in it came out near white
// (203/214/166 of 255 where open ground gives 101/113/92; the owner's machine, 2026-12-29: the ground 2 to
// 2.6 stops over the mean). Only a bright part that is daylight counts: one as bright as open ground in
// this light (`outside`: outside_stops) in full, less down to k_bright_under stops under that, and none
// below. A room's walls by a window, a lamp's pool and a tunnel's lit end are far under the open (rooms by
// day measured 3.8 to 6.7 stops under it) and never darken the room; sun on the floor of a room does, as
// it does on a porch. `sun_height` (the sun's direction, y): in full from 0.35, none at 0.1 and under,
// as outside_stops takes the sky: at dusk a lamp is as bright as the land. (The gap to the mean was tried
// as the test and dropped: a denser wood is as far apart as a window, and the fade swung the exposure.)
inline constexpr float k_bright_over = 1.0f;
// (On the owner's machine, 2026-12-30, a maple wood at five times of day: metered alone it sat at the
// exposure's limit, 12.1, its sunlit ground 12 times middle grey; with this 2 to 3 times, at 1.5 to 2.9.
// Sunlit ground filling a twelfth of the view was missed by the 85th to 95th pixels, and 2 stops were
// too few: both from the counts read back, last_frame's `bins`.)
inline constexpr float k_bright_low = 0.90f;  // the bright part: from this share of the lit pixels
inline constexpr float k_bright_high = 0.98f; // to this
inline constexpr float k_bright_most = 2.5f;
inline constexpr float k_bright_under = 1.5f;
float bright_part_kept(float scene_stops, float bright_stops, float outside, float sun_height);

// A target held `lift` stops lighter (a snowfield, metered down to mid grey), never past
// `max_stops` by it: a view the limit already holds back (a wood, a room) gets none. A lift
// under 0 or no number: none.
float exposure_lifted(float target, float lift, float max_stops);
// The most any exposure is, whatever is asked (stops).
inline constexpr float k_exposure_most = 20.0f;

// `current` moved towards `target` by at most `up` stops a second when
// brightening and `down` when darkening, over `seconds`.
float ease_exposure(float current, float target, float up, float down, float seconds);


// Lightning on the screen, kept from whiting it out at a night's wide-open
// exposure. `flash_seen`: Lighting::flash as shading takes it at `exposure`:
// never more than lights a white surface to k_flash_most before tone mapping.
// `glare_seen`: how much of a bolt's or a lit cloud's own brightness is kept:
// all of it up to exposure 1, then less as the exposure opens (as bright on
// the screen as at exposure 1, no brighter).
inline constexpr float k_flash_most = 0.2f;
float flash_seen(float flash, float exposure);
float glare_seen(float exposure);

} // namespace giant::render
