// Virtual shadow maps for the sun: which shadow pages exist, where they
// live in the physical page pool, and which must be drawn this frame
// (docs/architecture.md, "Sun shadows").
//
// The sun's view is a clipmap of square levels in light space, centred on
// the camera: level 0 covers `extent` metres, each level up twice as much.
// Each level is a window of 16 x 16 virtual pages of 128 x 128 texels, so
// a texel of level L is extent * 2^L / 2048 metres, and moved a page at a
// time with the camera (a page keeps its slot, its coordinate modulo 16,
// while it stays in the window). Only pages something on screen asked for
// are kept: shading asks for the page it wants (and, when that one is not
// drawn yet, each coarser one it falls back to), the GPU's requests are
// read back a couple of frames later, and the pages they name are given
// room in the pool and drawn. A drawn page stays as it is (cached) until
// what casts onto it changes: a caster added, moved, changed or removed
// dirties the pages under where it was and where it is. A new sun
// direction (in steps of a quarter of a degree, as a clock moves it) or
// depth anchor starts a new view: the pages drawn so far that were asked
// for lately (k_recent_frames; the rest are freed, so both views of what
// is on screen fit in the pool) are kept as the
// previous view (read-only, sampled with its own axes, windows and
// depths) and shown whole while the new view is drawn behind it (the new
// view's pages only where it has none), then shading fades from it to the
// new one over k_fade_frames (never page by page: a shadow the sun moved
// would be cut along page edges); the same pages are asked for again
// at once in the new view (in free room only), and the fade starts once
// none of the new view's is waiting to be drawn for the first time and
// shading's requests in it have come back and found room; the previous
// view's pages are given back when it ends (or, to make room when the pool runs dry, plan's budget a frame,
// coarse levels first as the new view draws them; or after
// k_previous_frames). Caster changes do not touch it (a stand-in may show
// a moved caster's old shadow for the few frames it stands in). A view that
// drew less than the previous one holds leaves that one in place. Drawing is budgeted: at most
// `pages_per_frame` pages a frame, pages never drawn first (coarse levels
// first), then those dirty longest; only pages asked for lately. A page not drawn yet reads as missing (the shader falls
// back to a coarser level); a dirty one keeps its old content until it is
// drawn again. When the pool is full, the page used longest ago makes room.
//
// Plain CPU bookkeeping, tested on its own; the renderer turns plan()
// into GPU work (clears, culling and raster per level).
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"

#include <functional>
#include <utility>
#include <span>
#include <unordered_map>
#include <vector>

namespace giant::render {

namespace gpu {
struct ShadowLevel;
}

struct ShadowDesc {
    u32 levels = 12;            // 1 to 16
    float extent = 16.0f;       // level 0's width, metres (level 11: about 33 km)
    u32 pool_pages = 1024;      // physical pages of 128 x 128 (64 MiB of depths; the renderer asks for 2048: RendererDesc::shadow_pages; at most 8192)
    float depth_range = 40000.0f; // metres along the sun, centred on the camera
    // Pages kept about the camera whether shading asks for them or not
    // (ShadowPages::k_cover_levels: the 3 x 3 pages about the camera's on
    // three coarse levels, 27 pages). Shading asks only for what is on
    // screen, and hears back two or three frames later; a sun step keeps
    // only what was asked for lately. So ground that comes into view just
    // after a step (a turn of the head) would find no page on any level and
    // show lit until its own arrive: with these it finds a coarse one.
    // They take free room only (never another page's), are not given up
    // for another page, go with a view over a sun step, and while nothing
    // on screen asks for them are drawn again for what moves over them
    // only every k_cover_frames (a stand-in for a few frames may be that
    // stale), and not for what sways. The renderer turns it on.
    bool cover = false;
};

struct ShadowStats {
    u32 resident = 0;    // pages with room in the pool
    u32 capacity = 0;    // the pool, pages
    u32 drawn = 0;       // pages drawn this frame
    u32 waiting = 0;     // pages asked for or dirty, not drawn yet
    // Of them, those behind: never drawn, or dirty longer than
    // k_behind_frames (pages under things that move all the time, as
    // cloth and swinging lanterns in a storm, are dirty again each frame
    // and drawn in turn: waiting, not behind, while the budget keeps up).
    u32 behind = 0;
    u32 missing = 0;     // pages asked for that found no room (pool full of pages in use)
    u32 swayed = 0;      // of drawn, pages drawn again for what sways on them (plan's sway budget)
    u32 giant = 0;       // of drawn, pages under a giant that moved drawn past the budget (plan's giant budget)
};

// Each level's window (its minimum page).
struct ShadowWindows {
    i32 x[16] = {};
    i32 y[16] = {};
};

class ShadowPages {
public:
    static constexpr u32 k_page_texels = 128;
    static constexpr u64 k_behind_frames = 30; // dirty longer: behind (ShadowStats::behind)
    static constexpr u32 k_pages_per_axis = 16;
    static constexpr u32 k_slots = k_pages_per_axis * k_pages_per_axis; // per level
    static constexpr u32 k_no_page = ~0u;
    // Texels past its bounds a caster may be drawn (grown: renderer.h's
    // RenderSettings::grow_pixels): the pages under that are its too.
    static constexpr double k_grown_texels = 4.0;
    // Table entries: the physical page in the low bits, these flags above.
    static constexpr u32 k_page_mask = 0xFFFFu;
    static constexpr u32 k_drawn_bit = 1u << 30; // has content (drawn at least once)
    static constexpr u32 k_draw_bit = 1u << 29;  // drawn this frame
    // ShadowDesc::cover: the levels (12.5 cm, 50 cm and 2 m a texel at the
    // default extent: at least 16, 64 and 256 m every way from the camera).
    static constexpr u32 k_cover_levels[3] = {4, 6, 8};
    // A cover page nothing on screen asks for waits this long dirty before it is drawn again.
    static constexpr u64 k_cover_frames = 30;

    explicit ShadowPages(const ShadowDesc& desc = {});

    const ShadowDesc& desc() const { return m_desc; }
    u32 levels() const { return m_desc.levels; }
    u32 atlas_pages_per_axis() const { return m_atlas_pages; } // the pool as a square of pages
    double page_size(u32 level) const;  // metres
    double texel_size(u32 level) const { return page_size(level) / k_page_texels; }
    // The texel a level's casters take their detail by (the LOD error is counted in it), where
    // it is finer than the level's own. The levels the soft edges read together (the search
    // level, whose texels are under twice k_soft_texel: shadow_search_level in
    // shadow_pages.slang, k_shadow_soft_reach / 2; and the finer ones their filters run on)
    // must hold the same shapes: a leaf drawn on a fine level and merged away on the search's
    // got no soft edge (the owner's PC, 2026-12-11). So with `error` texels allowed, none of
    // them is off by more than k_caster_error near the camera (further off the renderer lets
    // them go by the view's own detail: draw_shadows); coarser levels go by their own texels.
    static constexpr double k_soft_texel = 0.25;     // metres: shadow_search_level's
    static constexpr double k_caster_error = 0.0625; // metres
    static double detail_texel(double texel, double error) {
        if (texel >= 2.0 * k_soft_texel * 0.99 || !(error > 0.0)) {
            return texel;
        }
        return texel < k_caster_error / error ? texel : k_caster_error / error;
    }

    // The light's axes for a sun direction (unit, towards the sun): x and y
    // across, z along the light (away from the sun).
    struct Basis {
        DVec3 x;
        DVec3 y;
        DVec3 z;
    };
    // (With a previous basis, its turn is kept while it still keeps the
    // world's edges well off the texel rows, so the grid does not swing
    // from one sun step to the next.)
    static Basis basis_for(const Vec3& sun_direction, const Basis* previous = nullptr);
    const Basis& basis() const { return m_basis; }
    DVec3 to_light(const DVec3& world) const;
    // Depths are 0.5 - (light z - anchor) / depth range (larger: nearer
    // the sun), the anchor a fixed light z near the camera. For a point
    // relative to the camera: 0.5 - z_rel / depth range + depth_offset.
    double depth_offset(const DVec3& camera) const;
    // Sun directions closer than this to the one in use are not taken up.
    static constexpr double k_sun_step = 0.25 * 3.14159265358979323846 / 180.0;

    // Starts a frame: moves the windows with the camera (pages that leave
    // are freed) and, if the sun moved (or the depth anchor), starts a new
    // view, the old one kept as the previous.
    void begin_frame(const DVec3& camera, const Vec3& sun_direction);
    // The windows as they are now, to go with requests asked against them.
    using Windows = ShadowWindows;
    Windows windows() const;
    // The GPU's requests, a bit per slot, level after level (levels() * 8
    // words), from a recent frame. With `asked_in` (the windows then),
    // slots whose page has changed since are dropped; without, they are
    // read against the windows as they are now.
    void request(std::span<const u32> bits, const Windows* asked_in = nullptr);
    // Something casting shadows changed inside this world box: the pages
    // under it (on every level) are drawn again.
    void invalidate(const DVec3& min, const DVec3& max);
    // The same on `count` levels from `first` only (for what is known to have moved
    // less than shows on the others). `giant`: a giant's joints moved there (her
    // pages may be drawn past the budget: plan's giant budget).
    void invalidate(const DVec3& min, const DVec3& max, u32 first, u32 count, bool giant = false);
    void invalidate_all();
    // Something in this world box sways in the wind this frame, by up to
    // `reach` metres: its pages on the levels fine enough to show that (a
    // texel under `reach`) are drawn again in turn, longest drawn first, at
    // most plan's sway budget a frame, so its shadow sways with it. Call
    // each frame (after begin_frame) for what sways then.
    void sway(const DVec3& min, const DVec3& max, float reach);

    // What to draw this frame, at most `budget` pages (at least one if any
    // wait); then, of those still waiting that a giant's move dirtied
    // lately (within k_recent_frames) and that were drawn before (never
    // drawn ones go first in the budget anyway), at most `giant_budget` more, finest levels first (nearest the camera:
    // where her shadow's pieces drawn at different moments would show),
    // the longest dirty first within a level; and besides those at most
    // `sway_budget` drawn pages again for what sways on them: marks them
    // drawn. Call once a frame, after the requests.
    struct Draw {
        u32 level = 0;
        u32 slot = 0;
        u32 physical = 0;
        i32 page_x = 0; // absolute page coordinate in the level's grid
        i32 page_y = 0;
    };
    std::vector<Draw> plan(u32 budget, u32 sway_budget = 0, u32 giant_budget = 0);

    // For the GPU: levels() * k_slots table entries (k_no_page, or the
    // physical page with flags), and per level its window; then, where
    // `out` has room for twice that, the previous view's (all k_no_page
    // without one).
    void write_table(std::span<u32> out) const;
    void write_levels(std::span<gpu::ShadowLevel> out, const DVec3& camera) const;
    // The previous view, while one is kept: shading shows it whole (the
    // new view's pages only where it has none) until every page of the new
    // view is drawn, then fades to the new one over k_fade_frames.
    bool has_previous() const { return m_prev.on; }
    // How much of the current view shading shows: 1 with no previous view,
    // 0 while the current one is being drawn behind the previous, rising to
    // 1 over the fade. (Not handed over page by page: a shadow that
    // moved with the sun would show part at its old place and part at its
    // new, cut along the pages' edges. Only where there is no other way:
    // a previous view older than one step, kept under a fast clock, stands
    // in page by page, weight 1, as does one the pool has to take pages
    // from.)
    float current_weight() const;
    static constexpr u64 k_fade_frames = 8;
    // The fade waits for the pages given room within this many frames of
    // the view's start (those asked again at the step, and shading's first
    // requests in the new view) to be drawn: pages asked for later (a
    // moving camera asks for new ones all the time) do not hold it up.
    static constexpr u64 k_step_frames = 6;
    const Basis& previous_basis() const { return m_prev.basis; }
    double previous_depth_offset(const DVec3& camera) const;
    // A previous view is given back after this many frames at most.
    static constexpr u64 k_previous_frames = 600;
    // ...and kept at least this many (shading's requests in the new view
    // come back a few frames later).
    static constexpr u64 k_previous_min_frames = 3;
    // (At most plan's budget of its pages are given up a frame to make
    // room: the new view draws about that many, so what stands in goes as
    // it does.)
    // The previous view's entry for the page holding a world position on a
    // level (tests): k_no_page, or its table entry.
    u32 previous_entry_at(u32 level, const DVec3& world) const;
    // A level's window: its minimum page.
    i32 window_x(u32 level) const { return m_window[level].x; }
    i32 window_y(u32 level) const { return m_window[level].y; }
    u32 slot_of(i32 page_x, i32 page_y) const;

    const ShadowStats& stats() const { return m_stats; }
    // The state of the page holding a world position on a level (tests):
    // k_no_page, or its table entry.
    u32 entry_at(u32 level, const DVec3& world) const;

    // Keeps a copy of the casters (the frame's instances with their world
    // bounds) and dirties the pages under every one that changed: moved,
    // another mesh, or starting or stopping to cast (`casts`, per instance:
    // drawn as a mesh this frame; empty: all cast). Many changes at once
    // (more than max(256, an eighth)) dirty everything.
    using MeshLookup = std::function<const geometry::ClusterMesh*(MeshId)>;
    // With `cells` (FrameInput::cells), only the cells that changed since
    // the last call are compared.
    void track(std::span<const Instance> instances, std::span<const CellRange> cells, std::span<const u8> casts,
               u64 meshes_version, const MeshLookup& meshes);
    // A mesh was removed: whatever takes its id next is another mesh, though it may have the same
    // bounds (a terrain tile made again with other heights), so the casters that use the id are
    // redrawn at the next mesh change track() sees.
    void forget_mesh(MeshId mesh);
    // `with` is the same surface as `old`, which is being removed, to well within a texel where
    // it is seen from (Renderer::replace_mesh): a caster that changes from `old` to `with` and
    // nothing else has no page drawn again for it.
    void stands_for(MeshId with, MeshId old) {
        if (const auto was = m_stands_for.find(old); was != m_stands_for.end()) {
            old = was->second; // (no caster had left that one yet)
            m_stands_for.erase(was);
        }
        m_stands_for[with] = old;
    }
    // Groups of a mesh came to show (GeometryStreamer::take_shown), and what stood in for them had
    // this error (mesh space): at the next track(), the pages under the mesh's casters on the
    // levels that draw finer than that (by `threshold`, the LOD error in texels: detail_texel)
    // are drawn again. Pages drawn before held the coarser shape, and nothing else redraws them
    // while nothing moves (sway() does, in wind). Only pages drawn in the last `within` frames
    // (the groups went then: a page drawn while they showed holds them), ~0: all.
    void finer(MeshId mesh, float error, float threshold, u64 within = ~u64{0});
    // What the last track() found changed, for other shadows to follow
    // (local lights' shadows): boxes round casters that came, went or
    // moved (world space), or everything (too many to list).
    const std::unordered_map<u64, std::pair<DVec3, DVec3>>& changed_boxes() const { return m_boxes; }
    bool changed_all() const { return m_track_all; }

private:
    struct Page {
        u32 physical = k_no_page;
        i32 x = 0;
        i32 y = 0;
        bool drawn = false; // has content
        bool dirty = false; // to be drawn (again)
        bool draw = false;  // drawn this frame
        u64 used = 0;       // the frame it was last asked for
        u64 dirty_since = 0; // the frame it became dirty
        u64 drawn_at = 0;    // the frame it was last drawn
        u64 sways = ~u64{0}; // the frame something swaying was last on it
        u64 since = 0;       // the frame it was given room
        u64 cover = ~u64{0}; // the frame it was last one of the cover pages (ShadowDesc::cover)
        u64 giant = ~u64{0}; // the frame a giant's move last dirtied it (~0: none since drawn)
    };
    struct Window {
        i32 x = 0;
        i32 y = 0;
    };
    struct Caster {
        Instance instance;
        DVec3 min{};
        DVec3 max{};
        bool live = false;  // has a mesh (and bounds)
        bool casts = false; // drawn this frame (with live: dirties pages)
    };

    struct Previous {
        bool on = false;
        Basis basis{};
        double anchor = 0.0;
        std::vector<Window> window;
        std::vector<u32> table; // per level and slot: k_no_page or the physical page with k_drawn_bit
        u64 since = 0;          // the frame it was kept
        u64 fading = 0;         // the frame the view after it was whole (0: not yet): shading fades from then
        // Shown whole until the fade (current_weight 0). Not when it is
        // older than the view before the current one (kept over a thinner
        // view: a fast clock, or the time of day dragged), which would hold
        // the shadows at an old sun while the steps go on: then the
        // current view's pages show as they are drawn, it standing in.
        bool whole = false;
        bool turned = false;    // its sun's direction differs from the current view's (else: no fade, the same shadows)
        u32 held = 0;           // pages it still holds
        u32 cursor = 0;         // where giving pages back to make room goes on from (downwards: coarse first)
    };

    Page& page(u32 level, u32 slot) { return m_pages[level * k_slots + slot]; }
    // Keeps the view so far as the previous (the one before is given
    // back) and empties the current one; the pages used lately are asked
    // for again once the windows are placed.
    // `turned`: the sun's direction changes (else only the depth anchor: both views show the same shadows).
    void retire_view(const DVec3& camera, bool turned);
    void release_previous();
    // Gives one of the previous view's pages back to the pool (finest
    // levels first); false when it holds none.
    bool release_previous_page();
    // Room in the pool for the pages of these indices (levels * slots)
    // that have none, the previous view's pages and then those used longest
    // ago given up for it.
    // `asked`: by shading (else asked again after a step: only free room).
    void allocate(std::span<const u32> indices, bool asked);
    // ShadowDesc::cover: the pages about the camera (light space) marked
    // as cover this frame, and given room where the pool has some free.
    void cover(const DVec3& light);
    const Page& page(u32 level, u32 slot) const { return m_pages[level * k_slots + slot]; }
    void free_page(Page& p);
    void mark_dirty(Page& p);
    // Calls visit(level, page) for each resident page under a world box, on
    // levels [first, levels); false when the box is not finite.
    template <typename Visit>
    bool for_pages_under(const DVec3& min, const DVec3& max, u32 levels, Visit&& visit, u32 first = 0);
    // Dirty pages not asked for within this many frames wait to be asked again.
    static constexpr u64 k_recent_frames = 30;
    bool in_window(u32 level, i32 x, i32 y) const;
    Caster caster_of(const Instance& in, const MeshLookup& meshes) const;

    ShadowDesc m_desc;
    u32 m_atlas_pages = 0;
    Basis m_basis;
    Vec3 m_sun{};
    double m_anchor = 0.0; // light z depths are measured from
    bool m_anchor_placed = false;
    bool m_placed = false;
    u64 m_frame = 0;
    std::vector<Window> m_window;
    std::vector<Page> m_pages; // per level and slot
    std::vector<u32> m_free;   // physical pages
    std::vector<Caster> m_casters;
    // Each caster's `casts`, 0 or 1, kept beside them: instances that neither moved nor began or stopped
    // casting are passed over eight at a time, without their casters (large) being read at all.
    std::vector<u8> m_casts_was;
    std::vector<CellRange> m_seen_cells;    // FrameInput::cells as last tracked
    std::vector<CellRange> m_changed_cells; // scratch
    std::vector<u8> m_look;                 // scratch: 1 for instances in changed cells
    u64 m_meshes_version = ~u64{0};
    // The bounds each mesh had when casters last used it (by MeshId): when
    // meshes come and go, only the casters of those whose bounds changed
    // are looked at again.
    struct MeshSeen {
        bool known = false;
        bool live = false;
        geometry::Sphere bounds{};
        bool remade = false; // forget_mesh since track() last looked
    };
    std::vector<MeshSeen> m_mesh_seen;
    std::vector<u8> m_mesh_stale; // scratch, by MeshId (3: finer groups came, m_mesh_finer)
    struct Finer {
        MeshId mesh = 0;
        float error = 0.0f;
        u64 within = 0;
    };
    std::vector<Finer> m_finer; // finer() since track() last looked
    std::unordered_map<MeshId, MeshId> m_stands_for; // stands_for: a mesh, and the removed one it replaced
    float m_finer_threshold = 1.0f;
    std::vector<float> m_mesh_finer; // scratch, by MeshId: the largest error finer() gave
    std::vector<u64> m_mesh_within;  // scratch, by MeshId: the most frames back finer() gave
    struct FinerBox {
        DVec3 min;
        DVec3 max;
        u32 levels = 0; // from the finest
        u64 within = 0; // pages drawn in this many frames back
    };
    std::unordered_map<u64, FinerBox> m_finer_boxes; // scratch (track)
    // The levels from the finest whose casters draw groups an error this big (world) stood in for.
    u32 finer_levels(double error) const;
    // Whether a world box's pages (grown as casters are) reach the level's window.
    bool in_windows(const DVec3& min, const DVec3& max, u32 level) const;
    bool m_meshes_version_changed = false; // this track() call (scratch)
    static constexpr MeshId k_max_seen_mesh = 1u << 22; // ids noted in m_mesh_seen
    ShadowStats m_stats;
    // Scratch, kept to avoid allocating every frame.
    std::vector<u32> m_asked;
    std::vector<u32> m_victims;
    std::vector<u32> m_waiting;
    std::vector<u32> m_swaying;
    Previous m_prev;
    u32 m_prev_given = 0; // its pages given up this frame
    u64 m_view_since = 0; // the frame the current view started
    u32 m_budget = 64;    // plan's budget, as last given
    struct Reask {
        u32 level;
        i32 dx; // pages from the camera's
        i32 dy;
    };
    std::vector<Reask> m_reask; // pages to ask for again in a new view
    std::vector<u32> m_reask_indices; // scratch
    std::vector<u32> m_cover; // scratch
    // Boxes to dirty this frame, gathered by 32 m square (thousands of
    // scatter placements arriving are a few invalidations, not thousands).
    std::unordered_map<u64, std::pair<DVec3, DVec3>> m_boxes;
    bool m_track_all = false; // the last track() changed everything
};

} // namespace giant::render
