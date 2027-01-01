// Assemblies (foliage assembly plan, piece 1; renderer.h set_assembly,
// geometry/assembly.h): a plant drawn near the camera as its parts, each
// placement an instance of its part mesh, which this writes into the
// instance buffer's room for them (after the scene's, before the GPU
// foliage's), clearing their not-drawn bits and setting the plant's own
// (its merged far mesh) for the frame. Farther off the merged mesh is drawn
// as it is, so this writes nothing.
//
// The CPU picks the plants (Renderer::pick_assemblies: where the far mesh
// would show its error, nearest first within the room, with some
// hysteresis, the view's frustum aside so shadows keep what casts them) and
// gives each its slots in the room, so this only writes.
//
// Layouts match engine/render/src/gpu_layout.h (AssemblyPush,
// AssemblyPlacement 64 bytes, AssemblyEntry 16, an item 16).
#include "common.slang"

static const uint k_placement_bytes = 64;  // gpu::AssemblyPlacement
static const uint k_entry_bytes_a = 16;    // gpu::AssemblyEntry
static const uint k_item_bytes = 16;       // (instance, assembly, first slot in the room, -)

struct AssemblyPush {
    uint frame;
    uint frame_offset;
    uint instances;     // write descriptor: the instance buffer
    uint placements;    // read descriptor: every assembly's placements, in a row
    uint entries;       // read descriptor: per assembly, (first placement, count, far error, -)
    uint items;         // read descriptor: the plants expanded this frame
    uint items_offset;
    uint item_count;
    uint first;         // the room's first instance
    uint capacity;      // instances it holds
    uint anchor;        // the room's anchor slot (camera-relative 0)
    uint pad[5];
};
ConstantBuffer<AssemblyPush> push : register(b0);

struct Plant {
    uint instance;
    uint first; // its placements
    uint count;
};

// A group a plant (x + y * 65535): its parts written as instances.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_emit(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID) {
    const uint k = group.x + group.y * 65535u;
    if (k >= push.item_count) {
        return;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    const uint4 item = read_buffer(push.items).Load4(push.items_offset + k * k_item_bytes);
    const uint4 e = read_buffer(push.entries).Load4(item.y * k_entry_bytes_a);
    Plant p;
    p.instance = item.x;
    p.first = e.x;
    p.count = e.y;
    const uint first = item.z;
    if (p.count == 0u || first + p.count > push.capacity) {
        return; // (the CPU keeps the plants within the room: never, but never past it either)
    }
    RWByteAddressBuffer b = write_buffer(push.instances);
    if (lane.x == 0u) {
        // Its far mesh not drawn this frame (the bits are uploaded afresh each frame).
        uint ignored;
        b.InterlockedOr(f.skip_offset + (p.instance >> 5) * 4u, 1u << (p.instance & 31u), ignored);
    }
    const uint at = p.instance * k_instance_bytes;
    const float4 m0 = asfloat(b.Load4(at));
    const float4 m1 = asfloat(b.Load4(at + 16u));
    const float4 m2 = asfloat(b.Load4(at + 32u));
    const uint4 tail = b.Load4(at + 48u);
    // Camera-relative: the plant's translation from its anchor plus the anchor.
    const float3 anchor = asfloat(b.Load3(tail.w & ~3u));
    const float4 r0 = float4(m0.xyz, m0.w + anchor.x);
    const float4 r1 = float4(m1.xyz, m1.w + anchor.y);
    const float4 r2 = float4(m2.xyz, m2.w + anchor.z);
    const float plant_scale = asfloat(tail.z);
    ByteAddressBuffer placements = read_buffer(push.placements);
    for (uint i = lane.x; i < p.count; i += 64u) {
        const uint src = (p.first + i) * k_placement_bytes;
        const float4 l0 = asfloat(placements.Load4(src));
        const float4 l1 = asfloat(placements.Load4(src + 16u));
        const float4 l2 = asfloat(placements.Load4(src + 32u));
        const uint4 extra = placements.Load4(src + 48u); // mesh, its largest scale, -, -
        // The plant's matrix times the placement's (3x4 each, the fourth row (0 0 0 1)).
        const float3 c0 = float3(l0.x, l1.x, l2.x);
        const float3 c1 = float3(l0.y, l1.y, l2.y);
        const float3 c2 = float3(l0.z, l1.z, l2.z);
        const float3 c3 = float3(l0.w, l1.w, l2.w);
        const float4 o0 = float4(dot(r0.xyz, c0), dot(r0.xyz, c1), dot(r0.xyz, c2), dot(r0.xyz, c3) + r0.w);
        const float4 o1 = float4(dot(r1.xyz, c0), dot(r1.xyz, c1), dot(r1.xyz, c2), dot(r1.xyz, c3) + r1.w);
        const float4 o2 = float4(dot(r2.xyz, c0), dot(r2.xyz, c1), dot(r2.xyz, c2), dot(r2.xyz, c3) + r2.w);
        const uint index = push.first + first + i;
        const uint base = index * k_instance_bytes;
        b.Store4(base, asuint(o0));
        b.Store4(base + 16u, asuint(o1));
        b.Store4(base + 32u, asuint(o2));
        // Its part's mesh, the plant's material (and always-mesh bit), scale, the room's anchor (Instance::part in its low bits).
        b.Store4(base + 48u, uint4(extra.x, tail.y, asuint(plant_scale * asfloat(extra.y)),
                                      push.anchor | (((p.first + i) * 2654435769u) >> 30u)));
        uint ignored;
        b.InterlockedAnd(f.skip_offset + (index >> 5) * 4u, ~(1u << (index & 31u)), ignored);
    }
}
