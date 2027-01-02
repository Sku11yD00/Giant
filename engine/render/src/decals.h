// Decal binning: which decals touch which screen tiles, worked out on the
// CPU each frame so the shading pass tests only the few decals over each
// pixel. A decal's box is projected to a screen rectangle (all of the
// screen when the box reaches behind the near plane) and listed in every
// tile it covers, in the frame's order (later decals draw on top).
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"
#include "gpu_layout.h"

#include <functional>
#include <span>
#include <vector>

namespace giant::render {

inline constexpr u32 k_decal_tile = 16;              // pixels
inline constexpr u32 k_max_decals = 1u << 16;        // per frame, in view
inline constexpr u32 k_max_decal_entries = 1u << 21; // (tile, decal) pairs
// gpu::Decal::shape: the shape in its low 8 bits, this bit for a press (Decal::press: its depth,
// the high 16 bits, in millimetres; else a hole's, in centimetres).
inline constexpr u32 k_decal_press_bit = 1u << 8;
inline constexpr u32 k_decal_patch_bit = 1u << 9; // (a wet decal's: Decal::patch)
inline constexpr u32 k_decal_foot_bit = 1u << 10; // (a patch's: Decal::foot), the next bit too for a left one
inline constexpr u32 k_decal_left_bit = 1u << 11;

struct DecalBins {
    std::vector<gpu::Decal> decals; // those in view, in frame order
    std::vector<u32> tiles;         // per tile: first entry, count
    std::vector<u32> entries;       // decal indices, tile by tile
    u32 columns = 0;
    u32 rows = 0;
    u32 halvings = 0; // a tile is k_decal_tile << this pixels wide
    bool overflow = false; // a limit was reached: some decals were left out
};

// A decal's texture as the shaders read it: its read descriptor (rhi::k_no_descriptor: not
// live, or not of that kind), and `pixels`, how wide the decal is on screen, for the level its
// textures need.
using DecalTexture = std::function<u32(TextureId id, bool srgb, float pixels)>;

// The GPU record of one decal (camera-relative), faded by its reach. `texture`: an image
// decal's maps (none: it draws its colour alone).
gpu::Decal to_gpu(const Decal& decal, const DVec3& camera, const DecalTexture& texture = {}, float pixels = 0.0f);

// `view_proj` takes camera-relative positions to clip space. Decals past their reach are left
// out. `halvings`: the tiles are 2^halvings times as wide (a frame finer than the screen has as many
// as the screen's would, and room for as many decals). `over`: more of them, drawn over those.
void bin_decals(std::span<const Decal> decals, const DVec3& camera, const Mat4& view_proj,
                const geometry::Frustum& frustum, u32 width, u32 height, DecalBins& out,
                const DecalTexture& texture = {}, u32 halvings = 0, std::span<const Decal> over = {});

} // namespace giant::render
