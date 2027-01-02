#include "giant/render/wet_soles.h"

#include <algorithm>
#include <cstdint>
#include <span>

namespace giant::render::embedded {
std::span<const std::uint8_t> wet_sole_shoe(); // data/wet_sole_*.r8 (cmake/embed_file.cmake)
std::span<const std::uint8_t> wet_sole_boot();
std::span<const std::uint8_t> wet_sole_bare();
} // namespace giant::render::embedded

namespace giant::render {

std::vector<u8> wet_sole_picture(WetSole sole, rhi::TextureDesc& desc) {
    const std::span<const std::uint8_t> picture = sole == WetSole::bare   ? embedded::wet_sole_bare()
                                                  : sole == WetSole::boot ? embedded::wet_sole_boot()
                                                                          : embedded::wet_sole_shoe();
    if (picture.size() != usize{k_wet_sole_width} * k_wet_sole_height) return {};
    desc = {};
    desc.width = k_wet_sole_width;
    desc.height = k_wet_sole_height;
    desc.format = rhi::Format::r8_unorm;
    desc.usage = rhi::TextureUsage::sampled;
    desc.mips = rhi::full_mip_count(desc.width, desc.height);
    desc.name = "wet sole";
    std::vector<u8> out(picture.begin(), picture.end());
    out.reserve(out.size() + out.size() / 3 + 2);
    usize from = 0;
    u32 wide = desc.width, tall = desc.height;
    for (u32 m = 1; m < desc.mips; ++m) {
        const u32 w = std::max(wide / 2, 1u), h = std::max(tall / 2, 1u);
        const usize to = out.size();
        for (u32 y = 0; y < h; ++y) {
            for (u32 x = 0; x < w; ++x) {
                u32 sum = 0;
                for (u32 c = 0; c < 4; ++c) {
                    sum += out[from + usize{std::min(2 * y + c / 2, tall - 1)} * wide + std::min(2 * x + c % 2, wide - 1)];
                }
                out.push_back(static_cast<u8>((sum + 2) / 4));
            }
        }
        from = to;
        wide = w;
        tall = h;
    }
    return out;
}

} // namespace giant::render
