#pragma once

#include <giant/render/renderer.h>

// A frame for the tests that read light off the picture: their bounds are for
// PBR Neutral's whole curve, not for the look a game starts with; and each
// pixel by its own light (no local exposure, on in a game).
inline giant::render::FrameInput measured_frame() {
    giant::render::FrameInput frame;
    frame.settings.tone_toe = 1.0f;
    frame.settings.local_exposure = false;
    return frame;
}
