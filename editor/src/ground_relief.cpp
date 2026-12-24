#include "ground_relief.h"

#include "giant/core/free_later.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/texture/texture.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>

namespace giant::editor {

namespace {

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h;
}

u64 bits_of(float v) {
    u32 b = 0;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

bool has_relief(const world::TerrainLayer& l) { return l.relief > 0.0f && !l.relief_map.empty(); }

double wrap(double v) { return v - std::floor(v); }

} // namespace

// What of the layers a relief mesh is made from (not their looks).
u64 relief_layers_key(const std::vector<world::TerrainLayer>& layers) {
    u64 h = 0x52454C494546ull + layers.size();
    for (const world::TerrainLayer& l : layers) {
        for (const float v : {l.tiling, l.min_slope, l.max_slope, l.slope_blend, l.min_height, l.max_height,
                              l.height_blend, l.relief}) {
            h = mix(h, bits_of(v));
        }
        h = mix(h, std::hash<std::string>{}(l.relief_map));
        h = mix(h, world::terrain_layer_patches(l) ? world::k_terrain_patch_ways : 0u);
        h = mix(h, bits_of(world::terrain_patch_edge(l))); // (how its image lies: world::terrain_patch)
    }
    return h == 0 ? 1 : h;
}


float ReliefImage::at(double u, double v, double span) const {
    if (levels.empty()) return 0.5f;
    usize level = 0;
    while (level + 1 < levels.size() && 1.0 / static_cast<double>(levels[level].width) < span) ++level;
    const Level& l = levels[level];
    if (l.width == 0 || l.height == 0) return 0.5f;
    // (Texel centres at half steps, as a texture is sampled.)
    const double x = wrap(u) * l.width - 0.5;
    const double y = wrap(v) * l.height - 0.5;
    const double fx0 = std::floor(x);
    const double fy0 = std::floor(y);
    const float tx = static_cast<float>(x - fx0);
    const float ty = static_cast<float>(y - fy0);
    const auto index = [](double f, u32 n) {
        const i64 i = static_cast<i64>(f) % static_cast<i64>(n);
        return static_cast<usize>(i < 0 ? i + static_cast<i64>(n) : i);
    };
    const usize x0 = index(fx0, l.width);
    const usize x1 = index(fx0 + 1.0, l.width);
    const usize y0 = index(fy0, l.height);
    const usize y1 = index(fy0 + 1.0, l.height);
    const auto h = [&](usize i, usize j) { return l.heights[j * l.width + i]; };
    const float top = h(x0, y0) + (h(x1, y0) - h(x0, y0)) * tx;
    const float bottom = h(x0, y1) + (h(x1, y1) - h(x0, y1)) * tx;
    return top + (bottom - top) * ty;
}

ReliefImage relief_image(const texture::Image& image) {
    ReliefImage out;
    if (image.width == 0 || image.height == 0 || image.rgba.size() < usize{image.width} * image.height * 4) return out;
    ReliefImage::Level top;
    top.width = image.width;
    top.height = image.height;
    top.heights.resize(usize{image.width} * image.height);
    for (usize i = 0; i < top.heights.size(); ++i) top.heights[i] = static_cast<float>(image.rgba[i * 4]) / 255.0f;
    // The heights it fills, but for a fiftieth of its texels at each end.
    {
        std::array<usize, 256> counts{};
        const usize texels = usize{image.width} * image.height;
        for (usize i = 0; i < texels; ++i) ++counts[image.rgba[i * 4]];
        const usize aside = texels / 50;
        usize below = 0;
        usize lo = 0;
        while (lo < 255 && below + counts[lo] <= aside) below += counts[lo++];
        usize over = 0;
        usize hi = 255;
        while (hi > lo && over + counts[hi] <= aside) over += counts[hi--];
        // (A band of a few grey levels, as flat sand has, is not stretched into stones: 16 levels at
        // least, about its middle. So low is under high whatever the image.)
        constexpr usize k_least = 16;
        if (hi - lo < k_least) {
            const usize middle = std::clamp<usize>((lo + hi) / 2, k_least / 2, 255 - k_least / 2);
            lo = middle - k_least / 2;
            hi = middle + k_least / 2;
        }
        out.low = static_cast<float>(lo) / 255.0f;
        out.high = static_cast<float>(hi) / 255.0f;
    }
    out.levels.push_back(std::move(top));
    while (out.levels.back().width > 1 || out.levels.back().height > 1) {
        const ReliefImage::Level& from = out.levels.back();
        ReliefImage::Level half;
        half.width = std::max<u32>(from.width / 2, 1);
        half.height = std::max<u32>(from.height / 2, 1);
        half.heights.resize(usize{half.width} * half.height);
        for (u32 j = 0; j < half.height; ++j) {
            for (u32 i = 0; i < half.width; ++i) {
                const u32 i0 = std::min(i * 2, from.width - 1);
                const u32 i1 = std::min(i * 2 + 1, from.width - 1);
                const u32 j0 = std::min(j * 2, from.height - 1);
                const u32 j1 = std::min(j * 2 + 1, from.height - 1);
                half.heights[usize{j} * half.width + i] =
                    0.25f * (from.heights[usize{j0} * from.width + i0] + from.heights[usize{j0} * from.width + i1] +
                             from.heights[usize{j1} * from.width + i0] + from.heights[usize{j1} * from.width + i1]);
            }
        }
        out.levels.push_back(std::move(half));
    }
    // Levels finer than any mesh here reads are let go (a 4096 image's own would be 64 MB).
    usize first = 0;
    while (first + 1 < out.levels.size() &&
           (out.levels[first].width > ReliefImage::k_max_side || out.levels[first].height > ReliefImage::k_max_side)) {
        ++first;
    }
    out.levels.erase(out.levels.begin(), out.levels.begin() + static_cast<std::ptrdiff_t>(first));
    return out;
}

bool load_relief_image(const std::string& path, ReliefImage& out, std::string& error) {
    const std::optional<std::vector<u8>> bytes = read_binary_file(path_from_utf8(path));
    if (!bytes) {
        error = "cannot read the file";
        return false;
    }
    texture::Image image;
    if (!texture::decode_image(*bytes, image, error)) return false;
    out = relief_image(image);
    if (out.levels.empty()) {
        error = "the image is empty";
        return false;
    }
    return true;
}

float relief_at(const ReliefInput& in, double x, double z, float height, float slope) {
    if (in.layers.empty()) return 0.0f;
    // The painted weights here, between the samples around.
    float painted[world::k_paintable_layers] = {};
    const u32 n = in.heights.samples;
    if (!in.paint.empty() && n > 0) {
        const double sx = std::clamp(x / in.heights.spacing, 0.0, static_cast<double>(n));
        const double sz = std::clamp(z / in.heights.spacing, 0.0, static_cast<double>(n));
        const u32 i0 = std::min(static_cast<u32>(sx), n);
        const u32 j0 = std::min(static_cast<u32>(sz), n);
        const float fx = static_cast<float>(sx - i0);
        const float fz = static_cast<float>(sz - j0);
        for (u32 k = 0; k < 4; ++k) {
            const u32 i = i0 + (k & 1u);
            const u32 j = j0 + (k >> 1);
            const float w = ((k & 1u) != 0 ? fx : 1.0f - fx) * ((k >> 1) != 0 ? fz : 1.0f - fz);
            if (w <= 0.0f || i > n || j > n) continue;
            const u8* at = in.paint.data() + (usize{j} * (n + 1) + i) * world::k_paint_channels;
            for (u32 l = 0; l < world::k_paintable_layers; ++l) painted[l] += w * static_cast<float>(at[l]) / 255.0f;
        }
    }
    const double grid = in.heights.spacing / std::max<u32>(in.detail, 1);
    const double wx = static_cast<double>(in.cell.x) * world::k_cell_size + x;
    const double wz = static_cast<double>(in.cell.z) * world::k_cell_size + z;
    // The stack, top down: each layer shows through what of it those over it leave.
    float left = 1.0f;
    float lift = 0.0f;
    for (usize i = in.layers.size(); i-- > 0 && left > 0.0f;) {
        const world::TerrainLayer& l = in.layers[i].layer;
        float cover = 1.0f;
        if (i > 0) {
            cover = world::terrain_band(slope, l.min_slope, l.max_slope, l.slope_blend) *
                    world::terrain_band(height, l.min_height, l.max_height, l.height_blend);
            if (i <= world::k_paintable_layers) cover = std::max(cover, painted[i - 1]);
        }
        const float shows = left * cover;
        left -= shows;
        if (shows <= 0.0f || !in.layers[i].image || l.relief <= 0.0f) continue;
        const double tiling = std::max<double>(l.tiling, world::k_min_terrain_tiling);
        // The image lies as the ground is coloured (world::terrain_patch: terrain.slang's patches).
        const world::TerrainPatch patch =
            world::terrain_layer_patches(l) ? world::terrain_patch(wx, wz, static_cast<float>(tiling), world::terrain_patch_edge(l)) : world::TerrainPatch{};
        float image = 0.0f;
        // Across an edge the way that stands higher wins (world::terrain_patch_shares, as the
        // colour is shared out by terrain.slang from the same heights): whole stones, not two
        // half as high through each other.
        std::array<float, 4> share{};
        std::array<float, 4> read{};
        std::array<float, 4> stands{};
        usize ways = 0;
        // (Four ways at most have any of a place: the one most of it lies and those across one or two edges.)
        const bool mid[4] = {patch.turn > 0.0f && patch.turn < 1.0f, patch.shift > 0.0f && patch.shift < 1.0f,
                             patch.shift2 > 0.0f && patch.shift2 < 1.0f, patch.half > 0.0f && patch.half < 1.0f};
        const u32 open = (mid[0] ? 1u : 0u) | (mid[1] ? 2u : 0u) | (mid[2] ? 4u : 0u) | (mid[3] ? 8u : 0u);
        const u32 main = (patch.turn == 1.0f ? 1u : 0u) | (patch.shift == 1.0f ? 2u : 0u) | (patch.shift2 == 1.0f ? 4u : 0u) |
                         (patch.half == 1.0f ? 8u : 0u);
        for (u32 way = 0; way < world::k_terrain_patch_ways; ++way) {
            if ((way & ~open) != main) continue;
            const float w = patch.weight(way);
            if (w <= 0.0f) continue;
            double u = 0.0;
            double v = 0.0;
            world::terrain_patch_uv(way, wx, wz, tiling, u, v);
            const float h = in.layers[i].image->at(u, v, grid / tiling);
            if (ways < 4) {
                share[ways] = w;
                read[ways] = h;
                stands[ways] = in.layers[i].image->stands(h);
                ++ways;
            } else {
                image += w * h; // (not reached: four at most have any of a place)
            }
        }
        // (As far as the mesh can show it: an edge under four vertices wide keeps the plain mix, as one
        // under four pixels wide does in the picture. At the usual detail that is every edge: the colour
        // then says whose stone it is, on the mixed heights of both.)
        const float sharp = world::terrain_patch_sharp(world::terrain_patch_edge(l) * static_cast<float>(tiling / grid));
        if (ways > 1 && sharp > 0.0f) share = world::terrain_patch_shares(share, stands, sharp);
        for (usize k = 0; k < ways; ++k) image += share[k] * read[k];
        lift += shows * (image - 0.5f) * l.relief;
    }
    return lift;
}

TileSurface relief_surface(const ReliefInput& in) {
    TileSurface out;
    const u32 n = in.heights.samples;
    const u32 d = std::clamp<u32>(in.detail, 1, 16);
    if (n == 0 || in.heights.heights.size() < usize{n + 3} * (n + 3)) return out;
    const u32 side = n + 3;
    const u32 fine = n * d;      // squares a side
    const u32 row = fine + 1;    // vertices a row
    const float s = static_cast<float>(in.heights.spacing);
    const float step = s / static_cast<float>(d);
    const auto h = [&](u32 i, u32 j) { return in.heights.heights[usize{j} * side + i]; }; // from -1, shifted by one
    const auto ground = [&](u32 i, u32 j) { return !std::isnan(h(i + 1, j + 1)); };       // sample (i, j)
    const auto slope_of = [&](float before, float at, float after) {
        const bool b = !std::isnan(before);
        const bool a = !std::isnan(after);
        if (a && b) return (after - before) / (2.0f * s);
        if (a) return (after - at) / s;
        if (b) return (at - before) / s;
        return 0.0f;
    };
    // The ground's own slopes at its samples (tile_surface's normals).
    std::vector<float> dx(usize{n + 1} * (n + 1), 0.0f);
    std::vector<float> dz(usize{n + 1} * (n + 1), 0.0f);
    for (u32 j = 0; j <= n; ++j) {
        for (u32 i = 0; i <= n; ++i) {
            if (!ground(i, j)) continue;
            const float y = h(i + 1, j + 1);
            dx[usize{j} * (n + 1) + i] = slope_of(h(i, j + 1), y, h(i + 2, j + 1));
            dz[usize{j} * (n + 1) + i] = slope_of(h(i + 1, j), y, h(i + 1, j + 2));
        }
    }
    out.mesh.vertices.resize(usize{row} * row);
    out.edge.assign(usize{row} * row, 0);
    std::vector<u8> set(usize{row} * row, 0);
    // A fine vertex inside one of a square's two triangles (split on its
    // (0, 0)-(1, 1) diagonal, as world::Terrain::height_at), where that
    // triangle has ground.
    const auto place = [&](u32 qi, u32 qj, u32 a, u32 b, bool upper) {
        const usize v = usize{qj * d + b} * row + (qi * d + a);
        if (set[v] != 0) return;
        set[v] = 1;
        const float fx = static_cast<float>(a) / static_cast<float>(d);
        const float fz = static_cast<float>(b) / static_cast<float>(d);
        const float h00 = h(qi + 1, qj + 1);
        const float h11 = h(qi + 2, qj + 2);
        // Weights of the triangle's corners: (0,0), (1,1) and (0,1) or (1,0).
        const float w11 = upper ? fx : fz;
        const float wother = upper ? fz - fx : fx - fz;
        const float w00 = 1.0f - w11 - wother;
        const u32 oi = upper ? qi : qi + 1;
        const u32 oj = upper ? qj + 1 : qj;
        const float y = w00 * h00 + w11 * h11 + wother * h(oi + 1, oj + 1);
        const auto at = [&](const std::vector<float>& of, u32 i, u32 j) { return of[usize{j} * (n + 1) + i]; };
        const float sx = w00 * at(dx, qi, qj) + w11 * at(dx, qi + 1, qj + 1) + wother * at(dx, oi, oj);
        const float sz = w00 * at(dz, qi, qj) + w11 * at(dz, qi + 1, qj + 1) + wother * at(dz, oi, oj);
        const Vec3 normal = normalize_or_zero(Vec3{-sx, 1.0f, -sz});
        const float x = static_cast<float>(qi * d + a) * step;
        const float z = static_cast<float>(qj * d + b) * step;
        const float slope = std::acos(std::clamp(normal.y, 0.0f, 1.0f)) * 57.29578f;
        // (In doubles from whole counts, so two tiles' shared edge reads the images at the same place.)
        const float lift = relief_at(in, static_cast<double>(qi * d + a) * in.heights.spacing / d,
                                     static_cast<double>(qj * d + b) * in.heights.spacing / d, y, slope);
        out.mesh.vertices[v].position = {x, y + lift, z};
        out.mesh.vertices[v].normal = normal;
        const u32 I = qi * d + a;
        const u32 J = qj * d + b;
        out.edge[v] = (I == 0 || J == 0 || I == fine || J == fine) ? 1 : 0;
    };
    out.mesh.indices.reserve(usize{fine} * fine * 6);
    for (u32 qj = 0; qj < n; ++qj) {
        for (u32 qi = 0; qi < n; ++qi) {
            const bool g00 = ground(qi, qj);
            const bool g11 = ground(qi + 1, qj + 1);
            const bool up = g00 && g11 && ground(qi, qj + 1);
            const bool low = g00 && g11 && ground(qi + 1, qj);
            if (!up && !low) continue;
            for (u32 b = 0; b <= d; ++b) {
                for (u32 a = 0; a <= d; ++a) {
                    if (b >= a && up) place(qi, qj, a, b, true);
                    if (a >= b && low) place(qi, qj, a, b, false);
                }
            }
            for (u32 b = 0; b < d; ++b) {
                for (u32 a = 0; a < d; ++a) {
                    const u32 v00 = (qj * d + b) * row + (qi * d + a);
                    const u32 v10 = v00 + 1;
                    const u32 v01 = v00 + row;
                    const u32 v11 = v01 + 1;
                    // (Each fine triangle lies in one of the square's two.)
                    if (b >= a ? up : low) out.mesh.indices.insert(out.mesh.indices.end(), {v00, v01, v11});
                    if (a >= b ? low : up) out.mesh.indices.insert(out.mesh.indices.end(), {v00, v11, v10});
                }
            }
        }
    }
    if (in.heights.skirt > 0.0f) {
        // A wall hanging from each edge (tile_surface's), from the relief's own edge.
        const auto add = [&](usize v) {
            geometry::Vertex bottom = out.mesh.vertices[v];
            bottom.position.y -= in.heights.skirt;
            out.mesh.vertices.push_back(bottom);
            out.edge.push_back(1);
            return static_cast<u32>(out.mesh.vertices.size() - 1);
        };
        const auto edge = [&](u32 i0, u32 j0, u32 di, u32 dj) {
            u32 prev_top = 0;
            u32 prev_bottom = 0;
            bool prev = false;
            for (u32 k = 0; k <= fine; ++k) {
                const u32 top = (j0 + k * dj) * row + (i0 + k * di);
                if (set[top] == 0) {
                    prev = false;
                    continue;
                }
                const u32 bottom = add(top);
                if (prev) {
                    out.mesh.indices.insert(out.mesh.indices.end(), {prev_top, prev_bottom, bottom, prev_top, bottom, top,
                                                                     prev_top, bottom, prev_bottom, prev_top, top, bottom});
                }
                prev_top = top;
                prev_bottom = bottom;
                prev = true;
            }
        };
        edge(0, 0, 1, 0);
        edge(0, fine, 1, 0);
        edge(0, 0, 0, 1);
        edge(fine, 0, 0, 1);
    }
    return out;
}

u32 relief_detail_at(u32 detail, double metres) {
    const u32 d = std::clamp<u32>(detail, 1, 16);
    const u32 least = std::min<u32>(d, 6);
    if (metres <= k_relief_full_metres) return d;
    return std::max(least, metres <= k_relief_half_metres ? d / 2 : d / 4);
}

u64 relief_memory(u32 detail, i32 reach, u32 samples) {
    // The tiles in reach, and a ring beyond kept while the camera is near them. Of them four at
    // most are within k_relief_full_metres of the camera (it stands by a corner), twelve more
    // within k_relief_half_metres.
    const u64 side = static_cast<u64>(std::max(reach, 0)) * 2 + 2;
    const u64 tiles = side * side;
    const u64 full = std::min<u64>(tiles, 4);
    const u64 half = std::min<u64>(tiles - full, 12);
    const u64 rest = tiles - full - half;
    const auto squares = [&](double metres) {
        const u64 d = relief_detail_at(detail, metres);
        return d * d;
    };
    const u64 fine_squares = full * squares(0.0) + half * squares(k_relief_half_metres) + rest * squares(1.0e9);
    return fine_squares * samples * samples * 2 * 150; // two triangles a square
}

geometry::ClusterMesh relief_clusters(const TileSurface& surface, JobSystem& jobs, usize cut_triangles) {
    const geometry::TriangleMesh& mesh = surface.mesh;
    const usize triangles = mesh.indices.size() / 3;
    // (A small tile: one build is quick, and a cut would only hold triangles along it.)
    if (triangles < cut_triangles || mesh.vertices.empty()) {
        return geometry::build_clusters(mesh, surface.edge, geometry::Growing{false, {}});
    }
    // Four quarters about the middle of the surface's box, each triangle by where its middle lies.
    float lo_x = mesh.vertices[0].position.x, hi_x = lo_x, lo_z = mesh.vertices[0].position.z, hi_z = lo_z;
    for (const geometry::Vertex& v : mesh.vertices) {
        lo_x = std::min(lo_x, v.position.x);
        hi_x = std::max(hi_x, v.position.x);
        lo_z = std::min(lo_z, v.position.z);
        hi_z = std::max(hi_z, v.position.z);
    }
    const float mid_x = (lo_x + hi_x) * 0.5f * 3.0f; // (against the three corners' sum)
    const float mid_z = (lo_z + hi_z) * 0.5f * 3.0f;
    constexpr u32 parts = 4;
    std::vector<u8> part_of(triangles);
    // A vertex two quarters use lies on the cut: locked in both, so they meet at every detail.
    std::vector<u8> owner(mesh.vertices.size(), 0xFF);
    std::vector<u8> locked(surface.edge.begin(), surface.edge.end());
    locked.resize(mesh.vertices.size(), 0);
    usize counts[parts] = {};
    for (usize t = 0; t < triangles; ++t) {
        const u32* tri = &mesh.indices[t * 3];
        const Vec3& a = mesh.vertices[tri[0]].position;
        const Vec3& b = mesh.vertices[tri[1]].position;
        const Vec3& c = mesh.vertices[tri[2]].position;
        const u8 part = static_cast<u8>((a.x + b.x + c.x >= mid_x ? 1 : 0) + (a.z + b.z + c.z >= mid_z ? 2 : 0));
        part_of[t] = part;
        ++counts[part];
        for (u32 k = 0; k < 3; ++k) {
            u8& o = owner[tri[k]];
            if (o == 0xFF) {
                o = part;
            } else if (o != part) {
                locked[tri[k]] = geometry::k_vertex_locked;
            }
        }
    }
    std::vector<geometry::ClusterMesh> built(parts);
    jobs.parallel_for(parts, 1, [&](usize begin, usize end) {
        for (usize part = begin; part < end; ++part) {
            if (counts[part] == 0) continue;
            geometry::TriangleMesh own;
            std::vector<u8> own_locked;
            std::vector<u32> place(mesh.vertices.size(), ~0u);
            own.indices.reserve(counts[part] * 3);
            for (usize t = 0; t < triangles; ++t) {
                if (part_of[t] != part) continue;
                for (u32 k = 0; k < 3; ++k) {
                    const u32 v = mesh.indices[t * 3 + k];
                    if (place[v] == ~0u) {
                        place[v] = static_cast<u32>(own.vertices.size());
                        own.vertices.push_back(mesh.vertices[v]);
                        own_locked.push_back(locked[v]);
                    }
                    own.indices.push_back(place[v]);
                }
            }
            place = {};
            built[part] = geometry::build_clusters(own, own_locked, geometry::Growing{false, {}});
        }
    });
    return geometry::merge_clusters(std::move(built));
}

GroundRelief::GroundRelief(render::Renderer* renderer, TerrainMeshes& ground) : m_renderer(renderer), m_ground(ground) {}

GroundRelief::~GroundRelief() {
    m_jobs.wait(m_work);
    for (auto& [cell, tile] : m_tiles) drop(cell, tile);
}

void GroundRelief::height_ranges(const std::vector<world::TerrainLayer>& layers, std::span<render::TerrainLayer> out) const {
    for (usize i = 0; i < out.size(); ++i) {
        render::TerrainLayer& r = out[i];
        const auto found = i < layers.size() && has_relief(layers[i]) ? m_images.find(layers[i].relief_map) : m_images.end();
        if (found == m_images.end() || !found->second.done || !found->second.image) {
            r.height_read = false; // (still named: wanted, so it is there when the image is read)
            continue;
        }
        r.height_low = found->second.image->low;
        r.height_high = found->second.image->high;
    }
}

GroundReliefStats GroundRelief::stats() const {
    GroundReliefStats s;
    for (const auto& [cell, tile] : m_tiles) {
        if (tile.key != 0) {
            ++s.tiles;
            s.triangles += tile.triangles;
            s.finest = std::max(s.finest, tile.detail);
        }
        if (tile.wanted != 0 || tile.pending_key != 0) ++s.building;
    }
    for (const auto& [path, image] : m_images) {
        if (image.done && image.image) ++s.images;
        if (image.done && !image.image) ++s.failed;
    }
    s.built = m_built;
    s.held = m_held;
    s.last_build_ms = m_last_build_ms;
    return s;
}

u64 GroundRelief::key_of(const world::Terrain& terrain, world::CellCoord cell, u32 tile_detail) const {
    u64 h = mix(m_layers_key, tile_detail);
    h = mix(h, bits_of(skirt_depth));
    // The tile's heights and those its mesh reaches (a ring into its
    // neighbours), and the paint it reads (its own and the next tiles' first).
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            const world::CellCoord c{cell.x + dx, cell.z + dz};
            h = mix(h, terrain.version(c));
            if (dx >= 0 && dz >= 0) h = mix(h, terrain.paint_version(c));
        }
    }
    return h == 0 ? 1 : h;
}

void GroundRelief::drop(world::CellCoord cell, Tile& tile) {
    if (tile.mesh != render::k_no_mesh || tile.counted) m_ground.draw_instead(cell, render::k_no_mesh);
    if (m_renderer != nullptr) {
        if (tile.mesh != render::k_no_mesh) m_renderer->remove_mesh(tile.mesh);
        if (tile.pending != render::k_no_mesh) m_renderer->remove_mesh(tile.pending);
    }
    tile.mesh = tile.pending = render::k_no_mesh;
    tile.key = tile.pending_key = 0;
    tile.detail = tile.pending_detail = 0;
    tile.counted = false;
}

void GroundRelief::start(const world::Terrain& terrain, world::CellCoord cell, Tile& tile, u64 key, u32 tile_detail) {
    ReliefInput in;
    in.cell = cell;
    in.heights = tile_heights(terrain, cell);
    // (Its skirt only hides where it meets a tile without relief, or a coarser cut of one with.)
    float lifts = 0.5f;
    for (const world::TerrainLayer& l : m_layers) lifts += has_relief(l) ? l.relief : 0.0f;
    in.heights.skirt = std::min(skirt_depth, lifts);
    in.detail = tile_detail;
    for (const world::TerrainLayer& l : m_layers) {
        ReliefInput::Layer layer;
        layer.layer = l;
        if (has_relief(l)) {
            const auto found = m_images.find(l.relief_map);
            if (found != m_images.end()) layer.image = found->second.image;
        }
        in.layers.push_back(std::move(layer));
    }
    // Paint at samples 0 to n: the tile's own, and the first of the tiles after it.
    const u32 n = terrain.samples();
    const world::Terrain::Paint* paints[4] = {terrain.paint(cell), terrain.paint({cell.x + 1, cell.z}),
                                              terrain.paint({cell.x, cell.z + 1}), terrain.paint({cell.x + 1, cell.z + 1})};
    if (paints[0] != nullptr || paints[1] != nullptr || paints[2] != nullptr || paints[3] != nullptr) {
        in.paint.assign(usize{n + 1} * (n + 1) * world::k_paint_channels, 0);
        for (u32 j = 0; j <= n; ++j) {
            for (u32 i = 0; i <= n; ++i) {
                const world::Terrain::Paint* from = paints[(i == n ? 1 : 0) + (j == n ? 2 : 0)];
                if (from == nullptr) continue;
                const usize at = (usize{j == n ? 0 : j} * n + (i == n ? 0 : i)) * world::k_paint_channels;
                if (at + world::k_paint_channels > from->size()) continue;
                std::copy_n(from->data() + at, world::k_paint_channels,
                            in.paint.data() + (usize{j} * (n + 1) + i) * world::k_paint_channels);
            }
        }
    }
    tile.wanted = key;
    tile.wanted_detail = tile_detail;
    ++m_in_flight;
    m_jobs.submit(m_work, [this, key, in = std::move(in)] {
        const auto began = std::chrono::steady_clock::now();
        const TileSurface surface = relief_surface(in);
        Result r;
        r.cell = in.cell;
        r.key = key;
        r.detail = in.detail;
        r.triangles = static_cast<u32>(surface.mesh.indices.size() / 3);
        // (The ground does not grow: terrain_meshes.cpp.)
        geometry::ClusterMesh mesh = relief_clusters(surface, m_quarters);
        // (And what handing it to the renderer would cost a frame: its clusters packed, its tables.)
        if (m_renderer != nullptr) r.mesh = render::Renderer::prepare_mesh(std::move(mesh));
        r.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - began).count();
        const std::lock_guard lock(m_mutex);
        m_done.push_back(std::move(r));
    });
}

void GroundRelief::take_results(const world::Terrain& terrain) {
    std::vector<Result> done;
    std::vector<std::pair<std::string, std::shared_ptr<const ReliefImage>>> read;
    {
        // (Never waited for in a frame: a worker holding it may have lost its core. Next frame, then.
        // A loading screen's end waits: nothing else gets it on.)
        std::unique_lock lock(m_mutex, std::defer_lock);
        if (m_finishing) {
            lock.lock();
        } else if (!lock.try_lock()) {
            return;
        }
        // One mesh a frame goes to the renderer (handing one over makes its tables on this thread).
        if (!m_done.empty()) {
            done.push_back(std::move(m_done.front()));
            m_done.erase(m_done.begin());
        }
        read.swap(m_read);
    }
    for (auto& [path, image] : read) {
        Image& entry = m_images[path];
        entry.image = std::move(image);
        entry.done = true;
    }
    for (Result& r : done) {
        // (One not handed to the renderer below, made from ground changed since or for a tile
        // let go, is megabytes to free: free_later.h.)
        const struct Unused {
            Result& result;
            ~Unused() { free_later(std::move(result.mesh)); }
        } unused{r};
        --m_in_flight;
        ++m_built;
        m_last_build_ms = r.ms;
        const auto found = m_tiles.find(r.cell);
        if (found == m_tiles.end()) continue; // let go while it was built
        Tile& tile = found->second;
        if (tile.wanted == r.key) tile.wanted = 0;
        if (r.key != key_of(terrain, r.cell, r.detail)) continue; // made from what has changed since: built again
        if (m_renderer == nullptr) {
            tile.key = r.key;
            tile.detail = r.detail;
            tile.triangles = r.triangles;
            tile.counted = true;
            continue;
        }
        if (tile.pending != render::k_no_mesh) m_renderer->remove_mesh(tile.pending);
        tile.pending = m_renderer->add_mesh(std::move(r.mesh));
        tile.pending_key = tile.pending != render::k_no_mesh ? r.key : 0;
        tile.pending_detail = r.detail;
        if (tile.pending == render::k_no_mesh) tile.failed = r.key;
        tile.pending_triangles = r.triangles;
    }
}

void GroundRelief::update(const world::Terrain& terrain, const DVec3& camera) {
    // The layers: any change to what relief is made from builds every tile again.
    const std::vector<world::TerrainLayer>& layers = terrain.material.layers;
    if (layers != m_layers) {
        m_layers = layers;
        m_layers_key = relief_layers_key(layers);
    }
    take_results(terrain);
    bool wanted = false;
    bool reading = false;
    for (const world::TerrainLayer& l : m_layers) {
        if (!has_relief(l)) continue;
        const auto [entry, added] = m_images.try_emplace(l.relief_map);
        if (added) {
            m_jobs.submit(m_work, [this, path = l.relief_map] {
                auto image = std::make_shared<ReliefImage>();
                std::string error;
                const bool ok = load_relief_image(path, *image, error);
                if (!ok) log_warning("editor", "relief image " + path + ": " + error + "; no relief from it");
                const std::lock_guard lock(m_mutex);
                m_read.emplace_back(path, ok ? std::move(image) : nullptr);
            });
        }
        if (!entry->second.done) reading = true;
        if (entry->second.done && entry->second.image) wanted = true;
    }
    wanted = wanted && on;
    // Images no layer names any more are let go (one named again is read again: a file changed).
    for (auto it = m_images.begin(); it != m_images.end();) {
        const bool named = std::any_of(m_layers.begin(), m_layers.end(), [&](const world::TerrainLayer& l) {
            return has_relief(l) && l.relief_map == it->first;
        });
        it = named || !it->second.done ? std::next(it) : m_images.erase(it);
    }
    const world::CellCoord here = world::cell_of(camera);
    // Tiles out of keep, without ground, or with no relief to show go back to their own mesh.
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
        const world::CellCoord c = it->first;
        const bool in_reach = std::abs(c.x - here.x) <= reach && std::abs(c.z - here.z) <= reach;
        // (How far the camera is from the tile, over the ground.)
        const double x0 = c.x * world::k_cell_size;
        const double z0 = c.z * world::k_cell_size;
        const double off_x = std::max({x0 - camera.x, camera.x - (x0 + world::k_cell_size), 0.0});
        const double off_z = std::max({z0 - camera.z, camera.z - (z0 + world::k_cell_size), 0.0});
        const bool far_off = !in_reach && std::max(off_x, off_z) > keep;
        // (One kept beyond reach is not built again: once what it was made from has changed,
        // it goes back too.)
        const bool stale = !in_reach && it->second.key != 0 && it->second.key != key_of(terrain, c, it->second.detail);
        if ((far_off || stale || !wanted || !on || terrain.find(c) == nullptr) && it->second.wanted == 0) {
            drop(c, it->second);
            it = m_tiles.erase(it);
        } else {
            ++it;
        }
    }
    // Flying over, or through fast: relief would be built for ground that is not looked at closely.
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - m_last_time).count();
    const double moved = std::hypot(camera.x - m_last_camera.x, camera.z - m_last_camera.z);
    // (A cut is not flight: a camera put somewhere else in one frame (a respawn, a cutscene's cut,
    // fast travel) would read as thousands of metres a second and hold relief off for seconds
    // after it, where it is looked at from the first frame.)
    const bool cut = seconds > 1e-4 && moved > k_cut_metres && moved / seconds > k_cut_speed;
    if (m_seen && seconds > 1e-4 && !cut) m_speed += (moved / seconds - m_speed) * std::min(seconds * 4.0, 1.0);
    m_last_time = now;
    m_last_camera = camera;
    m_seen = true;
    const std::optional<double> under = terrain.height_at(camera.x, camera.z);
    const bool held = on && !m_finishing && (m_speed > max_speed || (under && camera.y - *under > max_height));
    bool settled = !reading;
    m_held = wanted && held;
    if (wanted && !reading && !held) {
        // Nearest first: the camera's tile, then the ring.
        std::vector<world::CellCoord> cells;
        for (i32 dz = -reach; dz <= reach; ++dz) {
            for (i32 dx = -reach; dx <= reach; ++dx) cells.push_back({here.x + dx, here.z + dz});
        }
        std::sort(cells.begin(), cells.end(), [&](world::CellCoord a, world::CellCoord b) {
            const auto far_of = [&](world::CellCoord c) {
                return std::max(std::abs(c.x - here.x), std::abs(c.z - here.z));
            };
            return far_of(a) < far_of(b);
        });
        for (const world::CellCoord c : cells) {
            // (Only where the tile's own mesh is drawn: relief stands in for it.)
            if (terrain.find(c) == nullptr || !m_ground.drawn(c)) continue;
            Tile& tile = m_tiles[c];
            // Made from what has changed (the ground sculpted, painted, the layers): the tile's own
            // mesh, which follows at once, shows until the new relief is there.
            if (tile.key != 0 && tile.key != key_of(terrain, c, tile.detail)) drop(c, tile);
            if (tile.pending_key != 0 && tile.pending_key != key_of(terrain, c, tile.pending_detail)) drop(c, tile);
            // Its detail by how far the camera is from it. One that has more (built when the camera
            // was nearer) keeps it; one that has less is drawn as it is until the finer one is there.
            const double cell_size = world::k_cell_size;
            const double near_x = std::clamp(camera.x, c.x * cell_size, (c.x + 1) * cell_size);
            const double near_z = std::clamp(camera.z, c.z * cell_size, (c.z + 1) * cell_size);
            const u32 by_distance = relief_detail_at(detail, std::hypot(camera.x - near_x, camera.z - near_z));
            const u32 top = std::clamp<u32>(detail, 1, 16);
            const u32 has = std::max(tile.key != 0 ? tile.detail : 0u, tile.pending_key != 0 ? tile.pending_detail : 0u);
            const u32 want = has > by_distance && has <= top ? has : by_distance;
            const u64 key = key_of(terrain, c, want);
            // (A setting lowered: what is finer than it now goes.)
            if (tile.key != 0 && tile.detail > top) drop(c, tile);
            if (tile.pending_key != 0 && tile.pending_detail > top) drop(c, tile);
            const bool current = tile.key == key || tile.pending_key == key || tile.wanted == key || tile.failed == key;
            if (!current && tile.wanted == 0 && m_in_flight < std::max<u32>(builds, 1)) start(terrain, c, tile, key, want);
            // (One handed to the renderer waits on its streaming alone: a loading screen leaves that
            // to its own wait for the GPU.)
            if (tile.key != key && tile.failed != key && tile.pending_key != key) settled = false;
        }
    }
    // Meshes the renderer can draw now take their tiles' place.
    for (auto& [cell, tile] : m_tiles) {
        if (tile.pending != render::k_no_mesh && m_renderer != nullptr && m_renderer->mesh_ready(tile.pending)) commit(cell, tile);
    }
    m_settled = settled;
}

void GroundRelief::commit(world::CellCoord cell, Tile& tile) {
    const render::MeshId old = tile.mesh;
    tile.mesh = tile.pending;
    tile.key = tile.pending_key;
    tile.detail = tile.pending_detail;
    tile.triangles = tile.pending_triangles;
    tile.pending = render::k_no_mesh;
    tile.pending_key = 0;
    m_ground.draw_instead(cell, tile.mesh);
    if (old != render::k_no_mesh && m_renderer != nullptr) m_renderer->remove_mesh(old);
}

void GroundRelief::finish(const world::Terrain& terrain, const DVec3& camera) {
    const u32 kept = builds;
    builds = std::numeric_limits<u32>::max();
    m_finishing = true;
    for (;;) {
        update(terrain, camera);
        // Not drawable yet: with no frames to stream them in, swapped in now (as TerrainMeshes::finish).
        bool swapped = false;
        for (auto& [cell, tile] : m_tiles) {
            if (tile.pending == render::k_no_mesh) continue;
            commit(cell, tile);
            swapped = true;
        }
        bool waiting = false;
        {
            const std::lock_guard lock(m_mutex);
            waiting = !m_done.empty() || !m_read.empty();
        }
        if (!swapped && !waiting && m_in_flight == 0 && m_settled) break;
        m_jobs.wait(m_work);
    }
    builds = kept;
    m_finishing = false;
}

} // namespace giant::editor
