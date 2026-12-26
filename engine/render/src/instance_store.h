// The frame's instances, kept on the GPU from frame to frame by world cell
// (FrameInput::cells): a frame uploads only the cells that changed, plus
// each cell's anchor (one float4) and a bit per instance saying whether it
// is drawn. Instance translations are from their cell's anchor (its first
// instance's position when uploaded), so they stay precise in float
// however far the world reaches; the anchors, rewritten each frame
// relative to the camera, put them back in camera space (common.slang
// load_instance). Without cells, everything is uploaded each frame, from
// one anchor at the camera.
//
// The buffer: instances (64 bytes each, in FrameInput order), then room
// for `generated` more the GPU writes each frame (GPU foliage: PCG piece
// 3; camera-relative from an anchor slot of their own at 0, not drawn until
// the GPU clears their bits), then
// the anchors, then the not-drawn bits.
#pragma once

#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"
#include "pipeline_list.h"

#include <span>
#include <vector>

namespace giant::render {

// The tone (0 to gpu::k_copy_tones - 1) an instance of this seed is given (Instance::seed).
u32 copy_tone_of(u32 seed);

class InstanceStore {
public:
    // With `list` its pipeline is left there to be made with the renderer's; without, made now.
    explicit InstanceStore(rhi::Device& device, PipelineList* list = nullptr);
    ~InstanceStore();
    InstanceStore(const InstanceStore&) = delete;
    InstanceStore& operator=(const InstanceStore&) = delete;

    // Inside a frame, before anything reads the instances. `drawn` lists
    // the indices of the instances drawn this frame, ascending. False when
    // out of memory (then nothing should be drawn).
    bool update(rhi::CommandList& cmd, std::span<const Instance> instances, std::span<const CellRange> cells,
                u32 material_count, const DVec3& camera, std::span<const u32> drawn, u32 generated = 0);

    rhi::BufferHandle buffer() const { return m_buffer; }
    // The GPU's own instances (update's `generated`): from index generated_first(), their
    // anchor's byte offset generated_anchor() (camera-relative 0).
    u32 generated_first() const { return m_generated_first; }
    u32 generated_anchor() const { return m_generated_anchor; }
    u32 skip_offset() const { return m_skip_offset; }
    u32 uploaded() const { return m_uploaded; } // instances uploaded by the last update
    // Instances the last update copied over on the GPU into a grown buffer (not uploaded again).
    u32 carried() const { return m_carried; }

private:
    // fresh: a new buffer holding nothing. With `cmd`, a grown buffer keeps the first `carry`
    // instances of the one before (copied on the GPU, their anchors moved): not fresh.
    bool ensure(rhi::CommandList* cmd, u32 instances, u32 cells, u32 carry, bool& fresh);
    bool upload(rhi::CommandList& cmd, std::span<const Instance> instances, const CellRange& cell, u32 slot,
                u32 material_count);

    rhi::Device& m_device;
    rhi::BufferHandle m_buffer;
    rhi::PipelineHandle m_rebase; // instance_store.slang cs_rebase
    u32 m_instance_capacity = 0;
    u32 m_cell_capacity = 0;
    u32 m_anchor_offset = 0; // bytes
    u32 m_skip_offset = 0;
    std::vector<CellRange> m_seen;    // the cells as uploaded
    std::vector<CellRange> m_changed; // scratch
    std::vector<CellRange> m_previous; // m_seen before this update (scratch)
    std::vector<u32> m_slots;          // per cell of m_seen: its anchor slot
    std::vector<u32> m_previous_slots; // scratch
    std::vector<u8> m_claimed;         // scratch
    std::vector<u8> m_kept;            // per cell: exactly as before (scratch)
    std::vector<u32> m_free_slots;     // anchor slots no cell has
    u32 m_slot_count = 0;              // anchor slots in use or free
    std::vector<DVec3> m_anchors;      // per anchor slot, as uploaded
    u32 m_material_count = ~0u;
    bool m_clamped = false; // some instance uploaded had a material past the table (drawn with the default)
    u32 m_uploaded = 0;
    u32 m_carried = 0;
    u32 m_generated_first = 0;
    u32 m_generated_anchor = 0;
    std::vector<u8> m_scratch;
    std::vector<u32> m_bits;
    std::vector<float> m_anchor_data;
};

} // namespace giant::render
