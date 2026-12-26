// A UI frame drawn by the processor into a picture, without a graphics device: the start screen is up
// while the graphics driver is busy compiling and holds every frame drawn through it back.
#pragma once

#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <functional>
#include <span>
#include <vector>

namespace giant::editor {

// A texture's pixels, rgba8, rows top to bottom.
struct SoftTexture {
    u32 width = 0, height = 0;
    std::span<const u8> rgba;
};

// Draws `ui` over `pixels` (width x height, 0x00RRGGBB each) as the graphics device's UI shader does
// into an rgba8 target: triangles with the colour times the texture, blended as they are. What a
// texture's id stands for is asked of `texture` once a command (an empty one: the command is
// skipped). Of UiShade only `plain` (what panels use), and no colour filter.
void draw_ui_soft(const rhi::UiFrame& ui, const std::function<SoftTexture(rhi::TextureId)>& texture,
                  std::span<u32> pixels, u32 width, u32 height);

} // namespace giant::editor
