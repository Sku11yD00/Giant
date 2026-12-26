#include "large_photo.h"

#include "giant/core/log.h"
#include "giant/core/text.h"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <utility>

namespace giant::editor {

u32 photo_scale_that_fits(u32 asked, u32 width, u32 height, u64 frame_bytes, const rhi::VideoMemory& memory) {
    const u32 longest = std::max({width, height, 1u});
    u32 scale = std::clamp(asked, 1u, std::max(k_photo_most_side / longest, 1u));
    if (memory.budget == 0) return scale;
    const u64 left_alone = memory.budget / 20;
    const u64 taken = std::min(memory.used, memory.budget) + left_alone;
    const u64 room = (memory.budget > taken ? memory.budget - taken : 0) + frame_bytes;
    const u64 image = u64{width} * height * 4;
    // (The frame's own images by their pixels, a tenth more for what is made as it is drawn, and the picture.)
    while (scale > 1 && (frame_bytes + frame_bytes / 10 + image) * scale * scale > room) --scale;
    return scale;
}

bool ViewSettle::settled(u64 busy) {
    ++m_frames;
    // (The first look's counts are the view before's.)
    if (m_frames == 1) return false;
    if (busy == 0) return ++m_quiet >= k_quiet;
    m_quiet = 0;
    if (busy < m_least) {
        m_least = busy;
        m_flat = 0;
    } else {
        ++m_flat;
    }
    m_gave_up = m_flat >= k_stall || m_frames >= k_most;
    return m_gave_up;
}

std::string LargePhoto::start(LargePhotoJob job) {
    if (running()) return "a picture is being taken";
    if (job.width == 0 || job.height == 0 || job.width > k_photo_most_side || job.height > k_photo_most_side) return "no such size";
    rhi::TextureDesc desc;
    desc.width = job.width;
    desc.height = job.height;
    desc.format = rhi::Format::rgba8_srgb;
    desc.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
    desc.name = "large photo";
    m_target = m_device.create_texture(desc);
    if (!m_target.valid() || !m_readbacks.create(m_device, desc.format, job.width, job.height, 1)) {
        release();
        return "no memory for a picture of " + std::to_string(job.width) + " x " + std::to_string(job.height);
    }
    m_job = std::move(job);
    m_error.clear();
    m_settle.begin();
    m_seconds = 0.0;
    m_keep = false;
    m_stage = Stage::taking;
    return {};
}

LargePhoto::~LargePhoto() {
    cancel("the program ended");
    release();
}

void LargePhoto::settle(u64 busy, double seconds) {
    if (!taking()) return;
    if (std::isfinite(seconds) && seconds > 0.0) m_seconds += std::min(seconds, k_most_frame);
    m_keep = m_settle.settled(busy) || (m_seconds >= k_most_seconds && m_settle.frames() > 1);
}

void LargePhoto::drawn(rhi::CommandList& list) {
    if (!taking() || !m_keep) return;
    m_keep = false;
    m_ticket = m_readbacks.begin(list, m_target);
    if (m_ticket == 0) {
        cancel("the picture could not be copied from the GPU");
        return;
    }
    m_stage = Stage::reading;
}

bool LargePhoto::poll(PhotoWriter& writer) {
    if (m_stage != Stage::reading) return false;
    std::vector<u8> pixels;
    const rhi::TextureReadbacks::Status status = m_readbacks.try_finish(m_ticket, pixels);
    return hand_over(status, pixels, writer);
}

void LargePhoto::finish(PhotoWriter& writer) {
    if (m_stage == Stage::reading) {
        std::vector<u8> pixels;
        const rhi::TextureReadbacks::Status status = m_readbacks.finish(m_ticket, pixels);
        (void)hand_over(status, pixels, writer);
    }
    cancel("the program ended");
}

bool LargePhoto::hand_over(rhi::TextureReadbacks::Status status, std::vector<u8>& pixels, PhotoWriter& writer) {
    if (status == rhi::TextureReadbacks::Status::pending) return false;
    if (status == rhi::TextureReadbacks::Status::failed) {
        cancel("the picture could not be read back from the GPU");
        return false;
    }
    writer.write(m_job.path, m_job.width, m_job.height, std::move(pixels));
    release();
    m_stage = Stage::idle;
    return true;
}

void LargePhoto::cancel(const std::string& why) {
    if (!running()) return;
    m_error = why;
    log_warning("editor", "take_photo: " + path_to_utf8(m_job.path.filename()) + ": " + why);
    std::error_code error;
    if (std::filesystem::file_size(m_job.path, error) == 0 && !error) std::filesystem::remove(m_job.path, error);
    release();
    m_keep = false;
    m_stage = Stage::idle;
}

void LargePhoto::release() {
    m_readbacks.release(); // (the device frees them once the GPU is done: safe with a copy in flight)
    if (m_target.valid()) m_device.destroy(m_target);
    m_target = {};
    m_ticket = 0;
}

rhi::UiDrawList scaled_ui(const rhi::UiDrawList& list, float scale, std::vector<rhi::UiVertex>& vertices,
                          std::vector<rhi::UiDrawCommand>& commands) {
    vertices.assign(list.vertices.begin(), list.vertices.end());
    for (rhi::UiVertex& v : vertices) v.x *= scale, v.y *= scale;
    commands.assign(list.commands.begin(), list.commands.end());
    for (rhi::UiDrawCommand& c : commands) {
        c.clip_min_x *= scale;
        c.clip_min_y *= scale;
        c.clip_max_x *= scale;
        c.clip_max_y *= scale;
    }
    rhi::UiDrawList out = list;
    out.vertices = vertices;
    out.commands = commands;
    return out;
}

} // namespace giant::editor
