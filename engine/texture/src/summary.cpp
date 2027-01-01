// A colour texture measured for the voxel world: its average colour and
// how much of it alpha cutoffs leave.
#include "giant/texture/texture.h"

#include <algorithm>
#include <cmath>

namespace giant::texture {

namespace {

// The step below a cutoff and how far past it (cutoff in (0, 1]).
void step_of(float cutoff, u32& below, float& t) {
    const float at = std::min(cutoff, 1.0f) * static_cast<float>(ColorSummary::k_steps);
    below = std::min(static_cast<u32>(at), ColorSummary::k_steps - 1);
    t = at - static_cast<float>(below);
}

} // namespace

float ColorSummary::coverage_at(float cutoff) const {
    if (!(cutoff > 0.0f)) {
        return 1.0f; // also NaN
    }
    u32 below = 0;
    float t = 0.0f;
    step_of(cutoff, below, t);
    return coverage[below] + (coverage[below + 1] - coverage[below]) * t;
}

Vec3 ColorSummary::average_at(float cutoff) const {
    if (!(cutoff > 0.0f)) {
        return average[0];
    }
    u32 below = 0;
    float t = 0.0f;
    step_of(cutoff, below, t);
    return average[below] + (average[below + 1] - average[below]) * t;
}

namespace {

// The finest level within max_side texels a side (the coarsest if none is), decoded; empty if it does not.
std::vector<u8> level_within(const Cooked& texture, u32 max_side, u32& w, u32& h) {
    const rhi::TextureDesc& desc = texture.desc;
    u32 mip = 0;
    while (mip + 1 < desc.mips && std::max(desc.width >> mip, desc.height >> mip) > std::max(max_side, 1u)) {
        ++mip;
    }
    w = std::max(desc.width >> mip, 1u);
    h = std::max(desc.height >> mip, 1u);
    const u64 offset = level_offset(desc, 0, mip);
    const u64 bytes = rhi::level_bytes(desc.format, w, h);
    if (offset + bytes > texture.contents.size()) {
        return {};
    }
    return decode_blocks(desc.format, w, h, std::span<const u8>(texture.contents).subspan(offset, bytes));
}

// The slices, each texel in one across and one down (an image of fewer texels than slices
// gives a texel to several). `solid`: whatever its alpha holds. `linear`: each byte's linear value
// (null: not a colour's, no linear means).
void take_slices(ColorSummary& out, const std::vector<u8>& texels, u32 w, u32 h, bool solid, const std::array<float, 256>* linear) {
    const auto slices = [&](std::array<Vec4, ColorSummary::k_slices>& to, std::array<Vec3, ColorSummary::k_slices>& light, bool across) {
        const u32 side = across ? w : h, other = across ? h : w;
        for (u32 k = 0; k < ColorSummary::k_slices; ++k) {
            const u32 first = static_cast<u32>(u64{k} * side / ColorSummary::k_slices);
            const u32 last = std::max(static_cast<u32>(u64{k + 1} * side / ColorSummary::k_slices), first + 1);
            u64 sum[4] = {};
            double lit[3] = {};
            for (u32 a = first; a < last; ++a) {
                for (u32 b = 0; b < other; ++b) {
                    const u8* t = &texels[(across ? usize{b} * w + a : usize{a} * w + b) * 4];
                    for (u32 c = 0; c < 4; ++c) sum[c] += c == 3 && solid ? 255u : t[c];
                    if (linear != nullptr) {
                        for (u32 c = 0; c < 3; ++c) lit[c] += static_cast<double>((*linear)[t[c]]);
                    }
                }
            }
            if (linear != nullptr) {
                const double n = static_cast<double>(u64{last - first} * other);
                light[k] = {static_cast<float>(lit[0] / n), static_cast<float>(lit[1] / n), static_cast<float>(lit[2] / n)};
            }
            const double d = 255.0 * static_cast<double>(u64{last - first} * other);
            to[k] = {static_cast<float>(static_cast<double>(sum[0]) / d), static_cast<float>(static_cast<double>(sum[1]) / d),
                     static_cast<float>(static_cast<double>(sum[2]) / d), static_cast<float>(static_cast<double>(sum[3]) / d)};
        }
    };
    slices(out.across, out.across_light, true);
    slices(out.down, out.down_light, false);
}

} // namespace

ColorSummary summarize_normal(const Cooked& texture, u32 max_side) {
    ColorSummary out;
    const rhi::TextureDesc& desc = texture.desc;
    if (texture.kind != Kind::normal || desc.format != rhi::Format::bc5_unorm || desc.mips == 0 || desc.width == 0 || desc.height == 0) {
        return out;
    }
    u32 w = 0, h = 0;
    const std::vector<u8> texels = level_within(texture, max_side, w, h);
    if (!texels.empty()) take_slices(out, texels, w, h, true, nullptr);
    return out;
}

ColorSummary summarize_color(const Cooked& texture, u32 max_side) {
    ColorSummary out;
    const rhi::TextureDesc& desc = texture.desc;
    const rhi::Format format = desc.format;
    const bool bc7 = format == rhi::Format::bc7_srgb || format == rhi::Format::bc7_unorm;
    const bool bc1 = format == rhi::Format::bc1_srgb || format == rhi::Format::bc1_unorm;
    if (texture.kind != Kind::color || (!bc7 && !bc1) || desc.mips == 0 || desc.width == 0 || desc.height == 0) {
        return out;
    }
    u32 w = 0, h = 0;
    const std::vector<u8> texels = level_within(texture, max_side, w, h);
    if (texels.empty()) {
        return out;
    }
    const bool srgb = format == rhi::Format::bc7_srgb || format == rhi::Format::bc1_srgb;
    std::array<float, 256> linear{};
    for (u32 i = 0; i < 256; ++i) {
        const float c = static_cast<float>(i) / 255.0f;
        linear[i] = !srgb ? c : c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    // Per alpha byte: how many texels and their colour sums, then summed
    // from the top down into the steps. (BC1 as cooked carries no alpha:
    // its 3-colour blocks' black is not a hole.)
    std::array<u64, 256> count_by_alpha{};
    std::array<std::array<double, 3>, 256> sum_by_alpha{};
    const usize count = usize{w} * h;
    for (usize i = 0; i < count; ++i) {
        const u8* t = &texels[i * 4];
        const u32 alpha = bc1 ? 255u : t[3];
        ++count_by_alpha[alpha];
        for (u32 c = 0; c < 3; ++c) sum_by_alpha[alpha][c] += linear[t[c]];
    }
    take_slices(out, texels, w, h, bc1, &linear);
    for (u32 k = 0; k <= ColorSummary::k_steps; ++k) {
        u64 n = 0;
        double sum[3] = {};
        for (u32 alpha = 0; alpha < 256; ++alpha) {
            // alpha / 255 >= k / 16, in integers.
            if (alpha * ColorSummary::k_steps < k * 255u) continue;
            n += count_by_alpha[alpha];
            for (u32 c = 0; c < 3; ++c) sum[c] += sum_by_alpha[alpha][c];
        }
        out.coverage[k] = static_cast<float>(static_cast<double>(n) / static_cast<double>(count));
        if (n > 0) {
            const double d = static_cast<double>(n);
            out.average[k] = {static_cast<float>(sum[0] / d), static_cast<float>(sum[1] / d),
                              static_cast<float>(sum[2] / d)};
        } else {
            out.average[k] = k > 0 ? out.average[k - 1] : Vec3{1.0f, 1.0f, 1.0f}; // none left: the step below's
        }
    }
    return out;
}

float mean_roughness(const Cooked& texture, u32 blocks) {
    const rhi::TextureDesc& desc = texture.desc;
    if (texture.kind != Kind::roughness_metal || desc.format != rhi::Format::bc5_unorm || desc.mips == 0 || desc.width == 0 ||
        desc.height == 0 || blocks == 0) {
        return -1.0f;
    }
    const u32 across = (desc.width + 3) / 4;
    const u32 down = (desc.height + 3) / 4;
    const u64 offset = level_offset(desc, 0, 0);
    constexpr u64 k_block = 16; // (a BC5 block's bytes)
    if (offset + u64{across} * down * k_block > texture.contents.size()) {
        return -1.0f;
    }
    const u32 nx = std::min(blocks, across);
    const u32 ny = std::min(blocks, down);
    double sum = 0.0;
    u64 count = 0;
    for (u32 j = 0; j < ny; ++j) {
        const u32 by = static_cast<u32>((u64{j} * 2 + 1) * down / (u64{ny} * 2));
        for (u32 i = 0; i < nx; ++i) {
            const u32 bx = static_cast<u32>((u64{i} * 2 + 1) * across / (u64{nx} * 2));
            const std::vector<u8> texels =
                decode_blocks(desc.format, 4, 4, std::span<const u8>(texture.contents).subspan(offset + (u64{by} * across + bx) * k_block, k_block));
            if (texels.size() != 64) {
                return -1.0f;
            }
            for (usize t = 0; t < 16; ++t) sum += texels[t * 4];
            count += 16;
        }
    }
    return count == 0 ? -1.0f : static_cast<float>(sum / (255.0 * static_cast<double>(count)));
}

} // namespace giant::texture
