// The graphics level picked for a PC (giant/render/graphics_quality.h): cards found by name, the
// level a card holds at a screen's size, memory and threads holding it down, and what each level
// lays over the world's own settings. Stress: every card of the table at every common screen,
// every mix of memory and threads, names that are nothing like a card's.
#include "giant/render/graphics_quality.h"
#include "giant/render/renderer.h"
#include "giant_test.h"

#include <cmath>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

constexpr u64 k_gib = 1ull << 30;

Hardware pc(std::string gpu, double vram_gib, double ram_gib, u32 threads, u32 width, u32 height, u32 vendor = k_vendor_nvidia) {
    Hardware h;
    h.gpu = std::move(gpu);
    h.gpu_vendor = vendor;
    // (As the driver tells it: a little under the GB it is sold with.)
    h.video_memory = static_cast<u64>(vram_gib * 0.985 * static_cast<double>(k_gib));
    h.system_memory = static_cast<u64>(ram_gib * 0.985 * static_cast<double>(k_gib));
    h.cpu_threads = threads;
    h.screen_width = width;
    h.screen_height = height;
    h.refresh_hz = 60;
    return h;
}

GraphicsQuality picked(const Hardware& h) { return pick_graphics(h).quality; }

} // namespace

GIANT_TEST("graphics: cards are found by their whole name, Ti and Super apart") {
    GIANT_CHECK(rate_gpu("NVIDIA GeForce RTX 3060", k_vendor_nvidia, 12 * k_gib).matched == "rtx 3060");
    GIANT_CHECK(rate_gpu("NVIDIA GeForce RTX 3060 Ti", k_vendor_nvidia, 8 * k_gib).matched == "rtx 3060 ti");
    GIANT_CHECK(rate_gpu("NVIDIA GeForce RTX 4070 Ti SUPER", k_vendor_nvidia, 16 * k_gib).matched == "rtx 4070 ti super");
    GIANT_CHECK(rate_gpu("NVIDIA GeForce RTX 4070 SUPER", k_vendor_nvidia, 12 * k_gib).matched == "rtx 4070 super");
    GIANT_CHECK(rate_gpu("AMD Radeon RX 7900 XTX", k_vendor_amd, 24 * k_gib).matched == "rx 7900 xtx");
    GIANT_CHECK(rate_gpu("AMD Radeon RX 7900 XT", k_vendor_amd, 20 * k_gib).matched == "rx 7900 xt");
    GIANT_CHECK(rate_gpu("AMD Radeon RX 7900 GRE", k_vendor_amd, 16 * k_gib).matched == "rx 7900 gre");
    GIANT_CHECK(rate_gpu("Intel(R) Arc(TM) B580 Graphics", k_vendor_intel, 12 * k_gib).matched == "arc b580");
    // (A 3060 is the 100 the levels are measured against.)
    GIANT_CHECK(rate_gpu("NVIDIA GeForce RTX 3060", k_vendor_nvidia, 12 * k_gib).score == 100.0f);
    GIANT_CHECK(rate_gpu("NVIDIA GeForce RTX 5090", k_vendor_nvidia, 32 * k_gib).score >
                rate_gpu("NVIDIA GeForce RTX 4090", k_vendor_nvidia, 24 * k_gib).score);
}

GIANT_TEST("graphics: a laptop's card is slower than its desktop namesake") {
    const GpuRating desk = rate_gpu("NVIDIA GeForce RTX 4070", k_vendor_nvidia, 12 * k_gib);
    const GpuRating lap = rate_gpu("NVIDIA GeForce RTX 4070 Laptop GPU", k_vendor_nvidia, 8 * k_gib);
    GIANT_CHECK(lap.known && lap.laptop && !desk.laptop);
    GIANT_CHECK(lap.score < desk.score * 0.7f);
    // AMD's laptop cards glue an M or S on.
    const GpuRating m = rate_gpu("AMD Radeon RX 6600M", k_vendor_amd, 8 * k_gib);
    GIANT_CHECK(m.known && m.laptop && m.matched == "rx 6600");
    GIANT_CHECK(m.score < rate_gpu("AMD Radeon RX 6600", k_vendor_amd, 8 * k_gib).score);
    // An integrated "780M" is not a laptop's "780" card.
    const GpuRating apu = rate_gpu("AMD Radeon 780M Graphics", k_vendor_amd, 512ull << 20);
    GIANT_CHECK(apu.known && apu.integrated && !apu.laptop);
}

GIANT_TEST("graphics: built-in graphics, software and cards not in the table") {
    GIANT_CHECK(rate_gpu("Intel(R) Iris(R) Xe Graphics", k_vendor_intel, 128ull << 20).integrated);
    GIANT_CHECK(rate_gpu("Intel(R) UHD Graphics 770", k_vendor_intel, 128ull << 20).integrated);
    GIANT_CHECK(rate_gpu("AMD Radeon(TM) Graphics", k_vendor_amd, 512ull << 20).integrated);
    GIANT_CHECK(rate_gpu("Microsoft Basic Render Driver", 0x1414, 0, true).score <= 1.0f);
    // A card newer than the table: guessed from its memory, never as nothing.
    const GpuRating next = rate_gpu("NVIDIA GeForce RTX 6070", k_vendor_nvidia, 12 * k_gib);
    GIANT_CHECK(!next.known && !next.integrated && next.score >= 100.0f);
    // An Intel card by any other name with little memory of its own is its built-in graphics.
    GIANT_CHECK(rate_gpu("Intel(R) Graphics", k_vendor_intel, 4 * k_gib).integrated);
}

GIANT_TEST("graphics: the most common Steam PC is High at 1080p, as the worlds are authored for") {
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 3060", 12, 16, 12, 1920, 1080)) == GraphicsQuality::high);
    // The same PC on a 1440p screen draws 78% more pixels: Medium.
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 3060", 12, 16, 12, 2560, 1440)) == GraphicsQuality::medium);
    // 4K: Low.
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 3060", 12, 16, 12, 3840, 2160)) == GraphicsQuality::low);
}

GIANT_TEST("graphics: high-end cards get Ultra where they hold it") {
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 5090", 32, 64, 32, 3840, 2160)) == GraphicsQuality::ultra);
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 5090", 32, 64, 32, 2560, 1440)) == GraphicsQuality::ultra);
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 4090", 24, 32, 24, 2560, 1440)) == GraphicsQuality::ultra);
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 4090", 24, 32, 24, 3840, 2160)) == GraphicsQuality::high);
    GIANT_CHECK(picked(pc("AMD Radeon RX 7900 XTX", 24, 32, 16, 1920, 1080, k_vendor_amd)) == GraphicsQuality::ultra);
    // A 10 GB 3080 holds Ultra at 1080p by speed, but not by its memory.
    const GraphicsPick ten = pick_graphics(pc("NVIDIA GeForce RTX 3080", 10, 32, 16, 1920, 1080));
    GIANT_CHECK(ten.by_gpu == GraphicsQuality::ultra && ten.quality == GraphicsQuality::ultra);
    const GraphicsPick eight = pick_graphics(pc("NVIDIA GeForce RTX 3070 Ti", 8, 32, 16, 1280, 720));
    GIANT_CHECK(eight.by_gpu == GraphicsQuality::ultra && eight.quality == GraphicsQuality::high);
    GIANT_CHECK(eight.why.size() == 2);
}

GIANT_TEST("graphics: small PCs: built-in graphics, the Steam Deck, too little memory or too few threads") {
    GIANT_CHECK(picked(pc("AMD Radeon 780M Graphics", 0.5, 16, 16, 1920, 1080, k_vendor_amd)) == GraphicsQuality::low);
    GIANT_CHECK(picked(pc("AMD Custom GPU 0405", 1, 16, 8, 1280, 800, k_vendor_amd)) == GraphicsQuality::low);
    GIANT_CHECK(picked(pc("Intel(R) Iris(R) Xe Graphics", 0.125, 8, 8, 1920, 1080, k_vendor_intel)) == GraphicsQuality::low);
    // A strong card in a PC with 8 GB of RAM: Medium at most.
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 4080", 16, 8, 16, 1920, 1080)) == GraphicsQuality::medium);
    // With 4 GB: Low.
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 4080", 16, 4, 16, 1920, 1080)) == GraphicsQuality::low);
    // 4 threads: Medium; 2: Low.
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 4080", 16, 32, 4, 1920, 1080)) == GraphicsQuality::medium);
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 4080", 16, 32, 2, 1920, 1080)) == GraphicsQuality::low);
    // A 6 GB card: Medium at most; 2 GB: Low.
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 6090", 6, 32, 16, 1280, 720)) == GraphicsQuality::medium);
    GIANT_CHECK(picked(pc("NVIDIA GeForce RTX 3050", 2, 32, 16, 1280, 720)) == GraphicsQuality::low);
    // No GPU at all.
    Hardware warp = pc("Microsoft Basic Render Driver", 0, 16, 8, 1920, 1080, 0x1414);
    warp.software = true;
    GIANT_CHECK(picked(warp) == GraphicsQuality::low);
}

GIANT_TEST("graphics: what is not known does not hold a level down") {
    Hardware h = pc("NVIDIA GeForce RTX 3060", 12, 16, 12, 0, 0);
    h.system_memory = 0;
    h.cpu_threads = 0;
    const GraphicsPick p = pick_graphics(h);
    GIANT_CHECK(p.quality == GraphicsQuality::high); // (taken as 1080p)
    GIANT_CHECK(p.why.size() == 1);
}

GIANT_TEST("graphics stress: a faster card or a smaller screen never picks lower, over every card and screen") {
    const std::vector<std::pair<u32, u32>> screens = {{1280, 720},  {1280, 800},  {1366, 768},  {1600, 900},  {1920, 1080}, {1920, 1200},
                                                      {2560, 1080}, {2560, 1440}, {3440, 1440}, {3840, 1600}, {3840, 2160}, {5120, 1440},
                                                      {5120, 2880}, {7680, 4320}};
    for (usize s = 0; s < screens.size(); ++s) {
        for (float score = 0.0f; score < 800.0f; score += 2.5f) {
            const auto level = [](float sc, u32 w, u32 h) {
                for (const GraphicsQuality q : {GraphicsQuality::ultra, GraphicsQuality::high, GraphicsQuality::medium})
                    if (sc >= score_needed(q, w, h)) return static_cast<int>(q);
                return 0;
            };
            const int here = level(score, screens[s].first, screens[s].second);
            GIANT_CHECK(level(score + 2.5f, screens[s].first, screens[s].second) >= here);
            if (s + 1 < screens.size() &&
                static_cast<u64>(screens[s + 1].first) * screens[s + 1].second >= static_cast<u64>(screens[s].first) * screens[s].second)
                GIANT_CHECK(level(score, screens[s + 1].first, screens[s + 1].second) <= here);
        }
    }
    // More memory or threads never picks lower, whatever the card.
    for (const char* gpu : {"NVIDIA GeForce RTX 2060", "NVIDIA GeForce RTX 4060", "AMD Radeon RX 6700 XT", "NVIDIA GeForce RTX 5090", "Intel(R) Arc(TM) A770 Graphics"}) {
        for (double ram = 2; ram <= 128; ram *= 2) {
            for (u32 threads = 1; threads <= 64; threads *= 2) {
                const int here = static_cast<int>(picked(pc(gpu, 12, ram, threads, 1920, 1080)));
                GIANT_CHECK(static_cast<int>(picked(pc(gpu, 12, ram * 2, threads, 1920, 1080))) >= here);
                GIANT_CHECK(static_cast<int>(picked(pc(gpu, 12, ram, threads * 2, 1920, 1080))) >= here);
            }
        }
    }
}

GIANT_TEST("graphics stress: names that are nothing like a card's are guessed, never fail") {
    const std::vector<std::string> names = {"", " ", "rtx", "RTX RTX RTX", "Ti", "4070", "rx", "xt xt xt", "GeForce", "????",
                                            std::string(10000, 'x'), "NVIDIA\tGeForce\nRTX\r3060", "ＲＴＸ ３０６０", "rtx 3060 ti super xtx",
                                            "\xff\xfe\xfd", std::string("rtx\0 3060", 9), "Radeon RX 99999M", "1234567890123456789012345s"};
    for (const std::string& n : names) {
        for (const u64 vram : {u64{0}, u64{1} << 20, 4 * k_gib, 64 * k_gib, ~u64{0}}) {
            const GpuRating r = rate_gpu(n, 0, vram);
            GIANT_CHECK(std::isfinite(r.score) && r.score > 0.0f);
            const GraphicsPick p = pick_graphics(pc(n, static_cast<double>(vram) / static_cast<double>(k_gib), 16, 8, 1920, 1080));
            GIANT_CHECK(static_cast<u32>(p.quality) < k_graphics_quality_count);
            GIANT_CHECK(!p.why.empty());
        }
    }
    // (The tab and new line split words as spaces do.)
    GIANT_CHECK(rate_gpu("NVIDIA\tGeForce\nRTX\r3060", k_vendor_nvidia, 12 * k_gib).matched == "rtx 3060");
    // "rtx 3060 ti super" is no card of the table (nor a plain 3060): guessed from its memory.
    GIANT_CHECK(!rate_gpu("rtx 3060 ti super", k_vendor_nvidia, 8 * k_gib).known);
}

GIANT_TEST("graphics: the hardware's key changes with the card, memory, threads or screen, not with the refresh") {
    const Hardware a = pc("NVIDIA GeForce RTX 3060", 12, 16, 12, 1920, 1080);
    Hardware b = a;
    b.refresh_hz = 144;
    GIANT_CHECK(hardware_key(a) == hardware_key(b));
    b.gpu = "NVIDIA GeForce RTX 5070";
    GIANT_CHECK(hardware_key(a) != hardware_key(b));
    b = a;
    b.system_memory *= 2;
    GIANT_CHECK(hardware_key(a) != hardware_key(b));
    b = a;
    b.screen_width = 2560, b.screen_height = 1440;
    GIANT_CHECK(hardware_key(a) != hardware_key(b));
    // (The few MB a driver takes or gives back is no other PC.)
    b = a;
    b.video_memory += 50ull << 20;
    GIANT_CHECK(hardware_key(a) == hardware_key(b));
    GIANT_CHECK(hardware_text(a) == "NVIDIA GeForce RTX 3060, 12 GB; 16 GB RAM; 12 threads; 1920 x 1080 at 60 Hz");
}

GIANT_TEST("graphics: names of the levels") {
    for (u32 i = 0; i < k_graphics_quality_count; ++i)
        GIANT_CHECK(graphics_quality_from_string(to_string(static_cast<GraphicsQuality>(i))) == static_cast<GraphicsQuality>(i));
    GIANT_CHECK(!graphics_quality_from_string("auto"));
    GIANT_CHECK(!graphics_quality_from_string("High"));
    GIANT_CHECK(graphics_budget_scale(GraphicsQuality::high) == 1.0f);
    GIANT_CHECK(graphics_budget_scale(GraphicsQuality::low) < graphics_budget_scale(GraphicsQuality::medium));
}

namespace {

template <class... T>
std::vector<double> numbers(T... values) {
    return {static_cast<double>(values)...};
}

// Every number a level may change, as one list (bools as 0 and 1).
std::vector<double> costs(const RenderSettings& s) {
    return numbers(s.shadow_pages_per_frame, s.gi_bricks_per_frame, s.gi_ms_per_frame,  s.cloud_steps,       s.hair_detail,
            s.foliage_distance,       s.assembly_reach,      s.planar_water_scale, s.local_shadow_faces_per_frame,
            s.multisampling_surfaces, s.wind_distance,       s.planar_reflection_scale, s.planar_reflection_far,
            s.planar_reflection_distance, s.planar_water_distance, s.planar_water_foliage, s.air_light_distance,
            s.far_field_distance,     s.wind_shadow_pages_per_frame, s.ambient_occlusion_radius,
            s.planar_water, s.glossy_reflections, s.skin_relief);
}
// Where more is cheaper (bigger error allowed, smaller shadow tiles sooner).
std::vector<double> cheaper_when_more(const RenderSettings& s) { return numbers(s.lod_error_pixels, s.local_shadow_small_texels); }

// What sets the look, never touched.
std::vector<double> look(const RenderSettings& s) {
    return numbers(s.shadow_softness, s.exposure_compensation, s.exposure_max, s.bloom_strength, s.tone_white, s.tone_contrast,
            s.tone_saturation, s.grade_temperature, s.vignette, s.film_grain, s.night_vision, s.supersampling,
            static_cast<u32>(s.tone_mapper), s.multisampling, s.multisampling_samples, s.shadows, s.gi, s.clouds, s.antialiasing,
            s.air_dust, s.aerial_distance, s.grow_pixels);
}

} // namespace

GIANT_TEST("graphics: High is the world as authored; Medium and Low only lower costs, Ultra only raises them") {
    const RenderSettings world;
    RenderSettings high = world;
    lay_graphics_quality(high, GraphicsQuality::high);
    GIANT_CHECK(costs(high) == costs(world) && cheaper_when_more(high) == cheaper_when_more(world) && look(high) == look(world));
    for (const GraphicsQuality q : {GraphicsQuality::low, GraphicsQuality::medium, GraphicsQuality::ultra}) {
        RenderSettings s = world;
        lay_graphics_quality(s, q);
        GIANT_CHECK(look(s) == look(world));
        const std::vector<double> a = costs(world), b = costs(s), c = cheaper_when_more(world), d = cheaper_when_more(s);
        for (usize i = 0; i < a.size(); ++i) GIANT_CHECK(q == GraphicsQuality::ultra ? b[i] >= a[i] : b[i] <= a[i]);
        for (usize i = 0; i < c.size(); ++i) GIANT_CHECK(q == GraphicsQuality::ultra ? d[i] <= c[i] : d[i] >= c[i]);
        GIANT_CHECK(costs(s) != costs(world));
    }
    // Low is cheaper than Medium throughout.
    RenderSettings low = world, medium = world;
    lay_graphics_quality(low, GraphicsQuality::low);
    lay_graphics_quality(medium, GraphicsQuality::medium);
    const std::vector<double> l = costs(low), m = costs(medium);
    for (usize i = 0; i < l.size(); ++i) GIANT_CHECK(l[i] <= m[i]);
}

GIANT_TEST("graphics: a world's own cheaper or dearer choices stay") {
    RenderSettings world;
    world.cloud_steps = 16;        // already under Medium's 32
    world.planar_water = false;    // off by the world
    world.foliage_distance = 0.3f; // near its 0.25 floor
    world.hair_detail = 8.0f;      // over Ultra's 4
    RenderSettings medium = world, ultra = world, low = world;
    lay_graphics_quality(medium, GraphicsQuality::medium);
    lay_graphics_quality(ultra, GraphicsQuality::ultra);
    lay_graphics_quality(low, GraphicsQuality::low);
    GIANT_CHECK(medium.cloud_steps == 16);
    GIANT_CHECK(!medium.planar_water && !ultra.planar_water);
    GIANT_CHECK(ultra.hair_detail == 8.0f);
    GIANT_CHECK(low.foliage_distance >= 0.25f && medium.foliage_distance >= 0.25f);
    // Laid again (each frame lays it over the world's own, never over its own result: but twice is no worse).
    RenderSettings twice = low;
    lay_graphics_quality(twice, GraphicsQuality::low);
    GIANT_CHECK(twice.foliage_distance >= 0.25f);
}
