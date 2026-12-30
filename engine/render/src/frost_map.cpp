#include "frost_map.h"

#include <cstdint>
#include <span>

namespace giant::render::embedded {
std::span<const std::uint8_t> frost_ferns(); // data/frost_ferns.r8 (cmake/embed_file.cmake)
}

namespace giant::render {

std::vector<u8> frost_feathers(u32& levels) {
    levels = 0;
    const std::span<const std::uint8_t> picture = embedded::frost_ferns();
    const usize first = usize{k_frost_map_size} * k_frost_map_size;
    if (picture.size() != first) return {};
    std::vector<u8> out;
    out.reserve(first + first / 3 + 1);
    out.assign(picture.begin(), picture.end());
    levels = 1;
    usize from = 0;
    for (u32 size = k_frost_map_size; size > 1; size /= 2) {
        const u32 half = size / 2;
        const usize to = out.size();
        out.resize(to + usize{half} * half);
        for (u32 y = 0; y < half; ++y) {
            for (u32 x = 0; x < half; ++x) {
                const usize at = from + usize{y} * 2 * size + usize{x} * 2;
                const u32 sum = u32{out[at]} + out[at + 1] + out[at + size] + out[at + size + 1];
                out[to + usize{y} * half + x] = static_cast<u8>((sum + 2) / 4);
            }
        }
        from = to;
        ++levels;
    }
    return out;
}

} // namespace giant::render
