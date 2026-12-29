// Little pictures of assets for the asset browser's tiles (editor UI plan,
// piece 4). Each kind of asset that has a way to draw one (a "maker": models
// are drawn by a small software rasteriser, three-quarter view, lit; textures
// are shrunk) gets a 128-texel picture, made on a worker of the thumbnails'
// own, kept on disk (giant_cache/thumbnails, one file per asset and version
// of it: its path, size and time) so the next session reads it straight
// back, and written into a sheet of GPU pages a few a frame inside the frame
// (no texture made or freed while browsing, no waits: rule 9). Only pictures
// asked for (tiles in sight) are made, the newest asked first, on a thread
// behind the engine's others; at most 512 stay on the GPU, the least lately
// drawn giving its place first.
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
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::editor {

constexpr u32 k_thumbnail_side = 128;

struct Thumbnail {
    u32 side = 0;
    std::vector<u8> rgba; // side * side * 4, rows top to bottom, straight alpha (0 where nothing is)
    bool keep = true;     // false: not all of it could be read, so it is made anew the next session
};

// Draws triangles (one colour each, linear RGB 0..1; empty: grey; a negative
// red: left out, as glass is) seen from the front, right and above, its
// outline fitted to the picture, lit by a key light and the sky. `side`
// texels a side (drawn at twice that and averaged down).
Thumbnail draw_mesh_thumbnail(const geometry::TriangleMesh& mesh, const std::vector<Vec3>& triangle_colors, u32 side);
// A picture shrunk to fit `side` (its shape kept, centred).
Thumbnail shrink_image(u32 width, u32 height, const std::vector<u8>& rgba, u32 side);

// The makers for models (.glb, .gltf, .fbx), images (and DDS), high dynamic range images (.hdr, .exr:
// tone mapped as texture::tone_map_preview) and sounds (.wav: its wave). Empty: could not be read (the
// reason in `error`). An asset's own picture (asset_index.h) is read as an image, whatever its kind.
std::optional<Thumbnail> model_thumbnail(const std::filesystem::path& file, std::string& error);
std::optional<Thumbnail> texture_thumbnail(const std::filesystem::path& file, std::string& error);
std::optional<Thumbnail> hdr_thumbnail(const std::filesystem::path& file, std::string& error);
std::optional<Thumbnail> sound_thumbnail(const std::filesystem::path& file, std::string& error);
// A sound's wave, `side` texels a side, white on clear: each column's lowest to highest sample, its
// loudness (RMS) brighter in the middle, scaled so the loudest peak reaches nine tenths of the way.
Thumbnail draw_waveform(std::span<const float> samples, u32 side);
// ... and for trees and plants in parts (.assembly): every part where it is placed, of its own material.
// (`stop`: given up when it turns true.)
std::optional<Thumbnail> assembly_thumbnail(const std::filesystem::path& file, std::string& error, const std::atomic<bool>* stop = nullptr);
// Another number once one of its parts' files is another (their sizes and times).
u64 assembly_stamp(const std::filesystem::path& file);

// The thumbnail file's name for one version of an asset (Thumbnails::key).
std::string thumbnail_file_name(u64 key);
// The cache file's bytes and back (a small header, then the texels).
std::vector<u8> thumbnail_file(const Thumbnail& t);
std::optional<Thumbnail> read_thumbnail_file(std::span<const u8> bytes);

// Where a picture is on the GPU: a page of the sheet and its rows there (ImGui::Image with uv (0, v0) to (1, v1)).
struct ThumbnailRef {
    rhi::TextureId texture = 0; // 0: none (yet)
    float v0 = 0.0f;
    float v1 = 0.0f;
};

class Thumbnails {
public:
    using Maker = std::function<std::optional<Thumbnail>(const std::filesystem::path& file, std::string& error)>;
    // The GPU sheet: pages one picture wide and k_slots_per_page tall, made once as needed (no texture
    // made or freed while browsing); a picture is written into a free slot, or the least lately drawn one's.
    static constexpr u32 k_slots_per_page = 128;                    // 128 x 16384 texels: 8 MB a page
    static constexpr u32 k_pages = 4;                               // 512 pictures on the GPU, 32 MB
    static constexpr usize k_uploads_a_frame = 8;                   // 512 KB a frame at most
    static constexpr usize k_max_wanted = 256;                      // asked for, not yet made (the oldest asked are dropped)
    static constexpr u64 k_max_file_bytes = 64ull * 1024ull * 1024ull; // bigger files get no picture
    static constexpr u64 k_cache_bytes = 256ull * 1024ull * 1024ull;   // the disk cache is cut back to 3/4 past this

    static constexpr u32 k_tries = 3;                               // one that cannot be read is tried so often ...
    static constexpr u64 k_retry_frames = 900;                      // ... this many frames apart, while in sight

    // `device` null: pictures are made and cached, never uploaded (tests). `cache` empty: none on disk.
    Thumbnails(rhi::Device* device, std::filesystem::path cache);
    ~Thumbnails();
    Thumbnails(const Thumbnails&) = delete;
    Thumbnails& operator=(const Thumbnails&) = delete;

    // A kind's maker (by AssetType::name). False when the kind has one, or once a picture was asked for.
    bool add_maker(const std::string& type, Maker maker);
    bool has_maker(const std::string& type) const { return m_makers.contains(type); }

    // Main thread, once a frame before the UI is built.
    void new_frame() { ++m_frame; }
    // Main thread: the asset's picture (none while it is being made, or none can be), asking for it if it
    // was not. `root` is the folder its path is from.
    ThumbnailRef get(const std::filesystem::path& root, const AssetEntry& entry, const std::string& type);
    // Main thread, inside the frame before the UI is drawn (once a frame: later calls do nothing): writes
    // finished pictures into the sheet, a few a frame.
    void upload();
    // Right after the UI is drawn: the sheet back to the state upload writes it in.
    void after_draw(rhi::CommandList& cmd);
    // Blocks until nothing is being made (tests), then takes the finished pictures in.
    void finish();

    // For tests and the Engine panel.
    usize resident() const { return m_resident; }
    usize made() const { return m_made.load(); }
    usize from_disk() const { return m_from_disk.load(); }
    // The finished picture's texels, if it is waiting for a slot or there is no device (tests).
    const Thumbnail* picture(const std::filesystem::path& root, const AssetEntry& entry) const;
    // Its key: the asset's folder, path, size and time.
    static u64 key(const std::filesystem::path& root, const AssetEntry& entry);

private:
    enum class State { wanted, ready, uploaded, failed };
    struct Entry {
        State state = State::wanted;
        Thumbnail picture; // ready: until written into the sheet
        u32 slot = 0;      // uploaded: its slot (page * k_slots_per_page + row)
        u64 used = 0;      // the frame it was last asked for
        u64 failed = 0;    // the frame it last failed in
        u32 tries = 0;     // how often it failed
    };
    struct Job {
        u64 key = 0;
        std::filesystem::path file;
        std::string type;
        std::filesystem::path picture; // its own picture (empty: none)
    };
    struct Done {
        u64 key = 0;
        std::optional<Thumbnail> picture;
    };
    void work();
    void take_done();
    std::optional<u32> free_slot();
    void forget_stale();

    rhi::Device* m_device;
    std::filesystem::path m_cache;
    std::unordered_map<std::string, Maker> m_makers;
    std::unordered_map<u64, Entry> m_entries;
    std::deque<u64> m_ready; // keys ready to write, oldest first
    std::vector<rhi::TextureHandle> m_pages;
    std::vector<u64> m_slots; // each slot's entry key (0: free)
    u64 m_frame = 1;
    u64 m_uploaded_frame = 0;
    usize m_resident = 0;
    bool m_asked = false; // makers are fixed from the first get (the worker reads them)
    bool m_upload_failed = false; // logged once

    std::mutex m_mutex;       // guards m_wanted, m_done
    std::deque<Job> m_wanted; // the newest at the back: made first
    std::vector<Done> m_done;
    std::atomic<bool> m_working{false};
    std::atomic<bool> m_stop{false};
    std::atomic<usize> m_made{0};
    std::atomic<usize> m_from_disk{0};
    WaitGroup m_group;
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first, finishing what is queued
};

} // namespace giant::editor
