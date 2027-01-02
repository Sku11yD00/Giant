// Material textures, by image file. Materials name image files
// (world::MaterialMaps); the library cooks each (giant/texture: mips, block
// compression) on its own worker threads the first time a material asks for
// it, keeps the result in a disk cache of .gtex files so the next session
// loads it straight back, and hands it to the renderer a few at a time
// (update(), once a frame, under a byte budget) so a scene full of new
// textures does not stall a frame. Textures no drawn material has used for
// a while leave the GPU (asked for again, they come back from the cache).
//
// Streamed (photoreal part 3b-2): a texture goes to the GPU from its
// tail (sides up to tail_size), and its finer levels follow where drawn
// pixels want them (the renderer's feedback), read from its .gtex on a
// worker and uploaded by the renderer a row of blocks at a time; levels no
// longer wanted are dropped after a while, at once when the textures pass
// gpu_budget_bytes (still over: the biggest lose their finest level even if
// wanted), finer requests then waiting until they fit. Without a cache, a
// streamed texture's levels stay in memory to stream from.
//
// Until a texture is ready its materials draw their plain values (a
// cut-out nothing: clear_until_ready). Like meshes, textures are assets, not scene changes: not undoable.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "giant/texture/texture.h"
#include "giant/world/scene.h"

#include <array>
#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

class LiveReport;

class TextureLibrary {
public:
    // What a file is to a material, which decides how it is cooked.
    enum class Slot : u8 {
        base_color,      // sRGB colour, BC7
        normal,          // tangent-space normal map, BC5
        roughness_metal, // glTF metallic-roughness (G, B), BC5, widened by `normal`'s detail
        occlusion,       // glTF occlusion (R), BC4
        flow,            // a direction in the image (hair's flow map: R, G as slopes), BC5, weighted by `second`'s coverage
    };
    static const char* to_string(Slot slot);

    // One texture: a file cooked for a slot. Paths as entities store them
    // (MeshLibrary::normalize; other spellings of a path find the same one).
    struct Key {
        std::string path;
        Slot slot = Slot::base_color;
        bool green_down = false; // normal and roughness_metal: the normal map is DirectX-authored
        std::string normal;      // roughness_metal: the material's normal map ("" for none)
        // roughness_metal from grey images of one each (MaterialMaps::roughness, metallic): 1,
        // `path` is the roughness image and `second` the metalness one ("" for none); 2,
        // `path` is the metalness image and there is no roughness one. 0: a packed image.
        u8 grey = 0;
        // (normal: a second normal map added to it, by `strength`.)
        float strength = 1.0f;
        std::string second; // roughness_metal: the metalness image; base_color: an opacity image (grey) that becomes its alpha;
                        // flow: what says where strands are (grey 1: an opacity image; 2: a colour image's alpha)
        // roughness_metal for a ground layer: an occlusion image (its red) that takes the metal's
        // place in the texture ("" for none; the ground is not metal). grey 3: `path` is that
        // image itself and there is no roughness one. grey 4: a skin's two masks, `path` the
        // first's and `second` the other's ("" for none: white), no roughness or metal at all.
        std::string occlusion;
        // roughness_metal of skin: how its shine varies (its areas' gloss in the roughness, its
        // mask and cavities in the metal's place; skin is no metal). Empty for none.
        world::SkinShine shine;
        // base_color: shading worked into it (world::ColourShade: a mouth's front to back, teeth
        // and gums, a head's hollows). Empty for none.
        world::ColourShade shade;
        Key() = default;
        Key(std::string path_, Slot slot_, bool green_down_ = false, std::string normal_ = {})
            : path(std::move(path_)), slot(slot_), green_down(green_down_), normal(std::move(normal_)) {}
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        usize operator()(const Key& k) const;
    };

    // Stable for the session; k_no_ref for none.
    using Ref = u32;
    static constexpr Ref k_no_ref = ~0u;

    // unloaded: left the GPU unused (asked for again, it loads again).
    enum class Status : u8 { cooking, ready, failed, unloaded };
    static const char* to_string(Status status);
    struct Entry {
        Key key;
        Status status = Status::cooking;
        std::string error;                           // failed (or a reload that failed): why
        std::string warning;                         // ready, but something was left out (a normal map that failed)
        render::TextureId id = render::k_no_texture; // ready, with a renderer
        u32 width = 0;                               // ready: its largest mip
        u32 height = 0;
        u32 mips = 0;
        u64 bytes = 0;           // ready: on the GPU
        bool from_cache = false; // ready: read from the disk cache, not cooked
        bool previewed = false;  // ready, but only the small first version cooked while the whole one cooks
        // Ready base colour textures: their average colours and alpha
        // coverage by cutoff, for the voxel world (default: white, solid).
        // Ready normal maps: how their slices lean (texture::summarize_normal).
        texture::ColorSummary summary;
        // Ready roughness and metal textures: the plain mean of their roughness (under 0: not
        // known), for a road that dulls an image that reads as wet (world::road_dry_shift).
        float roughness_mean = -1.0f;
        float seconds = 0.0f;    // ready or failed: decoding, cooking or reading it
        u32 generation = 0;      // which request a finished job answers (reload asks again)
        bool queued = false;     // waiting to start cooking
        u32 cooking = 0;         // jobs cooking it (results not yet taken; one at a time)
        u32 uploading = 0;       // finished results waiting to upload
        bool used = true;        // by a drawn material (set_used); newly requested ones count as used
        bool kept = false;       // stays, small, when unused (keep())
        u64 unused_since = 0;    // the update() count when it stopped being used
        // Streaming (ready, with a renderer). `bytes` above: its levels on
        // the GPU now.
        u32 first_mip = 0;       // the finest level on the GPU
        u32 tail_mip = 0;        // the finest kept with nothing wanting more (sides up to tail_size)
        u32 wanted_mip = render::TextureResidency::k_not_seen; // what drawn pixels wanted lately
        u64 full_bytes = 0;      // all its levels
        std::array<u64, 16> bytes_from{}; // its levels from each on (streaming's sums, made once)
        bool reading = false;    // finer levels being read (then uploaded by the renderer)
        u32 read_to = 0;         // the level a read under way brings it to
        u64 trimmed_at = 0;      // the update() that last trimmed it (no read in the same one)
        u64 coarser_since = 0;   // the update() since which it has had more than wanted (0: not)
        // Where its levels come from: its .gtex (read from the file again),
        // or kept in memory when it has none (no cache, or cooked with a
        // warning).
        rhi::TextureDesc desc;
        std::filesystem::path file;
        std::shared_ptr<const std::vector<u8>> contents;
    };

    // Without a renderer (tests) textures are cooked and measured only.
    // `cache` is the folder for cooked files ("" for none: always cooked).
    TextureLibrary(render::Renderer* renderer, std::filesystem::path cache, u32 workers = 2);
    ~TextureLibrary(); // cooking not yet started is dropped; what is under way finishes
    TextureLibrary(const TextureLibrary&) = delete;
    TextureLibrary& operator=(const TextureLibrary&) = delete;

    // The texture for this key, cooking it in the background if new (or
    // loading it again if it was unloaded). An empty path is k_no_ref.
    Ref request(const Key& key);
    // A material's maps, as a mesh drawing it asks for them: base colour, normal,
    // roughness-metal (with the normal map), occlusion, then glow and light-through colour
    // (both sRGB as the base colour; the last only with `through`: the material has a
    // through_color to tint). `skin`: its skin look (null: none), whose shine is cooked into
    // the third.
    using MaterialRefs = std::array<Ref, 6>;
    MaterialRefs request(const world::MaterialMaps& maps, const world::SkinLook* skin = nullptr, bool through = false);
    // The keys request(maps) asks its colour and normal textures by (the opacity image, the
    // shade as drawn, the second normal map): for whoever asks for one of them alone.
    static Key colour_key(const world::MaterialMaps& maps);
    static Key normal_key(const world::MaterialMaps& maps);
    // The same for another image on those uvs that takes the maps' shade (a face's wrinkle
    // colour maps lie over its colour map).
    static Key colour_key(const std::string& path, const world::ColourShade& shade);
    // A ground layer's: base colour, normal, and one texture of roughness (a packed
    // roughness_metal image's, or a grey `roughness` image) with `occlusion` beside it where
    // the metal would be, so the ground's shader reads both with one sample. The fourth is
    // unused. `occlusion_packed`: the third holds occlusion.
    std::array<Ref, 4> request_ground(const world::MaterialMaps& maps, bool& occlusion_packed);
    // A ground layer's height image (its red, one channel) for where the layer's patches meet.
    Ref request_height(const std::string& path);
    // Skin's detail normal map (k_no_ref for none).
    Ref request(const world::SkinLook& skin);
    // Skin relief's displacement map (heights in red, cooked as one channel; k_no_ref for none).
    Ref request_displacement(const world::SkinLook& skin);
    // Its transmission map (SkinLook::transmission_map), one linear channel.
    Ref request_transmission(const world::SkinLook& skin);
    // Its masks (SkinLook::detail_mask and spread_mask) as one texture of two channels, the
    // larger image's size: red the detail's fourth root (so that its smaller levels average the
    // mask itself; white without one), green the spread's (mid grey without one: the strength as
    // it is); k_no_ref for neither.
    Ref request_masks(const world::SkinLook& skin);
    // Hair cards' own maps: the flow map (linear slopes, its green flipped by flow_green_down,
    // averaged in smaller levels only where `maps` says strands are: its opacity image, else its
    // colour image's alpha), the root and ID maps (linear, red, one channel each); k_no_ref for
    // each it does not have.
    std::array<Ref, 4> request(const world::HairCardLook& hair, const world::MaterialMaps& maps);
    // Its renderer id once ready and uploaded; k_no_texture before (or on
    // failure, once unloaded, or without a renderer).
    render::TextureId id(Ref ref) const;
    const Entry* entry(Ref ref) const;
    // For a cut-out whose colour image is on its way (cooking, or read back from the cache): a clear
    // texel, so it draws nothing until its holes are known, not its cards whole. k_no_texture when it
    // is not on its way (none asked for, ready, or failed: drawn whole, to be seen), or without a renderer.
    render::TextureId clear_until_ready(Ref ref);
    // A cut-out's colour image: once ready its small levels stay on the GPU though nothing drawn uses it
    // (while small, and the textures within their budget), so plants met again are there at once, not bare.
    void keep(Ref ref);
    static constexpr u64 k_most_kept_bytes = u64{512} << 10; // (an image with no small levels is not kept)
    const std::vector<Entry>& entries() const { return m_entries; }
    // Changes whenever a texture's id appears, changes or goes.
    u64 version() const { return m_version; }
    // The textures drawn materials use now (all others count as unused from
    // now on); unloaded ones among them load again.
    void set_used(std::span<const Ref> refs);
    // Takes finished cooks and uploads their tails: at least one a call,
    // then more while within upload_bytes_per_update; starts waiting cooks
    // (at most `workers` at once, so each holds its memory only while it
    // runs); streams levels in and out (above); and unloads textures unused
    // for unload_after_updates calls (but for keep()'s). Call once a frame from the
    // renderer's thread, before Renderer::render.
    void update();
    u64 upload_bytes_per_update = u64{16} << 20; // tails a call (at least one)
    u64 unload_after_updates = 600;               // about 10 s at 60 fps
    u32 unloads_per_update = 16;                  // the most that leave in one call
    // 4096 a side (about 22 MiB as BC7, 5.3 MiB at 2048) keeps a cook's
    // memory (two at once) in hand; streaming no longer needs the cap.
    u32 max_size = 4096;
    u32 tail_size = 256;                    // largest side uploaded at first
    u64 gpu_budget_bytes = u64{1} << 30;    // all textures' levels on the GPU (budget_for the card)
    // The budget for a card with this much memory of its own (0: not known, 1 GiB): 1 GiB on an
    // 8 GB card, 1.5 on a 12 GB one (the RTX 3060, Steam's most used), 384 MiB under 4 GB.
    static u64 budget_for(u64 video_memory);
    u64 trim_after_updates = 120;           // more detail than wanted this long: dropped
    u32 max_level_reads = 4;                // finer levels read at once
    // Tests: the level a texture is wanted at, instead of the GPU's
    // feedback (render::TextureResidency::k_not_seen: not drawn).
    std::function<u32(Ref)> wanted_override;
    // Cooks every texture again from its file (the files changed; the cache
    // gives back unchanged ones at once). A texture keeps drawing its old
    // version until the new one is uploaded; one that now fails keeps it.
    void reload();
    // Textures waiting to cook, cooking, waiting to upload, or having
    // finer levels read.
    usize pending() const;
    // Its counts, for take_snapshot (live_snapshot.h): textures known, on the GPU (and their bytes there), failed.
    void report_live(LiveReport& report) const;
    // Waits until nothing is waiting, cooking or being read (starting what
    // waits), without uploading (tests).
    void wait_cooked();
    // wait_cooked, then uploads new cooks whole and puts every streamed
    // texture up whole at once, read and decompressed on this thread (tests, and a
    // screenshot that must show textures sharp; levels not wanted go again
    // after trim_after_updates, or at once over gpu_budget_bytes).
    void finish();

    // The cache file a key's texture is kept in (under `cache`): named by a
    // hash of the key, then one of its files' sizes and change times (an
    // edited file cooks again; the older file of the key is deleted);
    // empty if the file cannot be read.
    std::filesystem::path cache_file(const Key& key) const;

    // An image inside a glTF, as a map names it: "path/to/file.glb#image2"
    // (the file's image 2; any name, as glTFs can be .vrm and the like).
    // False for a plain path.
    static bool split_image_ref(std::string_view path, std::string& file, u32& image);
    // Images the editor makes itself, named where a material names an image file ("@image/...").
    // k_end_grain: a trunk's end grain, for the wood a cut shows. True with the image for one.
    // Others: what broken things show inside (broken_images.h).
    // (k_built_in_version: raised when a recipe changes, so cached cooks are made again.)
    static constexpr std::string_view k_built_in_prefix = "@image/";
    static constexpr std::string_view k_end_grain = "@image/end_grain";
    static constexpr u32 k_built_in_version = 3;
    // The plain colour of cut wood (linear): the end grain image is a tint of it, so a cut drawn
    // before its image is on the GPU is this colour, not white.
    static constexpr std::array<float, 3> k_cut_wood{0.52f, 0.38f, 0.21f};
    static bool built_in_image(std::string_view path, texture::Image& out);
    static bool built_in_image_there(std::string_view path); // whether there is one of that name (nothing made)

    // A skin's masks into what a roughness and metalness texture is cooked from: `image` (the
    // pore mask; its red) and `spread` (the light-spread mask; null or unreadable: mid grey, the
    // strength as it is), at the larger's size (k_masks_side a side at most, larger ones averaged down); green the pore mask's fourth root, blue the spread.
    static void pack_masks(texture::Image& image, const texture::Image* spread);
    static constexpr u32 k_masks_side = 1024; // the most texels a side a skin's masks are kept at (the renderer never wants them sharper)
    // Grey images of roughness and of metalness made one glTF metallic-roughness image in
    // `image` (roughness G, metallic B): `image` is the roughness one, or with `is_metal` the
    // metalness one (roughness then all 1: the material's value rules). `metal`: the metalness
    // image beside a roughness one (any size: read at the same place on the surface); none
    // where `named` says one was to be there: no metal; none at all: all 1.
    static void pack_grey(texture::Image& image, bool is_metal, const texture::Image* metal, bool named);
    // A ground layer's occlusion into the blue of what is cooked as roughness_metal (read
    // there in metal's place): `beside`, `image` holds roughness in its green already and
    // `occlusion`'s red goes beside it (null: open, 255); else `image` is the occlusion image
    // itself (its red) and roughness is full.
    static void pack_occlusion(texture::Image& image, const texture::Image* occlusion, bool beside = false);
    // Skin's shine into what is cooked as roughness_metal: each area's smoothness times its gloss
    // (areas over each other add up), and in the blue, metal's place, the mask's red times the
    // cavity map's by `cavity`. Images any size; null for one there is none of (or that failed):
    // it changes nothing.
    // A colour image shaded as `shade` says (world::ColourShade), in linear light: each kind's
    // saturation and brightness, times the front-to-back gradient's, times the hollows'. An
    // image that is null (not there, or not read) leaves its part out.
    static void pack_shade(texture::Image& image, const world::ColourShade& shade, const texture::Image* gradient,
                           const texture::Image* kinds, const texture::Image* hollows, const texture::Image* overlay = nullptr);
    // A normal map with a second one's slopes, times `strength`, added to its own (both as
    // painted, the same green; the second drawn to the first's size).
    static void add_normals(texture::Image& image, const texture::Image& second, float strength);
    static void pack_shine(texture::Image& image, const world::SkinShine& shine, const texture::Image* mask,
                           const texture::Image* cavity, std::span<const texture::Image* const> areas);
    // A normal map levelled where the shine's wet spots are, by how wet: for roughening a texture by its
    // bumps alone (the film's surface is smooth over them), never to draw.
    static void level_under_water(texture::Image& normals, const world::SkinShine& shine);
    // A colour image's alpha made its own times a grey opacity image's (white: there; any size).
    static void take_opacity(texture::Image& image, const texture::Image& opacity, u32 max_side = 16384);
    // The same with another image's alpha (`of_alpha`) or red.
    static void take_coverage(texture::Image& image, const texture::Image& cover, bool of_alpha);

private:
    struct Done;
    struct LevelsDone;
    void queue(Ref ref);
    void stream();
    void take_levels();
    void start_waiting();
    void cook(Key key, Ref ref, u32 generation, u32 max_side, u32 preview_side, u32 tail_side);
    void cook_into(const Key& key, u32 max_side, u32 preview_side, u32 tail_side, Done& done);
    std::filesystem::path cache_file(const Key& key, u32 max_side) const;
    void upload(Done& done, bool whole);
    // The finest level whose sides are within tail_size (and that a
    // texture can start at).
    u32 tail_of(const rhi::TextureDesc& desc) const;
    // The level a cooked result goes up from: its tail (0 when whole), as
    // sharp as a drawn version it replaces.
    u32 upload_first(const Done& done, bool whole) const;
    // Puts a ready texture up with all its levels at once (finish()).
    void make_whole(Ref ref);
    void take_done();

    render::Renderer* m_renderer;
    std::filesystem::path m_cache;
    u32 m_workers;
    std::vector<Entry> m_entries;
    std::unordered_map<Key, Ref, KeyHash> m_lookup; // the given spellings too
    render::TextureId m_clear = render::k_no_texture; // clear_until_ready's, made when first asked for
    u64 m_version = 0;
    u64 m_updates = 0;
    bool m_over_budget = false; // stream(): the levels held pass gpu_budget_bytes
    usize m_running = 0; // jobs submitted, not taken back
    std::deque<Ref> m_waiting_to_cook;
    std::atomic<bool> m_stopping{false};
    std::mutex m_mutex; // protects m_done
    std::vector<std::unique_ptr<Done>> m_done;
    std::vector<std::unique_ptr<Done>> m_to_upload; // taken, not yet uploaded (over the budget)
    std::vector<std::unique_ptr<LevelsDone>> m_levels_done; // (m_mutex)
    usize m_reading = 0;    // level reads submitted, not taken back
    bool m_whole = false;   // finish(): uploads whole
    WaitGroup m_group;
    // The block encoders' own workers, a step behind the frame's threads: a cook's rows of blocks
    // are encoded on all of them (a 4K normal map took 22 s on one core; reading the image, its
    // mips and writing the cache file are still one thread's). Not
    // m_jobs: its workers would start other cooks inside this one.
    std::unique_ptr<JobSystem> m_encoders;
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first, running what is queued
};

} // namespace giant::editor
