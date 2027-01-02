#include "giant/render/graphics_quality.h"

#include "giant/render/renderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <span>
#include <type_traits>

namespace giant::render {

namespace {

constexpr u64 k_gib = 1ull << 30;

// Each card's speed against an RTX 3060's 100, by its name's words (raster at 1080p to 1440p, the
// desktop cards; a laptop's is taken from its desktop namesake, see rate_gpu). Rounded: the pick
// only needs which side of a level's line a card falls.
struct Card {
    const char* name;
    float score;
    bool integrated = false;
};
constexpr Card k_cards[] = {
    // NVIDIA (the RTX 4050 is a laptop's only: its number is the desktop one it would be)
    {"rtx 2050", 35},          {"rtx 2060", 80},           {"rtx 2060 super", 92},    {"rtx 2070", 98},
    {"rtx 2070 super", 110},   {"rtx 2080", 120},          {"rtx 2080 super", 127},   {"rtx 2080 ti", 150},
    {"rtx 3050", 75},          {"rtx 3050 ti", 70},        {"rtx 3060", 100},         {"rtx 3060 ti", 120},
    {"rtx 3070", 135},         {"rtx 3070 ti", 143},       {"rtx 3080", 195},         {"rtx 3080 ti", 215},
    {"rtx 3090", 220},         {"rtx 3090 ti", 240},       {"rtx 4050", 94},          {"rtx 4060", 118},
    {"rtx 4060 ti", 140},      {"rtx 4070", 175},          {"rtx 4070 super", 200},   {"rtx 4070 ti", 215},
    {"rtx 4070 ti super", 230}, {"rtx 4080", 285},         {"rtx 4080 super", 290},   {"rtx 4090", 360},
    {"rtx 5050", 110},         {"rtx 5060", 140},          {"rtx 5060 ti", 165},      {"rtx 5070", 210},
    {"rtx 5070 ti", 260},      {"rtx 5080", 300},          {"rtx 5090", 460},         {"titan rtx", 160},
    {"titan v", 140},          {"titan xp", 85},           {"titan x", 75},
    {"gtx 1050", 25},          {"gtx 1050 ti", 30},        {"gtx 1060", 50},          {"gtx 1070", 65},
    {"gtx 1070 ti", 75},       {"gtx 1080", 82},           {"gtx 1080 ti", 105},      {"gtx 1630", 22},
    {"gtx 1650", 45},          {"gtx 1650 super", 55},     {"gtx 1650 ti", 45},       {"gtx 1660", 60},
    {"gtx 1660 super", 68},    {"gtx 1660 ti", 68},        {"mx450", 18},             {"mx550", 18},
    {"mx570", 22},             {"rtx a2000", 70},          {"rtx a4000", 125},        {"rtx a5000", 165},
    {"rtx a6000", 200},        {"rtx 2000 ada", 90},       {"rtx 4000 ada", 145},     {"rtx 4500 ada", 175},
    {"rtx 5000 ada", 230},     {"rtx 6000 ada", 330},
    // AMD
    {"rx 570", 38},            {"rx 580", 48},             {"rx 590", 52},            {"rx vega 56", 62},
    {"rx vega 64", 70},        {"radeon vii", 105},        {"rx 5500 xt", 50},        {"rx 5600 xt", 75},
    {"rx 5700", 85},           {"rx 5700 xt", 95},         {"rx 6400", 38},           {"rx 6500", 40},
    {"rx 6500 xt", 42},        {"rx 6600", 100},           {"rx 6600 xt", 115},       {"rx 6650 xt", 120},
    {"rx 6700", 130},          {"rx 6700 xt", 140},        {"rx 6750 gre", 140},      {"rx 6750 xt", 148},
    {"rx 6800", 175},          {"rx 6800 xt", 200},        {"rx 6900 xt", 215},       {"rx 6950 xt", 230},
    {"rx 7600", 120},          {"rx 7600 xt", 125},        {"rx 7650 gre", 125},      {"rx 7700", 150},
    {"rx 7700 xt", 165},       {"rx 7800 xt", 200},        {"rx 7900 gre", 225},      {"rx 7900 xt", 260},
    {"rx 7900 xtx", 300},      {"rx 9060 xt", 165},        {"rx 9070 gre", 210},      {"rx 9070", 255},
    {"rx 9070 xt", 280},
    {"radeon 890m", 35, true}, {"radeon 880m", 32, true},  {"radeon 780m", 30, true}, {"radeon 760m", 25, true},
    {"radeon 740m", 18, true}, {"radeon 680m", 25, true},  {"radeon 660m", 18, true}, {"radeon graphics", 15, true},
    {"vega 8", 10, true},      {"vega 7", 9, true},        {"vega 6", 8, true},       {"vega 3", 5, true},
    {"radeon 8060s", 105, true}, {"radeon 8050s", 85, true}, // (Strix Halo: big built-in graphics)
    {"amd custom gpu 0405", 15, true}, // (the Steam Deck's)
    // Intel
    {"arc a310", 32},          {"arc a380", 40},           {"arc a580", 90},          {"arc a750", 105},
    {"arc a770", 115},         {"arc b570", 102},          {"arc b580", 115},
    {"arc 140v", 30, true},    {"arc 130v", 25, true},     {"arc graphics", 25, true}, {"iris xe", 15, true},
    {"uhd graphics", 8, true}, {"iris plus", 10, true},
};

// A name's words: lower case, split at everything that is not a letter or digit, without the
// trademarks' (R) and (TM) ("Intel(R) Arc(TM) B580 Graphics": intel arc b580 graphics).
std::vector<std::string> words_of(std::string_view text) {
    std::vector<std::string> out;
    std::string word;
    const auto end_word = [&] {
        if (!word.empty() && word != "r" && word != "tm") out.push_back(std::move(word));
        word.clear();
    };
    for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        else end_word();
    }
    end_word();
    return out;
}

// Words that make a card another: "rtx 4070" is not found in "rtx 4070 ti".
bool qualifier(std::string_view word) {
    return word == "ti" || word == "super" || word == "xt" || word == "xtx" || word == "gre";
}

// Where `card` is found in `words`, as a run of whole words not followed by a qualifier (`loose`:
// followed by one too: a Ti, Super, XT or GRE the table has not is taken as its plain card).
bool found_in(std::span<const std::string> words, std::span<const std::string> card, bool loose) {
    if (card.empty() || card.size() > words.size()) return false;
    for (usize at = 0; at + card.size() <= words.size(); ++at) {
        if (!std::equal(card.begin(), card.end(), words.begin() + static_cast<std::ptrdiff_t>(at))) continue;
        const usize next = at + card.size();
        if (!loose && next < words.size() && qualifier(words[next])) continue;
        return true;
    }
    return false;
}

const Card* card_in(std::span<const std::string> words, bool loose = false) {
    const Card* best = nullptr;
    usize best_words = 0;
    for (const Card& card : k_cards) {
        const std::vector<std::string> card_words = words_of(card.name);
        if (card_words.size() > best_words && found_in(words, card_words, loose)) {
            best = &card;
            best_words = card_words.size();
        }
    }
    return best;
}

// A laptop's card runs on less power than its desktop namesake: the small ones are much the same
// chip (four fifths), the big ones a smaller chip altogether (an RTX 4090 or 5090 laptop's is a
// desktop 4080's or 5080's, cut down: a half).
float laptop_share(float desktop) { return desktop <= 140.0f ? 0.8f : desktop <= 220.0f ? 0.7f : desktop <= 300.0f ? 0.6f : 0.5f; }

bool has(const std::vector<std::string>& words, std::string_view w) { return std::find(words.begin(), words.end(), w) != words.end(); }

std::string gib_text(u64 bytes) {
    // Whole GiB as a card or a PC is sold with (a 12 GB card tells 11.9: rounded).
    return std::to_string(static_cast<u64>(std::llround(static_cast<double>(bytes) / static_cast<double>(k_gib))));
}

} // namespace

const char* to_string(GraphicsQuality quality) {
    return k_graphics_quality_names[static_cast<u32>(quality) % k_graphics_quality_count];
}

std::optional<GraphicsQuality> graphics_quality_from_string(std::string_view name) {
    for (u32 i = 0; i < k_graphics_quality_count; ++i)
        if (name == k_graphics_quality_names[i]) return static_cast<GraphicsQuality>(i);
    return std::nullopt;
}

GpuRating rate_gpu(std::string_view name, u32 vendor, u64 video_memory, bool software) {
    GpuRating out;
    if (software) {
        out.score = 1.0f;
        out.integrated = true;
        out.matched = "software";
        return out;
    }
    std::vector<std::string> words = words_of(name);
    // ("with Max-Q Design": NVIDIA's thin laptops' cards.)
    out.laptop = has(words, "laptop") || has(words, "mobile") || (has(words, "max") && has(words, "q"));
    const Card* card = card_in(words);
    if (card == nullptr) {
        // A laptop's AMD card is named as the desktop's with an M or S glued on ("rx 6600m",
        // "rx 6800s"): found as that one, slower.
        std::vector<std::string> unglued = words;
        bool any = false;
        for (std::string& w : unglued) {
            if (w.size() >= 4 && (w.back() == 'm' || w.back() == 's') &&
                std::all_of(w.begin(), w.end() - 1, [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
                w.pop_back();
                any = true;
            }
        }
        if (any) {
            card = card_in(unglued);
            if (card != nullptr && !card->integrated) out.laptop = true;
            else card = nullptr;
        }
    }
    // A Ti, Super, XT or GRE the table has not: as its plain card (they are a little faster: not counted).
    if (card == nullptr) card = card_in(words, true);
    if (card != nullptr) {
        out.known = true;
        out.matched = card->name;
        out.integrated = card->integrated;
        out.score = card->score;
        if (out.laptop && !out.integrated) out.score *= laptop_share(out.score);
        return out;
    }
    // Not in the table: newer than it, older, or rare. Built-in graphics: an Intel one that is no Arc,
    // an AMD one that is no RX or Pro card (its "own" memory is what the BIOS sets aside, often
    // gigabytes), or one with under 2 GiB of its own.
    const double gib = static_cast<double>(video_memory) / static_cast<double>(k_gib);
    out.integrated = gib < 1.9 || (vendor == k_vendor_intel && !has(words, "arc")) ||
                     (vendor == k_vendor_amd && !has(words, "rx") && !has(words, "pro") && !has(words, "firepro"));
    if (out.integrated) {
        out.score = 15.0f;
        return out;
    }
    // A card by its memory, which grows with a card's class, but never above an RTX 3060 (High at
    // 1080p at most): an old card with much memory (an RX 570 with 8 GB) is far slower than a new one.
    out.score = gib >= 7.5 ? 100.0f : gib >= 5.5 ? 75.0f : gib >= 3.5 ? 50.0f : 35.0f;
    if (out.laptop) out.score *= laptop_share(out.score);
    return out;
}

float score_needed(GraphicsQuality quality, u32 width, u32 height) {
    const float base = quality == GraphicsQuality::ultra   ? k_score_for_ultra
                       : quality == GraphicsQuality::high  ? k_score_for_high
                       : quality == GraphicsQuality::medium ? k_score_for_medium
                                                            : 0.0f;
    if (width == 0 || height == 0) width = 1920, height = 1080;
    const double pixels = static_cast<double>(width) * static_cast<double>(height);
    return base * static_cast<float>(std::pow(pixels / (1920.0 * 1080.0), 0.75));
}

GraphicsPick pick_graphics(const Hardware& hw) {
    GraphicsPick out;
    out.gpu = rate_gpu(hw.gpu, hw.gpu_vendor, hw.video_memory, hw.software);
    const u32 width = hw.screen_width != 0 && hw.screen_height != 0 ? hw.screen_width : 1920;
    const u32 height = hw.screen_width != 0 && hw.screen_height != 0 ? hw.screen_height : 1080;
    out.by_gpu = GraphicsQuality::low;
    for (const GraphicsQuality q : {GraphicsQuality::ultra, GraphicsQuality::high, GraphicsQuality::medium}) {
        if (out.gpu.score >= score_needed(q, width, height)) {
            out.by_gpu = q;
            break;
        }
    }
    char line[256];
    std::snprintf(line, sizeof(line), "the card (%s, %s %.0f against an RTX 3060's 100) holds %s at %u x %u%s",
                  hw.gpu.empty() ? "not known" : hw.gpu.c_str(), out.gpu.known ? "rated" : "guessed from its memory at",
                  static_cast<double>(out.gpu.score), to_string(out.by_gpu), width, height,
                  hw.screen_width == 0 ? " (the screen's size not known)" : "");
    out.why.emplace_back(line);
    out.quality = out.by_gpu;
    const auto hold = [&out](GraphicsQuality most, const std::string& because) {
        if (static_cast<u8>(most) < static_cast<u8>(out.quality)) {
            out.quality = most;
            out.why.push_back(because + ": " + to_string(most) + " at most");
        }
    };
    const double vram = static_cast<double>(hw.video_memory) / static_cast<double>(k_gib);
    // (Built-in graphics has none of its own to speak of: its score holds it down already.)
    if (!out.gpu.integrated && hw.video_memory != 0) {
        if (vram < 3.5) hold(GraphicsQuality::low, gib_text(hw.video_memory) + " GB on the card");
        else if (vram < 7.0) hold(GraphicsQuality::medium, gib_text(hw.video_memory) + " GB on the card");
        else if (vram < 9.5) hold(GraphicsQuality::high, gib_text(hw.video_memory) + " GB on the card");
    }
    if (!hw.mesh_shaders && !hw.software)
        hold(GraphicsQuality::medium, "no mesh shaders (an older card: geometry is drawn the slower way)");
    if (hw.system_memory != 0) {
        // (Built-in graphics' memory is the system's, set aside: counted with it.)
        const u64 all = hw.system_memory + (out.gpu.integrated ? hw.video_memory : 0);
        const double ram = static_cast<double>(all) / static_cast<double>(k_gib);
        if (ram < 5.5) hold(GraphicsQuality::low, gib_text(all) + " GB of RAM");
        else if (ram < 11.0) hold(GraphicsQuality::medium, gib_text(all) + " GB of RAM");
    }
    if (hw.cpu_threads != 0) {
        if (hw.cpu_threads < 4) hold(GraphicsQuality::low, std::to_string(hw.cpu_threads) + " CPU threads");
        else if (hw.cpu_threads < 6) hold(GraphicsQuality::medium, std::to_string(hw.cpu_threads) + " CPU threads");
    }
    return out;
}

std::string hardware_key(const Hardware& hw) {
    // (The picker's own version first: a game whose table or lines change picks again on Auto.)
    return "v" + std::to_string(k_picker_version) + "|" + hw.gpu + "|" + gib_text(hw.video_memory) + "|" + gib_text(hw.system_memory) + "|" + std::to_string(hw.cpu_threads) + "|" +
           std::to_string(hw.screen_width) + "x" + std::to_string(hw.screen_height) + (hw.software ? "|software" : "") +
           (hw.mesh_shaders ? "" : "|no mesh shaders");
}

std::string hardware_text(const Hardware& hw) {
    std::string out = hw.gpu.empty() ? std::string("graphics card not known") : hw.gpu;
    if (hw.software) out += " (no GPU: drawn by the CPU)";
    else if (hw.video_memory != 0) out += ", " + gib_text(hw.video_memory) + " GB";
    if (hw.system_memory != 0) out += "; " + gib_text(hw.system_memory) + " GB RAM";
    if (hw.cpu_threads != 0) out += "; " + std::to_string(hw.cpu_threads) + " threads";
    if (hw.screen_width != 0 && hw.screen_height != 0) {
        out += "; " + std::to_string(hw.screen_width) + " x " + std::to_string(hw.screen_height);
        if (hw.refresh_hz != 0) out += " at " + std::to_string(hw.refresh_hz) + " Hz";
    }
    return out;
}

void lay_graphics_quality(RenderSettings& s, GraphicsQuality quality) {
    // Lower only (Medium, Low): a value the world already has lower stays.
    const auto at_most = [](auto& value, auto most) { value = std::min(value, static_cast<std::remove_reference_t<decltype(value)>>(most)); };
    const auto at_least = [](auto& value, auto least) { value = std::max(value, static_cast<std::remove_reference_t<decltype(value)>>(least)); };
    // A value whose 0 is a choice of its own (nothing sways, always the far mesh, no time cap): 0 stays.
    const auto at_least_unless_off = [&](float& value, float least) {
        if (value != 0.0f) at_least(value, least);
    };
    // A limit whose 0 is none (the dearest): capped.
    const auto limit = [](float& value, float most) { value = value == 0.0f ? most : std::min(value, most); };
    // Edges from the finished image alone (a world with only multisampling gets that instead: never raw edges).
    const auto no_multisampling = [&s] {
        if (s.multisampling) s.antialiasing = true;
        s.multisampling = false;
    };
    switch (quality) {
    case GraphicsQuality::high: return; // the world's own, as authored
    case GraphicsQuality::ultra:
        // Budgets and reaches up (light and shadows keep up sooner, plants and hair finer and further);
        // a world that asks for more keeps it.
        at_least(s.shadow_pages_per_frame, 96u);
        at_least(s.gi_bricks_per_frame, 384u);
        at_least_unless_off(s.gi_ms_per_frame, 2.0f);
        at_least(s.cloud_steps, 64u);
        at_least(s.hair_detail, 4.0f);
        s.foliage_distance = std::min(2.0f, s.foliage_distance * 1.25f);
        at_least_unless_off(s.assembly_reach, 500.0f);
        at_least(s.planar_water_scale, 0.75f);
        at_least(s.local_shadow_faces_per_frame, 32u);
        at_most(s.local_shadow_small_texels, 0.75f);
        at_least(s.multisampling_surfaces, 4u);
        at_most(s.lod_error_pixels, 0.75f);
        at_least_unless_off(s.wind_distance, 200.0f);
        return;
    case GraphicsQuality::medium:
        s.glass_reflections = false; // (a window's mirrored view is a second drawing of the street: High and up)
        s.glass_back_walls = false;  // (and a cup's far wall a second drawing of the small glass)
        at_most(s.cloud_steps, 32u);
        at_most(s.planar_reflection_scale, 0.75f);
        limit(s.planar_reflection_far, 200.0f);
        at_most(s.planar_water_scale, 0.4f);
        at_most(s.planar_water_distance, 100.0f);
        at_most(s.planar_water_foliage, 30.0f);
        limit(s.gi_ms_per_frame, 1.0f);
        at_most(s.gi_bricks_per_frame, 192u);
        s.foliage_distance = std::max(std::min(s.foliage_distance, 0.25f), s.foliage_distance * 0.8f); // (not under its 0.25 floor)
        at_most(s.assembly_reach, 300.0f);
        at_most(s.hair_detail, 2.0f);
        // (What pays: 6 to 16% of a frame on the owner's RTX 5090, tools/graphics_cost_probe.py,
        // 2026-12-25, and the multisampled targets' memory.)
        no_multisampling();
        s.glossy_reflections = false; // (screen reflections stay, mirror sharp)
        s.water_high_clouds = false; // (0.2 ms at 4K on the RTX 5090, a lake over half the view: High and up)
        s.near_light = false; // (0.14 / 0.22 / 0.47 ms at 1080p / 1440p / 4K on the RTX 5090, about 0.6 / 1 ms on an RTX 3060: High and up)
        at_most(s.multisampling_surfaces, 2u);
        at_most(s.local_shadow_faces_per_frame, 16u);
        at_least(s.local_shadow_small_texels, 1.5f);
        at_most(s.wind_distance, 120.0f);
        s.far_field_distance *= 0.8f;
        at_least(s.shadow_edge_pixels, 3.5f); // (at 4K the ring from 8 m on starts at 3.6: close up alone)
        at_least(s.lod_error_pixels, 1.5f);
        return;
    case GraphicsQuality::low:
        at_most(s.cloud_steps, 24u);
        at_most(s.planar_reflection_scale, 0.5f);
        at_most(s.planar_reflection_distance, 30.0f);
        limit(s.planar_reflection_far, 120.0f);
        s.planar_water = false; // (the voxels' reflections stay)
        at_most(s.planar_water_scale, 0.4f);
        at_most(s.planar_water_distance, 100.0f);
        at_most(s.planar_water_foliage, 30.0f);
        s.skin_relief = false;
        // What pays, as Medium's: bounce light and rough reflections from the nearest voxels (with
        // their squares), no reflections of the screen where the voxels have them, the sun's edges
        // hard and without the contact shadows.
        no_multisampling();
        s.gi_smooth_cones = false;
        s.smooth_reflections = false;
        if (s.gi && s.voxel_world) s.screen_space_reflections = false; // (else water and wet ground would mirror nothing)
        s.glossy_reflections = false;
        s.glass_reflections = false;
        s.glass_back_walls = false;
        s.contact_shadows = false;
        s.water_high_clouds = false; // (as Medium)
        s.near_light = false; // (as Medium)
        s.shadow_softness = 0.0f;
        at_least(s.shadow_edge_pixels, 5.0f);
        limit(s.gi_ms_per_frame, 0.75f);
        at_most(s.gi_bricks_per_frame, 128u);
        at_most(s.shadow_pages_per_frame, 48u);
        at_most(s.wind_shadow_pages_per_frame, 16u);
        s.foliage_distance = std::max(std::min(s.foliage_distance, 0.25f), s.foliage_distance * 0.4f);
        at_most(s.assembly_reach, 200.0f);
        at_most(s.hair_detail, 1.5f);
        at_most(s.multisampling_surfaces, 2u);
        at_most(s.local_shadow_faces_per_frame, 8u);
        at_least(s.local_shadow_small_texels, 2.0f);
        at_most(s.wind_distance, 80.0f);
        s.far_field_distance *= 0.6f;
        at_least(s.lod_error_pixels, 2.0f);
        return;
    }
}

} // namespace giant::render
