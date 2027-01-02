// The editor's own commands: everything the editor can do so far, as
// commands people and the AI share (rule 7 in AGENTS.md).
#pragma once

#include "giant/ai/commands.h"
#include "giant/core/jobs.h"
#include "giant/core/log_history.h"
#include "giant/platform/gamepad.h"
#include "giant/platform/window.h"
#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"
#include "asset_files.h"
#include "asset_index.h"
#include "chat.h"
#include "details_cards.h"
#include "ground_wait.h"
#include "placed_things.h"
#include "editor_layout.h"
#include "find_anything.h"
#include "game_logic.h"
#include "grid_snap.h"
#include "mods.h"
#include "panel_sections.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

// The viewport camera. View state: moving it is not undoable, like
// scrolling a document.
struct EditorCamera {
    DVec3 position{0.0, 2.0, 8.0};
    float yaw_degrees = 0.0f;     // 0 looks down -Z (north), 90 looks west (-X)
    float pitch_degrees = -10.0f; // up is positive, -89 to 89
    float vertical_fov_degrees = 60.0f;
    float speed = 8.0f; // metres per second when flying
};

// The viewport's terrain brush (editor/src/terrain_brush_tool.h): view
// state, set in the Scene panel's Terrain section.
struct BrushSettings {
    bool enabled = false;
    std::string op = "raise"; // sculpt_terrain's op, or "paint" / "erase" (paint_terrain)
    double radius = 8.0;
    float strength = 0.5f;
    float falloff = 0.5f;
    float height = 0.0f; // flatten
    // The largest radius the panel offers, in metres for a sample spacing:
    // 128 samples, so a frame's dab is a small part of it.
    static double max_radius(double spacing) { return 128.0 * spacing; }
    bool flatten_to_start = true; // flatten to the ground where the stroke began, not `height`
    u32 layer = 1; // paint / erase: paint_terrain's layer (1 to 7: the second layer to the eighth)
};

// The viewport's path pen (editor/src/path_draw_tool.h): view state, set in the Terrain panel's
// ground recipe. Clicks on the ground lay a new trail's or road's points; finishing adds it to the
// ground recipe as a path step (set_ground_recipe), one undo step.
struct PathDrawSettings {
    bool enabled = false;
    world::PathSurface surface = world::PathSurface::trail;
    float width = 2.5f; // metres
    u32 layer = 0;      // the ground layer painted over it (0: none)
    std::string roadside = "country"; // a road is dressed so when laid (dress_road's style; "none": bare)
    std::vector<world::GroundPoint> points;
    std::optional<DVec3> hover; // where the pointer meets the ground (none: off it)
    std::string error;          // why the last finish was refused
};

// The viewport's scatter brush (editor/src/scatter_brush_tool.h): view state, set in the Scatter
// graph panel. Dragging over the ground sends brush_scatter strokes.
struct ScatterBrushSettings {
    bool enabled = false;
    std::string mode = "erase"; // brush_scatter's: erase, paint or restore
    float radius = 4.0f;        // metres (brush_scatter's radius: 0.1 to 256)
    std::string layer;          // the layer brushed
    std::string node;           // paint: the paint node's id (empty: the graph's only one)
    // Where the pointer meets the ground now (the tool sets it while on; none: off the ground).
    std::optional<DVec3> hover;
    // Where the circle is drawn while the pointer is not over the viewport (none: only at the
    // pointer): show_scatter_graph's brush ring_at, so a picture can show it with no mouse there.
    std::optional<DVec3> ring_at;
    std::string error; // why the last stroke was refused (empty: it was not)
};

// What the Scatter graph panel shows (view state, like the camera). The panel is the UI's and
// commands run without it (headless), so show_scatter_graph only asks: it sets `asked` and counts
// `serial` up, the panel takes the request at its next draw (`taken`), and writes back what it
// shows and its live preview's last result for show_scatter_graph to report.
struct ScatterGraphView {
    struct Target {
        bool library = false; // a graph of the scene's library (else a layer's)
        std::string name;     // the layer's or the graph's (empty: none)
        std::string node;     // the node picked (empty: none; its points are shown while one is)
    };
    Target asked;
    u64 serial = 0; // counts up with each request
    Target shown;   // as the panel last drew
    u64 taken = 0;  // the last request the panel took
    // What it shows now: the request while the panel has not taken it, else what it drew.
    const Target& now() const { return serial != taken ? asked : shown; }
    struct Preview {
        std::string layer, node; // the layer placing and the node's id as placed (empty: none yet)
        u64 points = 0;          // shown (at most k_max_preview_points)
        bool cut = false;        // more there than that: every so many shown
        bool building = false;   // another being worked out
        u64 serial = 0;          // counts up with each result taken in
        std::vector<std::pair<std::string, u64>> counts; // each node's points in the camera's cell
    };
    Preview preview;
};

// What the Timeline panel shows (show_timeline; view state, like the camera). Commands run without
// the panel (headless), so this is the truth both go by: the cutscene shown and the playhead, which
// the panel and show_timeline set and the panel follows while that cutscene plays. `previewing`:
// the cutscene is held at the playhead (played at speed 0) for the timeline, by a scrub or
// show_timeline's preview; closing the panel or another scene ends such a preview
// (settle_timeline_preview, timeline_rows.h).
struct TimelineView {
    std::string cutscene; // the one shown (empty: none; the panel picks the scene's first)
    double playhead = 0.0; // seconds
    bool previewing = false;
    u64 preview_serial = 0; // the play (CutsceneState::serial) the preview is: only that one is the timeline's to end
    // As the panel last drew (written back by it; 0 to 0 before it has drawn): the seconds across its width.
    double shown_from = 0.0, shown_to = 0.0;
};

class MeshLibrary;
class UnrealImport;
struct UnrealReport;
class Thumbnails;
class TextureLibrary;
class TerrainMeshes;
class GroundRelief;
class RoadMeshes;
class RoadScars;
class RoadWear;
class RoadProps;
class FarGround;
class ScatterPlacer;
class FarScatter;
class WeatherState;
class ClockState;
class PhysicsState;
class PlayState;
class AnimationState;
class ClothState;
class RopeState;
class HairState;
class PoseBakes;
class SwingState;
class EffectsState;
class CutsceneState;
class CutsceneExport;
class ExportFrames;
class BreakEffects;
class SmokeState;
class FireState;
class Explosives;
class WeatherEffects;
class Icicles;
class WeatherLens;
class WaterFalls;
class WaterSurf;
class WaterRocks;
class NavState;
class LinkClips;
class WalkerState;
class FollowerState;
class HandState;
class KickState;
class LimbState;
class OrderState;
class KeyBinds;
class Translations;
class CameraRigs;
class PhotoMode;
class PhotoWriter;
class LargePhoto;
struct LargePhotoJob;
class TriggerState;
class UseState;
class CheckpointState;
class RideState;
class FootfallState;
class FootprintTrail;
class GrowthState;
class GrowthPulses;
class PeopleState;
class PeopleFigures;
class PeopleRoutines;
class PeopleSenses;
class PeopleTravel;
class Profiler;
class RagdollState;
class GameUi;
class GameMenus;
class AudioState;
class GameSaves;
class WaterWake;
class LakesFilling;
class RiverBelow;
class HitTargets;
class WorldStreaming;
class LiveReport;

// Where the main thread's time went in a frame, for finding what makes a
// slow one (get_engine_info's `phases_since`).
enum class FramePhase : u8 {
    events,      // window events
    mcp,         // MCP commands (a screenshot's frame too)
    scripts,     // C# scripts
    ui,          // panels
    weather,     // weather and the player's input
    physics,     // bodies following the scene, stepping
    animation,   // skinned entities' clips moving on, their poses, what bullets meet of them
    cloth,       // cloth, hair and hanging things in the wind
    effects,     // particles: the scene's, those events throw up, the weather's
    nav,         // nav tiles taken and started, searches moved on
    audio,       // what is heard: the weather, the water, the mix's orders
    begin_frame, // waiting for a frame in flight to finish
    travel,      // the people's trips: ways looked for, those arrived
    senses,      // what the people hear and see
    routines,    // the people's routines and behaviours: those sent
    people,      // entities for the people near the camera, walking and acting
    terrain,     // terrain meshes
    far_ground,  // far ground levels
    scatter,     // scatter placement results
    scene,       // the scene's instances and cells
    render,      // recording the GPU work (render::CpuSection: its parts)
    ui_draw,     // recording the panels' draw
    end_frame,   // submitting and presenting
    streaming,   // world cells loading and unloading
    tail,        // the end of the loop: the log's report, pacing on the null device
    other,
    count
};
inline constexpr std::array<const char*, static_cast<usize>(FramePhase::count)> k_frame_phase_names = {
    "events",     "mcp",     "scripts", "ui",     "weather", "physics",   "animation", "cloth", "effects", "nav", "audio", "begin_frame", "travel",
    "senses",     "routines", "people", "terrain",
    "far_ground", "scatter", "scene",   "render", "ui_draw", "end_frame", "streaming", "tail",        "other"};
static_assert(k_frame_phase_names.back() != nullptr, "a name for every phase");
static_assert(render::k_cpu_section_names.back() != nullptr, "a name for every section");
// Then the renderer's own (render::CpuSection, within `render`), named
// "render/<section>", and the terrain's (TerrainPart, within `terrain`),
// named "terrain/<part>" (the near tiles' only: the far ground's levels are
// timed whole, under `far_ground`).
enum class TerrainPart : u8 {
    changes, // taking the terrain's changes: which tiles to look at
    uploads, // handing built meshes to the renderer (its buffers are made here)
    swaps,   // meshes the renderer can draw replacing the old, which are freed
    starts,  // the queue looked through: heights copied, builds started, meshes of tiles gone freed
    paint,   // the tiles' paint handed to the renderer
    count
};
inline constexpr std::array<const char*, static_cast<usize>(TerrainPart::count)> k_terrain_part_names = {
    "changes", "uploads", "swaps", "starts", "paint"};
static_assert(k_terrain_part_names.back() != nullptr, "a name for every part");
inline constexpr usize k_frame_render_parts = static_cast<usize>(FramePhase::count);
inline constexpr usize k_frame_terrain_parts = k_frame_render_parts + render::k_cpu_section_names.size();
inline constexpr usize k_frame_phases = k_frame_terrain_parts + k_terrain_part_names.size();
using FramePhaseMs = std::array<float, k_frame_phases>;
inline std::string frame_phase_name(usize i) {
    if (i < k_frame_render_parts) return std::string(k_frame_phase_names[i]);
    if (i < k_frame_terrain_parts) return "render/" + std::string(render::k_cpu_section_names[i - k_frame_render_parts]);
    return "terrain/" + std::string(k_terrain_part_names[i - k_frame_terrain_parts]);
}

// The last few seconds of frame times, for get_engine_info (performance
// checks such as the N1 gate run over MCP), with each frame's phases and
// the main thread's CPU time.
// What the GPU device did in a frame that can hold the GPU up without
// being GPU work (rhi::FrameStats): memory made and freed, and how long
// begin_frame waited for an earlier frame.
struct FrameDevice {
    u32 created = 0;
    u32 allocations = 0;
    u32 released = 0;
    float wait_ms = 0.0f;    // the frame's waits for the GPU (end_frame's and begin_frame's)
    float release_ms = 0.0f; // begin_frame then freeing what the GPU was done with
};

struct FrameTimes {
    static constexpr usize k_frames = 240;
    std::array<float, k_frames> ms{};
    std::array<FramePhaseMs, k_frames> phase_ms{}; // the same frames' phases
    std::array<float, k_frames> cpu_ms{};          // and the main thread's CPU time
    std::array<FrameDevice, k_frames> device{};    // and the device's
    // Whether the window itself was handled in the frame (platform::Window::take_handled:
    // moved, sized, minimised or restored, focus come or gone, or held): a long `events`
    // phase is then the desktop's.
    std::array<bool, k_frames> window{};
    usize count = 0; // frames recorded, ever
    void add(float frame_ms, const FramePhaseMs& phases = {}, float thread_cpu_ms = 0.0f,
             const FrameDevice& device_stats = {}, bool window_handled = false) {
        window[count % k_frames] = window_handled;
        phase_ms[count % k_frames] = phases;
        cpu_ms[count % k_frames] = thread_cpu_ms;
        device[count % k_frames] = device_stats;
        ms[count++ % k_frames] = frame_ms;
    }
    usize size() const { return std::min(count, k_frames); }
    // Where frame `frame` (counted from 0, ever) is kept; false when it is
    // not (too old, or not yet).
    bool slot_of(usize frame, usize& slot) const {
        if (frame >= count || count - frame > k_frames) return false;
        slot = frame % k_frames;
        return true;
    }
    // The recorded times, oldest first.
    std::vector<float> in_order() const {
        std::vector<float> out;
        out.reserve(size());
        const usize start = count > k_frames ? count % k_frames : 0;
        for (usize i = 0; i < size(); ++i) out.push_back(ms[(start + i) % k_frames]);
        return out;
    }
    float average() const {
        float sum = 0.0f;
        for (usize i = 0; i < size(); ++i) sum += ms[i];
        return size() > 0 ? sum / static_cast<float>(size()) : 0.0f;
    }
    float worst() const {
        float w = 0.0f;
        for (usize i = 0; i < size(); ++i) w = std::max(w, ms[i]);
        return w;
    }
    // The frame time `fraction` of frames are at or under (0.5 median,
    // 0.99 the 99th percentile). Consistency matters as much as the average.
    float percentile(float fraction) const {
        if (size() == 0) return 0.0f;
        std::array<float, k_frames> sorted = ms;
        const auto end = sorted.begin() + static_cast<std::ptrdiff_t>(size());
        std::sort(sorted.begin(), end);
        const auto rank = static_cast<usize>(fraction * static_cast<float>(size() - 1) + 0.5f);
        return sorted[std::min(rank, size() - 1)];
    }
    // Stutters: frames half again over the median (at least one missed
    // display refresh) and over it by more than 2 ms (not timer noise).
    usize hitches() const {
        const float median = percentile(0.5f);
        const float limit = std::max(1.5f * median, median + 2.0f);
        usize n = 0;
        for (usize i = 0; i < size(); ++i) n += ms[i] > limit ? usize{1} : usize{0};
        return n;
    }
};

// get_engine_info's frame_times.phases: the frames since `since` (counted
// from 0, ever) still kept, each phase's median over them (`typical`,
// `typical_cpu_ms`) and those over `over_ms` in full (`slow`).
ai::Json frame_phases(const FrameTimes& times, usize since, float over_ms);

// The newest finished frame's GPU time per pass (Device::gpu_timings), with
// repeats of a name (the two culling passes, say) added up, in the order
// first seen.
std::vector<rhi::GpuTiming> gpu_passes(const rhi::Device& device);

// What the commands read and change. Owned by main; outlives the registry.
// Blocks to free a share a frame (free_some): ground heights and paint no undo step holds
// any more. Past k_most waiting they are freed where they are let go of.
struct FreeInShares {
    static constexpr usize k_most = 65536;
    static constexpr usize k_a_frame = 32;
    std::vector<std::vector<float>> heights;
    std::vector<std::vector<u8>> paint;
    usize waiting() const { return heights.size() + paint.size(); }
    void free_some(usize blocks = k_a_frame) {
        for (; blocks > 0 && !paint.empty(); --blocks) paint.pop_back();
        for (; blocks > 0 && !heights.empty(); --blocks) heights.pop_back();
        if (waiting() == 0 && heights.capacity() + paint.capacity() > 1024) {
            heights = {};
            paint = {};
        }
    }
};

// The viewport's tool (the toolbar's Pick, Position, Rotation, Scale, Build and Blockout; Q, W, E, R, B, G) and its
// steps (set_viewport_tool). View state, not undoable.
struct ViewportTool {
    enum class Kind : u8 { pick, position, rotation, scale, build, blockout };
    Kind kind = Kind::position;  // pick: a click picks, no handles shown; build: clicks draw walls (below)
    bool local = false;      // the handles along the thing's own axes (else the world's)
    bool snap = false;       // moves in steps (Ctrl held while dragging does the other)
    float snap_position = 0.5f;  // metres: the world grid's spacing (moves and drops land on it, world axes)
    float snap_rotation = 15.0f; // degrees
    float snap_scale = 0.1f;  // a part of the scale
    // While snapping (grid_snap.h): which point of a thing lands on the grid, whether a
    // moved thing clicks flush with the faces of things within `snap_reach` metres, and
    // whether the grid is drawn under what is moved or dropped.
    GridAnchor grid_anchor = GridAnchor::automatic;
    bool snap_pieces = true;
    float snap_reach = 0.25f;
    bool show_grid = true;
    // The build tool: clicks on the ground put down points on the set's module grid, and finishing
    // builds walls along them (build_walls) or, in building mode, a building round them
    // (build_building: `build_storeys` storeys, floors, and a `build_roof_shape` roof at `build_pitch`, `build_overhang` past the walls and `build_roof_edges` along its eaves,
    // unless `build_roof` is off, windows every `build_windows`th wall (0 none), a door and stairs).
    enum class BuildMode : u8 { walls, building };
    std::string build_set;
    BuildMode build_mode = BuildMode::walls;
    u32 build_storeys = 1;
    bool build_roof = true;
    float build_pitch = 35.0f;
    float build_overhang = 0.4f; // metres a gable or hip roof reaches past the walls
    bool build_roof_edges = true; // the set's trim or gutter along its eaves (when it has one)
    std::string build_roof_shape = "auto"; // auto, flat or gable (build_building's roof)
    u32 build_windows = 2;
    bool build_door = true;
    bool build_stairs = true;
    bool build_living = true; // a building keeps its shape and look, to be changed at any time (add_building)
    // The blockout tool (blockout.h): a drag on any surface draws a block's footprint on the grid (snap_position
    // apart), the mouse then pulls its height and a click puts it down (add_block); the picked block's faces are
    // pushed and pulled by the squares on them (set_block push). Its shape (1 to 8), the colour new blocks take,
    // whether a person's height is drawn beside what is drawn, and the height the last block took (the next starts so).
    std::string blockout_shape = "box";
    std::string blockout_colour = "grey";
    bool blockout_figure = true;
    float blockout_height = 3.0f;
};
const char* tool_name(ViewportTool::Kind kind);

// Nav links drawn in the editor's viewport (set_nav_view; nav_link_view.h). View state.
struct NavLinkView {
    bool links = true;        // drawn while editing (never while playing)
    float distance = 150.0f;  // metres from the camera a link is drawn within (1 to k_max_distance)
    u32 max_links = 512;      // drawn at most (to k_max_links)
    u32 drawn = 0;            // links drawn last frame
    u32 lines = 0;            // and the lines that took
    static constexpr float k_max_distance = 5000.0f;
    static constexpr u32 k_max_links = 4096;
};

// The toolbar's Pause and Step (pause_game; F7 and F8): play and simulating stand still while paused,
// and a step lets `steps` frames of 1/60 s through. Forgotten once neither plays nor simulates. View state.
struct GamePause {
    bool on = false;
    u32 steps = 0;
    static constexpr float k_step_seconds = 1.0f / 60.0f;
    // The game's seconds this frame (a step taken from `steps`), given the frame's.
    float take(float seconds) {
        if (!on) return seconds;
        if (steps == 0) return 0.0f;
        --steps;
        return k_step_seconds;
    }
    bool holds() const { return on && steps == 0; }
};

// One kit made, changed or removed, as an undo step keeps it: by its name, so that steps apart leave each
// other's kits alone.
struct KitChange {
    std::string name;
    std::optional<world::Kit> before, after;
    usize at = 0; // where it goes in the list when it is put back
    void apply(world::Scene& scene, bool forward) const;
};

// A file scatter_asset put in a scatter layer, as its undo step keeps it: the item, and the layer when it was
// made for it.
struct ScatterAdded {
    std::string layer;
    world::ScatterItem item;
    std::optional<world::ScatterLayer> made;
    // Puts it in (again), or takes it out: what is wrong, or "" (a layer gone since: nothing to take out).
    std::string apply(world::Scene& scene, bool forward) const;
};

// One file place_asset puts in the world, or scatter_asset in a scatter layer: shared by the list of those on their way and its undo step.
struct Placing {
    ai::Json args; // the command's
    std::string file;
    std::future<std::pair<std::vector<std::string>, std::string>> reading; // an .assembly's meshes, or why not
    std::vector<std::string> paths;                                        // the meshes it waits for
    usize next = 0;                                                        // the first not known to be there
    u64 scene = 0;                                                         // the scene it is for (scene_generation)
    std::string failed;
    bool landed = false; // in the scene: this entity, and the kit made for it (null: it was there)
    world::Entity entity;
    std::shared_ptr<KitChange> kit;
    bool scatter = false;            // scatter_asset's: into layer args["layer"] (none: a new one)
    std::optional<ScatterAdded> strewn; // landed so
};

struct BuildingLoads; // building_commands.h

struct EditorState {
    // The computer's RAM in bytes (platform::physical_memory; 0: not known, as in tests): ground
    // that would fill half of it is refused (terrain_commands.cpp).
    u64 machine_memory = 0;
    platform::Window* window = nullptr;
    rhi::Device* device = nullptr;
    const LogHistory* log = nullptr;
    // The scene being edited; its sky colour is the viewport background.
    world::Scene scene;
    // Changes when the whole scene is replaced (new_scene, load_scene). Undo
    // steps capture it and do nothing if it no longer matches, so an undo
    // never touches a different scene that reuses the same entity ids (a
    // script can replace the scene without recording history).
    u64 scene_generation = 1;
    u64 next_scene_generation = 2;
    EditorCamera camera;
    BrushSettings brush;
    ScatterBrushSettings scatter_brush;
    PathDrawSettings path_draw;
    // What people did to ground not loaded yet (ground_wait.h): done once it is in.
    GroundWait ground_wait;
    // The path step put in last (put_path_step), as its undo step holds it.
    struct PathStepPut {
        std::weak_ptr<world::RecipeStep> step;
        usize index = 0;
        u64 scene = 0;
    };
    PathStepPut path_step_put;
    // What the Scatter graph panel shows (show_scatter_graph): view state.
    ScatterGraphView scatter_graph_view;
    // What the Timeline panel shows (show_timeline): view state.
    TimelineView timeline_view;
    // Counts up with every change to the scene's cutscenes (an edit, its undo and redo): what the
    // Timeline panel compares to build its rows again only when they changed.
    u64 cutscene_edits = 0;
    // Whether a brush has the viewport's left mouse button (the terrain's or the scatter's): picking
    // and the move handles then stand aside.
    bool mouse_tool_active() const { return brush.enabled || scatter_brush.enabled || path_draw.enabled; }
    world::EntityId selected = 0; // in the outliner; view state
    // A living building's piece picked stands for its whole building, unless it is this one (picked alone: a double
    // click, or its card). View state.
    world::EntityId building_part = 0;
    std::optional<world::BuildingLook> building_look; // the look copied from a building's card, to paste on others
    // The editor window's panels, Add menu, layouts and UI size (editor_layout.h): view state.
    EditorLayout layout;
    // Cards other parts of the editor add to the Details panel (details_cards.h).
    DetailsCards details_cards;
    // Things with a place that are not entities, by kind (placed_things.h), and which is picked: none while
    // an entity is (`selected`). Whether the viewport marks them (set_placed_markers) is view state too.
    PlacedThings placed;
    std::optional<PlacedPick> placed_pick;
    bool placed_markers = true;
    // A command whose form the Commands panel opens next (show_command).
    std::string command_form;
    // What the Details panel's "Find a setting" box is set to next (find_setting; empty: emptied).
    std::optional<std::string> find_setting;
    // File > Import from Unreal project opens next frame (show_unreal_import).
    bool show_unreal_import = false;
    // Sections added to panels, and the toolbar's Test menu (panel_sections.h).
    PanelSections sections;
    TestActions tests;
    // Imported meshes; set by main (and tests). Entities with shape mesh
    // name a file in it.
    MeshLibrary* meshes = nullptr;
    // What place_asset was asked for whose files are on their way (place_loaded, each frame).
    std::vector<std::shared_ptr<Placing>> placing;
    // What was asked of building sets whose files are on their way (building_frame, each frame). Null: nothing yet.
    std::shared_ptr<BuildingLoads> building_loads;
    // Why the last file scatter_asset read in the background could not be strewn ("": it was, or none was asked for
    // since): the Scatter panel says it.
    std::string strew_failed;
    // The asset browser's list of files under the working folder (asset_index.h);
    // set by main (and tests). Null: list_assets is refused.
    AssetScanner* assets = nullptr;
    // The asset browser's tile pictures (asset_thumbnails.h); set by main. Null: badges only.
    Thumbnails* thumbnails = nullptr;
    // What the Assets panel shows (show_assets): view state.
    AssetView asset_view;
    // Favourites and tags (asset_notes.h): replaced whole by each change (searches on workers hold the old one).
    // Read from and written to giant_assets.json in the working folder (asset_notes_file).
    std::shared_ptr<const AssetNotes> asset_notes = std::make_shared<const AssetNotes>();
    // Copies files brought in from Explorer (asset_files.h); set by main (and tests). Null: import_assets is refused.
    AssetImporter* importer = nullptr;
    // Brings assets out of Unreal projects (unreal_import.h); set by main (and tests). Null: import_unreal is refused.
    UnrealImport* unreal = nullptr;
    std::shared_ptr<const UnrealReport> unreal_report; // how the last one went
    // What find anything (Ctrl+P, find_anything) looks through: things, assets, panels, layouts, the Add menu,
    // commands (find_anything.h). A feature adds its own with add_find_source.
    std::vector<FindSource> find_sources;
    // The find box asked open with these words (show_find_anything); the panels take it. View state.
    std::optional<std::string> find_request;
    // The asset drawer (Ctrl+Space): the Assets panel over the bottom of the viewport. View state.
    bool asset_drawer = false;
    // The viewport's tool and its steps (set_viewport_tool). View state.
    ViewportTool tool;
    // Nav links drawn in the viewport (set_nav_view). View state.
    NavLinkView nav_view;
    // Play and simulating paused (pause_game). View state.
    GamePause pause;
    // Material textures cooked from image files (get_textures); set by main
    // (and tests). Null: materials draw their plain values.
    TextureLibrary* textures = nullptr;
    // The world streamed by cell (open_world, save_world); set by main (and
    // tests). Null: worlds are not available.
    WorldStreaming* world = nullptr;
    // The terrain's tile meshes (get_terrain reports them); set by main.
    TerrainMeshes* terrain_meshes = nullptr;
    // The workers big ground edits are spread over (terrain_commands.cpp: made at the first one).
    std::shared_ptr<JobSystem> edit_jobs;
    // What dropped undo steps of many ground tiles held (terrain_commands.cpp): freed a share a
    // frame by main, on this thread (4,096 tiles are 8,192 blocks and 200 MB; freed at once
    // they stall the frame, and freed on another thread they stalled this one's allocations
    // on the owner's PC).
    std::shared_ptr<FreeInShares> ground_trash = std::make_shared<FreeInShares>();
    // The ground's relief near the camera (get_terrain reports it); set by main.
    GroundRelief* ground_relief = nullptr;
    // The recipe's road meshes and what stomps left on roads and trails (get_terrain reports them); set by main.
    RoadMeshes* road_meshes = nullptr;
    RoadScars* road_scars = nullptr;
    RoadWear* road_wear = nullptr;
    RoadProps* road_props = nullptr;
    // The streamed world's far ground (get_terrain reports it; save_world
    // hands it the chunks written); set by main.
    FarGround* far_ground = nullptr;
    // The scatter layers' placements (get_scatter reports them); set by main.
    ScatterPlacer* scatter = nullptr;
    FarScatter* far_scatter = nullptr; // the scatter past the placer's radius, as canopies (set_far_scatter)
    // The weather the view shows (blends, wind-carried clouds); set by main.
    WeatherState* weather = nullptr;
    // The time of day the view shows (play moves it on); set by main (and
    // tests). Null: get_time reports the scene's clock as it is.
    ClockState* clock = nullptr;
    // The scene's bodies and simulating them (a play button); set by main
    // (and tests). Null: physics is not available.
    PhysicsState* physics = nullptr;
    // Walking the scene as the player (play mode, on the physics); set by
    // main (and tests). Null: play is not available.
    PlayState* play = nullptr;
    std::function<usize()> play_changes; // how many of the scene's things the game played now has changed (null: none)
    u64 play_scene_generation = 0; // the scene the play began in (leave_level_as_it_was)
    // Skinned entities playing their clips; set by main (and tests). Null:
    // animation is not available.
    AnimationState* animation = nullptr;
    // Cloth entities blowing in the wind; set by main (and tests). Null:
    // cloth is not available.
    ClothState* cloth = nullptr;
    // Rope entities (ropes and chains) hanging and swinging; set by main (and tests). Null: ropes are not available.
    RopeState* ropes = nullptr;
    // Hair on entities, grown and simulated; set by main (and tests).
    // Null: hair is not available.
    HairState* hair = nullptr;
    // Null: poses cannot be baked.
    PoseBakes* poses = nullptr;
    // Swinging entities (lanterns, signs) in the wind; set by main (and
    // tests). Null: nothing swings.
    SwingState* swing = nullptr;
    // Effects given birth to (entities' and spawned: spawn_effect); set by
    // main (and tests). Null: nothing is emitted.
    EffectsState* effects = nullptr;
    // The cutscene playing (play_cutscene); set by main (and tests). Null: none can play.
    CutsceneState* cutscenes = nullptr;
    // A cutscene rendered to disk (export_cutscene, cutscene_export.h) and where its frames are drawn;
    // set by main (and tests). Null: none can be exported.
    CutsceneExport* cutscene_export = nullptr;
    ExportFrames* export_frames = nullptr;
    // The weather's particles (rain splashes, storm leaves and grit); set by
    // main (and tests). Null: none.
    WeatherEffects* weather_effects = nullptr;
    const Icicles* icicles = nullptr;         // those hanging near the camera (get_weather)
    const WeatherLens* weather_lens = nullptr; // what is on the camera's lens (get_weather)
    // Dust, chips and sound of what breaks (destruction plan, step 6); set by main.
    BreakEffects* break_effects = nullptr;
    Explosives* explosives = nullptr; // charges planted; set by main
    SmokeState* smoke = nullptr; // smoke and dust that fill rooms; set by main
    FireState* fire = nullptr; // what burns; set by main
    // Waterfalls' mist and spray (water_falls.h); set by main (and tests). Null: none.
    WaterFalls* water_falls = nullptr;
    // A sea's breakers' spray (water_surf.h); set by main. Null: none.
    WaterSurf* water_surf = nullptr;
    // What stands in running water (water_rocks.h); set by main (and tests). Null: none.
    WaterRocks* water_rocks = nullptr;
    // Where people can walk and paths over it; set by main (and tests).
    // Null: no navigation.
    NavState* nav = nullptr;
    // Entities sent walking (walk_to); set by main (and tests). Null: none walk.
    WalkerState* walkers = nullptr;
    // What walkers' characters play over nav links (link_clips.h); set by main (and tests). Null: not told.
    LinkClips* link_clips = nullptr;
    // Entities grown on screen (grow); set by main (and tests). Null: none grow.
    GrowthState* growth = nullptr;
    // Growth pulses on those (growth_pulse.h); set by main (and tests). Null: none pulse.
    GrowthPulses* pulses = nullptr;
    // What the steps of those grown do (footfall_state.h); set by main (and tests).
    FootfallState* footfalls = nullptr;
    // Footprints too small for the terrain, drawn near the camera (footprint_trail.h); set by main (and tests).
    FootprintTrail* footprints = nullptr;
    // Entities that follow the player or another (follow); set by main (and tests). Null: none follow.
    FollowerState* followers = nullptr;
    // Characters reaching down, offering a hand, carrying the player (hand_state.h); set by main
    // (and tests). Null: none reach.
    HandState* hands = nullptr;
    KickState* kicks = nullptr;
    LimbState* limbs = nullptr; // a giant's limbs as bodies (limb_state.h); set by main
    RideState* rides = nullptr;   // the player on a giant's shoulder (ride_state.h); set by main
    OrderState* orders = nullptr; // what giants are told to do (order_state.h); set by main
    KeyBinds* key_binds = nullptr; // what the last bound key did (key_binds.h); set by main
    Translations* translations = nullptr; // the game's text in the player's language (translations.h); set by main
    platform::Gamepad* gamepad = nullptr; // the gamepad (platform/gamepad.h); set by main
    PhotoMode* photo = nullptr; // photo mode while playing (photo_mode.h); set by main
    // A picture being taken (take_photo): the frame drawn without the editor's panels, and
    // (`picture_ui` false) without the game's UI.
    bool picture_only = false;
    bool picture_ui = true;
    // Where take_photo writes (a game: beside the person's settings; else `photos` in the working folder).
    std::filesystem::path photo_folder = "photos";
    LargePhoto* large_photo = nullptr; // a picture larger than the window being taken (large_photo.h); set by main (none: not taken)
    PhotoWriter* photo_writer = nullptr; // pictures encoded and written off the main thread; set by main (none: at once)
    CameraRigs* camera_rigs = nullptr; // camera rigs and shake while playing (camera_rigs.h); set by main
    TriggerState* triggers = nullptr; // trigger zones while playing (trigger_state.h); set by main
    CheckpointState* checkpoints = nullptr; // the checkpoint reached while playing (checkpoint_state.h); set by main
    UseState* uses = nullptr;         // use points while playing (use_state.h); set by main
    // The people near the camera, given entities (people_state.h); set by
    // main (and tests). Null: people stay records.
    PeopleState* people = nullptr;
    // Those farther off, drawn as figures (people_figures.h); set by main
    // (and tests). Null: only those with entities are drawn.
    PeopleFigures* figures = nullptr;
    // Where the people are while the world runs, and their trips along
    // the roads (people_travel.h); set by main (and tests). Null: nobody travels.
    PeopleTravel* travel = nullptr;
    // The people following their routines (people_routines.h); set by main
    // (and tests). Null: nobody acts on its routine.
    PeopleRoutines* routines = nullptr;
    // The person the camera follows (follow_person; people_list.h): view state.
    struct Follow {
        world::PersonId person = 0; // 0: nobody
        u64 scene = 0;              // the scene it is one of (another scene: nobody is followed)
        float distance = 6.0f;      // metres behind it (1 to 200)
    };
    Follow follow;
    // What the people hear (people_senses.h); set by main (and tests). Null: nobody hears anything.
    PeopleSenses* senses = nullptr;
    // Characters gone limp (ragdoll_entity); set by main (and tests). Null: none do.
    RagdollState* ragdolls = nullptr;
    // Sounds played in the scene, heard at the camera; set by main (and
    // tests). Null: no sound.
    AudioState* audio = nullptr;
    // Game saves beside the open world (save_game, load_game); set by main
    // (and tests). Null: no game saves.
    GameSaves* saves = nullptr;
    // The water that moves where the ground is struck, and the lakes it left still rising
    // (get_physics's `moving_water`); also the water moving after an edit in the editor
    // (settle_water, set_live_water); set by main. Null: none.
    WaterWake* water_wake = nullptr;
    const LakesFilling* lakes_filling = nullptr;
    const RiverBelow* river_below = nullptr;
    // The game's own UI over the scene (get_game_ui, show_toast); set by main.
    // Null: none.
    GameUi* game_ui = nullptr;
    GameMenus* menus = nullptr; // the game's menus over play (pause, saves, settings)
    // The world is coming in round a view that jumped, with a loading screen's shares of each
    // frame (view_jump.h); updated by the main loop.
    bool arriving = false;
    // Characters' hit shapes (bone capsules) for bullets; set by main (and
    // tests). Null: characters are not hit.
    HitTargets* hits = nullptr;
    // LOD error and debug view: view state, not undoable.
    render::RenderSettings render_settings;
    // The look zones' look where the view stood last frame (world::look_at), and how many had it:
    // laid over render_settings for the frame, never written into them.
    world::ZoneLook look_now;
    usize look_zones_in = 0;
    // The focus, metres, of the cutscene shot driving the view this frame (0: none): its depth of
    // field is the frame's then, not the render settings'.
    float shot_focus = 0.0f;
    // Last frame's renderer counts, updated by the main loop.
    render::RenderStats scene_stats;
    // The lightning bolt the last frame asked the sky to draw (get_weather's `bolt`): its top
    // and foot in the world and its light (0: none).
    DVec3 bolt_top{};
    DVec3 bolt_foot{};
    float bolt_light = 0.0f;
    // The screen the window is on (HDR mode, brightness), updated by the
    // main loop from the swap chain.
    rhi::DisplayInfo display;
    u32 water_broken_lakes = 0; // lakes not drawn: their shore crosses itself (WaterMeshes)
    float water_swell = 0.0f;   // the most the sea's swell rises now (world::swell_most, before a sea's waves)
    FrameTimes frame_times; // updated by the main loop
    // Frames drawn where nobody sees them, since the program began: the window minimised while an MCP
    // client drives it, or its swap chain unusable (the main loop's). They are frames like any other
    // (the world streams in, time passes, frame_times counts them), at about 60 a second.
    u64 unseen_frames = 0;
    // The profiler (profiler.h: frames kept whole, hitches caught); set by main (and tests). Null: none.
    Profiler* profiler = nullptr;
    bool quit_requested = false;
    // The program runs as a game (--game <world>): the game's menus lead (game_menus.h), its UI
    // always shows, and no editor panel is drawn. Set by main (and tests).
    bool game_mode = false;
    // The viewport's free area between the editor's docked panels, as shares of the window (x0, y0, x1, y1;
    // set by the panels each frame): the game's UI is laid out in it, not under the panels. All of it in a game.
    float view_area[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    bool vsync_now = true; // as the program started: its frames wait for the display
    // The program's own file and where its C# API is (package_game copies them; empty: not known).
    std::string program;
    std::string managed_folder;
    // Renders the editor as it looks now (viewport and panels) and returns
    // RGBA8 pixels at the window's pixel size; empty on failure. Set by main.
    std::function<std::vector<u8>()> render_screenshot;
    // What the voxel world holds at a point, per level (finest first). Set by main.
    std::function<std::vector<render::VoxelProbeLevel>(const DVec3&)> probe_voxels;

    // C# scripts. Commands cannot run commands, so loading is requested here
    // and done by the main loop right after the command.
    std::string scripts_loaded;      // path of the loaded assembly, empty if none
    std::string scripts_to_load;     // set by load_scripts
    bool scripts_fresh = false;      // load_scripts `fresh`: restart instead of keeping state on a reload
    bool scripts_unload_requested = false;
    u32 scripts_running = 0;         // updated by the main loop
    bool dotnet_available = true;    // false once starting .NET failed
    // The renderer, read only (take_snapshot's counts). Null in tests.
    const render::Renderer* renderer = nullptr;
    // Adds the C# scripts' memory to a snapshot (take_snapshot), if .NET has
    // started (never starts it). Set by the main loop; empty in tests.
    std::function<void(LiveReport&)> report_scripts;

    // The chat with Claude (chat.h). Null where there is none (tests).
    ChatLink* chat = nullptr;
    // Tools and tests: the world folder (UTF-8) whose mods are meant (list_mods, enable_mod), whatever is open.
    // Empty: the open world's.
    std::string mods_world;
    // The machine's list of mods whose scripts may run (world::ModScriptsAllowed; UTF-8), in the editor's
    // settings folder. Set by main (and tests). Empty: no mod's scripts run, and none can be allowed.
    std::string mods_scripts_allowed_file;
    // The scripts of the mods the open world was opened with (open_world finds them); the main loop
    // loads those that run while that world is open, and says which it loaded.
    ModsScripts mods_scripts;
    std::vector<std::string> mods_scripts_loaded; // ids, in the order loaded
    // Who may allow a mod's scripts (enable_mod with scripts: true). Set by main; tests choose.
    ScriptsConsent mods_scripts_consent = ScriptsConsent::none;
    // The scene's clock moves on while simulating, as it does in play (`simulate` with `clock`):
    // for watching the people's day from the editor's own camera. View state.
    bool simulate_clock = false;
    world::RunSettings run_followed; // what follow_run_settings last put in force
    GameLogic logic;                 // the game's values and what happened in it (game_logic.h)
    world::GameRules game_followed;  // what follow_game_rules last put in force
    u64 game_scripts_asked = 0;      // the world session whose scripts were loaded or asked about
    u64 game_scripts_scene = 0;      // the scene's generation then
    bool scripts_by_world = false;   // the scripts loaded are so by the world's rules, not by a command
    bool scripts_asked_by_world = false; // those loading or asked about are
    struct ScriptsCompared {         // (worlds_own_scripts)
        std::string loaded, named;
        bool same = true;
    } scripts_compared;
    std::string game_problem;        // why a game's rules do not run, said on its main menu (empty: they do)
    // Whether the clock moves on this frame: in play, and while simulating when that was asked for.
    bool clock_runs(bool playing, bool simulating) const { return playing || (simulate_clock && simulating); }
    // A mod whose scripts a command asked to have allowed, until the person answers in the window (the panels').
    std::optional<ModsScriptsRequest> mods_scripts_request;
    // Who may have load_scripts load a file. Set by main; tests choose.
    ScriptsConsent scripts_consent = ScriptsConsent::none;
    // The script file (UTF-8, where it really is on the disk) a command asked to load, until the person
    // answers in the window (the panels').
    std::optional<std::string> scripts_request;
    // The script files the person allowed in this run of the editor (as scripts_request names them; the
    // one given with --scripts too): load_scripts loads these again without asking. Not kept.
    std::vector<std::string> scripts_allowed;
    // The person's say over what Claude changes from the chat (chat.h).
    ChatGate chat_gate;

    u64 chat_stamp = 0;     // another number whenever the conversation may have changed (the main loop's)
    bool chat_busy = false; // Claude is working on a message (the main loop's)
};

// A change to the current scene: its undo and redo only run while the scene
// is still the one they were recorded against (see scene_generation).
ai::Change scene_change(EditorState& state, std::function<void()> undo,
                        std::function<void()> redo);
// The same for one that changes entities through the scene only (ai::Change::entities_only), and for one
// whose undo puts back the whole of what `whole` names (ai::Change::whole), by a command that may be run
// again with its arguments (ai::Change::run_again).
ai::Change entity_change(EditorState& state, std::function<void()> undo, std::function<void()> redo);
ai::Change whole_change(EditorState& state, const char* whole, std::function<void()> undo, std::function<void()> redo);
// And for one that only may be run again, its undo being of a part (one link, one language).
ai::Change again_change(EditorState& state, std::function<void()> undo, std::function<void()> redo);
// Playing leaves the level as it was: what scripts, keys, zones and use points changed in the scene while it
// was played is taken back as play stops, and a person's own edits meanwhile stay (play_rollback.cpp). Called
// once; follows PlayState::begun and ended.
void leave_level_as_it_was(ai::CommandRegistry& registry, EditorState& state);
// Why the level may not be saved now (a game being played has changed it: that would be saved too), or nothing.
std::optional<std::string> unsavable_while_played(const EditorState& state);

// Registers every editor command. Asserts on a bad registration (a bug).
void register_editor_commands(ai::CommandRegistry& registry, EditorState& state);
// Every frame, before anything follows what changed (and before a raycast between frames, PhysicsState::before_flush): the made meshes ("@block/", "@model/") of entities added or changed that
// the library does not have are made: let go since (MeshLibrary::superseded) and brought back by any command's
// undo, or come with a part of the world (model_commands.cpp).
void follow_made_meshes(EditorState& state);
// A scene just read: what names another version of a model than the scene has draws the one it has.
void models_as_now(world::Scene& scene);
// The scene, lighting and camera commands (scene_commands.cpp).
void register_scene_commands(ai::CommandRegistry& registry, EditorState& state);
// What breaks, burns and is marked takes the scene's amounts (world::Destruction): each frame, and at once
// where a command changes them (physics_commands.cpp).
void follow_destruction(EditorState& state);
// Autosave and the world's loading take the scene's settings (world::RunSettings): each frame, and at once where
// a command changes them. Only what changed since the last time: a session's own (set_autosave,
// set_world_streaming) stays till the scene's is another (run_commands.cpp).
void follow_run_settings(EditorState& state);
// The same for its game's rules (world::GameRules): how the player moves, the sounds loaded with it, and its
// scripts, which are loaded as load_scripts would (asked about in the editor's window first).
void follow_game_rules(EditorState& state);
// The scripts loaded, or asked about, for a world that is no longer the one open: their question is withdrawn, and
// they are asked to unload (true). Called before scripts hear or do anything in a frame.
bool worlds_scripts_leave(EditorState& state);
// Whether the scripts loaded are the file the world's rules name (or neither). Cheap each frame.
bool worlds_own_scripts(EditorState& state);
void register_game_rules_commands(ai::CommandRegistry& registry, EditorState& state);
// load_scripts, for a path: what it answers.
ai::CommandResult request_scripts(EditorState& state, const std::string& path, bool fresh);
// set_run_settings, get_run_settings (run_commands.cpp).
void register_run_commands(ai::CommandRegistry& registry, EditorState& state);
// Glass shatters by itself (world::Destruction::glass_shatters): before simulating starts, every plain box of
// glass that stands still and collides is made a placement of a kit of its shards (as make_breakable makes
// it: a mirror too), and a breakable kit's own boxes of glass get the shards they break into. How many it
// made so; nothing where all are done, the scene's switch is off or a game is being played. One undo step
// in `context`; without one, only in a game (EditorState::game_mode: its own start, a saved game's load),
// where there is nothing to undo to: in the editor a command cuts, or nothing does (scene_commands.cpp).
// Left as they are: what moves, is hidden, is a prefab's part, is under 10 cm or over 60 m, a slab over
// 20 m each way.
usize shatter_glass_by_default(EditorState& state, ai::CommandContext* context = nullptr);
// The terrain commands (terrain_commands.cpp).
void register_terrain_commands(ai::CommandRegistry& registry, EditorState& state);
// Baking trails' and roads' stretches (road_bake.cpp).
void register_road_commands(ai::CommandRegistry& registry, EditorState& state);
// The scatter commands (scatter_commands.cpp).
void register_scatter_commands(ai::CommandRegistry& registry, EditorState& state);
// The weather commands (weather_commands.cpp).
void register_weather_commands(ai::CommandRegistry& registry, EditorState& state);
void register_clock_commands(ai::CommandRegistry& registry, EditorState& state);
// The water commands (water_commands.cpp).
void register_water_commands(ai::CommandRegistry& registry, EditorState& state);
// The people, person look and place commands (people_commands.cpp).
void register_people_commands(ai::CommandRegistry& registry, EditorState& state);
// The road and path commands (route_commands.cpp).
void register_route_commands(ai::CommandRegistry& registry, EditorState& state);
// The particle look and effect commands (effects_commands.cpp).
void register_effects_commands(ai::CommandRegistry& registry, EditorState& state);
// Prefabs (prefab_commands.cpp): reusable groups of entities, placed as instances.
void register_prefab_commands(ai::CommandRegistry& registry, EditorState& state);
// The cutscene commands, and show_timeline (TimelineView) (cutscene_commands.cpp); with them the
// export commands (export_cutscene, get_export_state, cancel_export: cutscene_export_commands.cpp).
void register_cutscene_commands(ai::CommandRegistry& registry, EditorState& state);
void register_export_commands(ai::CommandRegistry& registry, EditorState& state);
// The physics commands (physics_commands.cpp).
void register_physics_commands(ai::CommandRegistry& registry, EditorState& state);
// get_physics's `moving_water`: the water that moves where the ground was struck by water
// (EditorState::water_wake), the lakes it left rising and the river run dry below it; null with none.
ai::Json moving_water_json(const EditorState& state);
// The animation commands (animation_commands.cpp).
void register_animation_commands(ai::CommandRegistry& registry, EditorState& state);
// The cloth commands (cloth_commands.cpp).
void register_cloth_commands(ai::CommandRegistry& registry, EditorState& state);
// The rope commands (rope_commands.cpp).
void register_rope_commands(ai::CommandRegistry& registry, EditorState& state);
// The hair commands (hair_commands.cpp).
void register_hair_commands(ai::CommandRegistry& registry, EditorState& state);
// The baked poses' commands (pose_commands.cpp).
void register_pose_commands(ai::CommandRegistry& registry, EditorState& state);
// The swing commands (swing_commands.cpp).
void register_swing_commands(ai::CommandRegistry& registry, EditorState& state);
// The navigation commands (nav_commands.cpp).
void register_nav_commands(ai::CommandRegistry& registry, EditorState& state);
// The walker commands (walker_commands.cpp).
void register_walker_commands(ai::CommandRegistry& registry, EditorState& state);
// The Details panel's cards for characters (ui/character_cards.h).
void add_character_cards(EditorState& state);
void register_growth_commands(ai::CommandRegistry& registry, EditorState& state);
// The footfall commands, and set_footprints and get_footprints (footfall_commands.cpp).
void register_footfall_commands(ai::CommandRegistry& registry, EditorState& state);
// The sound commands (audio_commands.cpp).
void register_audio_commands(ai::CommandRegistry& registry, EditorState& state);
// save_game, load_game, list_saves, delete_save, get_save, close_game (game_saves.h).
void register_save_commands(ai::CommandRegistry& registry, EditorState& state);
// get_game_ui, set_game_ui, show_toast (game_ui.h).
void register_game_ui_commands(ai::CommandRegistry& registry, EditorState& state);
void register_package_commands(ai::CommandRegistry& registry, EditorState& state); // game_package.h
// The walkers steered and posed around step_physics's fixed steps
// (state.physics's before_fixed_step and after_fixed_step). Once both are set.
void connect_walkers(EditorState& state);
// Those growing grown on with step_physics's fixed steps (after connect_walkers and connect_ragdolls).
void connect_growth(EditorState& state);
// Growth pulses made real (growth_pulse.h), each frame after the effects' update: their beats
// heard, their sparkles, haze, stones and dust given to the effects, the player's view shaken,
// their swell put on the pose (and let go of when they end).
void pulse_world(EditorState& state);
// This frame's skin glows, one a glow slot of the scene frame (SceneFrame::glow_entities: an
// entity pulsing glows, the rest have strength 0), and the pulses' lights added to `lights`.
void pulse_glows(const EditorState& state, std::span<const world::EntityId> glow_entities,
                 std::vector<render::SkinGlow>& glows, std::vector<render::LocalLight>& lights);
// follow, stop_following, get_followers (follower_commands.cpp).
void register_follower_commands(ai::CommandRegistry& registry, EditorState& state);
// The followers sent after their leaders before the walkers are steered, with step_physics's
// fixed steps too (after connect_walkers, connect_ragdolls and connect_growth).
void connect_followers(EditorState& state);
// offer_hand, pick_up, put_down, withdraw_hand, get_hands (hand_commands.cpp).
void register_hand_commands(ai::CommandRegistry& registry, EditorState& state);
// kick, get_kicks (kick_commands.cpp).
void register_kick_commands(ai::CommandRegistry& registry, EditorState& state);
// set_limbs, get_limbs (limb_commands.cpp).
void register_limb_commands(ai::CommandRegistry& registry, EditorState& state);
// ride, dismount, get_ride, order, get_orders (ride_commands.cpp).
void register_ride_commands(ai::CommandRegistry& registry, EditorState& state);
// Who rides does not steer one an order walks (after both are set).
void connect_orders(EditorState& state);
// bind_key, unbind_key, press_key, get_key_binds: keys that run commands while playing (key_binds.h).
void register_key_bind_commands(ai::CommandRegistry& registry, EditorState& state);
// set_language, remove_language, get_languages: the game's text in other languages (language_commands.cpp).
void register_language_commands(ai::CommandRegistry& registry, EditorState& state);
// get_gamepad, rumble_gamepad (platform/gamepad.h).
void register_gamepad_commands(ai::CommandRegistry& registry, EditorState& state);
// The gamepad shaken for the game (rumble_gamepad, a shaken view): not when the player turned
// vibration off. False: not felt.
bool rumble_gamepad(EditorState& state, float low, float high, float seconds);
// set_photo_mode, get_photo_mode, take_photo (photo_mode.h).
void register_photo_commands(ai::CommandRegistry& registry, EditorState& state);
// Photo mode begun from where the view is (the pause menu's entry, set_photo_mode), with what a
// player is told on beginning. Empty: begun; else why not (not playing, a menu open, a cutscene has
// the view).
std::string begin_photo_mode(EditorState& state, float reach);
// Why it cannot begin now ("": it can).
std::string photo_mode_refusal(const EditorState& state);
// What a larger picture is of, noted as it is asked for; and why it is no longer that (a string that
// lives for ever; null: it still is): another scene, play begun or stopped, a menu, a cutscene, a loaded game.
void note_photo_subject(const EditorState& state, LargePhotoJob& job);
const char* photo_subject_gone(const EditorState& state, const LargePhotoJob& job);
// The picture size chosen in photo mode, said on the game's UI in pixels (what the card has room for).
void say_photo_size(EditorState& state);
// Encodes and writes pictures on a thread of its own, one at a time; the program's end waits for
// the last. What could not be written is logged.
class PhotoWriter {
public:
    PhotoWriter();
    ~PhotoWriter();
    PhotoWriter(const PhotoWriter&) = delete;
    PhotoWriter& operator=(const PhotoWriter&) = delete;
    void write(std::filesystem::path path, u32 width, u32 height, std::vector<u8> pixels);
    // The same fitted into `side` x `side` first (its shape kept, clear margins: an asset's picture),
    // there and then, written whole (beside, then renamed over).
    void write_fitted(std::filesystem::path path, u32 width, u32 height, std::vector<u8> pixels, u32 side);
    // True once for each time since the last call that a fitted picture was written (main: the asset
    // list is looked at again).
    bool take_fitted_written();
    void wait(); // (tests, and before the file is read back)
    // Pictures handed over and not written yet.
    u32 waiting() const;

private:
    struct Inner;
    std::unique_ptr<Inner> m;
};
// set_camera_rig, remove_camera_rig, get_camera_rigs, use_camera_rig, shake_camera (camera_rigs.h).
void register_camera_rig_commands(ai::CommandRegistry& registry, EditorState& state);
// set_trigger, remove_trigger, get_triggers, enable_trigger: zones that run commands as things go in
// or come out while playing (trigger_state.h; kept with the scene as world::TriggerZone).
void register_trigger_commands(ai::CommandRegistry& registry, EditorState& state);
// set_use, remove_use, get_uses, enable_use, use: spots the player can use while playing (use_state.h;
// kept with the scene as world::UsePoint).
void register_use_commands(ai::CommandRegistry& registry, EditorState& state);
// set_checkpoint, get_checkpoint, respawn: the last place reached while playing and going back to it (checkpoint_state.h).
void register_checkpoint_commands(ai::CommandRegistry& registry, EditorState& state);
// ragdoll_entity, stop_ragdoll, get_ragdoll: characters gone limp (ragdoll_state.h).
void register_ragdoll_commands(ai::CommandRegistry& registry, EditorState& state);
// chat_send, get_chat, stop_chat, clear_chat: the chat with Claude (chat.h).
void register_chat_commands(ai::CommandRegistry& registry, EditorState& state);
// load_scripts, unload_scripts, get_scripts (script_commands.cpp).
void register_script_commands(ai::CommandRegistry& registry, EditorState& state);
// A command a script asked for, with its arguments as JSON text: run as game logic (out of the undo
// history). Loading and unloading scripts is not for the scripts themselves (one that unloaded its own
// file would end every script of it from inside one's update): refused.
ai::CommandResult run_for_script(ai::CommandRegistry& registry, std::string_view command, std::string_view arguments);
// take_snapshot, list_snapshots, compare_snapshots, clear_snapshots: what is
// alive now, for finding leaks (live_snapshot.h, snapshot_commands.cpp).
void register_snapshot_commands(ai::CommandRegistry& registry, EditorState& state);
// The mod commands (mods_commands.cpp).
void register_mod_commands(ai::CommandRegistry& registry, EditorState& state);
// list_panels, show_panel, set_editor_layout (editor_layout.h), show_scatter_graph (ScatterGraphView).
void register_layout_commands(ai::CommandRegistry& registry, EditorState& state);
// select_entity, pick_entity, focus_entity, duplicate_entities (viewport_pick.h), set_viewport_tool, pause_game.
void register_viewport_commands(ai::CommandRegistry& registry, EditorState& state);
// The asset browser's: list_asset_types, list_assets, rescan_assets (asset_commands.cpp).
void register_asset_commands(ai::CommandRegistry& registry, EditorState& state);
// Its file work and notes: import_assets, rename_asset, make_asset_folder, reveal_asset, set_asset_favorite,
// tag_assets, list_asset_tags, set_asset_picture (asset_file_commands.cpp).
void register_asset_file_commands(ai::CommandRegistry& registry, EditorState& state);
void register_unreal_commands(ai::CommandRegistry& registry, EditorState& state); // unreal_import.h
// A saved world's snapshot for its tile in the Assets panel: the view as it is now (no editor panels)
// fitted into k_asset_picture_side, as `folder`/snapshot.png. Not when the world has a picture of its
// own, or there is no window to take one from. Empty: written; else why not.
std::string write_world_snapshot(EditorState& state, const std::filesystem::path& folder);
inline constexpr u32 k_asset_picture_side = 256;
// find_anything, show_find_anything, show_asset_drawer (find_commands.cpp); adds the default find sources.
void register_find_commands(ai::CommandRegistry& registry, EditorState& state);
// get_profiler, set_profiler, save_profile (profiler_commands.cpp).
void register_profiler_commands(ai::CommandRegistry& registry, EditorState& state);
// set_sound_emitter, remove_sound_emitter, get_sound_emitters, play_sound_emitter, set_reverb_zone,
// remove_reverb_zone, get_reverb_zones (sound_commands.cpp).
void register_sound_commands(ai::CommandRegistry& registry, EditorState& state);
// set_look_zone, remove_look_zone, get_look_zones: places with a picture look of their own.
void register_look_zone_commands(ai::CommandRegistry& registry, EditorState& state);
// Building sets and placing their pieces by role (building_commands.cpp).
void register_building_commands(ai::CommandRegistry& registry, EditorState& state);
// Living buildings: kept as a shape and a look, reshaped and restyled (living_building.cpp).
void register_living_building_commands(ai::CommandRegistry& registry, EditorState& state);
// Blockout: blocks, their export to Blender and the pieces made there brought back (blockout_commands.cpp).
void register_blockout_commands(ai::CommandRegistry& registry, EditorState& state);
void register_model_commands(ai::CommandRegistry& registry, EditorState& state);
// A building piece's mesh file cut to break as what it is made of (brick in courses, glass in shards...),
// as a kit's pieces: the file whole first, then its pieces, each solid by its own shape (a window's wall
// round its hole, not across it), all standing as `fit` puts the file. None with why (a made mesh, a file
// that cannot be cut): the file is then placed as one piece. Cuts are kept until MeshLibrary::forget_cuts.
std::optional<std::vector<world::KitPiece>> cut_building_piece(MeshLibrary& meshes, const std::string& file, const world::Transform& fit,
                                                               std::string& why, u32 way = 0);
// Gives a kit just cut its other ways to break (Kit::other_cuts), as many as it is to have: `make` gives the pieces of
// way 1, 2..., none where it cannot (it then has those before it).
void cut_other_ways(world::Kit& kit, const std::function<std::optional<std::vector<world::KitPiece>>(u32 way)>& make);
// set_weather_zone, remove_weather_zone, use_weather_zones, get_weather_zones (weather_zone_commands.cpp): places with a weather of their own.
void register_weather_zone_commands(ai::CommandRegistry& registry, EditorState& state);
// Whether the zones are there, or the scene's weather everywhere; and the weather they stand in (a loaded game's over the scene's, both).
bool weather_zones_on(const EditorState& state);
const std::optional<world::Weather>& weather_round_zones(const EditorState& state);
// list_placed, select_placed, focus_placed, set_placed_markers; and the engine's kinds of placed things
// (placed_things.h) put in state.placed.
void register_placed_commands(ai::CommandRegistry& registry, EditorState& state);
// The frame's render settings with the zones' look laid over them (added, multiplied and held to
// the settings' own ranges; a default look changes nothing).
void lay_zone_look(render::RenderSettings& settings, const world::ZoneLook& look);
// What a look's exposure stops multiply the frame's light by (Lighting::exposure): at once, in
// every exposure mode, past auto exposure's limits.
float zone_exposure(const world::ZoneLook& look);
// A cutscene shot's own depth of field (its camera keys' `focus`) laid over one frame's settings:
// sharp at pose.focus metres, the sharp band and its falloff in proportion to it (near focus, a thin
// band), blurred as much as pose.focus_blur (less, focused past world::k_cutscene_focus_far). A pose without focus leaves the settings as they are.
void lay_shot_focus(render::RenderSettings& settings, const world::CameraPose& pose);
// Once a frame (main, between frames; not in play): what place_asset was asked for whose files are there now,
// placed and selected; one whose file cannot be read is said in the log.
void place_loaded(ai::CommandRegistry& registry, EditorState& state);
// Once a frame (main): finished copies said in the log, looked at again and picked in the Assets panel.
void take_imports(EditorState& state);
// Files that came into the working folder: said in the log, the list looked at again, the first picked in the Assets panel.
void show_imported(EditorState& state, const ImportReport& report);
// What is wrong with an asset path as assets name them (relative, forward slashes, inside the working folder), or "".
std::string bad_asset_path(const std::string& path);
// A finished import from an Unreal project (unreal_import.h), shown: main thread, once a frame.
void take_unreal_import(EditorState& state);
// Where a project's assets go when no folder is named: "assets/unreal/<project>".
std::string unreal_folder_for(const std::string& project);
// The person's answer to EditorState::mods_scripts_request, given in the editor's window (the panels'
// button) and on purpose by no command: a command may come from an AI or a script. Allows the scripts
// of the mod and world the request named, or not; the request is gone either way. What to tell the person.
std::string answer_mods_scripts_request(EditorState& state, bool allow);
// The most script files allowed in one run of the editor (EditorState::scripts_allowed).
inline constexpr usize k_most_scripts_allowed = 64;
// Where a script file really is (UTF-8), as scripts_request and scripts_allowed name it. Empty when it cannot be told.
std::string script_file_key(const std::filesystem::path& file);
// The person's answer to EditorState::scripts_request, given in the editor's window and by no command
// (as answer_mods_scripts_request). Allowed, the file is loaded after this frame, and load_scripts may load
// it again until the editor closes. What to tell the person.
std::string answer_scripts_request(EditorState& state, bool allow);
// Lets the ragdolls follow the fixed steps run by hand too (state.physics,
// state.ragdolls and state.meshes set; after connect_walkers).
void connect_ragdolls(EditorState& state);
// Shots knock the swinging things they hit and blows (impact) throw them
// and the cloth near (state.physics's on_hits and on_impact, reading
// state.swing and state.cloth when they come); and they drop the characters
// they strike hard enough, and blows throw those lying (state.ragdolls,
// state.hits). Once the physics is set.
void connect_blows(EditorState& state);
// Bullets' hits heard where they strike (state.physics's on_hits, after what
// connect_blows set; state.audio), and a grown foot put down heard and felt
// (state.footfalls' on_footfall; state.play: set before this, or it is not
// taken). Once those are set, after connect_blows.
void connect_sounds(EditorState& state);
// A shot fired from `origin` at `velocity` heard (state.audio): its report and
// crack as play_sound's JSON reports them; null without audio. `range`: where
// the bullet stopped or glanced off, when known (else a ray along the aim).
// Bullets striking, blasts and splashes are noises the people hear (state.physics's on_hits,
// on_impact and on_splashes, after what the others set; state.senses). Once both are set, after
// connect_blows and connect_sounds (connect_blows called later takes the hooks back: connect last). A
// shot's report is made by the shot's command.
void connect_senses(EditorState& state);
// The travel's and the senses' clocks brought up to the physics' now (no pass over the people):
// before a noise is made or what was heard is reported, by a command or within a physics step.
void sync_senses(EditorState& state);
ai::Json hear_shot(EditorState& state, const DVec3& origin, const Vec3& velocity, float mass,
                   std::optional<double> range = std::nullopt);

// What the AI is told when it connects over MCP.
const char* mcp_instructions();

} // namespace giant::editor
