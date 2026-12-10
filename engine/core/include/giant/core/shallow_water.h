// Water that moves (the living-ground plan, piece 3; in core so world and
// render share it, as they do wind): the shallow-water
// equations on a grid of square cells over the ground, where something
// has disturbed it (a giant's foot in a river, a dam let go). The GPU runs
// this on pages of 64 x 64 cells near the camera; this is the same
// arithmetic on the CPU, step for step, for tests to hold the GPU's to and
// for small grids the CPU can afford.
//
// Each cell keeps its bed, a lift over it (what stands in the water this
// step: a foot, a fallen trunk: water flows round it and is pushed off it
// as off raised ground), and the depth of water over both. Each face
// between two cells keeps the water's speed across it (a staggered grid:
// u on the faces across x, w on those across z). A step:
//   1. carries the speeds along with the water, in the form that keeps
//      momentum (Stelling and Duinmeijer): water flowing into a face's
//      cells brings its speed, so a river keeps its speed through a bend,
//      shoots over a lip and a dam break runs out as fast as it should;
//   2. speeds up each face down the slope of the water's surface (g times
//      the difference in level over the spacing), slowed by the bed's
//      roughness (Manning's n), kept under `max_courant` cells a step;
//   3. moves water across each face: its speed times the depth on the side
//      it comes from (upwind), so water never comes out of a dry cell;
//   4. scales down what leaves a cell where it would take more than the
//      cell holds (the virtual-pipes model's rule), so depth never goes
//      under 0 and not a drop is made or lost but by sources, open edges
//      and held cells (all counted in drained()).
// A still lake stays exactly still over any bed (the surface is level, so
// no face speeds up). Steps longer than stable_step() may ring.
#pragma once

#include "giant/core/types.h"

#include <array>
#include <span>
#include <vector>

namespace giant {

struct ShallowWaterSettings {
    float gravity = 9.81f;   // m/s^2
    float roughness = 0.03f; // Manning's n (0: no friction)
    float min_depth =
        1.0e-3f; // metres: shallower counts as dry (nothing moves out of it); 1e-6 at least
    float max_courant = 0.5f; // the most of a cell water may cross in a step (over 0, at most 0.5)
};

// What happens at the grid's edge on each side: water stops (a wall; but
// see set_held_velocity: held water runs through one) or
// leaves as it comes (open: it flows on out at the speed it reaches the
// edge with, never in).
enum class WaterEdge : u8 { wall, open };
enum class GridSide : u8 { west, east, south, north }; // -x, +x, -z, +z

class ShallowWater {
  public:
    // width x height cells `spacing` metres a side, all dry on a bed at 0.
    ShallowWater(u32 width, u32 height, float spacing, ShallowWaterSettings settings = {});

    u32 width() const { return m_width; }
    u32 height() const { return m_height; }
    float spacing() const { return m_spacing; }
    const ShallowWaterSettings& settings() const { return m_settings; }
    usize cells() const { return static_cast<usize>(m_width) * m_height; }
    usize cell(u32 i, u32 j) const { return static_cast<usize>(j) * m_width + i; }

    // Per cell (cell(i, j)): the ground, what stands on it this step, and
    // the water's depth over both (metres; never under 0). Set lift()
    // directly to stand something in the water with its water lifted onto
    // it (it runs off, half a cell a step at most), or by set_lift to push
    // it aside.
    std::vector<float>& bed() { return m_bed; }
    std::vector<float>& lift() { return m_lift; }
    std::vector<float>& depth() { return m_depth; }
    const std::vector<float>& bed() const { return m_bed; }
    const std::vector<float>& lift() const { return m_lift; }
    const std::vector<float>& depth() const { return m_depth; }
    // Cells held at a level (not finite: free, as all are at first), and
    // how fast (1/s; 0: free) each step pulls their water to it (or dry
    // where the ground stands over it) and calms it there, what that takes
    // or gives counted in drained(). A band of them round a window cut
    // from a lake or a river, pulled harder towards the edge (a sponge:
    // 4 cells, up to 10/s, takes in waves without sending them back), is
    // the water beyond: it flows in to fill what the window lost and takes
    // what runs out, as the rest of the lake would. A single ring pulled
    // at once is a wall to waves: they come back off it.
    std::vector<float>& hold() { return m_hold; }
    const std::vector<float>& hold() const { return m_hold; }
    std::vector<float>& hold_rate() { return m_hold_rate; }
    const std::vector<float>& hold_rate() const { return m_hold_rate; }
    // The speed held water is calmed to, across each face (m/s; the
    // speeds' layouts; 0 at first: a lake's). A river's own, so the band
    // lets it in and out as fast as it runs beyond the window: calmed to
    // none, it would have to start from rest inside (a step down at the
    // window's upstream side, a standing wave further on).
    std::vector<float>& hold_speed_x() { return m_hold_u; }
    const std::vector<float>& hold_speed_x() const { return m_hold_u; }
    std::vector<float>& hold_speed_z() { return m_hold_w; }
    const std::vector<float>& hold_speed_z() const { return m_hold_w; }
    // The water's surface (or the top of what is there where it is dry).
    float level(usize c) const { return m_bed[c] + m_lift[c] + m_depth[c]; }
    // What stands in the water from now on (a cell each; not finite: as
    // it was; under 0: 0), the water a cell's rise takes (as much of its
    // depth as it rises by) pushed in equal shares to the cells beside it
    // (of eight) not rising: a foot coming down pushes its water off to
    // its rim, in no time and not a drop lost. A cell with none beside it
    // to take it (the middle of a wide foot set down at once) keeps it on
    // top, to run off. Where lift falls, the water stays as deep (the
    // hole left fills from round it).
    void set_lift(std::span<const float> lift);

    // Speeds across the faces (m/s, + along x or z): u at face (i, j),
    // i in 0..width, between cells (i - 1, j) and (i, j), at
    // [j * (width + 1) + i]; w at face (i, j), j in 0..height, between
    // cells (i, j - 1) and (i, j), at [j * width + i].
    const std::vector<float>& speed_x() const { return m_u; }
    const std::vector<float>& speed_z() const { return m_w; }
    // The water that crossed each face last step (m^2/s: speed times the
    // upwind depth, after each cell's share): the next step's carry reads
    // it. Same layouts as the speeds.
    const std::vector<float>& flow_x() const { return m_qx; }
    const std::vector<float>& flow_z() const { return m_qz; }
    // The water's velocity at a cell's middle (its faces' averaged).
    float velocity_x(usize c) const;
    float velocity_z(usize c) const;

    // Sets every face's speed from the cells' velocities (vx, vz: a cell
    // each, m/s): the two cells' mean across a face where both are wet, 0
    // elsewhere and on the grid's edge (a river's flow, as it starts).
    void set_velocity(std::span<const float> vx, std::span<const float> vz);

    // The speeds held water is calmed to (hold_speed_x, hold_speed_z),
    // from the cells' velocities as set_velocity takes them; on the
    // grid's edge the edge cell's own: where that cell is held (and the
    // edge a wall) the water beyond runs through it at that speed, in or
    // out, what crosses counted in drained() (less what came in). So a
    // river cut by a window comes in and leaves as it runs beyond it.
    // (What comes in is that speed times the edge cell's depth: such a
    // cell wants a strong hold_rate, or a rising window draws in more.
    // Held speeds are kept under the step's reach, and a face not held is
    // not looked at; a held one must be a number: set_held_velocity sees
    // to it, the arrays set directly do not.)
    void set_held_velocity(std::span<const float> vx, std::span<const float> vz);
    // Manning's n from now on (0 to 1; no number: as it was). A window cut
    // from a river takes the n at which the river as made neither speeds
    // up nor slows down its slope (n = depth^(2/3) sqrt(slope) / speed).
    void set_roughness(float roughness);

    void set_edge(GridSide side, WaterEdge edge) { m_edges[static_cast<usize>(side)] = edge; }
    WaterEdge edge(GridSide side) const { return m_edges[static_cast<usize>(side)]; }

    // Water poured into a cell each step (cubic metres a second; a river
    // coming in, a spring, rain gathered). Negative: taken out (as much as
    // is there).
    struct Source {
        usize cell = 0;
        float flow = 0.0f;
    };
    std::vector<Source>& sources() { return m_sources; }
    const std::vector<Source>& sources() const { return m_sources; }

    // Moves the water on by `seconds` (one step; nothing for none or a bad
    // number).
    void step(float seconds);
    // The longest step that keeps waves and water within max_courant
    // cells a step (the waves' speed sqrt(g h) and the water's own).
    float stable_step() const;

    // Water held now (cubic metres), and what has left by open edges, been
    // taken by sources and by held cells and run out through held cells on
    // a wall (less what they gave and what ran in: it can be under 0)
    // since the grid was made.
    double volume() const;
    double drained() const { return m_drained; }
    // The fastest the water moves across any face now (m/s).
    float fastest() const;

  private:
    usize face_x(u32 i, u32 j) const { return static_cast<usize>(j) * (m_width + 1) + i; }
    usize face_z(u32 i, u32 j) const { return static_cast<usize>(j) * m_width + i; }
    void carry(float dt);
    void accelerate(float dt);
    void move(float dt);

    u32 m_width = 0;
    u32 m_height = 0;
    float m_spacing = 1.0f;
    ShallowWaterSettings m_settings;
    std::array<WaterEdge, 4> m_edges{WaterEdge::wall, WaterEdge::wall, WaterEdge::wall,
                                     WaterEdge::wall};
    std::vector<float> m_bed, m_lift, m_depth, m_hold, m_hold_rate, m_hold_u, m_hold_w;
    std::vector<float> m_u, m_w;
    std::vector<float> m_u_carried, m_w_carried; // step scratch
    std::vector<float> m_qx, m_qz;               // water across each face last step (m^2/s)
    std::vector<float> m_share; // step scratch: the share of its outflow a cell can give
    std::vector<Source> m_sources;
    double m_drained = 0.0;
};

} // namespace giant
