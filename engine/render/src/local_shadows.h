// Shadows for local lights (lights part L3): depth tiles in an atlas, one
// per spot light and six per point light (a cube round it), for the
// nearest lights in view that cast shadows (LocalLight::shadow_id). A
// light near the camera takes tiles of 256 x 256; one far enough that a
// texel of a 128 x 128 tile, on what it lights half its range away, is
// about a pixel of the view (`small_texels`), tiles of 128 x 128, a quarter
// the room and the drawing (shadows part 2: more lamps cast in the same
// atlas), as do the furthest when the atlas would not hold them all. A
// light changing size is shaded from the tiles it had until the new are
// drawn. Tiles
// are kept from frame to frame by the light's id and drawn again only when
// the light changes or a caster near it comes, goes or moves (the sun
// shadow pages' changed boxes and posed skinned meshes), a few faces a
// frame (faces with nothing drawn first, nearest lights first, then those
// drawn longest ago);
// until a face is drawn the light shines unshadowed there. A light moved
// only a little (a lantern swinging) keeps shading with its old faces while
// they are drawn again.
//
// A face looks from the light down its axis F with right R and up
// U = cross(R, F), a square view `tan_half` across each way (a little over
// 45 degrees for a cube face, so filtering at its edge stays inside it);
// depth is near / (distance along F), larger nearer, as the sun's pages
// keep it. Cube faces: +x, -x, +y, -y, +z, -z, with R (0,0,1) for x and
// (1,0,0) for y and z. A spot's R is any direction across its axis (made
// here); shaders/lights.slang finds the same texels.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "gpu_layout.h"

#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::render {

inline constexpr u32 k_local_shadow_size = 256; // texels across a tile (a near light's)
inline constexpr u32 k_local_shadow_small = 128; // and across a far light's: a quarter of one
inline constexpr u32 k_max_shadowed_lights = 128; // per frame
// Faces a frame drawn for lamps' lit boxes alone (LocalShadows::measure), each on a quarter tile
// of its own past the atlas's shadow tiles: a lamp without a tile there (no shadows, or none to
// be had) still learns the room it lights.
inline constexpr u32 k_lamp_measure_faces = 24;
static_assert(k_lamp_measure_faces % 4 == 0); // (whole large tiles of room for them)

// A light that may cast shadows this frame, nearest first.
struct ShadowCandidate {
    u32 light = 0;  // its index in the frame's binned lights (LightBins::lights)
    const LocalLight* source = nullptr;
};

class LocalShadows {
public:
    struct Face {
        u32 tile = 0;      // its first quarter tile (128 x 128 texels) in the atlas
        u32 size = k_local_shadow_size; // texels across
        DVec3 position{};  // the light (world)
        Vec3 forward{};    // F
        Vec3 right{};      // R
        float tan_half = 1.0f;
        float near = 0.1f;
        float housing = 0.0f; // LocalLight::shadow_housing
        float range = 1.0f; // the light's, for detail
        u32 first_tile = 0; // its light's first quarter tile (the faces of one light share it)
        // Whose and which: the light's id, this face (0..count-1) of its count, and the
        // light as drawn (for its lit box, read_bounds).
        u32 id = 0;
        u32 face = 0;
        u32 count = 1;
        LightKind kind = LightKind::point;
        Vec3 direction{};
        float outer = 0.0f;
    };
    // A shadowed light this frame: its GPU record goes beside the lights.
    struct Shadowed {
        u32 light = 0;        // index in the binned lights
        gpu::LightShadow record{};
    };

    explicit LocalShadows(u32 tiles) : m_tiles(tiles), m_owner(usize{tiles} * 4, k_free) {}

    // Plans this frame: which lights keep or get tiles, which faces to draw
    // (at most `budget`, or five more: a moved light's are drawn together). `changed`: the casters' changed boxes; `all`: all
    // casters changed.
    // `hidden`: shadow ids of lights in the view left out as hidden behind walls
    // (light_occlusion.h): their tiles are kept (not forgotten, and given up only after those
    // of lights not in the view), so a lamp coming into sight round a corner is shadowed at
    // once, not lit through its walls until its faces are drawn again.
    void plan(std::span<const ShadowCandidate> candidates, const DVec3& camera,
              std::span<const std::pair<DVec3, DVec3>> changed, bool all, u32 budget,
              std::span<const u32> hidden = {});
    // `bounds`: the lit boxes too (false: changes were noted all along, note_changes).
    void invalidate_all(bool bounds = true);
    // (draws() keeps each light's faces together, in face order.)
    // This frame's faces from `from` on could not be drawn: drawn again
    // later, their lights unshadowed there until then.
    void undo_draws(usize from = 0);

    const std::vector<Face>& draws() const { return m_draws; }
    const std::vector<Shadowed>& shadowed() const { return m_shadowed; }
    u32 tiles() const { return m_tiles; }
    u32 tiles_used() const; // (quarters rounded up)
    // A light takes small tiles where a small tile's texel, on what it lights half its range
    // away, covers no more than `small_texels` pixels of the view (`pixel_angle`: a pixel's
    // angle, radians; 0 either: never small), and large ones again a quarter nearer than that
    // (so one at the edge keeps what it has). Set before plan().
    float small_texels = 1.0f;
    float pixel_angle = 0.0f;
    u32 small() const { return m_small; }     // this frame's shadowed lights on small tiles
    u32 no_room() const { return m_no_room; } // this frame's lights left without tiles
    u32 waiting() const { return m_waiting; } // faces of this frame's lights not drawn yet (or stale)

    // Lit boxes (lights part L7): what a shadowed lamp's light can reach, as its drawn faces
    // tell (a lamp in a closed room lights that room and no further, however far its range
    // reaches through the walls and floors round it). `boxes`: per face of `faces` (drawn in
    // plan number `frame`, as draws() gave them), 6 floats read back from the GPU
    // (lamp_bounds.slang: low x y z, high x y z, metres from the lamp): each the box the face
    // lets light into. A lamp has a lit box once every face of it is read back, drawn from
    // where it is now. Casters changed near it (note_changes, every frame they are known,
    // before binning) grow it by all they may have shadowed until every face that sees them is
    // drawn and read again; readings arriving late get the changes since they were drawn.
    // Far lamp groups' (merged) ids are not kept.
    void read_bounds(u64 frame, std::span<const Face> faces, std::span<const float> boxes);
    void note_changes(std::span<const std::pair<DVec3, DVec3>> changed, bool all);
    // Every lit box dropped, and readings of plans so far refused (changes went unseen).
    void forget_bounds();
    // The box (world) `light` (with its shadow id) can light, kept within its reach; false:
    // none known (its sphere stands).
    bool bound(const LocalLight& light, DVec3& lo, DVec3& hi) const;
    u64 frame() const { return m_frame; } // this plan's number
    usize bounds_known() const { return m_bounds.size(); }
    // What became of the readings, for the stats: lamps with every face read, faces read in all,
    // readings refused as from before a forget, and forgets.
    u32 bounds_whole() const;
    u64 faces_read() const { return m_faces_read; }
    u64 readings_refused() const { return m_readings_refused; }
    u64 forgets() const { return m_forgets; }
    // The id a lamp's lit box is kept by: its shadow id, or without one its room id (0: none).
    static u32 box_key(const LocalLight& light) { return light.shadow_id != 0 ? light.shadow_id : light.room_id; }
    // Lamps without tiles this plan (no shadows, or none to be had), nearest first: the faces of
    // those whose lit box is unknown or grown by changes are drawn too, on quarter tiles of their
    // own past the shadow tiles (`tiles()` x 4 on), up to `budget` faces (at most
    // k_lamp_measure_faces), for their readings alone (they shade nothing). Call after plan(); a
    // lamp's faces are not drawn again before its reading is due. Its light is then kept to its
    // lit box as a shadowed lamp's is (lights through walls no more), unshadowed within.
    void measure(std::span<const ShadowCandidate> lamps, u32 budget = k_lamp_measure_faces);
    u32 measured() const { return m_measured; } // faces this plan drew for lit boxes alone

    // The face set of a light: its axis and right (spot: from its direction).
    static void face_axes(LightKind kind, const Vec3& direction, u32 face, Vec3& forward, Vec3& right);
    static float tan_half(LightKind kind, float outer_angle, u32 size = k_local_shadow_size);
    // Whether a face of a light at `light` may see the box [lo, hi] (the
    // box against the face's four sides; conservative).
    static bool face_sees_box(LightKind kind, const Vec3& direction, float outer, u32 face, const DVec3& light,
                              const DVec3& lo, const DVec3& hi, u32 size = k_local_shadow_size);
    // Camera-relative world to the face's clip space (reverse depth, no far plane).
    static Mat4 face_matrix(const Face& face, const DVec3& camera);
    // The face's culling planes (inward; camera-relative): 4 sides and far
    // (at `range` along the face's axis).
    static void face_planes(const Face& face, const DVec3& camera, float out[20]);
    // Culling planes for all of a light's faces at once: the box round its
    // reach, open at the top (five planes; what is above it is mostly sky).
    static void light_planes(const Face& face, const DVec3& camera, float out[20]);

private:
    static constexpr u32 k_free = ~0u;
    struct Entry {
        u32 first = 0;      // first quarter tile
        u32 count = 0;      // faces: 1 or 6
        u32 size = k_local_shadow_size; // texels across each
        u32 drawn = 0;      // faces drawn (bit per face)
        u32 dirty = 0;      // faces to draw (again)
        u64 used = 0;       // last frame it was a candidate
        // Changing size: the tiles it had stand in (was_size 0: none) until every face they
        // held is drawn at the new size.
        u32 was_first = 0;
        u32 was_size = 0;
        u32 was_drawn = 0;
        DVec3 was_position{};
        Vec3 was_direction{};
        Vec3 was_right{};
        u64 retry = 0;      // no room for its new size: not tried again before this frame
        // What its tiles are for (this frame's light).
        DVec3 position{};
        Vec3 direction{};
        LightKind kind = LightKind::point;
        float range = 0.0f;
        float outer = 0.0f;
        float near = 0.0f;
        float housing = 0.0f;
        // Where its drawn faces were all drawn from: they are looked up from there (the shadow
        // fits what casts it, a frame or two behind the light) and drawn again together. A light
        // moved far from it drops them.
        DVec3 drawn_position{};
        Vec3 drawn_direction{};
        Vec3 drawn_right{};    // face 0's right axis (a spot's)
        u64 face_frame[6]{};   // when each was last drawn
    };
    // `count` quarter tiles in a row: the lowest free (large tiles) or, `top`, the highest
    // (small ones: the two kinds meet in the middle, so small ones do not split the room).
    bool allocate(u32 count, bool top, u32& first);
    // The same, and when none is free, the row that costs least to clear: of lights not wanted
    // this frame first, then of wanted ones further than `rank` (they find room again in their
    // turn, or go without: the nearest come first). Never of a nearer one's, or `id`'s own.
    bool find_room(u32 count, bool top, u32 id, u32 rank, u32& first);
    void give_back(u32 first, u32 quarter_tiles);
    static u32 quarters(u32 size) { return (size / k_local_shadow_small) * (size / k_local_shadow_small); }
    void release(u32 id);

    // A lamp's lit box as its faces were read back (lamp space, margins in), and what changed
    // near it since (world boxes; the plan they are in what is drawn from, and the faces that
    // see them).
    struct Grown {
        u64 stamp = 0;
        u32 mask = 0;
        DVec3 lo{};
        DVec3 hi{};
    };
    struct Bound {
        DVec3 position{};
        LightKind kind = LightKind::point;
        Vec3 direction{};
        float outer = 0.0f;
        float near = 0.0f;
        float range = 0.0f;
        u32 count = 0;
        u32 have = 0;      // faces read (bit per face)
        u64 drawn[6]{};    // the plan each was drawn in
        Vec3 lo[6]{};
        Vec3 hi[6]{};
        std::vector<Grown> grown;
        mutable u64 used = 0;
        mutable bool fresh = false; // world_lo/hi are up to date
        mutable DVec3 world_lo{};
        mutable DVec3 world_hi{};
    };
    void grow_bound(Bound& b, u64 stamp, const DVec3& lo, const DVec3& hi) const;
    // The faces of `light` (kept by `key`) its lit box wants drawn: all where none is known for
    // it as it is, else those not read and those changes grew it by.
    u32 faces_wanted(const LocalLight& light, u32 key) const;
    // Lamps measured alone: when, from where, and how long they wait before they are again (their
    // reading on its way; longer each time one has moved meanwhile: a swinging lantern's never fits).
    struct Measuring {
        u64 at = 0;
        u64 wait = 0;
        DVec3 position{};
    };
    std::unordered_map<u32, Measuring> m_measured_at;
    u32 m_measured = 0;
    std::unordered_map<u32, Bound> m_bounds;
    std::vector<std::pair<u64, std::vector<std::pair<DVec3, DVec3>>>> m_change_log; // by plan stamp
    u64 m_bounds_cleared_at = 0;
    u64 m_notes = 0;
    u64 m_faces_read = 0;
    u64 m_readings_refused = 0;
    u64 m_forgets = 0;

    u32 m_tiles;
    std::vector<u32> m_owner; // per quarter tile: the id using it, or k_free
    std::unordered_map<u32, Entry> m_entries;
    std::vector<u32> m_hidden; // this plan's hidden lights' ids, sorted
    std::vector<Face> m_draws;
    std::vector<Shadowed> m_shadowed;
    u64 m_frame = 0;
    u32 m_waiting = 0;
    u32 m_small = 0;
    u32 m_no_room = 0;
    u32 m_failed = ~0u; // this plan: no row of this many quarter tiles (or more) is to be had
    std::vector<std::pair<u32, u32>> m_rank; // this plan's lights: id, place (by id)
};

// The faces of one frame's lamp shadows measured for their lit boxes (a read-back copy's).
struct LampBoundsReading {
    std::vector<LocalShadows::Face> faces;
    u64 plan = 0;          // LocalShadows::frame() they were drawn in
    u64 tag = ~u64{0};     // the device's frames_completed() when recorded (~0: none waiting)
};
inline constexpr u32 k_lamp_bounds_most = 384 + k_lamp_measure_faces; // faces measured a frame (the most a plan draws)

} // namespace giant::render
