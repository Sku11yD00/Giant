// The instance store (src/instance_store.h) grown into a bigger buffer: the
// instances it held are copied over on the GPU, not uploaded again, and each
// one's anchor (a byte offset in the same buffer, common.slang
// load_instance) moved by as much as the anchors' place moved.
#include "giant/bindless.slang"

struct RebasePush {
    uint target; // write descriptor of the new buffer
    uint count;  // instances copied over
    uint delta;  // bytes the anchors moved (they only move up)
    uint pad;
};
ConstantBuffer<RebasePush> push : register(b0);

static const uint k_instance_bytes = 64;
static const uint k_anchor_at = 60; // gpu::Instance::anchor

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_rebase(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.count) {
        return;
    }
    RWByteAddressBuffer b = write_buffer(push.target);
    const uint at = id.x * k_instance_bytes + k_anchor_at;
    b.Store(at, b.Load(at) + push.delta);
}
