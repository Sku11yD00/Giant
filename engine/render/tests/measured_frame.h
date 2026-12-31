#pragma once

#include <giant/render/renderer.h>

// A frame for the tests that read light off the picture: their bounds are for
// PBR Neutral's whole curve, not for the look a game starts with.
inline giant::render::FrameInput measured_frame() {
    giant::render::FrameInput frame;
    frame.settings.tone_toe = 1.0f;
    return frame;
}
