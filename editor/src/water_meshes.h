// The scene's lakes, rivers and sea as the renderer's water
// (render::FrameInput::water_* and seas, water plan W2c): a lake's shore
// cut into triangles at its level (ear clipping), a river as a strip down
// its path (each point's width, level and flow; rapids where it falls
// steeply), the sea as a render::SeaSurface (its level and look: the
// renderer draws its rings round the camera, between the triangles lower
// than it and the rest, which show over it). Each body's triangles are kept and made again
// only when that body's shape changes (its look and a lake's level are put
// on as they are) (the scene's water is compared: its edits come from many
// places). The water pass draws over itself in order, so bodies are put
// lowest first: where surfaces overlap the highest shows, as the physics
// has it. Each visible body has its own look.
#pragma once

#include <functional>

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "giant/world/scene.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace giant::editor {

// A simple polygon's triangles (x, z; either winding), as index triples
// into `points`, by ear clipping. A shore that crosses itself (or has no
// area, or fewer than 3 points) gives none and `whole` false; points on
// top of the one before are dropped.
std::vector<u32> clip_ears(std::span<const world::WaterPoint> points, bool& whole);

// A body's look as the renderer takes it.
render::WaterLook water_look(const world::Water& water);

// The water the camera is in (render::FrameInput::underwater, water plan
// W3): the body over the camera's place (x, z) where its surface wins
// (world::water_at), whether the camera is under it or not (the renderer
// splits the view where the near plane meets it); off where there is none,
// or the camera is more than k_camera_water_margin over every surface (a
// sea's over its highest crest: `swell_most` metres, world::swell_most,
// times its waves; and `giants` metres of giant waves). The sea rides the swell (render::Underwater::swell).
inline constexpr double k_camera_water_margin = 2.0;
render::Underwater camera_water(std::span<const world::Water> water, const DVec3& camera, float swell_most = 0.0f,
                                double giants = 0.0);

class WaterMeshes {
public:
    // A river's rapids (render::WaterVertex::rapids), each stretch's own
    // (its corners its own): none where its surface falls less than this a
    // metre, the most from k_rapids_full (a waterfall too); less where a low
    // one is short for a broad river (k_white_short_least).
    static constexpr double k_rapids_from = 0.02;
    static constexpr double k_plunge = 1.5; // below a fall: its white fades over this many times its drop (its width, 4 m at least)
    static constexpr double k_fall_slope_span = 1.5; // metres of a fall's sheet each way its slope at a row is taken over
    static constexpr double k_plunge_boil = 0.5;   // of its width past where its sheet lands (2 m at least): all white
    static constexpr double k_plunge_patchy = 0.45; // the white left at the pool's end: patches of foam from there
    static constexpr double k_plunge_trail = 4.0;   // times the pool's reach: the patches carried on, thinning to none
    static constexpr double k_plunge_slope = 0.35; // a fall's stretches (WaterFalls::k_fall_slope)
    static constexpr double k_plunge_least = 1.5;  // metres a fall drops in all, at least (WaterFalls::k_fall_least)
    static constexpr double k_rapids_full = 0.1;
    static constexpr double k_white_gathers = 1.0; // metres above where it steepens that its white begins
    static constexpr double k_white_broad = 0.8;       // but on a river broader than this many metres (next line), below a rapid that came down (one of less: half its length at most)
    static constexpr double k_white_broad_from = 6.0;  // a metre or more, over this share of what it is broader by (above it, half that)
    static constexpr double k_white_broad_whole = 8.0; // broader than that by this many metres, never over less than k_white_carried says either
    static constexpr double k_white_broad_most = 40.0; // metres, at most
    static constexpr double k_white_short_least = 0.25; // of its white a low rapid shorter than half a broad river's width keeps
    static constexpr double k_white_carried = 3.0; // below a rapid its white thins out over this times its drop (a width, 4 m at least, at most)
    static constexpr double k_slope_same = 0.01;   // metres a metre: slopes this near alike need no corners of their own to turn at
    static constexpr double k_slope_turns = 0.5;   // metres from where two stretches meet over which the surface turns from one's slope to the other's
    // A river's surface slope given to the renderer (render::WaterVertex::slope_*,
    // a waterfall's too) is at most this (metres a metre).
    static constexpr double k_slope_most = 10.0;
    // A fall's sheet (render::WaterVertex::fall_time): the water leaves each lip of the fall level, at
    // k_fall_lip times the river's speed (k_fall_lip_least to k_fall_lip_most metres a second: it quickens
    // coming to the edge), and falls free, thrown out in an arc clear of the rock; where the river's own
    // surface is higher than the arcs from every lip above (a gentler stretch: rock), it runs down that.
    // It stays in the river's channel (between its banks, as far down the river as it is thrown: the
    // ground is cut along that, and a sheet thrown straight on past a bend would lie on the bank). It
    // lands where the arc meets the river below the fall (on its level there, however that slopes), or
    // straight on out in the lake or sea the river ends in; a river that ends in the air ends its sheet
    // there (straight down from its end). A row across it at every path point it passes and, in the
    // air, every k_fall_row_time of falling at least (k_fall_rows_free over a free fall; wider apart down
    // a fall of hundreds of rows). A fall whose lip another's sheet flies over is none of its own.
    static constexpr double k_fall_lip = 1.3;
    static constexpr double k_fall_lip_least = 1.0;
    static constexpr double k_fall_lip_most = 8.0;
    static constexpr double k_fall_row_time = 0.05;
    static constexpr double k_fall_rows_free = 48.0;
    // The water's speed leaving a fall's lip, for a river running at `flow`.
    static double fall_lip_speed(double flow);
    struct FallRow {
        double x = 0.0, z = 0.0; // its middle
        double y = 0.0;          // its level
        double half = 0.0;       // half its width
        double tx = 1.0, tz = 0.0; // the way the river goes there (level, unit)
        double along = 0.0;      // level metres down the river from the fall's top
        double time = 0.0;       // seconds the water has been falling
        bool air = false;        // thrown clear (else running down the river's own surface)
        usize stretch = 0;       // the river's stretch it is over (its upper point), and how far along that
        double part = 0.0;
        double past = 0.0;       // metres past the river's end (out in the still water it ends in)
    };
    struct FallSheet {
        usize top = 0;  // the path points the fall's steep stretches run between
        usize foot = 0;
        std::vector<FallRow> rows; // from its top to where it lands, two at least
    };
    // A river's falls (each run of stretches dropping k_plunge_slope a metre or more, k_plunge_least or
    // more in all), in order down it: none for water that is no river, hidden, or not flowing.
    // `still_below`: the river ends in a lake or the sea at `still_level` (a fall at its end lands out on that).
    static std::vector<FallSheet> fall_sheets(const world::Water& river, bool still_below, double still_level = 0.0);
    static std::vector<FallSheet> fall_sheets(std::span<const world::Water> water, const world::Water& river);
    // A river's mouth (where it runs on into a lake or the sea): its current
    // carried out as a plume (river_plume), k_plume_widths of its width long
    // (k_plume_least to k_plume_most metres), k_plume_fan times as wide at its
    // end, its sides slowing over k_plume_side widths; churning white where it
    // comes in (k_churn_per_speed a metre a second, at most k_churn_most) over
    // k_churn_widths; cut across every k_plume_piece of its length.
    static constexpr double k_plume_widths = 6.0;
    static constexpr double k_plume_least = 20.0;
    static constexpr double k_plume_most = 300.0;
    static constexpr double k_plume_fan = 2.5;
    static constexpr double k_plume_side = 0.75;
    static constexpr double k_plume_thins = 3.0; // widths out over a sea by which it has thinned out to nothing
    static constexpr double k_mouth_widths = 1.5; // widths up a river from its mouth over which it thins out over its plume
    static constexpr double k_mouth_most = 40.0;  // metres, at the most
    static constexpr double k_mouth_rise = 0.6;   // and no higher than this over its mouth, metres
    static constexpr double k_mouth_near = 0.02, k_mouth_over = 0.15; // metres over the sea: a plume thins out from the second on, all it does by the first
    // A river's steps' lips, bowed down the river (`bow`): a stretch this short, dropping this much and this steeply
    // is a step; its lip bows this share of the width, so many metres at most; a row gathers no more than this share
    // of the way to the next; columns so many metres apart; straight again within so many metres of its course's wrap.
    static constexpr double k_bow_step = 6.0, k_bow_drop = 0.04, k_bow_slope = 0.1, k_bow_share = 0.12, k_bow_most = 1.8, k_bow_gather = 0.45,
                            k_bow_column = 1.8, k_bow_wrap = 8.0;
    static constexpr usize k_bow_corners = 12800; // its points times its columns, at the most
    static constexpr float k_churn_per_speed = 0.15f;
    static constexpr float k_churn_most = 0.35f;
    static constexpr double k_churn_widths = 2.0;
    static constexpr double k_plume_piece = 0.125;
    static constexpr double k_plume_fine = 2.0; // metres: a plume's corners apart on a sea (it rides the swell)

    using Ground = std::function<std::optional<double>(double x, double z)>;
    // The water as its rivers meet the still water at their last ends, whatever levels they were given and whichever
    // was made first; the scene's own is not touched (take the sea away and the river runs on as it did). A river that
    // runs on under the sea is trimmed where it comes down to its level (all of it under: its path emptied, nothing
    // drawn, its look kept so that looks count as the scene's bodies do). One that runs down under a lake it ends in
    // stands at the lake's level from there on; one all under it is emptied where the lake is over its start too, else
    // raised if by no more than k_meet_over. One that ends at most that over a lake it lies in, or over the sea where
    // `ground` is under the sea's level, comes down to it over its last k_meet_widths widths, unless it ends in another
    // river. (Only a river that ended at the very level had a mouth: any other met the water in a hard line.)
    // None: every river already does (nothing copied). Called when the water changes, not each frame.
    static std::optional<std::vector<world::Water>> meet_still(std::span<const world::Water> water, const Ground& ground = {});
    static constexpr float k_meet_over = 1.0f; // metres
    static constexpr double k_meet_widths = 2.0;
    // A river drawn from wide to narrow in a step (a recipe's is laid as wide as a lake's walls reach where it runs into
    // it, 19 m from 11 a metre before) has its current's streaks drawn out into a line from bank to bank there (PC
    // water_meet1). It narrows k_width_ease metres a metre instead, as far as `ground` beside it stands over the water
    // all the way out and hides what is laid under it; never from a waterfall's lip to where its sheet comes down nor
    // about a sharp bend. Its own points all stay, k_max_water_points at most. Whether it changed any of `path`.
    static bool ease_widths(std::vector<world::RiverPoint>& path, const Ground& ground);
    static constexpr double k_width_ease = 0.35;
    static constexpr double k_ease_jump = 1.0; // metres narrower in a step, less is left
    static constexpr double k_ease_look = 0.5; // metres from look to look out at the ground beside it
    static constexpr double k_ease_most = 40.0; // metres wider than its own, at most
    static constexpr double k_ease_bend = 0.985; // the cosine of a sharp bend's turn (10 degrees)
    // Whether any of its stretches goes from wide to narrow, or back, in such a step.
    static bool steps_in_width(std::span<const world::RiverPoint> path);

    // Follows the scene's water (bodies that changed made again).
    void update(std::span<const world::Water> water, const Ground& ground = {});
    // The water as last met: the scene's, its rivers met with the still water they end in (meet_still).
    std::span<const world::Water> met() const { return m_met ? std::span<const world::Water>(*m_met) : std::span<const world::Water>(m_seen); }
    // And as it is drawn: a river's sudden widths eased too (its points are then no more the scene's).
    std::span<const world::Water> laid() const { return m_eased ? std::span<const world::Water>(*m_eased) : met(); }
    // A rectangle (x0, z0, x1, z1) left out of the lakes' and rivers'
    // surfaces (the triangles crossing it cut at its sides), or none: where
    // the water that moves is drawn instead (WaterWake's window). Seas are
    // the renderer's and stay whole.
    struct Cut {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        bool operator==(const Cut&) const = default;
    };
    void set_cut(std::optional<Cut> cut);

    std::span<const render::WaterVertex> vertices() const { return m_vertices; }
    std::span<const u32> indices() const { return m_indices; }
    std::span<const render::WaterLook> looks() const { return m_looks; }
    std::span<const render::SeaSurface> seas() const { return m_seas; }
    // The lakes' still surfaces as the renderer's reflectors (water's:
    // render::Reflector::water), each the rectangle round its shore at its
    // level. (The seas' the renderer makes itself; a river's surface slopes.)
    std::span<const render::Reflector> reflectors() const { return m_reflectors; }
    // Of indices(), how many come before the seas (bodies lower than the
    // lowest sea: drawn under it, render::FrameInput::water_indices_under_seas).
    u32 indices_under_seas() const { return m_under_seas; }
    // Changes whenever vertices(), indices() or looks() do (render::FrameInput::water_version).
    u64 version() const { return m_version; }
    u32 rebuilds() const { return m_rebuilds; } // bodies cut again (lakes and rivers), so far
    u32 broken_lakes() const { return m_broken; } // lakes not drawn: their shore crosses itself (or has no area)

private:
    // One body's own triangles, kept while it stays the same.
    struct Body {
        world::Water water;
        std::vector<render::WaterVertex> vertices; // look 0 (set when put together)
        std::vector<u32> indices;                  // into `vertices`
        bool broken = false;
        std::vector<u8> still; // its points out in a lake (or the sea, at its last end) at its ends (rivers; empty: none)
        u64 still_key = 0;     // the still water its plume is kept inside (rivers with a plume; else 0)
        // The still water its first end and its last lie in, by name (rivers; none: empty): a plume's corners
        // take that water's look when put together (WaterVertex::look 1 and 2 until then), so a plume is
        // lit as the lake or the sea it lies on and shows no edge where its current has died away.
        std::string still_name[2];
    };
    void assemble();
    // A river's plume out in a lake or the sea from its mouth (river_plume):
    // how far it reaches, the width and half-width it starts at, its speed,
    // how white it churns where it comes in and how white the river is at its
    // mouth, and its surface's slope (level water: none).
    // A fall's plunge pool as it lies along the river below: how white, `on` metres past a point.
    struct Pool {
        double from = 0.0;  // metres below its fall's foot, at this point
        double flat = 0.0;  // all white as far as this
        double reach = 0.0; // thinning to patches over this (0: no pool here)
        double trail = 0.0; // the patches thinning to none over this
        double white(double on) const {
            if (!(reach > 0.0)) return 0.0;
            const double d = from + on;
            if (d <= flat) return 1.0;
            if (d <= flat + reach) return 1.0 - (1.0 - k_plunge_patchy) * (d - flat) / reach;
            return std::max(k_plunge_patchy * (1.0 - (d - flat - reach) / trail), 0.0);
        }
    };
    static constexpr usize k_pools_most = 4; // falls' pools kept at a point (the whitest there)
    struct Plume {
        double reach = 20.0, width = 1.0, half = 0.5;
        float speed = 0.0f, churn = 0.0f, rapids = 0.0f, slope_x = 0.0f, slope_z = 0.0f;
        Pool pool; // a fall's that reaches the mouth (from: at the mouth)
        // The river's course at the mouth (render::WaterVertex::course_along there; under 0: none) and which
        // way it runs on out (1 downstream, -1 up, where the course goes on under 0: a turn is added): the plume keeps the river's foam pattern, so the river's
        // white thins out over it with its speed and does not end at a line across the mouth.
        double course = -1.0, course_way = 1.0;
        // The still water it lies on: which of its river's ends (1 the first, 2 the last; 0: none known), and
        // whether that is a sea (its corners ride the swell, as the sea under them).
        u32 still = 0;
        bool swell = false;
        double still_level = 0.0; // that water's level
    };
    // How far a plume `over` metres over a sea's level lies on that sea (1: at its level; 0: over its bed alone).
    static double near_still(double over);
    // The columns a plume `widest` metres wide at most is cut in (fine on a sea, whose swell it rides).
    static u32 plume_columns(bool swell, double widest);
    // One end of a piece of plume: where, its level and width, which way is
    // downstream there, and how far out from the mouth.
    struct PlumeEnd {
        double x = 0.0, z = 0.0;
        float level = 0.0f;
        double width = 0.0, tx = 1.0, tz = 0.0, into = 0.0;
    };
    // A piece of plume from `a` to `c`: its corners.
    // `inside` (given): whether a place lies in the still water the plume runs
    // out into; its sides are drawn in to stay inside (never past its shore).
    static void river_plume(const Plume& plume, const PlumeEnd& a, const PlumeEnd& c,
                            std::vector<render::WaterVertex>& vertices, std::vector<u32>& indices,
                            const std::function<bool(double, double)>& inside = {});
    std::vector<Body> m_bodies; // as the scene has them
    std::vector<world::Water> m_seen;
    std::optional<std::vector<world::Water>> m_met;
    std::optional<std::vector<world::Water>> m_eased; // (m_met's, or the scene's, with its rivers' widths eased)
    // Each look at the ground the two were laid by, k_looks_again of them looked at again a frame.
    struct Look {
        double x, z;
        std::optional<double> height;
    };
    static constexpr usize k_looks_again = 256;
    std::vector<Look> m_looked;
    usize m_look_next = 0;
    bool m_grounded = false; // laid by any ground
    bool m_built = false;
    std::optional<Cut> m_cut;
    u64 m_version = 0;
    std::vector<render::WaterVertex> m_vertices;
    std::vector<u32> m_indices;
    std::vector<render::WaterLook> m_looks;
    std::vector<render::SeaSurface> m_seas; // lowest first
    std::vector<render::Reflector> m_reflectors;
    u32 m_under_seas = 0;
    u32 m_rebuilds = 0;
    u32 m_broken = 0;
};

} // namespace giant::editor
