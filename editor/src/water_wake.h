// Water that moves where the ground is struck (living ground, piece 3b).
// A dent pressed in or beside a lake or a river (a giant's footprint, a
// crater) wakes a window of simulated water round it: render's water sim
// (core's ShallowWater, step for step on the GPU), started from the water
// as it stood on the ground as it was before the dent, on the ground as it
// is now, so the water falls into the new hole and rushes in to fill it.
// A sponge of cells round the window's edge is held at the water's level
// there: the lake or river beyond, giving what the hole takes and taking
// in the waves that run out. A river's water starts at its flow, and runs
// on through the window down the levels held at its two ends.
//
// While it is awake, more dents inside it change its ground (the water
// over them as deep as it was), and the feet of grown characters standing
// in it push it aside: each foot's sole, as its footprint's (while it is
// under the water's level as woken), is a column
// standing out of the water from the ground up (lift), its water pushed to
// its rim as it comes down and the hole left filling as it lifts.
// Its window is cut out of the scene's water as drawn (WaterMeshes::set_cut)
// and drawn by the renderer instead.
//
// One window at a time (a dent outside it does not move it), awake until
// the scene or its water changes, the simulation stops, or it has gone
// still (settled(): then leave() makes lakes of the water it leaves where
// the scene had none, and it sleeps). What floats and swims is given the
// window's surface as the GPU last finished it (float_on).
//
// View state: not undone, not saved.
#pragma once

#include "footfall_state.h"
#include "physics_state.h"
#include "water_meshes.h"

#include "giant/core/ground_carve.h"
#include "giant/core/ground_slump.h"
#include "giant/core/jobs.h"
#include "giant/core/shallow_water.h"
#include "giant/render/renderer.h"
#include "giant/world/hydrology.h"
#include "giant/world/scene.h"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

class WaterWake {
  public:
    struct Settings {
        bool on = true;
        float spacing = 0.0f; // metres a cell (0: by the dent: a quarter of its radius, 0.5 to 4)
        u32 cells = 128;      // a window's side (32 to render::k_water_sim_cells)
        u32 sponge = 4;       // cells round its edge held at the water's level (1 to 16)
        float pull = 10.0f;   // how fast the outermost are pulled to it (1/s; 0.1 to 100)
        float max_speed = 10.0f; // m/s the water may reach (the GPU's steps follow it; 1 to 100)
        u32 max_steps = 8;       // steps a frame at most (1 to 64)
        // Asleep again once still (piece 4a): its surface moving under
        // still_level (m/s; 0.0001 to 1) and its flow changing under
        // still_flow (m/s a second; 0.001 to 10) for still_seconds (1 to
        // 600), no foot in it and no new dent.
        float still_level = 0.005f;
        float still_flow = 0.05f;
        float still_seconds = 5.0f;
        // Loose ground slumps (piece 5a): the ground a dent struck, and
        // what slides after it, slides to the slope it holds (flatter
        // under water), a pass every slump_seconds of the game's clock
        // (0.05 to 2).
        bool slump = true;
        float slump_seconds = 0.125f;
        GroundSlumpSettings slumping;
        // Fast water carves (piece 5b): in the same pass, before the
        // slide, water running fast over free or loose ground cuts it
        // where it speeds up and drops it where it slows (ground_carve.h).
        // Part of that pass: with `slump` off nothing is carved either.
        bool carve = true;
        GroundCarveSettings carving;
        // Live water in the editor (piece 3a): an edit to a lake or a river
        // (not simulating) wakes a window over what changed, and the water
        // moves to its new shape (wake_edit).
        bool live_edits = true;
        float edit_pull = 1.0f; // how fast water both before and after an edit is drawn to its new level (1/s; 0.1 to 100)
        float edit_speed = 8.0f; // an edit's water runs this many times real time (1 to 16), within k_edit_cell_steps
    };
    const Settings& settings() const { return m_settings; }
    // Numbers that are none, or out of range, are put within it.
    void set_settings(const Settings& settings);

    // Each frame after the footfalls: the dents pressed since (from
    // PhysicsState::take_dents), the grown feet standing now, and the
    // game's seconds this frame (0 paused). `simulating` false: it sleeps.
    // `run`: which run of the simulation this is (PhysicsState::runs):
    // another than the window woke in, it is gone (stopped and started
    // between two frames: the ground is as authored again).
    void update(const world::Scene& scene, std::span<const PhysicsState::DentMark> dents,
                std::span<const FootfallState::FootNow> feet, double seconds, bool simulating,
                u64 run = 0);
    void clear() { clear(false); }
    // How far the tide has the seas off their level (Tides::metres).
    void set_tide(double metres) { m_tide = std::isfinite(metres) ? metres : 0.0; }

    // Live water in the editor (piece 3a). Each frame while not simulating,
    // after update(): the scene's water compared with the last frame's; a
    // lake or river added or changed (not one the ground recipe makes, not
    // the sea; one removed is simply gone) wakes a window over what changed
    // (EditBox, with a margin), started from the water as it was before on
    // the ground as it is now (or, woken already, from its surface as the
    // GPU last finished it: `surface`, null with none), its cells wet both
    // before and after held at their new level and flow (edit_pull), those
    // round its side at the scene's: water climbs a shore and floods what
    // lies under a lake's new level, drains back from what it left, runs
    // into a river's new bed. More edits wake it again, at most every
    // k_rewake_seconds. It runs on `seconds` (the editor's own clock: it
    // moves while the game stands still), dents, feet and sliding ground
    // apart (the editor's ground never moves). When it is settled() and
    // nothing has been edited for k_edit_quiet seconds, ready_to_bake():
    // the caller bakes it (settle_water: leave() as a game's, the lakes it
    // leaves added as one undo step), and it sleeps. Too wide an edit (more
    // than the widest window at 4 m a cell) moves no water: the new shape
    // stands at once, as before; so does what moves when an edit far from
    // it comes (near_edit).
    static constexpr double k_rewake_seconds = 0.25;
    static constexpr double k_edit_quiet = 0.5;
    // At most this many cell steps a frame for an edit's water run faster
    // than real time (8 steps a frame at 512 x 512 cells, 32 at 256).
    static constexpr usize k_edit_cell_steps = usize{1} << 21;
    static constexpr double k_edit_most_seconds = 0.9; // of the water's own a frame, sped up
    static constexpr double k_edit_margin = 0.15; // of the box's side, round it (at least 8 cells)
    struct EditBox {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        u32 body = 0; // a changed body in the water after (its look)
        bool removal = false; // (edited_each: a body taken away, nothing changed in the water after)
    };
    // What an edit changed, from the water before to after (none: nothing
    // live to move).
    // With `removals`, a body taken away too (its water drains).
    static std::optional<EditBox> edited(std::span<const world::Water> before, std::span<const world::Water> after,
                                         bool removals = false);
    // The same, each body apart (before and after together), the changed in the water after's order,
    // then those taken away.
    static std::vector<EditBox> edited_each(std::span<const world::Water> before, std::span<const world::Water> after,
                                            bool removals = false);
    // Of edits waiting (`parts`), the ones that wake together: those near what moves (`moving`, null:
    // nothing), else the last and those near it, gathered while any is near the box they make. Far
    // ones stand as their shape at once. None: nothing to wake (also only removals far from what moves).
    static std::optional<EditBox> gather(std::span<const EditBox> parts, const EditBox* moving);
    // Whether a new edit's box is near enough the one moving to share its
    // window (within k_edit_near metres or a quarter of the larger side):
    // else what moves stands as its shape and the new edit wakes its own.
    static constexpr double k_edit_near = 32.0;
    static bool near_edit(const EditBox& a, const EditBox& b);
    // Ground edited near water (piece 3b): ground tiles (whole world cells)
    // within k_ground_reach metres of a lake or river (not the sea, not the
    // recipe's water) and, while water moves, round the window's box, are
    // watched by version; one changed wakes the water as an edit to the
    // water does (from the water as it stands, on the new ground): dug
    // beside a lake, water runs into the hole; raised under it, it runs off.
    // At most k_ground_tiles_most tiles watched; the box woken is the
    // samples that changed (each tile's heights kept, k_ground_copy_bytes).
    static constexpr double k_ground_reach = 16.0;
    static constexpr usize k_ground_tiles_most = 8192;
    // The heights of watched tiles kept, to wake only over what an edit
    // changed (not its whole 64 m tile): at most this many bytes of them.
    static constexpr usize k_ground_copy_bytes = 16u << 20;
    // (`jobs`: what a window's cells are looked up on; none: the calling thread alone.)
    void set_jobs(JobSystem* jobs) { m_jobs = jobs; }
    void follow_edits(const world::Scene& scene, double seconds, bool simulating,
                      const render::WaterSimSurface* surface);
    // Woken by an edit (wake_edit): false when the box is too wide. Woken
    // already, at the same spacing, with the box inside: the same window.
    bool wake_edit(const world::Scene& scene, std::span<const world::Water> before, const EditBox& box,
                   const render::WaterSimSurface* surface);
    bool editing() const { return m_grid != nullptr && m_edit; }
    bool edit_waiting() const { return m_pending; }
    u64 scene() const { return m_scene; }
    // Asleep without baking (after an undo: a bake would end what can be redone), what is seen now.
    void let_go(const world::Scene& scene);
    bool ready_to_bake() const { return editing() && settled() && m_quiet >= k_edit_quiet && !m_pending; }
    // Of the lakes leave() gave after an edit, those standing: a lake with
    // water lower than it just outside its shore (the scene's, or another
    // of them), over ground lower than it there, is water still draining
    // into it (a sheet running down a bank the lake drew back from: it
    // would go on) and is let go, and so on until all left stand in a
    // hollow of their own. `step`: metres out from its shore looked at
    // (the surface's square).
    static std::vector<world::Water> standing(const world::Scene& scene, std::vector<world::Water> lakes, double step);
    // The scene's water baked (by the caller, from leave()): taken as seen, nothing woken by it.
    void baked(const world::Scene& scene) {
        m_seen = scene.water;
        m_seen_scene = scene.identity();
        ++m_bakes;
        m_ground_stale = true; // (its new lakes' ground watched too)
    }
    u64 edit_wakes() const { return m_edit_wakes; }
    u64 bakes() const { return m_bakes; }

    bool awake() const { return m_grid != nullptr; }
    // What the renderer is to do this frame (FrameInput::water_sim).
    const render::WaterSimInput& input() const { return m_input; }
    // Where the scene's water is not to be drawn (the window), if awake.
    std::optional<WaterMeshes::Cut> cut() const;
    // The window's start (its cells as they were woken), if awake.
    const ShallowWater* grid() const { return m_grid.get(); }
    const DVec3& origin() const { return m_origin; }

    // What floats and swims rides it (piece 3c): gives the physics the
    // window's surface as the GPU last finished it (Renderer::
    // water_sim_surface; none: nullptr), in place of the scene's lakes and
    // rivers there: a hole is dry until it fills, the waves lift and the
    // flow carries. Corners over no ground are made dry in `surface`. A
    // surface of another window is not taken; with none new for 8 frames
    // (the water not drawn), or asleep, the physics has the scene's water
    // everywhere again. Each frame, before the physics steps (the scene's
    // water changed: PhysicsWorld::set_water ends the window's there, and
    // update() puts it to sleep).
    void float_on(sim::PhysicsWorld& physics, render::WaterSimSurface* surface);

    // Still long enough to sleep (Settings::still_*), as float_on's
    // surfaces show it (compared half a second apart: the GPU's numbers a
    // few frames old, on the corners wet both times). With none read (the
    // water not drawn) it stays awake, and counts from nothing once one is.
    // (And its mud settled: the scene's water, drawn again when it sleeps, has none.)
    bool settled() const { return m_grid != nullptr && m_still >= m_settings.still_seconds && m_mud < k_mud_asleep; }
    static constexpr float k_mud_asleep = 0.05f;
    // Water thinner than this over the ground round it is a film: it keeps the window awake only
    // half a minute longer than the deeper water does.
    static constexpr float k_film = 0.05f;
    double still_for() const { return m_still; } // (the water's own seconds: edit_speed times real ones while an edit's moves)
    // What it leaves as it goes to sleep (when settled; else nothing, and
    // it stays awake): the water standing where the scene has none (a
    // crater beside a lake that broke into it, a hole wider than its
    // river), each joined patch a lake at its level with its shore traced
    // on the window's ground, looking as the water that woke it (at most
    // k_left_most, the biggest; patches under k_left_least square metres
    // are let go). Squares more than a tenth of a metre apart in level are
    // not one lake; one beside the scene's water at its level stands at
    // exactly that. Water over ground the scene's water covers already is
    // the scene's own again (it is drawn and found wherever the ground
    // lies under its level, however deep the hole). Names are new in
    // `scene`. Then it sleeps. The caller adds them to the scene
    // (PhysicsState::leave_water: while simulating, as its dents).
    static constexpr usize k_left_most = 8;
    static constexpr double k_left_least = 4.0;
    std::vector<world::Water> leave(const world::Scene& scene);
    // Of the lakes the last leave() made, those rising still as it slept
    // (piece 4c: a crater filling over a sill, slower than counts as
    // moving): how fast its surface rose when last looked at (m/s), how
    // high it will stand (where its hollow first meets other water, runs
    // off the window, or stands level with the water that woke it), the
    // ground to trace its shore on as it rises (the window's round its
    // hollow, a sample a square of the surface; other water stands in it
    // as walls at its level), and how much more the hollow holds at each level
    // from the one it was left at
    // (dips behind a saddle fill as it comes over: the level waits).
    // LakesFilling raises them.
    struct Rising {
        std::string name;
        float level = 0.0f; // as left
        float to = 0.0f;
        float rise = 0.0f;
        usize seed = 0;
        world::HydroGrid ground;
        world::BasinCurve hollow;
    };
    std::vector<Rising> take_rising() { return std::exchange(m_rising, {}); }
    u64 left() const { return m_left; } // lakes it has made, ever (those since taken out too)

    // How far loose ground has slid in the window (piece 5a) since it was
    // last asked: each cell's ground now over the terrain's own there
    // (metres; + risen), for the terrain to take
    // (PhysicsState::wear_ground): once a second while ground slides, so
    // the ground drawn and stood on follows, and what is left once the
    // window is gone (asleep, or ended otherwise). Cell (i, j)'s middle at
    // (x + (i + 0.5) spacing, z + (j + 0.5) spacing), cells x cells of them.
    // Only the cells i0..i1, j0..j1 hold any (the rest are 0), and only
    // moves of a millimetre and more are handed over while it is awake
    // (the rest wait for more). `scene`: the scene it slid in
    // (Scene::identity). False: nothing to take. `out` keeps its room
    // between calls.
    struct Worn {
        u64 scene = 0;
        double x = 0.0, z = 0.0;
        float spacing = 1.0f;
        u32 cells = 0;
        u32 i0 = 0, j0 = 0, i1 = 0, j1 = 0;
        std::vector<float> delta;
    };
    static constexpr double k_worn_every = 1.0;
    static constexpr float k_worn_least = 0.001f;
    // Loose ground spreads this many times a dent's reach from its middle
    // at most (the ground beyond stays as authored, however steep).
    static constexpr double k_loose_reach = 2.0;
    bool take_worn(Worn& out);
    // How it looks and sounds (piece 6). mud(): 0 to 1, the ground stirred into its water: up
    // with a dent struck in it and with ground sliding and being cut (all of it at k_mud_volume
    // cubic metres moved), settling in seconds once the ground rests (so little is left when it
    // sleeps and the scene's water is drawn again: it does not sleep with more than
    // k_mud_asleep; mud delays sleep for seconds only: once carving alone has held it awake
    // k_carve_awake seconds no more is stirred in). rush(): where its water runs fast (2 m/s and
    // more over the speed the water there was woken at, which is heard as the river already;
    // all of it by 4 m/s more) and how loud (0: none; 1: 20 m^2 of it; 3 at most), as the
    // surface last read had it and none when none was read for over a second and three
    // updates (then it does not count as still either): heard as a river is (hear_rush).
    float mud() const { return m_mud; }
    struct Rush {
        DVec3 at{};
        float loud = 0.0f;
    };
    const Rush& rush() const { return m_rush; }
    static constexpr double k_mud_volume = 4.0;
    // `look` with `mud` (0 to 1) stirred in: more turbid, its colour toward wet earth's.
    static render::WaterLook muddied(const render::WaterLook& look, float mud);
    // The frame's looks with the window's own: `looks` (the scene's) and after them the
    // window's (`look` of them, or the default past them) muddied, into `out`. False (`out`
    // not to be used) with next to no mud, or no room for one more look
    // (render::k_max_water_looks: then it is drawn as the scene's water). `out` must not be
    // what `looks` views (it is written while they are read).
    static bool look_for_frame(std::span<const render::WaterLook> looks, u32 look, float mud,
                               std::vector<render::WaterLook>& out);
    double carved() const { return m_carved; } // ground fast water cut and built in the last window woken, so far (m^3)
    u64 carves() const { return m_carves; }   // passes in which it did, ever
    double slumped() const { return m_slumped; } // ground moved in the last window woken, so far (m^3)
    u64 slumps() const { return m_slumps; }      // passes that moved ground, ever

    // Where its river leaves the window, and how much of it runs on
    // (piece 4b; none: asleep, woken by a lake, a river with no flow, or
    // one that ends inside). `running` is what the hole leaves of the
    // river's flow: 1 less what the struck ground took since the last
    // look (how fast the water it lacks is made up, on float_on's
    // surfaces half a second apart) over what the river carries (through
    // the window's side there as it was woken). 0 while a hole takes all
    // of it, 1 once it is full or takes nothing to speak of. RiverBelow
    // runs the river beyond by it.
    struct Outflow {
        double x = 0.0, z = 0.0; // on the window's side
        double running = 1.0;
    };
    const Outflow* outflow() const { return m_grid && m_out_on ? &m_out : nullptr; }
    u32 body() const { return m_body; } // which of the scene's water woke it
    // The river beyond the window's side stands `drop` metres lower than
    // it did (0 or more): the cells held at its level there are held that
    // much lower (not under their ground), so the stretch between the hole
    // and the side drains with it, and fills as it comes back.
    void lower_outflow(float drop);
    // The scene's water was changed by what runs it while simulating (a
    // river's levels by RiverBelow), not by its author: not a reason to sleep.
    void follow(const world::Scene& scene);

    u64 wakes() const { return m_wakes; } // windows woken, ever
    u64 dents_outside() const {
        return m_outside;
    } // dents by water while awake elsewhere: not simulated

  private:
    double m_tide = 0.0;
    void wake(const world::Scene& scene, const PhysicsState::DentMark& mark,
              const world::WaterHere& here);
    void dent_inside(const world::Scene& scene, const PhysicsState::DentMark& mark, bool in_bed);
    void stand(std::span<const FootfallState::FootNow> feet);
    void watch(const render::WaterSimSurface& surface);
    void find_outflow(const world::Water& river, const PhysicsState::DentMark& mark,
                      std::span<const float> flow_x, std::span<const float> flow_z);
    double lack(const render::WaterSimSurface& surface, const std::vector<u8>& wet) const;
    void wet_corners(const render::WaterSimSurface& surface, std::vector<u8>& wet) const;
    void fit_roughness(ShallowWater& grid, const std::vector<float>& levels, const std::vector<float>& depth,
                       const std::vector<float>& flow_x, const std::vector<float>& flow_z);
    // A drag of lakes' levels only, inside the window: its held cells follow (no wake). False: wake.
    bool shift_levels(std::span<const world::Water> before, std::span<const world::Water> after);
    void begin_window(usize cells);

    Settings m_settings;
    JobSystem* m_jobs = nullptr;
    u64 m_scene = 0;
    std::unique_ptr<ShallowWater> m_grid;
    std::vector<world::Water> m_water; // the scene's water as it was woken
    DVec3 m_origin{};
    std::vector<float> m_bed;  // the ground now (from origin.y)
    std::vector<float> m_lift; // what stands in it, as last sent
    std::vector<float> m_next_lift;
    render::WaterSimInput m_input;
    u32 m_body = 0;    // which of the scene's water woke it
    u64 m_floated = 0; // the window (m_wakes) the physics has the surface of
    u32 m_unread = 0;  // frames since a surface of it was read
    // Going still: the game's clock while awake, the surface as last
    // compared (and when), and how long it has been still.
    double m_clock = 0.0;
    double m_compared_at = 0.0;
    u32 m_across = 0, m_down = 0;
    float m_corner_spacing = 0.0f;
    std::vector<float> m_level, m_flow_x, m_flow_z;
    std::vector<float> m_rise;    // how fast each corner's level rose between the last two looks (m/s)
    std::vector<Rising> m_rising; // (leave()'s)
    std::vector<u8> m_wet, m_next_wet; // the corners the water reaches (m_level's; the new one's)
    double m_still = 0.0;
    double m_film = 0.0; // seconds the water under more than a film has lain still (watch)
    bool m_feet_in = false; // a foot stands in it (stand())
    u64 m_left = 0;
    // Where its river leaves (piece 4b): the window's side (0: -x, 1: +x,
    // 2: -z, 3: +z), what the river carries there as woken (m^3/s), the
    // cells held at the river's level there with the level each was woken
    // at, and how much lower they are held now. The cells a dent lowered,
    // the water's level as woken a cell, and the water the hole lacked at
    // the last look (under 0: not looked yet).
    bool m_out_on = false;
    Outflow m_out;
    u32 m_out_side = 0;
    double m_out_first = 0.0;
    std::vector<u32> m_out_cells;
    std::vector<float> m_out_held;
    std::vector<float> m_hold; // every cell's, as the renderer has it
    std::vector<u8> m_hole;
    std::vector<float> m_woken;
    double m_lack = -1.0;
    float m_out_drop = 0.0f;
    u64 m_wakes = 0;
    // Live water in the editor (follow_edits): woken by an edit, the water
    // as last seen and its scene, an edit waiting to wake it (from the
    // water before it), seconds since the last edit and wake.
    bool m_edit = false;
    std::vector<world::Water> m_seen;
    u64 m_seen_scene = 0;
    bool m_pending = false;
    std::vector<world::Water> m_pending_from;
    double m_quiet = 0.0;
    double m_since_wake = 0.0;
    u64 m_edit_wakes = 0;
    u64 m_bakes = 0;
    u32 m_after_play = 0;              // frames since play that are no edit yet
    EditBox m_edit_box;                // what the last edit woke it over
    // Ground near water as last seen (version by tile), when to look afresh, and the
    // ground edited waiting to wake it (with the body whose look it takes).
    struct GroundSeen {
        u64 version = 0;
        std::vector<float> heights; // as last seen (empty past k_ground_copy_bytes: the whole tile counts)
    };
    std::unordered_map<world::CellCoord, GroundSeen, world::CellCoordHash> m_ground;
    bool m_ground_stale = true;  // to be watched afresh (other bodies, a new window)
    bool m_ground_valid = false; // the watch is this scene's ground as last seen (else no look: nothing to tell from)
    std::vector<EditBox> m_ground_boxes; // (what changed in a tile each; bodies found when woken)
    u64 m_ground_since = 0;              // the newest tile version at the last look or watch
    u64 m_ground_edits = 0, m_ground_terrain = 0;
    usize m_ground_tiles = 0;            // the terrain's tiles when watched (streamed in or out: watched afresh)
    void watch_ground(const world::Scene& scene);
    std::vector<EditBox> ground_edited(const world::Scene& scene);
    // The body a ground edit's box wakes with: the first lake or river within k_ground_reach of it
    // (a river by its stretches, not its bounds), else, moving already and the box that near its
    // box, the edit's; else none (no water there to move).
    std::optional<u32> ground_body(const world::Scene& scene, const EditBox& box) const;
    static constexpr u32 k_held_by_none = ~0u;
    std::vector<u32> m_hold_of;
    std::vector<u8> m_drain; // a cell each: let go to drain (its body gone from it), kept on a rewake in the same window        // by cell: the body its hold is (k_held_by_none: none, or drained)
    u64 m_outside = 0;
    // Loose ground sliding (piece 5a): the cells that may slide, how far
    // each cell's ground stands from the terrain's own by it (what the
    // terrain has not taken yet), the water
    // over each cell at the last look (scratch), the last pass's moves
    // (scratch), and the clock since the last pass.
    void slump(double seconds);
    void clear(bool keep_worn);
    void loosen_round(const world::Scene& scene, const PhysicsState::DentMark& mark);
    std::vector<u8> m_loose; // (k_ground_fixed, _free, _loose)
    std::vector<float> m_worn, m_slid, m_over, m_moved; // (m_slid: all that slid since it woke)
    // Fast water carving (piece 5b): once for each surface read anew, over the seconds since.
    double carve(u32 border);
    void take_moved(const GroundSlumpBox& box, std::span<const float> moved, float& most);
    std::vector<float> m_deep, m_speed_x, m_speed_z, m_cut, m_carve_sum; // (each cell's water; a pass's; all carved)
    GroundCarveScratch m_carve_scratch;
    GroundSlumpBox m_free_box{1, 1, 0, 0}; // all the ground free to move (none)
    u64 m_read = 0, m_carve_read = 0;      // surfaces kept, and the one last carved on
    double m_carve_since = 0.0;            // seconds since the last carve
    bool m_carve_seen = false;             // the last pass cut fast enough to be seen (and to keep it awake)
    double m_carve_held = 0.0;             // seconds carving alone has kept it awake since the last dent
    bool m_carve_rest = true;              // the last carve moved nothing
    float m_mud = 0.0f;
    Rush m_rush;
    std::vector<float> m_own; // by cell: the speed the water there was woken at (a lake's: 0)
    double m_read_at = 0.0;   // the clock at the last surface read
    u32 m_unwatched = 0;      // updates since
    double m_carved = 0.0;
    u64 m_carves = 0;
    std::vector<float> m_rest; // the ground as it lay before the dent that woke it
    u64 m_run = 0;
    Worn m_worn_last; // what is left when the window is gone (cells 0: none)
    bool m_worn_any = false;
    double m_worn_since = 0.0; // seconds since the terrain last took it
    double m_slump_since = 0.0;
    bool m_slump_rest = false; // the last pass moved nothing
    GroundSlumpBox m_loose_box; // the loose cells' (and a cell round them)
    void loosen(u32 i, u32 j); // (a cell struck: loose, and in the box)
    double m_slumped = 0.0;
    u64 m_slumps = 0;
};

} // namespace giant::editor
