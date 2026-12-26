#pragma once

// Smoke that fills rooms: clouds on a grid of cells, spread from full ones to empty ones only where
// nothing solid stands between (a ray each way, looked at again and again), rising under a ceiling
// and along it, out of the door, and out of the hole just knocked in the wall. In the open it drifts
// with the wind and thins. What draws it, or asks how far one sees, reads its cells.
//
// One cloud is a sparse grid. Amounts are kept: what leaves a cell is in the next, less only what
// fades (and specks under a tenth of what is seen at all). Steps are of a fixed length, so the same physics gives the same smoke at any frame rate.

#include <array>
#include <span>
#include <unordered_map>
#include <vector>

#include "giant/core/math.h"
#include "giant/core/types.h"

namespace giant::sim {

class PhysicsWorld;

struct SmokeSettings {
    u32 max_clouds = 32;      // the thinnest makes way
    u32 max_cells = 16384;    // over all clouds: past them smoke grows denser where it is, not wider
    u32 max_cells_each = 4096; // of one cloud
    u32 rays_per_tick = 1024; // what is solid between cells: new ones first, then those seen before, in turn
};

struct SmokeDesc {
    DVec3 at{};
    float volume = 30.0f;  // cubic metres it fills at full thickness (density 1)
    float seconds = 0.0f;  // given off over so long (a fire); 0: at once (a blast)
    float cell = 0.0f;     // metres; 0: by its volume
    float rise = 1.0f;     // how hot: 1 as a fire's, 0 spreads even, under 0 it sinks (dust)
    float fades = 25.0f;   // seconds to a third, kept in; out in the open four times as fast
    u32 kind = 0;          // the caller's: what it is of (Cell::kind)
};

using SmokeId = u32; // 0: none

class Smoke {
public:
    static constexpr double k_step_seconds = 0.1; // each cloud's, a sixth of them at a time: no frame does all
    static constexpr u32 k_ticks = 6;
    static constexpr float k_least = 0.02f; // thinner than this a cell is empty
    static constexpr float k_least_cell = 0.1f;
    static constexpr float k_most_cell = 16.0f;

    explicit Smoke(const SmokeSettings& settings = {}) : m_settings(settings) {}

    // Null for bad numbers.
    SmokeId add(const SmokeDesc& desc);
    // More at once into the cloud of this kind that is already at that point; 0: none is, or it is as wide as one gets.
    SmokeId give(const DVec3& at, float volume, u32 kind);
    // A cloud going on: moves its source, or stops it (`seconds` 0).
    bool feed(SmokeId id, const DVec3& at, float volume_a_second, float seconds);
    void clear();

    // `wind`: m/s. What a long frame leaves over is dropped past `most_ticks` (each a sixtieth): smoke a
    // little behind is not seen, a frame made longer still is.
    void update(double seconds, const PhysicsWorld& physics, const Vec3& wind, u32 most_ticks = 3);
    // Something there broke, opened or shut: what is within `radius` is looked at anew, next.
    void changed(const DVec3& at, double radius);

    struct Cell {
        DVec3 at{};
        float density = 0.0f; // 1: as thick as it gets when it has room
        float size = 0.0f;    // metres
        bool outside = false; // nothing over it: the wind has it
        u32 cloud = 0;        // its SmokeId
        u32 kind = 0;
    };
    // Every cell with smoke in it, a cloud after another, in the same order every run.
    std::span<const Cell> cells() const { return m_out; }
    // How thick at a point, and how much between two (density times metres: past 3 or so one sees nothing).
    float density(const DVec3& at) const;
    float between(const DVec3& from, const DVec3& to) const;

    struct Stats {
        u32 clouds = 0;
        u32 cells = 0;
        u32 rays = 0;     // of the last tick
        float amount = 0; // cubic metres at full thickness, all of it
    };
    Stats stats() const;

private:
    enum class Way : u8 { unknown, open, shut };
    struct Key {
        i32 x = 0, y = 0, z = 0;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        usize operator()(const Key& k) const {
            const u64 h = (static_cast<u64>(static_cast<u32>(k.x)) * 0x9E3779B97F4A7C15ull) ^ (static_cast<u64>(static_cast<u32>(k.y)) * 0xC2B2AE3D27D4EB4Full) ^
                          (static_cast<u64>(static_cast<u32>(k.z)) * 0x165667B19E3779F9ull);
            return static_cast<usize>(h ^ (h >> 31));
        }
    };
    struct Node {
        Key key;
        float density = 0.0f;
        std::array<u32, 6> next{}; // the cell each way (k_none: not made): +x -x +y -y +z -z
        std::array<Way, 6> way{};
        u8 stale = 0; // ways to be looked at again (bits by side); gone by as they were till then
        bool sky = false;
        bool looked_up = false;
    };
    static constexpr u32 k_room = 512; // cells there are for a new cloud: the thinnest make way
    static constexpr u32 k_none = 0xFFFFFFFFu;
    struct Cloud {
        SmokeId id = 0;
        SmokeDesc desc;
        DVec3 origin{}; // the middle of cell 0,0,0
        float cell = 0.5f;
        float rate = 0.0f; // cells' worth a second still coming
        float left = 0.0f; // seconds of it
        Key source{};
        std::vector<Node> nodes;
        Key lo{}, hi{}; // the cells it reaches between
        std::unordered_map<Key, u32, KeyHash> at;
        u32 turn = 0; // where looking again goes on
    };

    void step(const PhysicsWorld& physics, const Vec3& wind);
    void spread(Cloud& c, const PhysicsWorld& physics, const Vec3& wind, float seconds, float share);
    void look(Cloud& c, u32 node, u32 side, const PhysicsWorld& physics);
    u32 node_at(Cloud& c, const Key& key);
    void trim(Cloud& c, const Vec3& wind);
    void coarsen(Cloud& c);
    void tell();
    static DVec3 place(const Cloud& c, const Key& k);
    static Key key_of(const Cloud& c, const DVec3& at);

    SmokeSettings m_settings;
    std::vector<Cloud> m_clouds;
    std::vector<Cell> m_out;
    void drop_thinnest();
    std::vector<float> m_flow; // scratch
    double m_owed = 0.0;
    u32 m_tick = 0;
    u32 m_cells = 0;
    u32 m_rays = 0;
    SmokeId m_next = 1;
};

} // namespace giant::sim
