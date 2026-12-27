#include "asset_thumbnails.h"

#include "giant/audio/sounds.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/core/thread_time.h"
#include "giant/geometry/assembly.h"
#include "giant/geometry/fbx.h"
#include "giant/geometry/gltf.h"
#include "giant/texture/texture.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

namespace giant::editor {

namespace {

constexpr u32 k_file_magic = 0x31485447; // "GTH1"
constexpr u64 k_max_part_bytes = 256ull * 1024ull * 1024ull; // an assembly's mesh files together: no picture past it
constexpr u64 k_max_drawn_triangles = 8'000'000;             // about, of an assembly: past it its commonest parts are thinned
constexpr usize k_max_outline_corners = 20'000'000;          // looked at for the outline of several meshes, about

u8 to_byte(float v) { return static_cast<u8>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }
// Linear light to the sRGB the picture is shown in.
float encode_srgb(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

u64 fnv1a(std::string_view s, u64 h = 1469598103934665603ull) {
    for (const char c : s) h = (h ^ static_cast<u8>(c)) * 1099511628211ull;
    return h;
}

std::optional<std::vector<u8>> read_file(const std::filesystem::path& file) {
    return read_binary_file(file);
}

} // namespace

namespace {

// A mesh to draw, where `at` puts it; every `step`th of its triangles.
struct DrawnMesh {
    const geometry::TriangleMesh* mesh = nullptr;
    const std::vector<Vec3>* colors = nullptr; // one a triangle (draw_mesh_thumbnail's)
    const geometry::AssemblyPlacement* at = nullptr; // null: where it is
    usize step = 1;
    const std::vector<u16>* materials = nullptr; // each triangle's; only those of `only` are drawn (null: all)
    u16 only = 0;
};

constexpr Vec3 k_no_color{0.62f, 0.62f, 0.62f}; // a triangle given none

// Seen from the front, right and above; their outline as seen fitted to the picture.
// (Stopped half way when `stop` says so: what there is by then.)
Thumbnail draw_meshes(std::span<const DrawnMesh> meshes, u32 side, const std::atomic<bool>* stop = nullptr) {
    const u32 big = side * 2; // drawn at twice the size, averaged down: smooth edges
    Thumbnail out;
    out.side = side;
    out.rgba.assign(static_cast<usize>(side) * side * 4, 0);
    if (side == 0) return out;

    const Vec3 forward = normalize_or_zero(Vec3{-0.62f, -0.42f, -0.66f}); // where the camera looks
    const Vec3 right = normalize_or_zero(cross(forward, Vec3{0.0f, 1.0f, 0.0f}));
    const Vec3 up = cross(right, forward);
    const Vec3 light = normalize_or_zero(Vec3{0.45f, 0.8f, 0.4f});
    const auto stopped = [stop] { return stop != nullptr && stop->load(std::memory_order_relaxed); };
    const auto put = [](const DrawnMesh& m, usize i) {
        const Vec3 p = m.mesh->vertices[i].position;
        return m.at == nullptr ? p : m.at->position + rotate(m.at->rotation, Vec3{p.x * m.at->scale.x, p.y * m.at->scale.y, p.z * m.at->scale.z});
    };
    // Past very many corners in all, the outline is found from every second, third... of the big meshes' ones.
    usize all_corners = 0;
    for (const DrawnMesh& m : meshes) all_corners += m.mesh->vertices.size();
    const usize thinner = meshes.size() == 1 ? 1 : all_corners / k_max_outline_corners + 1;
    float x_lo = 1e30f, x_hi = -1e30f, y_lo = 1e30f, y_hi = -1e30f;
    for (const DrawnMesh& m : meshes) {
        if (stopped()) return out;
        const usize every = std::min(thinner, m.mesh->vertices.size() / 4096 + 1);
        for (usize i = 0; i < m.mesh->vertices.size(); i += every) {
            const Vec3 p = put(m, i);
            const float x = dot(p, right), y = dot(p, up);
            if (!std::isfinite(x) || !std::isfinite(y)) continue;
            x_lo = std::min(x_lo, x);
            x_hi = std::max(x_hi, x);
            y_lo = std::min(y_lo, y);
            y_hi = std::max(y_hi, y);
        }
    }
    if (!(x_lo <= x_hi) || !(y_lo <= y_hi)) return out;
    const float extent = std::max({x_hi - x_lo, y_hi - y_lo, 1e-6f});
    const float scale = static_cast<float>(big) * 0.94f / extent;
    const float cx = (x_lo + x_hi) * 0.5f, cy = (y_lo + y_hi) * 0.5f;

    // Each corner on the picture (orthographic): x right, y down, depth along the view.
    struct Projected {
        float x, y, depth;
    };
    std::vector<Vec3> placed; // the mesh's corners where they are drawn, one mesh at a time
    std::vector<Projected> points;
    const auto project = [&](Vec3 p) {
        return Projected{static_cast<float>(big) * 0.5f + (dot(p, right) - cx) * scale,
                         static_cast<float>(big) * 0.5f - (dot(p, up) - cy) * scale, dot(p, forward)};
    };
    std::vector<float> depth(static_cast<usize>(big) * big, 1e30f);
    std::vector<Vec3> color(static_cast<usize>(big) * big);
    u32 nth = 0;
    for (const DrawnMesh& m : meshes) {
        if (stopped()) return out;
        const usize corners = m.mesh->vertices.size();
        placed.resize(corners);
        points.resize(corners);
        const auto move = [&](usize i) {
            placed[i] = put(m, i);
            points[i] = project(placed[i]);
        };
        // (Thinned: only the corners its drawn triangles have.)
        if (m.step == 1) {
            for (usize i = 0; i < corners; ++i) move(i);
        }
        const std::vector<u32>& indices = m.mesh->indices;
        const usize triangles = indices.size() / 3;
        // (Thinned ones start apart, so that places near each other fill each other's gaps.)
        for (usize t = m.step > 1 ? (++nth * 2654435761u >> 16) % m.step : 0; t < triangles; t += m.step) {
            if (m.materials != nullptr && (t >= m.materials->size() || (*m.materials)[t] != m.only)) continue;
            const u32 ia = indices[t * 3], ib = indices[t * 3 + 1], ic = indices[t * 3 + 2];
            if (ia >= points.size() || ib >= points.size() || ic >= points.size()) continue;
            if (m.step > 1) {
                move(ia);
                move(ib);
                move(ic);
            }
            const Projected a = points[ia], b = points[ib], c = points[ic];
            if (!std::isfinite(a.x + a.y + a.depth + b.x + b.y + b.depth + c.x + c.y + c.depth)) continue;
            const Vec3 base = m.colors != nullptr && t < m.colors->size() ? (*m.colors)[t] : k_no_color;
            if (base.x < 0.0f) continue; // left out (glass, clear shells)
            const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            if (std::abs(area) < 1e-12f) continue;
            // Its face, lit from both sides (a model's inside shows through gaps).
            const Vec3 pa = placed[ia], pb = placed[ib], pc = placed[ic];
            Vec3 n = normalize_or_zero(cross(pb - pa, pc - pa));
            if (dot(n, forward) > 0.0f) n = -n;
            const float lit = std::max(dot(n, light), 0.0f) * 0.85f + (0.5f + 0.5f * n.y) * 0.35f + 0.08f;
            const Vec3 shade = base * lit;
            const int x0 = std::max(0, static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))));
            const int x1 = std::min(static_cast<int>(big) - 1, static_cast<int>(std::ceil(std::max({a.x, b.x, c.x}))));
            const int y0 = std::max(0, static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))));
            const int y1 = std::min(static_cast<int>(big) - 1, static_cast<int>(std::ceil(std::max({a.y, b.y, c.y}))));
            const float inv = 1.0f / area;
            for (int y = y0; y <= y1; ++y) {
                const float py = static_cast<float>(y) + 0.5f;
                for (int x = x0; x <= x1; ++x) {
                    const float px = static_cast<float>(x) + 0.5f;
                    const float w0 = ((b.x - px) * (c.y - py) - (b.y - py) * (c.x - px)) * inv;
                    const float w1 = ((c.x - px) * (a.y - py) - (c.y - py) * (a.x - px)) * inv;
                    const float w2 = 1.0f - w0 - w1;
                    if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
                    const float d = w0 * a.depth + w1 * b.depth + w2 * c.depth;
                    const usize at = static_cast<usize>(y) * big + static_cast<usize>(x);
                    if (d >= depth[at]) continue;
                    depth[at] = d;
                    color[at] = shade;
                }
            }
        }
    }
    // Each texel the average of four (covered ones only for colour; how many for alpha).
    for (u32 y = 0; y < side; ++y) {
        for (u32 x = 0; x < side; ++x) {
            Vec3 sum{};
            int covered = 0;
            for (u32 dy = 0; dy < 2; ++dy) {
                for (u32 dx = 0; dx < 2; ++dx) {
                    const usize at = static_cast<usize>(y * 2 + dy) * big + (x * 2 + dx);
                    if (depth[at] < 1e29f) {
                        sum = sum + color[at];
                        ++covered;
                    }
                }
            }
            u8* px = &out.rgba[(static_cast<usize>(y) * side + x) * 4];
            if (covered == 0) continue;
            const Vec3 c = sum / static_cast<float>(covered);
            px[0] = to_byte(encode_srgb(c.x));
            px[1] = to_byte(encode_srgb(c.y));
            px[2] = to_byte(encode_srgb(c.z));
            px[3] = static_cast<u8>(covered * 255 / 4);
        }
    }
    return out;
}

} // namespace

Thumbnail draw_mesh_thumbnail(const geometry::TriangleMesh& mesh, const std::vector<Vec3>& triangle_colors, u32 side) {
    const DrawnMesh one{&mesh, &triangle_colors, nullptr, 1, nullptr, 0};
    return draw_meshes({&one, 1}, side);
}

Thumbnail shrink_image(u32 width, u32 height, const std::vector<u8>& rgba, u32 side) {
    Thumbnail out;
    out.side = side;
    out.rgba.assign(static_cast<usize>(side) * side * 4, 0);
    if (width == 0 || height == 0 || side == 0 || rgba.size() < static_cast<usize>(width) * height * 4) return out;
    // Its shape kept: the longer side fills the picture.
    const float fit = static_cast<float>(side) / static_cast<float>(std::max(width, height));
    const u32 w = std::max(1u, static_cast<u32>(std::lround(static_cast<float>(width) * fit)));
    const u32 h = std::max(1u, static_cast<u32>(std::lround(static_cast<float>(height) * fit)));
    const u32 ox = (side - std::min(w, side)) / 2, oy = (side - std::min(h, side)) / 2;
    for (u32 y = 0; y < h && y < side; ++y) {
        // The source texels this one covers (an average of all of them).
        const u32 sy0 = static_cast<u32>(static_cast<u64>(y) * height / h);
        const u32 sy1 = std::max(sy0 + 1, static_cast<u32>(static_cast<u64>(y + 1) * height / h));
        for (u32 x = 0; x < w && x < side; ++x) {
            const u32 sx0 = static_cast<u32>(static_cast<u64>(x) * width / w);
            const u32 sx1 = std::max(sx0 + 1, static_cast<u32>(static_cast<u64>(x + 1) * width / w));
            u64 sum[4] = {0, 0, 0, 0};
            for (u32 sy = sy0; sy < sy1 && sy < height; ++sy) {
                for (u32 sx = sx0; sx < sx1 && sx < width; ++sx) {
                    const u8* s = &rgba[(static_cast<usize>(sy) * width + sx) * 4];
                    for (int c = 0; c < 4; ++c) sum[c] += s[c];
                }
            }
            const u64 n = static_cast<u64>(std::min(sy1, height) - sy0) * (std::min(sx1, width) - sx0);
            u8* d = &out.rgba[(static_cast<usize>(y + oy) * side + (x + ox)) * 4];
            for (int c = 0; c < 4; ++c) d[c] = static_cast<u8>(sum[c] / std::max<u64>(n, 1));
        }
    }
    return out;
}

namespace {

float decode_srgb(u8 v) {
    const float f = static_cast<float>(v) / 255.0f;
    return f <= 0.04045f ? f / 12.92f : std::pow((f + 0.055f) / 1.055f, 2.4f);
}

// A colour map's average colour (linear), from the file's own image or one beside it.
std::optional<Vec3> average_color(const std::filesystem::path& model, const geometry::ImportedImage& image) {
    std::vector<u8> bytes;
    std::string error;
    if (image.embedded >= 0) {
        if (!geometry::read_gltf_image(model, static_cast<u32>(image.embedded), bytes, error)) return std::nullopt;
    } else {
        std::optional<std::vector<u8>> read = read_file(model.parent_path() / path_from_utf8(image.path));
        if (!read) return std::nullopt;
        bytes = std::move(*read);
    }
    texture::Image decoded;
    if (!texture::decode_image(bytes, decoded, error) || decoded.rgba.empty()) return std::nullopt;
    // (Every 8th texel each way: plenty for an average.)
    double sum[3] = {0.0, 0.0, 0.0};
    usize n = 0;
    for (u32 y = 0; y < decoded.height; y += 8) {
        for (u32 x = 0; x < decoded.width; x += 8) {
            const u8* p = &decoded.rgba[(static_cast<usize>(y) * decoded.width + x) * 4];
            for (int c = 0; c < 3; ++c) sum[c] += decode_srgb(p[c]);
            ++n;
        }
    }
    if (n == 0) return std::nullopt;
    const double k = 1.0 / static_cast<double>(n);
    return Vec3{static_cast<float>(sum[0] * k), static_cast<float>(sum[1] * k), static_cast<float>(sum[2] * k)};
}

} // namespace

namespace {

geometry::ImportResult import_model(const std::filesystem::path& file) {
    return geometry::is_fbx_path(file) ? geometry::import_fbx_file(file) : geometry::import_gltf_file(file);
}

// The colour maps' averages read for a picture, each map once (a tree's branches share theirs), a few at most.
struct MapColors {
    std::unordered_map<std::string, std::optional<Vec3>> averages;
    bool missing = false; // one could not be read
};
constexpr usize k_max_maps = 8;

// Each triangle's colour: its material's base colour times its colour map's average, glass and other see-through
// shells left out (not a plant's with a colour map: its leaves, drawn cut out, as the editor does).
std::vector<Vec3> model_colors(const std::filesystem::path& file, const geometry::ImportResult& imported, MapColors& maps, bool plant) {
    std::vector<Vec3> material_colors;
    for (const geometry::ImportedMaterial& m : imported.materials) {
        Vec3 c = m.base_color;
        if (m.blended && !(plant && !m.base_color_image.empty())) {
            material_colors.push_back({-1.0f, 0.0f, 0.0f});
            continue;
        }
        if (!m.base_color_image.empty()) {
            const std::string map = m.base_color_image.embedded >= 0
                                        ? path_to_utf8(file) + "#" + std::to_string(m.base_color_image.embedded)
                                        : path_to_utf8((file.parent_path() / path_from_utf8(m.base_color_image.path)).lexically_normal());
            auto known = maps.averages.find(map);
            if (known == maps.averages.end() && maps.averages.size() < k_max_maps) {
                known = maps.averages.emplace(map, average_color(file, m.base_color_image)).first;
                maps.missing |= !known->second;
            }
            if (known != maps.averages.end() && known->second) c = {c.x * known->second->x, c.y * known->second->y, c.z * known->second->z};
        }
        material_colors.push_back(c);
    }
    std::vector<Vec3> colors;
    colors.reserve(imported.triangle_materials.size());
    for (const u16 m : imported.triangle_materials) {
        colors.push_back(m < material_colors.size() ? material_colors[m] : Vec3{0.8f, 0.8f, 0.8f});
    }
    return colors;
}

} // namespace

std::optional<Thumbnail> model_thumbnail(const std::filesystem::path& file, std::string& error) {
    const geometry::ImportResult imported = import_model(file);
    if (!imported.ok()) {
        error = imported.error;
        return std::nullopt;
    }
    MapColors maps;
    return draw_mesh_thumbnail(imported.mesh, model_colors(file, imported, maps, false), k_thumbnail_side);
}

namespace {

// Where a part's mesh file is, or none: beside the assembly or in a folder under it only, as the editor takes them.
std::optional<std::filesystem::path> part_file(const std::filesystem::path& assembly, const geometry::AssemblyFilePart& part) {
    const std::filesystem::path relative = path_from_utf8(part.mesh).lexically_normal();
    if (relative.empty() || relative.is_absolute() || relative.has_root_path() || *relative.begin() == "..") return std::nullopt;
    return assembly.parent_path() / relative;
}

} // namespace

u64 assembly_stamp(const std::filesystem::path& file) {
    u64 h = fnv1a("");
    const std::optional<std::vector<u8>> text = read_file(file);
    if (!text) return h;
    const geometry::AssemblyFileResult read =
        geometry::parse_assembly_file({reinterpret_cast<const char*>(text->data()), text->size()});
    std::string last;
    for (const geometry::AssemblyFilePart& part : read.file.parts) {
        const std::optional<std::filesystem::path> mesh = part.mesh == last ? std::nullopt : part_file(file, part);
        last = part.mesh;
        if (!mesh) continue;
        std::error_code e;
        const auto size = std::filesystem::file_size(*mesh, e);
        const auto time = std::filesystem::last_write_time(*mesh, e).time_since_epoch().count();
        h = fnv1a(part.mesh + "|" + (e ? std::string("none") : std::to_string(size) + ":" + std::to_string(time)), h);
    }
    return h;
}

std::optional<Thumbnail> assembly_thumbnail(const std::filesystem::path& file, std::string& error, const std::atomic<bool>* stop) {
    const std::optional<std::vector<u8>> text = read_file(file);
    if (!text) {
        error = "cannot be read";
        return std::nullopt;
    }
    const geometry::AssemblyFileResult read =
        geometry::parse_assembly_file({reinterpret_cast<const char*>(text->data()), text->size()});
    if (!read.error.empty()) {
        error = read.error;
        return std::nullopt;
    }
    // Each mesh file once, however many parts are of it; each part its own material's triangles of it.
    struct File {
        geometry::ImportResult imported;
        std::vector<Vec3> colors;
    };
    struct Part {
        const File* file = nullptr;
        std::optional<u16> only; // its material in the file (none: all of it)
        u64 triangles = 0;       // at each place
        u64 places = 0;
    };
    std::unordered_map<std::string, File> files; // (its values stay where they are)
    std::vector<Part> parts(read.file.parts.size());
    MapColors maps;
    u64 bytes = 0;
    for (usize i = 0; i < parts.size(); ++i) {
        const geometry::AssemblyFilePart& part = read.file.parts[i];
        const auto [it, fresh] = files.try_emplace(part.mesh);
        File& f = it->second;
        if (fresh) {
            const std::optional<std::filesystem::path> mesh = part_file(file, part);
            if (!mesh) {
                error = "part \"" + part.name + "\" (" + part.mesh + "): meshes must be beside the assembly file or in a folder under it";
                return std::nullopt;
            }
            if (stop != nullptr && stop->load()) {
                error = "stopped";
                return std::nullopt;
            }
            const auto count = [&bytes](const std::filesystem::path& f_) {
                std::error_code size_error;
                const u64 size = static_cast<u64>(std::filesystem::file_size(f_, size_error));
                if (!size_error) bytes += size;
            };
            count(*mesh);
            if (!geometry::is_fbx_path(*mesh)) {
                for (const std::filesystem::path& buffer : geometry::gltf_buffer_files(*mesh)) count(buffer);
            }
            if (bytes > k_max_part_bytes) {
                error = "its parts are too big for a picture";
                return std::nullopt;
            }
            f.imported = import_model(*mesh);
            if (!f.imported.ok()) {
                error = "part \"" + part.name + "\" (" + part.mesh + "): " + f.imported.error;
                return std::nullopt;
            }
            f.colors = model_colors(*mesh, f.imported, maps, true);
        }
        Part& p = parts[i];
        p.file = &f;
        p.triangles = f.imported.mesh.indices.size() / 3;
        const std::vector<geometry::ImportedMaterial>& materials = f.imported.materials;
        const auto own = std::find_if(materials.begin(), materials.end(), [&](const geometry::ImportedMaterial& m) { return m.name == part.material; });
        if (!part.material.empty() && own != materials.end()) {
            p.only = static_cast<u16>(own - materials.begin());
            p.triangles = own->triangles;
        }
    }
    // A picture this small shows no more for more of them: a part whose places pass its share is thinned (a trunk
    // placed once and big enough to pass it has triangles far smaller than a texel).
    for (const geometry::AssemblyPlacement& at : read.file.placements) ++parts[at.part].places;
    u64 triangles = 0;
    for (const Part& p : parts) triangles += p.triangles * p.places;
    if (triangles == 0) {
        error = "nothing is placed";
        return std::nullopt;
    }
    const u64 share = triangles <= k_max_drawn_triangles ? triangles : std::max<u64>(k_max_drawn_triangles / parts.size(), 1);
    std::vector<DrawnMesh> drawn;
    drawn.reserve(read.file.placements.size());
    for (const geometry::AssemblyPlacement& at : read.file.placements) {
        const Part& p = parts[at.part];
        const usize step = static_cast<usize>((p.triangles * p.places + share - 1) / share);
        drawn.push_back({&p.file->imported.mesh, &p.file->colors, &at, std::max<usize>(step, 1),
                         p.only ? &p.file->imported.triangle_materials : nullptr, p.only.value_or(0)});
    }
    Thumbnail out = draw_meshes(drawn, k_thumbnail_side, stop);
    if (stop != nullptr && stop->load()) {
        error = "stopped";
        return std::nullopt;
    }
    out.keep = !maps.missing;
    return out;
}

std::optional<Thumbnail> texture_thumbnail(const std::filesystem::path& file, std::string& error) {
    const std::optional<std::vector<u8>> bytes = read_file(file);
    if (!bytes) {
        error = "cannot be read";
        return std::nullopt;
    }
    texture::Image image;
    if (!texture::decode_image(*bytes, image, error)) return std::nullopt;
    return shrink_image(image.width, image.height, image.rgba, k_thumbnail_side);
}

std::optional<Thumbnail> sound_thumbnail(const std::filesystem::path& file, std::string& error) {
    const std::optional<std::vector<u8>> bytes = read_file(file);
    if (!bytes) {
        error = "cannot be read";
        return std::nullopt;
    }
    const std::optional<audio::Sound> sound = audio::decode_wav(*bytes);
    if (!sound) {
        error = "not a WAV file this reads";
        return std::nullopt;
    }
    return draw_waveform(sound->samples, k_thumbnail_side);
}

Thumbnail draw_waveform(std::span<const float> samples, u32 side) {
    Thumbnail out;
    out.side = side;
    out.rgba.assign(static_cast<usize>(side) * side * 4, 0);
    if (side < 8) return out;
    // Each column's lowest and highest sample (the wave's outline) and its loudness (RMS, the bright
    // core), scaled so the loudest peak reaches nine tenths of the way: a quiet sound still shows its shape.
    const u32 columns = side - side / 8; // (a margin each side)
    const u32 left = (side - columns) / 2;
    std::vector<float> low(columns, 0.0f), high(columns, 0.0f), rms(columns, 0.0f);
    float peak = 0.0f;
    const usize n = samples.size();
    for (u32 c = 0; c < columns && n > 0; ++c) {
        const usize a = n * c / columns;
        const usize b = std::max(a + 1, n * (c + 1) / columns);
        double sum = 0.0;
        for (usize i = a; i < b && i < n; ++i) {
            const float v = std::isfinite(samples[i]) ? std::clamp(samples[i], -1.0f, 1.0f) : 0.0f;
            low[c] = std::min(low[c], v);
            high[c] = std::max(high[c], v);
            sum += static_cast<double>(v) * v;
        }
        rms[c] = static_cast<float>(std::sqrt(sum / static_cast<double>(b - a)));
        peak = std::max({peak, -low[c], high[c]});
    }
    const float scale = peak > 1e-6f ? 0.9f / peak : 0.0f;
    const float mid = static_cast<float>(side) * 0.5f;
    const float half = static_cast<float>(side) * 0.5f - 1.0f;
    const auto put = [&](u32 x, u32 y, u8 alpha) {
        u8* d = &out.rgba[(static_cast<usize>(y) * side + x) * 4];
        d[0] = d[1] = d[2] = 255;
        d[3] = std::max(d[3], alpha);
    };
    for (u32 c = 0; c < columns; ++c) {
        const u32 x = left + c;
        // At least the middle row: silence draws a flat line, not nothing.
        const float top = mid - std::max(high[c] * scale * half, 0.5f);
        const float bottom = mid - std::min(low[c] * scale * half, -0.5f);
        const float core = std::max(rms[c] * scale * half, 0.5f);
        for (u32 y = static_cast<u32>(std::max(0.0f, std::floor(top))); y < side && static_cast<float>(y) < bottom; ++y) {
            const float centre = static_cast<float>(y) + 0.5f;
            put(x, y, std::abs(centre - mid) <= core ? 240 : 150);
        }
    }
    return out;
}

std::optional<Thumbnail> hdr_thumbnail(const std::filesystem::path& file, std::string& error) {
    const std::optional<std::vector<u8>> bytes = read_file(file);
    if (!bytes) {
        error = "cannot be read";
        return std::nullopt;
    }
    texture::HdrImage hdr;
    if (!texture::decode_hdr_image(*bytes, hdr, error)) return std::nullopt;
    const texture::Image shown = texture::tone_map_preview(hdr);
    return shrink_image(shown.width, shown.height, shown.rgba, k_thumbnail_side);
}

std::string thumbnail_file_name(u64 key) {
    char out[32];
    std::snprintf(out, sizeof out, "%016llx.thumb", static_cast<unsigned long long>(key));
    return out;
}

std::vector<u8> thumbnail_file(const Thumbnail& t) {
    std::vector<u8> out(8);
    std::memcpy(out.data(), &k_file_magic, 4);
    std::memcpy(out.data() + 4, &t.side, 4);
    out.insert(out.end(), t.rgba.begin(), t.rgba.end());
    return out;
}

std::optional<Thumbnail> read_thumbnail_file(std::span<const u8> bytes) {
    if (bytes.size() < 8) return std::nullopt;
    u32 magic = 0, side = 0;
    std::memcpy(&magic, bytes.data(), 4);
    std::memcpy(&side, bytes.data() + 4, 4);
    if (magic != k_file_magic || side == 0 || side > 1024 || bytes.size() != 8 + static_cast<usize>(side) * side * 4) return std::nullopt;
    Thumbnail t;
    t.side = side;
    t.rgba.assign(bytes.begin() + 8, bytes.end());
    return t;
}

u64 Thumbnails::key(const std::filesystem::path& root, const AssetEntry& entry) {
    u64 h = fnv1a(path_to_utf8(root));
    h = fnv1a("|" + entry.path, h);
    h = fnv1a("|" + std::to_string(entry.bytes) + ":" + std::to_string(entry.modified), h);
    if (entry.picture != AssetPicture::none) {
        // Its own picture: a new one (or another kind of one) is a new thumbnail.
        h = fnv1a("|picture" + std::to_string(static_cast<int>(entry.picture)) + ":" + std::to_string(entry.picture_modified), h);
    }
    return h != 0 ? h : 1; // (0 marks a free slot)
}

Thumbnails::Thumbnails(rhi::Device* device, std::filesystem::path cache)
    : m_device(device), m_cache(std::move(cache)), m_jobs(std::make_unique<JobSystem>(1)) {
    (void)add_maker("model", model_thumbnail);
    (void)add_maker("texture", texture_thumbnail);
    (void)add_maker("hdr", hdr_thumbnail);
    (void)add_maker("sound", sound_thumbnail);
    (void)add_maker("assembly", [this](const std::filesystem::path& file, std::string& error) { return assembly_thumbnail(file, error, &m_stop); });
    m_slots.assign(static_cast<usize>(k_pages) * k_slots_per_page, 0);
    if (!m_cache.empty()) {
        // The disk cache cut back to 3/4 of its most, oldest first (on the worker).
        m_jobs->submit(m_group, [cache = m_cache] {
            (void)defer_this_thread();
            std::error_code error;
            std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
            u64 total = 0;
            for (std::filesystem::directory_iterator it(cache, error), end; !error && it != end; it.increment(error)) {
                std::error_code e;
                if (it->path().extension() != ".thumb") continue;
                const u64 bytes = static_cast<u64>(it->file_size(e));
                if (e) continue;
                total += bytes;
                files.emplace_back(it->last_write_time(e), it->path());
            }
            if (total <= k_cache_bytes) return;
            std::sort(files.begin(), files.end());
            for (const auto& [when, file] : files) {
                if (total <= k_cache_bytes / 4 * 3) break;
                std::error_code e;
                const u64 bytes = static_cast<u64>(std::filesystem::file_size(file, e));
                if (!e && std::filesystem::remove(file, e)) total -= bytes;
            }
        });
    }
}

Thumbnails::~Thumbnails() {
    m_stop.store(true);
    m_jobs->wait(m_group);
    if (m_device != nullptr) {
        for (const rhi::TextureHandle page : m_pages) m_device->destroy(page);
    }
}

bool Thumbnails::add_maker(const std::string& type, Maker maker) {
    if (m_asked || m_makers.contains(type) || !maker) return false;
    m_makers.emplace(type, std::move(maker));
    return true;
}

ThumbnailRef Thumbnails::get(const std::filesystem::path& root, const AssetEntry& entry, const std::string& type) {
    const bool own = entry.picture != AssetPicture::none; // (its own picture, whatever its kind)
    if (!own && (!m_makers.contains(type) || entry.bytes > k_max_file_bytes)) return {};
    m_asked = true;
    const u64 k = key(root, entry);
    auto [it, fresh] = m_entries.try_emplace(k);
    Entry& e = it->second;
    e.used = m_frame;
    bool ask = fresh;
    // One that failed is tried again now and then while it is looked at: its files may still have been arriving.
    if (e.state == State::failed && e.tries < k_tries && e.failed + k_retry_frames <= m_frame) {
        e.state = State::wanted;
        ask = true;
    }
    if (ask) {
        {
            const std::lock_guard lock(m_mutex);
            const bool maker_may = m_makers.contains(type) && entry.bytes <= k_max_file_bytes; // (the fallback too)
            m_wanted.push_back({k, root / path_from_utf8(entry.path), maker_may ? type : std::string(),
                                own ? asset_picture_file(root, entry) : std::filesystem::path{}});
            if (m_wanted.size() > k_max_wanted) {
                // The oldest asked for (scrolled past long ago) are forgotten: asked again when seen again.
                m_entries.erase(m_wanted.front().key);
                m_wanted.pop_front();
            }
        }
        if (!m_working.exchange(true)) m_jobs->submit(m_group, [this] { work(); });
    }
    if (e.state != State::uploaded) return {};
    const u32 page = e.slot / k_slots_per_page, row = e.slot % k_slots_per_page;
    return {rhi::ui_texture_id(m_pages[page]), static_cast<float>(row) / static_cast<float>(k_slots_per_page),
            static_cast<float>(row + 1) / static_cast<float>(k_slots_per_page)};
}

void Thumbnails::work() {
    (void)defer_this_thread(); // (behind the frame's threads and streaming: nobody waits for a picture)
    for (;;) {
        Job job;
        {
            const std::lock_guard lock(m_mutex);
            if (m_wanted.empty() || m_stop.load()) {
                m_working.store(false);
                return;
            }
            job = std::move(m_wanted.back()); // the newest asked: what is in sight now
            m_wanted.pop_back();
        }
        Done done{job.key, std::nullopt};
        try {
            const std::filesystem::path cached = m_cache.empty() ? std::filesystem::path{} : m_cache / thumbnail_file_name(job.type == "assembly" ? job.key ^ assembly_stamp(job.file) : job.key);
            if (!cached.empty()) {
                if (const std::optional<std::vector<u8>> bytes = read_file(cached)) {
                    done.picture = read_thumbnail_file(*bytes);
                    if (done.picture && done.picture->side != k_thumbnail_side) done.picture.reset();
                    if (done.picture) m_from_disk.fetch_add(1);
                }
            }
            if (!done.picture) {
                std::string error;
                // Its own picture; one that cannot be read leaves the picture drawn from it, if there is one.
                if (!job.picture.empty()) done.picture = texture_thumbnail(job.picture, error);
                const auto maker = m_makers.find(job.type);
                if (!done.picture && maker != m_makers.end()) done.picture = maker->second(job.file, error);
                if (done.picture && done.picture->side != k_thumbnail_side) done.picture.reset();
                if (done.picture) {
                    m_made.fetch_add(1);
                    if (!cached.empty() && done.picture->keep) {
                        std::error_code dir_error;
                        std::filesystem::create_directories(m_cache, dir_error);
                        // Written beside, then renamed: a picture half written is never read back.
                        const std::filesystem::path part = cached.string() + ".part";
                        const std::vector<u8> bytes = thumbnail_file(*done.picture);
                        {
                            std::ofstream out(part, std::ios::binary);
                            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                        }
                        std::error_code rename_error;
                        std::filesystem::rename(part, cached, rename_error);
                    }
                }
            }
        } catch (const std::exception&) {
            done.picture.reset(); // (no picture: the badge stays)
        }
        const std::lock_guard lock(m_mutex);
        m_done.push_back(std::move(done));
    }
}

void Thumbnails::take_done() {
    std::vector<Done> done;
    {
        const std::lock_guard lock(m_mutex);
        done.swap(m_done);
    }
    for (Done& d : done) {
        const auto it = m_entries.find(d.key);
        if (it == m_entries.end()) continue; // forgotten meanwhile
        if (!d.picture) {
            it->second.state = State::failed;
            it->second.failed = m_frame;
            ++it->second.tries;
            continue;
        }
        it->second.picture = std::move(*d.picture);
        it->second.state = State::ready;
        m_ready.push_back(d.key);
    }
    forget_stale();
}

std::optional<u32> Thumbnails::free_slot() {
    for (u32 s = 0; s < m_slots.size(); ++s) {
        if (m_slots[s] == 0) return s;
    }
    // None free: the least lately drawn's (never one drawn this frame or the last).
    u64 oldest_used = ~u64{0};
    std::optional<u32> oldest;
    for (u32 s = 0; s < m_slots.size(); ++s) {
        const auto it = m_entries.find(m_slots[s]);
        if (it == m_entries.end()) { // (its entry gone: the slot is free)
            m_slots[s] = 0;
            --m_resident;
            return s;
        }
        if (it->second.used + 1 < m_frame && it->second.used < oldest_used) {
            oldest_used = it->second.used;
            oldest = s;
        }
    }
    if (oldest) {
        m_entries.erase(m_slots[*oldest]); // asked again when seen again: read back from disk
        m_slots[*oldest] = 0;
        --m_resident;
    }
    return oldest;
}

void Thumbnails::forget_stale() {
    // Pictures that failed, and versions of files long out of sight, are not kept forever.
    if (m_entries.size() < 4 * m_slots.size() + k_max_wanted) return;
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        const bool stale = (it->second.state == State::failed || it->second.state == State::ready) && it->second.used + 600 < m_frame;
        if (stale) {
            std::erase(m_ready, it->first);
            it = m_entries.erase(it);
        } else {
            ++it;
        }
    }
}

void Thumbnails::upload() {
    take_done();
    if (m_device == nullptr || m_uploaded_frame == m_frame) return; // (once a frame: a screenshot's pass writes nothing)
    m_uploaded_frame = m_frame;
    usize written = 0;
    while (!m_ready.empty() && written < k_uploads_a_frame) {
        const u64 k = m_ready.front();
        const auto it = m_entries.find(k);
        if (it == m_entries.end() || it->second.state != State::ready) {
            m_ready.pop_front();
            continue;
        }
        const std::optional<u32> slot = free_slot();
        if (!slot) break; // every slot is in sight: the rest wait
        const u32 page = *slot / k_slots_per_page, row = *slot % k_slots_per_page;
        while (m_pages.size() <= page) {
            // A page made the first time it is needed (no texels: nothing waits), kept until the end.
            rhi::TextureDesc desc;
            desc.width = k_thumbnail_side;
            desc.height = k_thumbnail_side * k_slots_per_page;
            desc.format = rhi::Format::rgba8_unorm; // (as the UI draws: its bytes shown as they are, sRGB-encoded)
            desc.usage = rhi::TextureUsage::sampled;
            desc.name = "asset pictures";
            m_pages.push_back(m_device->create_texture(desc));
        }
        Entry& e = it->second;
        if (!m_pages[page].valid() ||
            !m_device->write_texture(m_pages[page], 0, row * k_thumbnail_side, e.picture.rgba)) {
            if (!m_upload_failed) log_warning("editor", "asset pictures could not be written to the GPU");
            m_upload_failed = true;
            break; // (kept ready: tried again next frame)
        }
        m_ready.pop_front();
        m_slots[*slot] = k;
        e.slot = *slot;
        e.picture = {};
        e.state = State::uploaded;
        ++m_resident;
        ++written;
    }
}

void Thumbnails::after_draw(rhi::CommandList& cmd) {
    // Drawing moved them to shader_read; write_texture takes a page in its common state (next frame).
    for (const rhi::TextureHandle page : m_pages) {
        if (page.valid()) cmd.barrier(page, rhi::ResourceState::common);
    }
}

void Thumbnails::finish() {
    m_jobs->wait(m_group);
    take_done();
}

const Thumbnail* Thumbnails::picture(const std::filesystem::path& root, const AssetEntry& entry) const {
    const auto it = m_entries.find(key(root, entry));
    return it != m_entries.end() && it->second.state == State::ready ? &it->second.picture : nullptr;
}

} // namespace giant::editor
