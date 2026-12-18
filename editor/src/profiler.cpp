#include "profiler.h"

#include "giant/ai/json.h"
#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

Profiler::Profiler() : m_ring(k_frames) {
    m_sorted.reserve(k_frames);
    m_gpu_names.reserve(k_gpu_names);
    m_captures.resize(k_captures);
    for (Capture& c : m_captures) c.frames.reserve(k_capture_before + 1 + k_capture_after);
    m_other_names.reserve(64);
}

const Profiler::Capture& Profiler::capture(usize i) const {
    GIANT_ASSERT(i < m_capture_count, "a capture past those kept");
    return m_captures[(m_capture_head + i) % k_captures];
}

std::optional<usize> Profiler::capture_of(u64 index) const {
    for (usize i = 0; i < m_capture_count; ++i)
        if (capture(i).index == index) return i;
    return std::nullopt;
}

u16 Profiler::name_of(std::string_view name) {
    for (usize i = 0; i < m_gpu_names.size(); ++i)
        if (m_gpu_names[i] == name) return static_cast<u16>(i);
    if (m_gpu_names.size() + 1 >= k_gpu_names) {
        // (The last name kept is "other": every pass past the most.)
        if (m_gpu_names.size() + 1 == k_gpu_names) m_gpu_names.emplace_back("other");
        if (m_other_names.size() < 1024 && std::find(m_other_names.begin(), m_other_names.end(), name) == m_other_names.end())
            m_other_names.emplace_back(name);
        return static_cast<u16>(k_gpu_names - 1);
    }
    m_gpu_names.emplace_back(name);
    return static_cast<u16>(m_gpu_names.size() - 1);
}

float Profiler::line_ms() const {
    if (m_hitch_ms > 0.0f) return m_hitch_ms;
    if (m_median <= 0.0f) return 0.0f; // (not known yet: nothing is a hitch)
    return std::max(1.5f * m_median, m_median + 2.0f);
}

void Profiler::clear() {
    m_count = 0;
    m_median = 0.0f;
    m_capture_head = m_capture_count = 0;
}

const Profiler::Frame& Profiler::frame(usize i) const {
    GIANT_ASSERT(i < size(), "a profiler frame past those kept");
    const u64 start = m_count > k_frames ? m_count - k_frames : 0;
    return m_ring[static_cast<usize>((start + i) % k_frames)];
}

const Profiler::Frame* Profiler::find(u64 index) const {
    for (usize i = 0; i < size(); ++i) {
        const Frame& f = frame(i);
        if (f.index == index) return &f;
    }
    return nullptr;
}

void Profiler::record(float frame_ms, const FramePhaseMs& phases, float cpu_ms, const FrameDevice& device, bool window,
                      float gpu_ms, std::span<const rhi::GpuTiming> gpu) {
    const u64 index = m_frame_index++;
    if (m_paused) return;
    const auto finite = [](float v) { return std::isfinite(v) ? std::max(v, 0.0f) : 0.0f; };
    Frame& f = m_ring[static_cast<usize>(m_count % k_frames)];
    f.index = index;
    f.ms = finite(frame_ms);
    f.cpu_ms = finite(cpu_ms);
    f.gpu_ms = finite(gpu_ms);
    for (usize i = 0; i < phases.size(); ++i) f.phases[i] = finite(phases[i]);
    f.device = device;
    f.window = window;
    // The GPU's passes, one a name (a pass run twice: its times summed).
    // (A pass is mostly where it was the frame before: its name is found there first, not among all.)
    f.gpu_count = 0;
    usize n = 0;
    for (const rhi::GpuTiming& t : gpu) {
        u16 name = 0;
        if (n < m_last_gpu.size() && m_last_gpu[n] < m_gpu_names.size() &&
            (m_gpu_names[m_last_gpu[n]] == t.name ||
             (m_last_gpu[n] == k_gpu_names - 1 && m_last_other[n] < m_other_names.size() && m_other_names[m_last_other[n]] == t.name))) {
            name = m_last_gpu[n];
        } else {
            name = name_of(t.name);
            if (n < m_last_gpu.size()) {
                m_last_gpu[n] = name;
                if (name == k_gpu_names - 1) { // (one past the most: where it is among those, for next time)
                    const auto at = std::find(m_other_names.begin(), m_other_names.end(), t.name);
                    m_last_other[n] = static_cast<u16>(at - m_other_names.begin());
                }
            }
        }
        ++n;
        if (m_slot_of[name] != 0) {
            f.gpu[m_slot_of[name] - 1].ms += finite(t.ms); // (run twice: summed)
        } else if (f.gpu_count < k_gpu_passes) {
            f.gpu[f.gpu_count++] = {name, finite(t.ms)};
            m_slot_of[name] = f.gpu_count;
        }
    }
    for (u8 k = 0; k < f.gpu_count; ++k) m_slot_of[f.gpu[k].name] = 0;
    ++m_count;
    ++m_recorded;
    // The median again now and then (and soon after starting).
    if (m_count % k_median_every == 0 || m_count == 10) {
        m_sorted.clear();
        for (usize i = 0; i < size(); ++i) m_sorted.push_back(frame(i).ms);
        const auto mid = m_sorted.begin() + static_cast<std::ptrdiff_t>(m_sorted.size() / 2);
        std::nth_element(m_sorted.begin(), mid, m_sorted.end());
        m_median = *mid;
    }
    const float line = line_ms();
    f.hitch = line > 0.0f && f.ms > line;
    // Captures still waiting for frames after their hitch get this one (marked: it may be a hitch too).
    for (usize i = 0; i < m_capture_count; ++i) {
        Capture& c = capture_slot(i);
        if (c.frames.size() < c.hitch_at + 1 + k_capture_after) c.frames.push_back(f);
    }
    if (!f.hitch) return;
    ++m_hitches;
    // Caught: it and the frames before it (those after come), in the oldest capture's room when full.
    if (m_capture_count == k_captures) m_capture_head = (m_capture_head + 1) % k_captures;
    else ++m_capture_count;
    Capture& c = capture_slot(m_capture_count - 1);
    c.index = index;
    c.line_ms = line;
    c.frames.clear(); // (its room kept)
    const usize kept = size();
    const usize before = std::min(k_capture_before, kept - 1);
    for (usize i = kept - 1 - before; i < kept; ++i) c.frames.push_back(frame(i));
    c.hitch_at = before;
}

std::string Profiler::chrome_trace(std::span<const Frame* const> frames) const {
    using ai::Json;
    Json events = Json::array();
    const auto name_thread = [&](int tid, const char* name) {
        events.push_back({{"ph", "M"}, {"name", "thread_name"}, {"pid", 1}, {"tid", tid}, {"args", {{"name", name}}}});
    };
    name_thread(1, "main thread");
    name_thread(2, "GPU (a frame or two behind)");
    const auto slice = [&](const std::string& name, const char* cat, int tid, double start_us, double ms, Json args = nullptr) {
        Json e{{"name", name}, {"cat", cat}, {"ph", "X"}, {"pid", 1}, {"tid", tid}, {"ts", start_us}, {"dur", ms * 1000.0}};
        if (!args.is_null()) e["args"] = std::move(args);
        events.push_back(std::move(e));
    };
    double at = 0.0; // microseconds
    for (const Frame* f : frames) {
        if (f == nullptr) continue;
        Json args{{"index", f->index}, {"cpu_ms", f->cpu_ms}, {"gpu_ms", f->gpu_ms}, {"hitch", f->hitch},
                  {"gpu_wait_ms", f->device.wait_ms}, {"created", f->device.created}, {"released", f->device.released}};
        slice("frame " + std::to_string(f->index), "frame", 1, at, f->ms, std::move(args));
        // The phases end to end in their order; the renderer's sections inside `render`, the terrain's parts inside `terrain`.
        // (Each kept inside the frame: the phases are timed from mark to mark, the frame from start to start.)
        const double end = at + static_cast<double>(f->ms) * 1000.0;
        double t = at;
        for (usize p = 0; p < k_frame_render_parts; ++p) {
            const double ms = std::min<double>(f->phases[p], (end - t) / 1000.0);
            if (ms <= 0.0) continue;
            slice(frame_phase_name(p), "cpu", 1, t, ms);
            const bool render = p == static_cast<usize>(FramePhase::render);
            const bool terrain = p == static_cast<usize>(FramePhase::terrain);
            if (render || terrain) {
                const usize from = render ? k_frame_render_parts : k_frame_terrain_parts;
                const usize to = render ? k_frame_terrain_parts : k_frame_phases;
                double inner = t;
                for (usize q = from; q < to; ++q) {
                    const double part = std::min<double>(f->phases[q], t + ms * 1000.0 - inner > 0.0 ? (t + ms * 1000.0 - inner) / 1000.0 : 0.0);
                    if (part <= 0.0) continue;
                    slice(frame_phase_name(q), "cpu", 1, inner, part);
                    inner += part * 1000.0;
                }
            }
            t += ms * 1000.0;
        }
        double g = at;
        for (u8 k = 0; k < f->gpu_count; ++k) {
            const GpuSlice& s = f->gpu[k];
            const double ms = std::min<double>(s.ms, (end - g) / 1000.0);
            if (ms <= 0.0) continue;
            slice(s.name < m_gpu_names.size() ? m_gpu_names[s.name] : std::string("other"), "gpu", 2, g, ms);
            g += ms * 1000.0;
        }
        at += std::max(static_cast<double>(f->ms), 0.001) * 1000.0;
    }
    return Json{{"traceEvents", std::move(events)}, {"displayTimeUnit", "ms"}}.dump();
}

} // namespace giant::editor
