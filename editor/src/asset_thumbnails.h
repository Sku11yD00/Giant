// Little pictures of assets for the asset browser's tiles (editor UI plan,
// piece 4). Each kind of asset that has a way to draw one (a "maker": models
// are drawn by a small software rasteriser, three-quarter view, lit; textures
// are shrunk) gets a 128-texel picture, made on a worker of the thumbnails'
// own, kept on disk (giant_cache/thumbnails, one file per asset and version
// of it: its path, size and time) so the next session reads it straight
// back, and handed to the GPU a few a frame inside the frame (no waits, rule
// 9). Only pictures asked for (tiles in sight) are made, the newest asked
// first; at most k_max_resident stay on the GPU, the least lately drawn
// leaving first.
//
// A new kind's picture is one add_maker (by the kind's name); the browser
// draws a badge for kinds with none, and while one is being made.
#pragma once

#include "asset_index.h"

#include "giant/core/jobs.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"
#include "giant/rhi/rhi.h"

#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::editor {

constexpr u32 k_thumbnail_side = 128;

struct Thumbnail {
    u32 side = 0;
    std::vector<u8> rgba; // side * side * 4, rows top to bottom, straight alpha (0 where nothing is)
};

// Draws triangles (one colour each, linear RGB 0..1; empty: grey) seen from
// the front, right and above, fitted to the picture, lit by a key light and
// the sky. `side` texels a side (drawn at twice that and averaged down).
Thumbnail draw_mesh_thumbnail(const geometry::TriangleMesh& mesh, const std::vector<Vec3>& triangle_colors, u32 side);
// A picture shrunk to fit `side` (its shape kept, centred).
Thumbnail shrink_image(u32 width, u32 height, const std::vector<u8>& rgba, u32 side);

// The makers for models (.glb, .gltf, .fbx) and images. Empty: could not be read (the reason in `error`).
std::optional<Thumbnail> model_thumbnail(const std::filesystem::path& file, std::string& error);
std::optional<Thumbnail> texture_thumbnail(const std::filesystem::path& file, std::string& error);

// The thumbnail file's name for one version of an asset.
std::string thumbnail_file_name(const AssetEntry& entry);
// The cache file's bytes and back (a small header, then the texels).
std::vector<u8> thumbnail_file(const Thumbnail& t);
std::optional<Thumbnail> read_thumbnail_file(std::span<const u8> bytes);

class Thumbnails {
public:
    using Maker = std::function<std::optional<Thumbnail>(const std::filesystem::path& file, std::string& error)>;
    static constexpr usize k_max_resident = 512;   // on the GPU at once (32 MB)
    static constexpr usize k_uploads_a_frame = 8;  // 512 KB a frame at most
    static constexpr usize k_max_wanted = 256;     // asked for, not yet made (the oldest asked are dropped)
    static constexpr u64 k_max_file_bytes = 512ull * 1024ull * 1024ull; // bigger files get no picture

    // `device` null: pictures are made and cached, never uploaded (tests). `cache` empty: none on disk.
    Thumbnails(rhi::Device* device, std::filesystem::path cache);
    ~Thumbnails();
    Thumbnails(const Thumbnails&) = delete;
    Thumbnails& operator=(const Thumbnails&) = delete;

    // A kind's maker (by AssetType::name). False when the kind has one, or once a picture was asked for.
    bool add_maker(const std::string& type, Maker maker);
    bool has_maker(const std::string& type) const { return m_makers.contains(type); }

    // Main thread: the asset's picture for ImGui::Image (0 while there is
    // none yet, or none can be made), asking for it if it was not.
    // `root` is the folder its path is from.
    rhi::TextureId get(const std::filesystem::path& root, const AssetEntry& entry, const std::string& type);
    // Main thread, inside the frame before the UI is drawn: makes GPU textures of finished pictures
    // (a few a frame) and lets the least lately drawn go past k_max_resident.
    void upload();
    // Blocks until nothing is being made (tests), then takes the finished pictures (as upload does, uncapped).
    void finish();

    // For tests and the Engine panel.
    usize resident() const { return m_resident; }
    usize made() const { return m_made.load(); }
    usize from_disk() const { return m_from_disk.load(); }
    // The finished picture's texels, if it is had (tests).
    const Thumbnail* picture(const AssetEntry& entry) const;

private:
    enum class State { wanted, ready, uploaded, failed };
    struct Entry {
        State state = State::wanted;
        Thumbnail picture;                      // ready: until uploaded (kept without a device)
        rhi::TextureHandle texture;
        u64 used = 0;                           // the frame it was last asked for
    };
    struct Job {
        std::string key;
        std::filesystem::path file;
        std::string type;
    };
    struct Done {
        std::string key;
        std::optional<Thumbnail> picture;
    };
    void work();
    void take_done(usize limit);

    rhi::Device* m_device;
    std::filesystem::path m_cache;
    std::unordered_map<std::string, Maker> m_makers;
    std::unordered_map<std::string, Entry> m_entries; // by thumbnail_file_name
    std::vector<std::string> m_ready;                  // keys ready to upload, oldest first
    u64 m_frame = 0;
    usize m_resident = 0;
    bool m_asked = false; // makers are fixed from the first get (the worker reads them)

    std::mutex m_mutex;          // guards m_wanted, m_done
    std::deque<Job> m_wanted;    // the newest at the back: made first
    std::vector<Done> m_done;
    std::atomic<bool> m_working{false};
    std::atomic<bool> m_stop{false};
    std::atomic<usize> m_made{0};
    std::atomic<usize> m_from_disk{0};
    WaitGroup m_group;
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first, finishing what is queued
};

} // namespace giant::editor
