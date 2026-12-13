#include "asset_thumbnails.h"

#include "giant/core/log.h"
#include "giant/core/text.h"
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
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    return std::vector<u8>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

} // namespace

Thumbnail draw_mesh_thumbnail(const geometry::TriangleMesh& mesh, const std::vector<Vec3>& triangle_colors, u32 side) {
    const u32 big = side * 2; // drawn at twice the size, averaged down: smooth edges
    Thumbnail out;
    out.side = side;
    out.rgba.assign(static_cast<usize>(side) * side * 4, 0);
    if (mesh.vertices.empty() || mesh.indices.size() < 3 || side == 0) return out;

    // Fit a ball round it: the camera looks at its middle from the front, right and above.
    Vec3 lo = mesh.vertices[0].position, hi = lo;
    for (const geometry::Vertex& v : mesh.vertices) {
        lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y), std::min(lo.z, v.position.z)};
        hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y), std::max(hi.z, v.position.z)};
    }
    const Vec3 middle = (lo + hi) * 0.5f;
    const float radius = std::max(length(hi - lo) * 0.5f, 1e-6f);
    const Vec3 forward = normalize_or_zero(Vec3{-0.62f, -0.42f, -0.66f}); // where the camera looks
    const Vec3 right = normalize_or_zero(cross(forward, Vec3{0.0f, 1.0f, 0.0f}));
    const Vec3 up = cross(right, forward);
    const Vec3 light = normalize_or_zero(Vec3{0.45f, 0.8f, 0.4f});
    const float scale = static_cast<float>(big) * 0.5f / (radius * 1.02f);

    // Each corner on the picture (orthographic): x right, y down, depth along the view.
    struct Projected {
        float x, y, depth;
    };
    std::vector<Projected> points(mesh.vertices.size());
    for (usize i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3 p = mesh.vertices[i].position - middle;
        points[i] = {static_cast<float>(big) * 0.5f + dot(p, right) * scale, static_cast<float>(big) * 0.5f - dot(p, up) * scale,
                     dot(p, forward)};
    }
    std::vector<float> depth(static_cast<usize>(big) * big, 1e30f);
    std::vector<Vec3> color(static_cast<usize>(big) * big);
    const usize triangles = mesh.indices.size() / 3;
    for (usize t = 0; t < triangles; ++t) {
        const u32 ia = mesh.indices[t * 3], ib = mesh.indices[t * 3 + 1], ic = mesh.indices[t * 3 + 2];
        if (ia >= points.size() || ib >= points.size() || ic >= points.size()) continue;
        const Projected a = points[ia], b = points[ib], c = points[ic];
        const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (std::abs(area) < 1e-12f) continue;
        // Its face, lit from both sides (a model's inside shows through gaps).
        const Vec3 pa = mesh.vertices[ia].position, pb = mesh.vertices[ib].position, pc = mesh.vertices[ic].position;
        Vec3 n = normalize_or_zero(cross(pb - pa, pc - pa));
        if (dot(n, forward) > 0.0f) n = -n;
        const Vec3 base = t < triangle_colors.size() ? triangle_colors[t] : Vec3{0.62f, 0.62f, 0.62f};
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

std::optional<Thumbnail> model_thumbnail(const std::filesystem::path& file, std::string& error) {
    const std::string ext = ascii_lower(path_to_utf8(file.extension()));
    const geometry::ImportResult imported = ext == ".fbx" ? geometry::import_fbx_file(file) : geometry::import_gltf_file(file);
    if (!imported.ok()) {
        error = imported.error;
        return std::nullopt;
    }
    // Each triangle its material's colour (as written: the base colour factor, linear).
    std::vector<Vec3> colors;
    colors.reserve(imported.triangle_materials.size());
    for (const u16 m : imported.triangle_materials) {
        colors.push_back(m < imported.materials.size() ? imported.materials[m].base_color : Vec3{0.8f, 0.8f, 0.8f});
    }
    return draw_mesh_thumbnail(imported.mesh, colors, k_thumbnail_side);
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

std::string thumbnail_file_name(const AssetEntry& entry) {
    u64 h = fnv1a(entry.path);
    h = fnv1a(std::to_string(entry.bytes) + ":" + std::to_string(entry.modified), h);
    char out[32];
    std::snprintf(out, sizeof out, "%016llx.thumb", static_cast<unsigned long long>(h));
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

Thumbnails::Thumbnails(rhi::Device* device, std::filesystem::path cache)
    : m_device(device), m_cache(std::move(cache)), m_jobs(std::make_unique<JobSystem>(1)) {
    (void)add_maker("model", model_thumbnail);
    (void)add_maker("texture", texture_thumbnail);
}

Thumbnails::~Thumbnails() {
    m_stop.store(true);
    m_jobs->wait(m_group);
    if (m_device != nullptr) {
        for (auto& [key, e] : m_entries) {
            if (e.texture.valid()) m_device->destroy(e.texture);
        }
    }
}

bool Thumbnails::add_maker(const std::string& type, Maker maker) {
    if (m_asked || m_makers.contains(type) || !maker) return false;
    m_makers.emplace(type, std::move(maker));
    return true;
}

rhi::TextureId Thumbnails::get(const std::filesystem::path& root, const AssetEntry& entry, const std::string& type) {
    const auto maker = m_makers.find(type);
    if (maker == m_makers.end() || entry.bytes > k_max_file_bytes) return 0;
    m_asked = true;
    const std::string key = thumbnail_file_name(entry);
    auto [it, fresh] = m_entries.try_emplace(key);
    Entry& e = it->second;
    e.used = m_frame;
    if (fresh) {
        const std::lock_guard lock(m_mutex);
        m_wanted.push_back({key, root / path_from_utf8(entry.path), type});
        if (m_wanted.size() > k_max_wanted) {
            // The oldest asked for (scrolled past long ago) are forgotten: asked again when seen again.
            m_entries.erase(m_wanted.front().key);
            m_wanted.pop_front();
        }
    }
    if (fresh && !m_working.exchange(true)) {
        m_jobs->submit(m_group, [this] { work(); });
    }
    return e.state == State::uploaded ? rhi::ui_texture_id(e.texture) : 0;
}

void Thumbnails::work() {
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
            const std::filesystem::path cached = m_cache.empty() ? std::filesystem::path{} : m_cache / job.key;
            if (!cached.empty()) {
                if (const std::optional<std::vector<u8>> bytes = read_file(cached)) {
                    done.picture = read_thumbnail_file(*bytes);
                    if (done.picture) m_from_disk.fetch_add(1);
                }
            }
            if (!done.picture) {
                std::string error;
                done.picture = m_makers.at(job.type)(job.file, error);
                if (done.picture) {
                    m_made.fetch_add(1);
                    if (!cached.empty()) {
                        std::error_code dir_error;
                        std::filesystem::create_directories(m_cache, dir_error);
                        const std::vector<u8> bytes = thumbnail_file(*done.picture);
                        std::ofstream(cached, std::ios::binary)
                            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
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

void Thumbnails::take_done(usize limit) {
    std::vector<Done> done;
    {
        const std::lock_guard lock(m_mutex);
        done = std::move(m_done);
        m_done.clear();
    }
    for (Done& d : done) {
        const auto it = m_entries.find(d.key);
        if (it == m_entries.end()) continue; // forgotten meanwhile
        if (!d.picture) {
            it->second.state = State::failed;
            continue;
        }
        it->second.picture = std::move(*d.picture);
        it->second.state = State::ready;
        m_ready.push_back(d.key);
    }
    // To the GPU, the oldest finished first, a few a frame.
    usize uploaded = 0;
    while (!m_ready.empty() && uploaded < limit) {
        const std::string key = m_ready.front();
        m_ready.erase(m_ready.begin());
        const auto it = m_entries.find(key);
        if (it == m_entries.end() || it->second.state != State::ready) continue;
        Entry& e = it->second;
        if (m_device == nullptr) continue; // (kept as texels: tests)
        rhi::TextureDesc desc;
        desc.width = e.picture.side;
        desc.height = e.picture.side;
        desc.format = rhi::Format::rgba8_unorm; // (as the UI draws: its bytes shown as they are, sRGB-encoded)
        desc.usage = rhi::TextureUsage::sampled;
        desc.name = "thumbnail";
        e.texture = m_device->create_texture(desc, e.picture.rgba); // (inside the frame: recorded, not waited for)
        if (!e.texture.valid()) {
            e.state = State::failed;
            continue;
        }
        e.picture = {};
        e.state = State::uploaded;
        ++m_resident;
        ++uploaded;
    }
    // Past the most kept: the least lately drawn go (none drawn this frame or the last).
    if (m_resident > k_max_resident) {
        std::vector<std::pair<u64, std::string>> by_use;
        for (const auto& [key, e] : m_entries) {
            if (e.state == State::uploaded && e.used + 1 < m_frame) by_use.emplace_back(e.used, key);
        }
        std::sort(by_use.begin(), by_use.end());
        for (usize i = 0; i < by_use.size() && m_resident > k_max_resident; ++i) {
            const auto it = m_entries.find(by_use[i].second);
            m_device->destroy(it->second.texture); // (kept until the GPU is done with it)
            m_entries.erase(it);                   // asked again when seen again: read back from disk
            --m_resident;
        }
    }
}

void Thumbnails::upload() {
    take_done(k_uploads_a_frame);
    ++m_frame;
}

void Thumbnails::finish() {
    m_jobs->wait(m_group);
    take_done(~usize{0});
}

const Thumbnail* Thumbnails::picture(const AssetEntry& entry) const {
    const auto it = m_entries.find(thumbnail_file_name(entry));
    return it != m_entries.end() && it->second.state == State::ready ? &it->second.picture : nullptr;
}

} // namespace giant::editor
