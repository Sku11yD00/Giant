// The pipelines a renderer needs, gathered as it is set up and then made all at once
// (rhi::Device::create_pipelines: on several threads). Each is asked for with the handle it is for,
// which is none until make().
#pragma once

#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <span>
#include <vector>

namespace giant::render {

class PipelineList {
public:
    // `to` must stay where it is until make(), as must what the description points at (its shaders and
    // name: built in). The description itself is copied: change it and add the next.
    void add(rhi::PipelineHandle& to, const rhi::GraphicsPipelineDesc& desc) {
        m_descs.emplace_back(desc);
        m_to.push_back(&to);
    }
    void add(rhi::PipelineHandle& to, const rhi::ComputePipelineDesc& desc) {
        m_descs.emplace_back(desc);
        m_to.push_back(&to);
    }
    void compute(rhi::PipelineHandle& to, rhi::ShaderCode code, const char* name) {
        rhi::ComputePipelineDesc desc;
        desc.compute = code;
        desc.name = name;
        add(to, desc);
    }

    // Makes them all (one that fails is logged and stays none) and empties the list.
    void make(rhi::Device& device, const rhi::PipelineBatchOptions& options = {}) {
        const std::vector<rhi::PipelineHandle> made = device.create_pipelines(m_descs, options);
        for (usize i = 0; i < m_to.size(); ++i) *m_to[i] = made[i];
        m_descs.clear();
        m_to.clear();
    }

private:
    std::vector<rhi::PipelineDesc> m_descs;
    std::vector<rhi::PipelineHandle*> m_to;
};

} // namespace giant::render
