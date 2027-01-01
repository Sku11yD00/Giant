// Data a ground tile has on the GPU, a block of `sample_bytes` a sample:
// painted terrain layers (photoreal part 5c-2: Renderer::set_terrain_paint,
// k_terrain_paint_channels bytes a sample) and the GPU foliage's ground
// heights and crush (PCG piece 3). Each in one pool buffer, a block a
// tile, and each frame a small table from tile to block (open addressing,
// terrain.slang's paint_block), so a shader finds a sample by its tile. Tiles changed are
// uploaded whole, within a byte budget a frame (at least one): a tile not
// uploaded yet draws as it was (or unpainted). In a store given copies
// (set_copy: the terrain's paint), the bytes a tile waits with are kept for
// the next once uploaded (`k_spare` of them: no allocation a tile while as
// many are set a frame as are uploaded), and those past that are freed a
// few an update (thousands of tiles gone at once free nothing in their
// frame; past `k_most_freeing` waiting, at once). A store only ever given
// its vectors (set) frees them as they are uploaded or taken away.
#pragma once

#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"

#include <span>
#include <unordered_map>
#include <vector>

namespace giant::render {

class GroundTileStore {
public:
    // At most `max_pool_bytes` of tiles (32-bit offsets in the shader: under 4 GiB).
    explicit GroundTileStore(rhi::Device& device, u64 max_pool_bytes = u64{1} << 30,
                             u32 sample_bytes = k_terrain_paint_channels, const char* name = "terrain paint",
                             bool heights = false)
        : m_device(device), m_max_pool_bytes(max_pool_bytes), m_sample_bytes(sample_bytes), m_name(name),
          m_heights(heights && sample_bytes == sizeof(float)) {}
    ~GroundTileStore();
    GroundTileStore(const GroundTileStore&) = delete;
    GroundTileStore& operator=(const GroundTileStore&) = delete;

    void set_grid(double tile_size, u32 samples); // a change drops all paint
    double tile_size() const { return m_tile_size; }
    u32 samples() const { return m_samples; }
    bool set(i32 x, i32 z, std::vector<u8> weights);
    // The same from bytes that stay the caller's (copied into a kept buffer; not empty).
    bool set_copy(i32 x, i32 z, std::span<const u8> weights);
    void clear();
    static constexpr usize k_spare = 256;         // buffers kept for the next tiles
    static constexpr usize k_frees_per_frame = 16; // of those past that, freed an update
    static constexpr usize k_most_freeing = 8192;  // waiting to be freed at most (updates may stop)
    usize spare() const { return m_spare.size(); }
    usize freeing() const { return m_trash.size(); }
    usize tiles() const { return m_tiles.size(); }
    usize waiting() const { return m_waiting.size() - m_waiting_gone; }

    // Inside a frame, before the terrain pass: uploads what changed (within
    // `budget` bytes), then, with `table`, the table. False: nothing to draw
    // from (no paint, no table asked for, or out of memory).
    struct Frame {
        // A 16-byte header (the painted tiles' min x, min z, max x, max z),
        // then entries of 16 bytes: x, z, block byte offset (~0: empty),
        // 0 (of `heights`, floats: the tile's highest, so what stands over it all reads no more).
        rhi::TransientMemory table;
        u32 table_mask = 0; // entries - 1 (a power of two)
        rhi::BufferHandle pool;
        u64 sent = 0; // bytes uploaded this frame
    };
    bool update(rhi::CommandList& cmd, u64 budget, bool table, Frame& out);

private:
    struct Key {
        i32 x = 0;
        i32 z = 0;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        usize operator()(const Key& k) const;
    };
    struct Tile {
        std::vector<u8> weights;
        float top = 0.0f;     // its block's highest sample (`heights`)
        u32 block = ~0u;      // its block in the pool (~0: none yet)
        bool shown = false;   // its block holds weights it had (it is in the table)
        bool waiting = false; // `weights` not uploaded yet (in m_waiting)
    };
    u64 block_bytes() const { return u64{m_samples} * m_samples * m_sample_bytes; }
    bool grow(rhi::CommandList& cmd, u32 blocks);
    void let_go(std::vector<u8>& weights); // kept for the next tile, or freed a later frame

    rhi::Device& m_device;
    u64 m_max_pool_bytes;
    u32 m_sample_bytes;
    const char* m_name;
    bool m_heights; // its samples are heights: the table has each tile's highest
    double m_tile_size = 0.0;
    u32 m_samples = 0;
    std::unordered_map<Key, Tile, KeyHash> m_tiles;
    // Tiles to upload, oldest first; a tile removed since stays listed until
    // passed over (Tile::waiting says whether a key still counts).
    std::vector<Key> m_waiting;
    usize m_waiting_gone = 0;                 // of m_waiting: removed since
    bool m_keeps = false;                     // set_copy was called: buffers are kept and freed in shares
    std::vector<std::vector<u8>> m_spare;     // block_bytes() each, for the next tiles set
    std::vector<std::vector<u8>> m_trash;     // to free, k_frees_per_frame an update
    std::vector<u32> m_free;     // blocks no tile has
    u32 m_blocks = 0;            // blocks the pool holds
    rhi::BufferHandle m_pool;
    std::vector<u32> m_table;    // the last table built (4 words an entry)
    bool m_table_stale = true;
    usize m_shown = 0;         // tiles in the table
    bool m_full_logged = false;
    bool m_full = false; // the pool could not grow: not tried again until a block is freed
};

// terrain.slang's paint table hash of a tile.
inline u32 terrain_paint_hash(i32 x, i32 z) {
    u32 h = static_cast<u32>(x) * 0x9E3779B1u ^ (static_cast<u32>(z) * 0x85EBCA77u);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return h;
}

} // namespace giant::render
