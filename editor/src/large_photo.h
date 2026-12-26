// A picture larger than the window (take_photo's `scale`; photo mode's P): the
// whole frame drawn into an image of its own, up to eight times the window's
// pixels each way, so a poster is as sharp as the screen is.
//
// Not a loop that blocks a frame: start() makes the image, then the main loop
// draws the scene into it instead of the window, the game standing still (the
// window shows it averaged down meanwhile), until what the finer view asks for
// (finer clusters and textures, voxel light, ground tiles) has come in
// (settle), then copies it into a readback buffer in that same frame (drawn)
// and draws the window again. Once the GPU is done with the copy, frames
// later, poll() hands the pixels to PhotoWriter's thread to encode and write.
// The view is the one asked for: a copy, whatever is flown or set meanwhile.
//
// What goes by pixels on screen stays as wide as on the screen
// (render::FrameInput::picture_scale), and memory is looked at first
// (photo_scale_that_fits): a card without room takes the largest that fits.
#pragma once

#include "editor_commands.h"
#include "photo_mode.h"

#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace giant::editor {

// The largest side a picture may have (a texture's most).
inline constexpr u32 k_photo_most_side = 16384;

// The largest whole scale up to `asked` (at least 1) at which a picture of a `width` x `height` window
// is no longer than k_photo_most_side and fits the card: `frame_bytes` is what the renderer's frame of
// the window's size takes now (given back while the picture is drawn), `memory` the card's (budget 0:
// not known, taken to fit). A twentieth of the budget is left alone.
u32 photo_scale_that_fits(u32 asked, u32 width, u32 height, u64 frame_bytes, const rhi::VideoMemory& memory);

// When a view being drawn again and again has all it asked for: nothing coming in for k_quiet frames in
// a row (what the GPU asks for is known two frames later), or no less of it for k_stall frames (it is
// not coming: no room), or k_most frames.
class ViewSettle {
public:
    static constexpr u32 k_quiet = 4;
    static constexpr u32 k_stall = 40;
    static constexpr u32 k_most = 400;
    void begin() { *this = {}; }
    // The frame before's `busy` (what was still coming in). True: settled.
    bool settled(u64 busy);
    u32 frames() const { return m_frames; }
    bool gave_up() const { return m_gave_up; } // settled with some of it still coming

private:
    u64 m_least = std::numeric_limits<u64>::max();
    u32 m_frames = 0, m_quiet = 0, m_flat = 0;
    bool m_gave_up = false;
};

struct LargePhotoJob {
    std::filesystem::path path; // taken already (an empty file), written over once it is there
    u32 width = 0, height = 0;  // the picture's
    u32 scale = 1;              // the window's pixels times this
    PhotoMode mode;             // as it was (off: the camera's own view)
    EditorCamera camera;        // the game's
    bool ui = false;            // the game's UI drawn in it
    // What it is of; when one of these is another, it is given up.
    u64 scene_generation = 0;
    bool playing = false;
    u32 menu = 0;  // the game menu open (GameMenus::Menu)
    u64 loads = 0; // games loaded
    std::string cutscene; // the one playing (none: empty)
};

class LargePhoto {
public:
    explicit LargePhoto(rhi::Device& device) : m_device(device) {}
    ~LargePhoto(); // (one under way is given up; finish() first to keep one already drawn)
    LargePhoto(const LargePhoto&) = delete;
    LargePhoto& operator=(const LargePhoto&) = delete;

    // Its image and readback buffer made. Empty: begun; else why not (no room, or one is under way).
    std::string start(LargePhotoJob job);
    // Frames are drawn into target(), the game standing still.
    bool taking() const { return m_stage == Stage::taking; }
    // Not done yet: taking, or read back from the GPU.
    bool running() const { return m_stage != Stage::idle; }
    const LargePhotoJob& job() const { return m_job; }
    rhi::TextureHandle target() const { return m_target; }
    // While taking, before the frame is drawn: how much was still coming in for the frame before.
    // (Past k_most_seconds of it, taken as it is: a frame may take a slow card a quarter of a second.)
    static constexpr double k_most_seconds = 15.0;
    static constexpr double k_most_frame = 1.0; // (a frame counts for no more: a PC that slept is no time drawn)
    void settle(u64 busy, double seconds = 0.0);
    // The frame about to be drawn is the one kept.
    bool keeps() const { return m_keep; }
    // After the frame was recorded into target(), before it ends.
    void drawn(rhi::CommandList& list);
    // Each frame: the pixels handed to `writer` once the GPU is done. True: just now.
    bool poll(PhotoWriter& writer);
    // The program's end, the GPU idle: one drawn already is read and handed to `writer`, one not is given up.
    void finish(PhotoWriter& writer);
    // Given up (its empty file removed). Nothing when none is under way.
    void cancel(const std::string& why);
    u32 frames() const { return m_settle.frames(); }
    bool gave_up() const { return m_settle.gave_up() || m_seconds >= k_most_seconds; }
    const std::string& last_error() const { return m_error; } // the last one's, "" when it went well

private:
    enum class Stage : u8 { idle, taking, reading };
    void release();
    bool hand_over(rhi::TextureReadbacks::Status status, std::vector<u8>& pixels, PhotoWriter& writer);

    rhi::Device& m_device;
    Stage m_stage = Stage::idle;
    LargePhotoJob m_job;
    rhi::TextureHandle m_target;
    rhi::TextureReadbacks m_readbacks;
    u64 m_ticket = 0;
    ViewSettle m_settle;
    double m_seconds = 0.0; // drawn for it
    bool m_keep = false;
    std::string m_error;
};

// `camera` as `as` while this lives (null: left alone), then as it was.
class CameraHeld {
public:
    CameraHeld(EditorCamera& camera, const EditorCamera* as) : m_camera(camera), m_kept(camera), m_on(as != nullptr) {
        if (m_on) camera = *as;
    }
    ~CameraHeld() {
        if (m_on) m_camera = m_kept;
    }
    CameraHeld(const CameraHeld&) = delete;
    CameraHeld& operator=(const CameraHeld&) = delete;

private:
    EditorCamera& m_camera;
    EditorCamera m_kept;
    bool m_on;
};

// `list` as drawn on a target `scale` times the size (`vertices` and `commands` hold it).
rhi::UiDrawList scaled_ui(const rhi::UiDrawList& list, float scale, std::vector<rhi::UiVertex>& vertices,
                          std::vector<rhi::UiDrawCommand>& commands);

} // namespace giant::editor
