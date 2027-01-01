// Water that moves, drawn (living ground, piece 3b): water_sim.slang's
// window as water.slang's triangles.
//
// One vertex a quad corner, quads `stride` cells a side (the mesh at most
// k_water_mesh_quads a side), at the level of the wet cells round the
// corner (a dry corner at the wet ones' beside it, so the surface runs on
// into the ground and the scene's depth cuts the shore; with none wet,
// under the ground), camera-relative, carrying the water's velocity, its
// slope and white water as it runs fast. Each quad two triangles, or one
// point (nothing drawn) where no cell in it is wet. Layout: WaterMeshPush
// in src/gpu_layout.h; vertices as gpu::WaterVertex from byte 0 of
// `mesh`, then indices at `indices_offset`.
#include "giant/bindless.slang"

struct WaterMeshPush {
    uint state; // write descriptor (the sim's arrays: read here)
    uint mesh;  // write descriptor
    uint width;
    uint height;
    float spacing;
    uint stride;
    uint quads_x;
    uint quads_z;
    float origin_x; // cell (0, 0)'s outer corner, camera-relative
    float origin_y;
    float origin_z;
    uint look;
    float min_depth;
    uint bed;
    uint lift;
    uint depth;
    uint u;
    uint w;
    uint indices_offset;
    uint pad;
};
ConstantBuffer<WaterMeshPush> mesh_push : register(b0);

float mesh_get(uint array, uint index) { return asfloat(write_buffer(mesh_push.state).Load(array + index * 4)); }

static const float k_mesh_slope_most = 10.0; // water.h's k_water_slope_most

uint pack_slope(float2 slope) {
    const float2 s = clamp(slope / k_mesh_slope_most, -1.0, 1.0) * 32767.0;
    const int2 q = int2(round(s));
    return (uint(q.x) & 0xFFFFu) | (uint(q.y) << 16);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_mesh(uint3 id : SV_DispatchThreadID) {
    const uint I = id.x, J = id.y;
    const uint W = mesh_push.width, H = mesh_push.height;
    if (I <= mesh_push.quads_x && J <= mesh_push.quads_z) {
        // The corner (x, z) in cells, and the four cells round it.
        const uint x = min(I * mesh_push.stride, W), z = min(J * mesh_push.stride, H);
        float wet_level = 0.0, wet = 0.0, ground = 1.0e30;
        float2 velocity = float2(0.0, 0.0);
        float levels[4];
        bool wets[4];
        [unroll]
        for (uint n = 0; n < 4; ++n) {
            const uint ci = min(n % 2u == 0u ? (x == 0u ? 0u : x - 1u) : x, W - 1u);
            const uint cj = min(n < 2u ? (z == 0u ? 0u : z - 1u) : z, H - 1u);
            const uint c = cj * W + ci;
            const float top = mesh_get(mesh_push.bed, c) + mesh_get(mesh_push.lift, c);
            const float d = mesh_get(mesh_push.depth, c);
            levels[n] = top + d;
            wets[n] = d > mesh_push.min_depth;
            ground = min(ground, top);
            if (wets[n]) {
                wet_level += top + d;
                wet += 1.0;
                const float u0 = mesh_get(mesh_push.u, cj * (W + 1u) + ci);
                const float u1 = mesh_get(mesh_push.u, cj * (W + 1u) + ci + 1u);
                const float w0 = mesh_get(mesh_push.w, cj * W + ci);
                const float w1 = mesh_get(mesh_push.w, (cj + 1u) * W + ci);
                velocity += float2(0.5 * (u0 + u1), 0.5 * (w0 + w1));
            }
        }
        float level = ground - 0.5; // all dry: under the ground
        if (wet > 0.0) {
            level = wet_level / wet;
            velocity /= wet;
        }
        [unroll]
        for (uint n = 0; n < 4; ++n) {
            if (!wets[n]) {
                levels[n] = level;
            }
        }
        // Cells 0, 1 are the row before the corner (-z), 0 and 2 the column before (-x).
        const float2 slope = float2((levels[1] + levels[3]) - (levels[0] + levels[2]),
                                    (levels[2] + levels[3]) - (levels[0] + levels[1])) /
                             (2.0 * mesh_push.spacing);
        const float speed = length(velocity);
        const uint at = (J * (mesh_push.quads_x + 1u) + I) * 32u;
        RWByteAddressBuffer m = write_buffer(mesh_push.mesh);
        m.Store3(at, asuint(float3(mesh_push.origin_x + float(x) * mesh_push.spacing, mesh_push.origin_y + level,
                                   mesh_push.origin_z + float(z) * mesh_push.spacing)));
        m.Store(at + 12u, mesh_push.look);
        // (The last eight bits of x say how far water has thinned out, gpu_layout.h WaterVertex: none of this has.)
        m.Store2(at + 16u, uint2(asuint(velocity.x) & ~0xffu, asuint(velocity.y)));
        // White water from 2 m/s, all of it by 6; and where it falls (over a hole's lip, down a
        // breach): from a surface sloping 1 in 4, all of it by 1 in 1, running 0.5 m/s and more (piece 6).
        // (Only where it moves: a film standing on a steep bank slopes as its ground does.)
        const float falls = wet > 0.0 ? saturate((length(slope) - 0.25) / 0.75) * saturate(speed / 0.5) : 0.0;
        m.Store(at + 24u, asuint(max(saturate((speed - 2.0) / 4.0), falls)));
        m.Store(at + 28u, pack_slope(slope));
    }
    if (I < mesh_push.quads_x && J < mesh_push.quads_z) {
        bool any = false;
        const uint x0 = I * mesh_push.stride, z0 = J * mesh_push.stride;
        const uint x1 = min(x0 + mesh_push.stride, W), z1 = min(z0 + mesh_push.stride, H);
        for (uint cz = z0; cz < z1 && !any; ++cz) {
            for (uint cx = x0; cx < x1 && !any; ++cx) {
                any = mesh_get(mesh_push.depth, cz * W + cx) > mesh_push.min_depth;
            }
        }
        const uint row = mesh_push.quads_x + 1u;
        const uint v00 = J * row + I, v10 = v00 + 1u, v01 = v00 + row, v11 = v01 + 1u;
        const uint at = mesh_push.indices_offset + (J * mesh_push.quads_x + I) * 24u;
        RWByteAddressBuffer m = write_buffer(mesh_push.mesh);
        if (any) {
            // Anticlockwise seen from above (+y): front faces wind counter-clockwise.
            m.Store3(at, uint3(v00, v01, v11));
            m.Store3(at + 12u, uint3(v00, v11, v10));
        } else {
            m.Store3(at, uint3(v00, v00, v00));
            m.Store3(at + 12u, uint3(v00, v00, v00));
        }
    }
}
