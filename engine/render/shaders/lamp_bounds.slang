// The box each lamp shadow face drawn this frame lets light into (src/lamp_bounds.h):
// over its texels, the farthest a point may lie and still be lit (lights.slang's
// light_shadow: as near as what the tile holds there, within its taps' reach), in the
// lamp's own space (metres from it). One group a face, its threads over its texels.
#include "giant/bindless.slang"

struct LampBoundsPush {
    uint atlas;       // read descriptor: the lamp shadow atlas (near / along; 0 nothing)
    uint faces;       // read descriptor of the faces (k_face_words words each)
    uint faces_offset;
    uint out;         // write descriptor: 6 floats a face (low x y z, high x y z)
};
ConstantBuffer<LampBoundsPush> push : register(b0);

static const uint k_face_words = 12;
static const uint k_threads = 256;

groupshared float3 g_lo[k_threads];
groupshared float3 g_hi[k_threads];

[shader("compute")]
[numthreads(k_threads, 1, 1)]
void cs_faces(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {
    // first word, size, tan_half, near, range, forward xyz, right xyz, (spare)
    ByteAddressBuffer faces = read_buffer(push.faces);
    const uint at = push.faces_offset + gid.x * k_face_words * 4;
    const uint first = faces.Load(at);
    const uint size = clamp(faces.Load(at + 4), 1u, 256u);
    const float tan_half = asfloat(faces.Load(at + 8));
    const float near_dist = asfloat(faces.Load(at + 12));
    const float range = asfloat(faces.Load(at + 16));
    const float3 forward = asfloat(faces.Load3(at + 20));
    const float3 right = asfloat(faces.Load3(at + 32));
    const float3 up = cross(right, forward);
    ByteAddressBuffer atlas = read_buffer(push.atlas);
    float3 lo = float3(0.0, 0.0, 0.0); // (the lamp itself)
    float3 hi = float3(0.0, 0.0, 0.0);
    const float step = 2.0 / float(size);
    for (uint t = tid.x; t < size * size; t += k_threads) {
        const uint tx = t % size;
        const uint ty = t / size;
        const float stored = asfloat(atlas.Load((first + t) * 4));
        // Lit only as near as this, along the face's axis (tap: stored <= receiver * 1.0005).
        float along = range;
        if (stored > 0.0) {
            along = min(near_dist / stored * 1.0005, range);
        }
        // A tap lets light to points whose texel position is within two texels of its
        // centre (light_shadow's `seen`): x from (t - 1.5) to (t + 2.5) texels' edges, y down. Within the face:
        // what lies past its side is another's, or unlit (the box ran on into the wall beyond, 18 cm at 6 m).
        const float x0 = max((float(tx) - 1.5) * step - 1.0, -1.0);
        const float x1 = min((float(tx) + 2.5) * step - 1.0, 1.0);
        const float y0 = max(1.0 - (float(ty) + 2.5) * step, -1.0);
        const float y1 = min(1.0 - (float(ty) - 1.5) * step, 1.0);
        [unroll] for (uint k = 0; k < 4; ++k) {
            const float x = (k & 1u) != 0u ? x1 : x0;
            const float y = (k & 2u) != 0u ? y1 : y0;
            const float3 p = (forward + right * (x * tan_half) + up * (y * tan_half)) * along;
            lo = min(lo, p);
            hi = max(hi, p);
        }
    }
    g_lo[tid.x] = lo;
    g_hi[tid.x] = hi;
    GroupMemoryBarrierWithGroupSync();
    for (uint s = k_threads / 2; s > 0; s >>= 1) {
        if (tid.x < s) {
            g_lo[tid.x] = min(g_lo[tid.x], g_lo[tid.x + s]);
            g_hi[tid.x] = max(g_hi[tid.x], g_hi[tid.x + s]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (tid.x == 0) {
        RWByteAddressBuffer out = write_buffer(push.out);
        out.Store3(gid.x * 24, asuint(g_lo[0]));
        out.Store3(gid.x * 24 + 12, asuint(g_hi[0]));
    }
}
