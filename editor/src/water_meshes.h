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
// times its waves). The sea rides the swell (render::Underwater::swell).
inline constexpr double k_camera_water_margin = 2.0;
render::Underwater camera_water(std::span<const world::Water> water, const DVec3& camera, float swell_most = 0.0f);

class WaterMeshes {
public:
    // A river's rapids (render::WaterVertex::rapids), each stretch's own
    // (its corners its own): none where its surface falls less than this a
    // metre, the most from k_rapids_full (a waterfall too).
    static constexpr double k_rapids_from = 0.02;
    static constexpr double k_plunge = 1.5; // below a fall: its white fades over this many times its drop (its width, 4 m at least)
    static constexpr double k_plunge_slope = 0.35; // a fall's stretches (WaterFalls::k_fall_slope)
    static constexpr double k_plunge_least = 1.5;  // metres a fall drops in all, at least (WaterFalls::k_fall_least)
    static constexpr double k_rapids_full = 0.1;
    // A river's surface slope given to the renderer (render::WaterVertex::slope_*,
    // a waterfall's too) is at most this (metres a metre).
    static constexpr double k_slope_most = 10.0;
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
    static constexpr double k_plume_side = 1.5;
    static constexpr float k_churn_per_speed = 0.15f;
    static constexpr float k_churn_most = 0.35f;
    static constexpr double k_churn_widths = 2.0;
    static constexpr double k_plume_piece = 0.125;

    // Follows the scene's water (bodies that changed made again).
    void update(std::span<const world::Water> water);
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
    };
    void assemble();
    // A river's plume out in a lake or the sea from its mouth (river_plume):
    // how far it reaches, the width and half-width it starts at, its speed,
    // how white it churns where it comes in and how white the river is at its
    // mouth, and its surface's slope (level water: none).
    struct Plume {
        double reach = 20.0, width = 1.0, half = 0.5;
        float speed = 0.0f, churn = 0.0f, rapids = 0.0f, slope_x = 0.0f, slope_z = 0.0f;
    };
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
