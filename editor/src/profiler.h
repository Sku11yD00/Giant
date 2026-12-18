// The profiler (Unity's and Godot's): the last k_frames frames kept whole,
// each with its main-thread phases (FramePhase, the renderer's sections,
// the terrain's parts), its GPU passes (timestamps: the newest finished
// frame's, a frame or two before), the main thread's CPU time and what the
// device did; and hitches caught as they happen (a frame over the hitch
// line: one and a half times the median and 2 ms over it, or a line set)
// with the frames before and after them (after: the GPU's numbers come a
// frame or two late, so the hitch's own GPU work is in those), kept apart so a stutter is there to look at
// after it scrolled away. Paused, nothing is added (the frame times the
// gates read go on). Written out as a Chrome trace (chrome://tracing,
// Perfetto: the phases laid end to end in their order, the GPU's passes on
// a track of their own) by save_profile. The panel draws it (Debug >
// Profiler); get_profiler reads it. View state: nothing is undoable.
//
// Cost: a frame's record copies about a kilobyte into a ring made up front
// (the captures' room too: a hitch allocates nothing) and looks its GPU
// passes' names up where they were the frame before (no allocation once
// each has been seen); the median is found again every 60 frames.
#pragma once

#include "editor_commands.h"

#include "giant/rhi/rhi.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace giant::editor {

class Profiler {
public:
    static constexpr usize k_frames = 600;       // 10 s at 60 frames a second
    static constexpr usize k_gpu_passes = rhi::k_max_gpu_timings;
    static constexpr usize k_gpu_names = 256;    // pass names kept (more: counted as "other")
    static constexpr usize k_captures = 16;      // hitches kept (the oldest let go)
    static constexpr usize k_capture_before = 2; // frames kept before each
    static constexpr usize k_capture_after = 2;  // and after (filled in as they come)
    static constexpr usize k_median_every = 60;

    struct GpuSlice {
        u16 name = 0; // into gpu_names()
        float ms = 0.0f;
    };
    struct Frame {
        u64 index = 0;      // counted from 0, ever (as FrameTimes::count)
        float ms = 0.0f;    // the whole frame, wall clock
        float cpu_ms = 0.0f; // the main thread's CPU time
        float gpu_ms = 0.0f;
        FramePhaseMs phases{};
        FrameDevice device{};
        u8 gpu_count = 0;
        std::array<GpuSlice, k_gpu_passes> gpu{};
        bool window = false; // the window itself was handled (a long `events` is the desktop's)
        bool hitch = false;
    };
    struct Capture {
        u64 index = 0;    // the hitch's frame
        float line_ms = 0.0f; // the hitch line it went over
        std::vector<Frame> frames; // the frames before it, it, then those after it as they come (room made up front)
        usize hitch_at = 0;        // where it is among them
    };

    Profiler();

    // Each frame, after it is timed.
    void record(float frame_ms, const FramePhaseMs& phases, float cpu_ms, const FrameDevice& device, bool window,
                float gpu_ms, std::span<const rhi::GpuTiming> gpu);

    bool paused() const { return m_paused; }
    void set_paused(bool paused) { m_paused = paused; }
    // The hitch line: 0 finds it from the median (one and a half times it, and 2 ms over it); else ms.
    float hitch_ms() const { return m_hitch_ms; }
    void set_hitch_ms(float ms) { m_hitch_ms = ms; }
    float line_ms() const; // the line now
    float median_ms() const { return m_median; }
    void clear(); // frames and captures let go (the counts go on)

    u64 recorded() const { return m_recorded; } // frames recorded, ever (not those paused)
    u64 hitches() const { return m_hitches; }   // caught, ever
    usize size() const { return static_cast<usize>(std::min<u64>(m_count, k_frames)); }
    // The `i`th frame kept, oldest first (under size()).
    const Frame& frame(usize i) const;
    const Frame* find(u64 index) const; // that frame, if kept
    usize capture_count() const { return m_capture_count; }
    const Capture& capture(usize i) const; // oldest first (under capture_count())
    std::optional<usize> capture_of(u64 index) const; // the capture of the hitch at frame `index`, if kept
    const std::vector<std::string>& gpu_names() const { return m_gpu_names; }

    // A Chrome trace (JSON) of `frames` (each laid after the one before by its time).
    std::string chrome_trace(std::span<const Frame* const> frames) const;

private:
    u16 name_of(std::string_view name);
    Capture& capture_slot(usize i) { return m_captures[(m_capture_head + i) % k_captures]; }
    std::vector<Frame> m_ring;
    u64 m_count = 0; // in the ring, ever
    u64 m_recorded = 0;
    u64 m_hitches = 0;
    u64 m_frame_index = 0; // every frame, paused or not
    bool m_paused = false;
    float m_hitch_ms = 0.0f;
    float m_median = 0.0f;
    std::vector<float> m_sorted; // (the median's scratch)
    std::vector<std::string> m_gpu_names;
    std::array<u16, k_gpu_passes * 2> m_last_gpu{}; // the last frame's passes' names, in their order
    std::array<u16, k_gpu_passes * 2> m_last_other{}; // (those past the most: which of m_other_names)
    std::array<u8, k_gpu_names> m_slot_of{};        // (record's: a name's place in the frame + 1)
    std::vector<Capture> m_captures; // k_captures, a ring from m_capture_head
    usize m_capture_head = 0, m_capture_count = 0;
    std::vector<std::string> m_other_names; // passes past k_gpu_names (so they are not looked for again), at most 1024
};

} // namespace giant::editor
