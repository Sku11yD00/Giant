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
    // NVIDIA
    {"rtx 2060", 80},          {"rtx 2060 super", 92},     {"rtx 2070", 98},          {"rtx 2070 super", 110},
    {"rtx 2080", 120},         {"rtx 2080 super", 127},    {"rtx 2080 ti", 150},      {"rtx 3050", 62},
    {"rtx 3060", 100},         {"rtx 3060 ti", 120},       {"rtx 3070", 135},         {"rtx 3070 ti", 143},
    {"rtx 3080", 170},         {"rtx 3080 ti", 190},       {"rtx 3090", 195},         {"rtx 3090 ti", 210},
    {"rtx 4050", 85},          {"rtx 4060", 118},          {"rtx 4060 ti", 140},      {"rtx 4070", 175},
    {"rtx 4070 super", 200},   {"rtx 4070 ti", 215},       {"rtx 4070 ti super", 230}, {"rtx 4080", 265},
    {"rtx 4080 super", 270},   {"rtx 4090", 360},          {"rtx 5050", 110},         {"rtx 5060", 140},
    {"rtx 5060 ti", 165},      {"rtx 5070", 210},          {"rtx 5070 ti", 260},      {"rtx 5080", 290},
    {"rtx 5090", 460},         {"gtx 1650", 40},           {"gtx 1660", 55},          {"gtx 1660 super", 62},
    {"gtx 1660 ti", 62},       {"gtx 1060", 45},           {"gtx 1070", 60},          {"gtx 1080", 75},
    {"gtx 1080 ti", 95},       {"rtx a2000", 70},          {"rtx a4000", 125},        {"rtx a5000", 165},
    {"rtx a6000", 200},
    // AMD
    {"rx 6400", 38},           {"rx 6500 xt", 42},         {"rx 6600", 100},          {"rx 6600 xt", 115},
    {"rx 6650 xt", 120},       {"rx 6700", 130},           {"rx 6700 xt", 140},       {"rx 6750 xt", 148},
    {"rx 6800", 175},          {"rx 6800 xt", 200},        {"rx 6900 xt", 215},       {"rx 6950 xt", 230},
    {"rx 7600", 120},          {"rx 7600 xt", 125},        {"rx 7700", 150},          {"rx 7700 xt", 165},
    {"rx 7800 xt", 200},       {"rx 7900 gre", 225},       {"rx 7900 xt", 260},       {"rx 7900 xtx", 300},
    {"rx 9060 xt", 165},       {"rx 9070", 255},           {"rx 9070 xt", 280},       {"rx 5500 xt", 50},
    {"rx 5600 xt", 75},        {"rx 5700", 85},            {"rx 5700 xt", 95},        {"rx 580", 40},
    {"radeon 890m", 35, true}, {"radeon 880m", 32, true},  {"radeon 780m", 30, true}, {"radeon 760m", 25, true},
    {"radeon 680m", 25, true}, {"radeon 660m", 18, true},  {"radeon graphics", 15, true},
    {"radeon 8060s", 105, true}, {"radeon 8050s", 85, true}, // (Strix Halo: big integrated graphics)
    {"amd custom gpu 0405", 15, true}, // (the Steam Deck's)
    // Intel
    {"arc a310", 32},          {"arc a380", 40},           {"arc a580", 90},          {"arc a750", 105},
    {"arc a770", 115},         {"arc b570", 115},          {"arc b580", 130},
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

// Where `card` is found in `words`, as a run of whole words not followed by a qualifier.
bool found_in(std::span<const std::string> words, std::span<const std::string> card) {
    if (card.empty() || card.size() > words.size()) return false;
    for (usize at = 0; at + card.size() <= words.size(); ++at) {
        if (!std::equal(card.begin(), card.end(), words.begin() + static_cast<std::ptrdiff_t>(at))) continue;
        const usize next = at + card.size();
        if (next < words.size() && qualifier(words[next])) continue;
        return true;
    }
    return false;
}

const Card* card_in(std::span<const std::string> words) {
    const Card* best = nullptr;
    usize best_words = 0;
    for (const Card& card : k_cards) {
        const std::vector<std::string> card_words = words_of(card.name);
        if (card_words.size() > best_words && found_in(words, card_words)) {
            best = &card;
            best_words = card_words.size();
        }
    }
    return best;
}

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
    out.laptop = std::find(words.begin(), words.end(), "laptop") != words.end() ||
                 std::find(words.begin(), words.end(), "mobile") != words.end();
    const Card* card = card_in(words);
    if (card == nullptr) {
        // A laptop's AMD card is named as the desktop's with an M or S glued on ("rx 6600m",
        // "rx 6800s"): found as that one, slower.
        bool unglued = false;
        for (std::string& w : words) {
            if (w.size() >= 4 && (w.back() == 'm' || w.back() == 's') &&
                std::all_of(w.begin(), w.end() - 1, [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
                w.pop_back();
                unglued = true;
            }
        }
        if (unglued) {
            card = card_in(words);
            if (card != nullptr && !card->integrated) out.laptop = true;
            else card = nullptr;
        }
    }
    if (card != nullptr) {
        out.known = true;
        out.matched = card->name;
        out.integrated = card->integrated;
        out.score = card->score;
        // A laptop's card runs on less power than its desktop namesake (and its RTX 4080/4090
        // are smaller chips altogether): about two thirds.
        if (out.laptop && !out.integrated) out.score *= 0.65f;
        return out;
    }
    // Not in the table (newer than it, or rare): by its own memory, which grows with a card's class.
    // Under 2 GiB of its own is built-in graphics sharing the system's.
    const double gib = static_cast<double>(video_memory) / static_cast<double>(k_gib);
    out.integrated = gib < 1.9;
    out.score = out.integrated ? 15.0f
                : gib >= 20.0  ? 260.0f
                : gib >= 15.0  ? 200.0f
                : gib >= 11.0  ? 140.0f
                : gib >= 9.5   ? 130.0f
                : gib >= 7.5   ? 100.0f
                : gib >= 5.5   ? 75.0f
                : gib >= 3.5   ? 50.0f
                               : 35.0f;
    // (An Intel card that is not an Arc, by any name, is its built-in graphics.)
    if (vendor == k_vendor_intel && std::find(words.begin(), words.end(), "arc") == words.end()) {
        out.integrated = true;
        out.score = std::min(out.score, 15.0f);
    }
    if (out.laptop && !out.integrated) out.score *= 0.65f;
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
    if (hw.system_memory != 0) {
        const double ram = static_cast<double>(hw.system_memory) / static_cast<double>(k_gib);
        if (ram < 5.5) hold(GraphicsQuality::low, gib_text(hw.system_memory) + " GB of RAM");
        else if (ram < 11.0) hold(GraphicsQuality::medium, gib_text(hw.system_memory) + " GB of RAM");
    }
    if (hw.cpu_threads != 0) {
        if (hw.cpu_threads < 4) hold(GraphicsQuality::low, std::to_string(hw.cpu_threads) + " CPU threads");
        else if (hw.cpu_threads < 6) hold(GraphicsQuality::medium, std::to_string(hw.cpu_threads) + " CPU threads");
    }
    return out;
}

std::string hardware_key(const Hardware& hw) {
    return hw.gpu + "|" + gib_text(hw.video_memory) + "|" + gib_text(hw.system_memory) + "|" + std::to_string(hw.cpu_threads) + "|" +
           std::to_string(hw.screen_width) + "x" + std::to_string(hw.screen_height) + (hw.software ? "|software" : "");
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
    switch (quality) {
    case GraphicsQuality::high: return; // the world's own, as authored
    case GraphicsQuality::ultra:
        // Budgets and reaches up (light and shadows keep up sooner, plants and hair finer and further);
        // a world that asks for more keeps it.
        at_least(s.shadow_pages_per_frame, 96u);
        at_least(s.gi_bricks_per_frame, 384u);
        at_least(s.gi_ms_per_frame, 2.0f);
        at_least(s.cloud_steps, 64u);
        at_least(s.hair_detail, 4.0f);
        s.foliage_distance = std::min(2.0f, s.foliage_distance * 1.25f);
        at_least(s.assembly_reach, 500.0f);
        at_least(s.planar_water_scale, 0.75f);
        at_least(s.local_shadow_faces_per_frame, 32u);
        at_most(s.local_shadow_small_texels, 0.75f);
        at_least(s.multisampling_surfaces, 4u);
        at_most(s.lod_error_pixels, 0.75f);
        at_least(s.wind_distance, 200.0f);
        return;
    case GraphicsQuality::medium:
        at_most(s.cloud_steps, 32u);
        at_most(s.planar_reflection_scale, 0.75f);
        at_most(s.planar_reflection_far, 200.0f);
        at_most(s.planar_water_scale, 0.4f);
        at_most(s.planar_water_distance, 100.0f);
        at_most(s.planar_water_foliage, 30.0f);
        at_most(s.gi_ms_per_frame, 1.0f);
        at_most(s.gi_bricks_per_frame, 192u);
        s.foliage_distance = std::max(std::min(s.foliage_distance, 0.25f), s.foliage_distance * 0.8f); // (not under its 0.25 floor)
        at_most(s.assembly_reach, 300.0f);
        at_most(s.hair_detail, 2.0f);
        at_most(s.multisampling_surfaces, 2u);
        at_most(s.local_shadow_faces_per_frame, 16u);
        at_least(s.local_shadow_small_texels, 1.5f);
        at_most(s.air_light_distance, 200.0f);
        at_most(s.wind_distance, 120.0f);
        s.far_field_distance *= 0.8f;
        at_least(s.lod_error_pixels, 1.5f);
        return;
    case GraphicsQuality::low:
        at_most(s.cloud_steps, 24u);
        at_most(s.planar_reflection_scale, 0.5f);
        at_most(s.planar_reflection_distance, 30.0f);
        at_most(s.planar_reflection_far, 120.0f);
        s.planar_water = false; // (the water's screen and voxel reflections stay)
        at_most(s.planar_water_scale, 0.4f);
        at_most(s.planar_water_distance, 100.0f);
        at_most(s.planar_water_foliage, 30.0f);
        s.glossy_reflections = false;
        s.skin_relief = false;
        at_most(s.gi_ms_per_frame, 0.75f);
        at_most(s.gi_bricks_per_frame, 128u);
        at_most(s.shadow_pages_per_frame, 48u);
        at_most(s.wind_shadow_pages_per_frame, 16u);
        s.foliage_distance = std::max(std::min(s.foliage_distance, 0.25f), s.foliage_distance * 0.6f);
        at_most(s.assembly_reach, 200.0f);
        at_most(s.hair_detail, 1.5f);
        at_most(s.multisampling_surfaces, 2u);
        at_most(s.local_shadow_faces_per_frame, 8u);
        at_least(s.local_shadow_small_texels, 2.0f);
        at_most(s.air_light_distance, 120.0f);
        at_most(s.wind_distance, 80.0f);
        s.far_field_distance *= 0.6f;
        at_most(s.ambient_occlusion_radius, 0.75f);
        at_least(s.lod_error_pixels, 2.0f);
        return;
    }
}

float graphics_budget_scale(GraphicsQuality quality) {
    switch (quality) {
    case GraphicsQuality::low: return 0.5f;
    case GraphicsQuality::medium: return 0.75f;
    case GraphicsQuality::high: return 1.0f;
    case GraphicsQuality::ultra: return 1.25f;
    }
    return 1.0f;
}

} // namespace giant::render
