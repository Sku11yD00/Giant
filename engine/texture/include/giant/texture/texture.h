// Material textures, cooked offline: images decoded, filtered into mips and
// block compressed, then saved as .gtex files the engine loads straight into
// rhi textures.
//
//   texture::Image albedo;
//   std::string error;
//   texture::decode_image(png_bytes, albedo, error);
//   texture::Cooked cooked;
//   texture::cook(albedo, {.kind = texture::Kind::color}, cooked, error);
//   save(texture::write_file(cooked));
//   ...
//   texture::read_file(file_bytes, cooked, error);
//   device.create_texture(cooked.desc, cooked.contents);
//
// Each kind of texture is filtered the way its data means:
//   - colour: in linear light, weighted by alpha so cut-out edges do not
//     darken; BC7 sRGB (or BC1 sRGB, half the size, without alpha). Each
//     smaller level's alpha is scaled so as much of it stays over
//     coverage_cutoff as of the top level's, so cut-out leaves do not thin
//     away in the distance.
//   - normal: the average of the vectors, renormalised; BC5 holds x and y,
//     shaders rebuild z.
//   - roughness_metal, from a glTF metallic-roughness image (roughness G,
//     metallic B): roughness filtered as GGX alpha squared, then widened by
//     the normal detail that smaller mips average away (Toksvig), so distant
//     bumpy surfaces do not sparkle; BC5 keeps roughness (R) and metallic
//     (G) apart, as they rarely move together (BC7 smears one into the
//     other).
//   - mask: one linear channel (any of the image's four), such as glTF
//     occlusion (R of the same image); BC4.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <array>
#include <iosfwd>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace giant {
class JobSystem;
}

namespace giant::texture {

enum class Kind : u8 {
    color,
    normal,
    roughness_metal,
    mask,
    // A direction in the image (hair's flow map): red and green as slopes, -1 to 1, as a normal
    // map's (flip_green turns green), averaged in smaller levels by the image's alpha and never
    // made unit again, so where directions disagree it shortens and where nothing is (alpha 0) it
    // is none (0, 0). BC5, linear.
    flow,
};

// RGBA8, rows top to bottom.
struct Image {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> rgba; // width * height * 4 bytes
};

// Decodes a PNG, JPEG, TGA, BMP (any channel count, 8 or 16 bits), WebP (its
// picture; an animation is refused) or DDS file (as decode_dds) into RGBA8. Images over 16384 texels a side are
// refused. False with a reason in `error` if the file cannot be read.
bool decode_image(std::span<const u8> file, Image& out, std::string& error);

// A DDS file's largest level (an array's or cube's first picture) as stored:
// BC1, BC2, BC3, BC4 (R in R, G and B), BC5 (R and G; B 0), BC7, and plain
// 8 to 32-bit texels (RGBA, BGRA, BGRX, by masks, luminance, alpha). Not
// BC6H (high dynamic range) or float formats.
bool is_dds(std::span<const u8> file);
bool decode_dds(std::span<const u8> file, Image& out, std::string& error);

// Linear float RGBA, rows top to bottom (a high dynamic range picture).
struct HdrImage {
    u32 width = 0;
    u32 height = 0;
    std::vector<float> rgba; // width * height * 4
};
// A Radiance .hdr or OpenEXR file (single part, not deep; its R, G, B and A
// channels) by its first bytes. Over 16384 a side or `max_texels` in all:
// refused before it is decoded.
bool is_hdr_image(std::span<const u8> file);
bool decode_hdr_image(std::span<const u8> file, HdrImage& out, std::string& error, u64 max_texels = u64{1} << 25);
// To look at: exposed to its log-average brightness, a Reinhard curve on
// brightness (hue kept), sRGB-encoded RGBA8.
Image tone_map_preview(const HdrImage& image);

// One channel at 16 bits, rows top to bottom: a height map from a PNG (an
// 8-bit file's levels are spread over 0 to 65535; a colour file's grey).
struct Grey16 {
    u32 width = 0;
    u32 height = 0;
    std::vector<u16> levels; // width * height
};
// Like decode_image, keeping 16 bits.
bool decode_grey16(std::span<const u8> file, Grey16& out, std::string& error);

struct CookOptions {
    Kind kind = Kind::color;
    // Colour only: BC1 instead of BC7, half the memory; alpha is dropped.
    bool small = false;
    // Colour only: the alpha cutoff whose coverage smaller levels keep
    // (materials' alpha_cutoff near it cut out best); 0: alpha filtered plainly.
    float coverage_cutoff = 0.5f;
    // Normal maps authored for DirectX (green pointing down the image) are
    // flipped to the engine's green-up convention.
    bool flip_green = false;
    // Mask only: the image channel it keeps (0 R, 1 G, 2 B, 3 A).
    u8 mask_channel = 0;
    // Roughness_metal only: the material's normal map (flip_green applies to
    // it too), whose detail lost in smaller mips
    // widens the roughness there. Any size; null for none.
    const Image* normal = nullptr;
    // The largest side kept; bigger images are filtered down to fit.
    u32 max_size = 16384;
    // Spreads block encoding over these workers; null encodes on the caller.
    JobSystem* jobs = nullptr;
    // Streamed textures start at their tail, the first level whose larger
    // side is within this; non-zero, the top level's sides are rounded
    // (streamable_sides) so that every level down to it halves into
    // multiples of 4, which a block-compressed texture must to start there.
    // 0: sides only rounded to multiples of 4.
    u32 tail_side = 0;
};

// The sides a width x height top level is drawn to so that its levels
// halve into multiples of 4 down to a larger side within `tail_side`: each
// rounded up to a multiple of 4 << k (down where that passes `limit`), k the
// halvings that take the larger side within tail_side. As they are when
// that would change a side by more than an eighth (a thin strip: a 4 x
// 4096 would grow 16 times), or tail_side is 0. A 4092 map becomes 4096, a
// 2000 x 3000 one 2048 x 3008; sides already so are unchanged.
std::pair<u32, u32> streamable_sides(u32 width, u32 height, u32 tail_side, u32 limit = 16384);

// A texture ready for rhi::Device::create_texture: its description and its
// contents (every mip, largest first, as rhi lays them out).
struct Cooked {
    Kind kind = Kind::color;
    rhi::TextureDesc desc;
    std::vector<u8> contents;
};

// The mips a cook encodes, as RGBA8 before compression (largest first; the
// top one resized to a multiple of 4 that fits `max_size`). Colour stays
// sRGB-encoded; normals are stored x, y, z in [0, 255] for [-1, 1];
// roughness_metal holds roughness in R and metallic in G; masks repeat
// their channel in R, G and B. All but colour are linear. Empty with a reason if the image or options are bad.
std::vector<Image> make_mips(const Image& image, const CookOptions& options, std::string& error);

// Cooks one image into a block-compressed texture with a full mip chain.
bool cook(const Image& image, const CookOptions& options, Cooked& out, std::string& error);

// Decodes a block-compressed level (`width` x `height` texels, blocks as
// rhi lays them out) back to RGBA8, for checks and tools. BC4 fills R, G and
// B; BC5 fills R and G (B 0). Empty for other formats or a size mismatch.
std::vector<u8> decode_blocks(rhi::Format format, u32 width, u32 height, std::span<const u8> blocks);

// What a colour texture looks like from far away, where the voxel world
// stands in for its surface: its average colour and how much of it a
// cutoff leaves, at 17 alpha steps (k / 16).
struct ColorSummary {
    static constexpr u32 k_steps = 16;
    // average[k]: the mean linear RGB of the texels whose alpha is at or
    // over k / 16 (average[0]: of every texel, as an opaque material shows
    // it, whatever its alpha). White when unknown or none are left.
    std::array<Vec3, k_steps + 1> average{};
    // coverage[k]: the share of texels whose alpha is at or over k / 16
    // (coverage[0] is 1). All 1 without alpha.
    std::array<float, k_steps + 1> coverage{};
    // The mean colour (as stored, sRGB, whatever its alpha) and alpha of even slices of the image:
    // `across` from its left to its right, `down` from its top to its bottom. What a road finds
    // its lines and verges by (world::fit_road_image). White and solid when unknown.
    static constexpr u32 k_slices = 64;
    std::array<Vec4, k_slices> across{};
    std::array<Vec4, k_slices> down{};
    // The same slices' mean colours in linear light (a slice's spread makes that brighter than its
    // stored mean turned linear).
    std::array<Vec3, k_slices> across_light{};
    std::array<Vec3, k_slices> down_light{};
    ColorSummary() {
        across.fill({1.0f, 1.0f, 1.0f, 1.0f});
        down.fill({1.0f, 1.0f, 1.0f, 1.0f});
        across_light.fill({1.0f, 1.0f, 1.0f});
        down_light.fill({1.0f, 1.0f, 1.0f});
        average.fill({1.0f, 1.0f, 1.0f});
        coverage.fill(1.0f);
    }
    // At an alpha cutoff, interpolated between the steps: 0 or less (or
    // NaN) is an opaque material (every texel, coverage 1).
    float coverage_at(float cutoff) const;
    Vec3 average_at(float cutoff) const;
};

// Measures a cooked colour texture on its finest level of at most
// `max_side` texels a side (decoded on the caller: tens of milliseconds at
// 512). Exact at every cutoff for textures that size or smaller; for
// bigger ones the level measured is a mip, whose alpha the cooker scaled to
// keep coverage at CookOptions::coverage_cutoff (0.5): exact there, close
// near it. Other kinds, or contents that do not decode, give the default
// (white, fully covered).
ColorSummary summarize_color(const Cooked& texture, u32 max_side = 512);
// A cooked normal map's slices alone (`across` and `down`: x and y as stored, 0.5 upright, their
// means): how each strip of the image leans. White, which is no lean, for another kind.
ColorSummary summarize_normal(const Cooked& texture, u32 max_side = 512);

// The plain mean of a cooked roughness_metal texture's roughness, 0 to 1, measured on its
// finest level (at most `blocks` x `blocks` of its 4x4 blocks, spread evenly: a millisecond).
// Its coarser levels will not do: they hold what a surface seen from far looks like, rougher
// by the bumps of its normal map and by its own unevenness, not the image's mean. Under 0 for
// another kind, or contents that do not decode.
float mean_roughness(const Cooked& texture, u32 blocks = 64);

// Where a level starts in a texture's contents, and its size.
u64 level_offset(const rhi::TextureDesc& desc, u32 layer, u32 mip);

// The .gtex file: a 64-byte header (magic "GTEX", version, kind, format,
// size, mips, layers, flags, contents length once decompressed, and a hash
// of the header, the level table and the contents; reserved bytes zero),
// then a table of each level's compressed length (u64, layer by layer, mip
// by mip), then the levels in that order, each its own zstd frame with its
// own checksum: up to about half the size of the blocks (1.9x smaller on 2K
// PBR materials, less on noisy ones), and a level reads alone
// (read_file_levels).
// Empty if the texture is not one read_file would take back (a format the
// file does not know, contents that do not fit the description).
std::vector<u8> write_file(const Cooked& texture);
// False with a reason if the file is not a .gtex this engine reads, is cut
// short, fails its hash or a level's checksum, pairs a kind with a format
// cooking never gives it, or describes a texture rhi would refuse.
bool read_file(std::span<const u8> file, Cooked& out, std::string& error);
// The levels [first_mip, end_mip) of the first layer, as rhi lays them out
// (from level_offset(desc, 0, first_mip) on), read and decompressed alone
// from a .gtex file's stream: what streaming finer levels in needs. `desc`
// is what the file must describe (from read_file earlier). Each level is
// checked by its checksum; the whole file's hash only by read_file. False
// (and `out` empty) with a reason otherwise.
bool read_file_levels(std::istream& in, const rhi::TextureDesc& desc, u32 first_mip, u32 end_mip, std::vector<u8>& out,
                      std::string& error);

inline constexpr u32 k_file_header_bytes = 64;
inline constexpr u32 k_file_version = 3; // 2: colour levels keep their alpha coverage; 3: levels zstd-compressed

} // namespace giant::texture
