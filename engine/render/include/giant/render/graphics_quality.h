// The player's graphics quality, picked for the PC a game runs on.
//
// A game started for the first time (and again whenever the PC it runs on
// is another: a new graphics card, more memory, a bigger screen) looks at
// the hardware it has (Hardware: the graphics card by name, its own memory,
// the system's memory, the CPU's threads, the screen's size) and picks the
// level that card holds at the screen's size at 60 frames a second
// (pick_graphics); the player can pick another in the game's settings.
//
// The levels change what a frame costs, not how the world is made to look:
// the world's own render settings are High, as authored (tuned for the most
// common Steam PC, an RTX 3060 at 1080p); Medium and Low draw plants, hair,
// mirrors and clouds less far and less finely, update light and shadows
// less a frame and leave out the finest work on edges, reflections and
// shadows, and Ultra more (lay_graphics_quality). Its colour, exposure and
// tone are never touched, nor what is lit at all. A level changed in play is a moment's
// work: the shadow pages are drawn again (the LOD error differs) and the
// mirrors' images made at their new size, once, in the menu. The picture is always drawn at the screen's own
// size: no level renders smaller and scales up, and none blends frames
// (no TAA). Supersampling is never picked: it stays the player's own.
#pragma once

#include "giant/core/types.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::render {

struct RenderSettings;

enum class GraphicsQuality : u8 { low, medium, high, ultra };
inline constexpr u32 k_graphics_quality_count = 4;
inline constexpr const char* k_graphics_quality_names[k_graphics_quality_count] = {"low", "medium", "high", "ultra"};
const char* to_string(GraphicsQuality quality);
std::optional<GraphicsQuality> graphics_quality_from_string(std::string_view name);

// What the PC has, as the program found it (zero: not known).
struct Hardware {
    std::string gpu;          // the graphics card's name as the driver gives it ("NVIDIA GeForce RTX 3060")
    u32 gpu_vendor = 0;       // PCI vendor: 0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel
    u64 video_memory = 0;     // the card's own, bytes
    bool software = false;    // no GPU: drawn by the CPU (WARP)
    u64 system_memory = 0;    // bytes
    u32 cpu_threads = 0;
    u32 screen_width = 0;     // pixels, of the screen the game's window is on
    u32 screen_height = 0;
    u32 refresh_hz = 0;
    // The card draws geometry with mesh shaders (DirectX 12 Ultimate: RTX 20 and later, RX 6000 and
    // later, Arc). Without them it takes the slower vertex path: Medium at most.
    bool mesh_shaders = true;
    bool operator==(const Hardware&) const = default;
};
inline constexpr u32 k_vendor_nvidia = 0x10DE, k_vendor_amd = 0x1002, k_vendor_intel = 0x8086;

// How fast a graphics card draws, against an RTX 3060 (100), by its name (a table of the cards
// of the last eight years: NVIDIA RTX 20 to 50, AMD RX 6000 to 9000, Intel Arc, the integrated
// ones), or, for a card not in it, by its memory.
struct GpuRating {
    float score = 0.0f;
    bool known = false;      // found in the table by name (else guessed from its memory)
    bool integrated = false; // shares the system's memory (a laptop's or a desktop's built-in graphics)
    bool laptop = false;     // a laptop's card: slower than the desktop one of the same name
    std::string matched;     // the table's name it was found by ("rtx 3060"); empty: guessed
};
GpuRating rate_gpu(std::string_view name, u32 vendor, u64 video_memory, bool software = false);

// What a level needs of the card's score at 1920 x 1080, 60 frames a second: more pixels need
// more (by pixels^0.75: a frame's cost does not all grow with them).
inline constexpr float k_score_for_medium = 55.0f;
inline constexpr float k_score_for_high = 95.0f;
inline constexpr float k_score_for_ultra = 150.0f;
float score_needed(GraphicsQuality quality, u32 width, u32 height);

struct GraphicsPick {
    GraphicsQuality quality = GraphicsQuality::high;
    GraphicsQuality by_gpu = GraphicsQuality::high; // what the card alone holds at the screen's size
    GpuRating gpu;
    std::vector<std::string> why; // each reason it is what it is, in plain words (the log's, get_graphics')
};
// The level for `hardware`: the highest the card holds at the screen's size (1920 x 1080 when
// not known), then held down by too little memory on the card (Ultra needs 9.5 GiB, High 7,
// Medium 3.5), in the system (under 11 GiB: Medium at most, under 5.5: Low; built-in graphics'
// own counted with it), too few CPU threads (under 6: Medium at most, under 4: Low) or no mesh
// shaders (Medium at most).
GraphicsPick pick_graphics(const Hardware& hardware);

// Raised whenever the table, the lines or what the levels cost change: a game on Auto then picks again.
inline constexpr u32 k_picker_version = 2; // (2: Medium and Low made cheaper)

// A line that is the same while the hardware is (the card, its memory and the system's in whole
// GiB, the threads, the screen's size): a game picks again on Auto when it is not what it picked for.
std::string hardware_key(const Hardware& hardware);
// "NVIDIA GeForce RTX 3060, 12 GB; 16 GB RAM; 16 threads; 1920 x 1080 at 144 Hz".
std::string hardware_text(const Hardware& hardware);

// `quality` laid over `settings` (the world's own, as authored): High leaves them as they are;
// Medium and Low only lower costs (a value already lower stays; a limit of 0, none, is capped),
// Ultra only raises budgets and reaches (a value already higher stays, and 0 where 0 is a choice:
// nothing sways, no GI time cap, always the far mesh). Nothing that sets the look (exposure, tone,
// colour, light, bounce light, ambient occlusion). Turned off: on Medium multisampling (edges are
// smoothed from the finished image) and blurred screen reflections; on Low also screen reflections
// (the voxels' and mirrors' stay), bounce light's and reflections' smooth sampling, contact shadows,
// the sun shadows' soft edges, water's mirror and skin relief.
void lay_graphics_quality(RenderSettings& settings, GraphicsQuality quality);

} // namespace giant::render
