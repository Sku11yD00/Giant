// The pictures of wet footprints built in (Decal::height_map of a wet `foot` decal): a sneaker's, a boot's and a
// bare foot's print as water leaves it, its tread's grooves and the arch dry. Each texel is how late it dries:
// 0 never wet, brighter later (shaders/decals.slang's sole_wet).
#pragma once

#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <vector>

namespace giant::render {

enum class WetSole : u8 { shoe, boot, bare };
inline constexpr u32 k_wet_soles = 3;
inline constexpr u32 k_wet_sole_width = 256;
inline constexpr u32 k_wet_sole_height = 512; // texels, the toes at the top

// A right foot's print, one byte a texel, all its smaller levels after it, and `desc` to make a texture of it
// (Renderer::add_texture). The print fills its picture but for a thin dry rim. Empty if the picture built in is not
// that size.
std::vector<u8> wet_sole_picture(WetSole sole, rhi::TextureDesc& desc);

} // namespace giant::render
