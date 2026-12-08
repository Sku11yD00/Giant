// Water that moves, on the GPU (living ground, piece 3): core's
// shallow_water.h (ShallowWater::step), step for step, over a window of
// cells. One step is seven passes, each over every face or cell:
//   cs_carry       speeds carried with the water (momentum kept) -> u2, w2
//   cs_accelerate  down the surface's slope, friction, the step's reach,
//                  the edges' rules                               -> u, w
//   cs_flux        water across each face from its upwind side     -> qx, qz
//   cs_share       the share of its outflow each cell can give     -> share
//   cs_scale       each face's flow times its giving cell's share  -> qx, qz
//   cs_apply       each cell's depth by what crossed its faces     -> depth
//   cs_sources     what pours in or is taken, one cell each        -> depth
// No pass reads what it writes, so each is a plain UAV barrier from the
// last. Where the CPU works a face's edge rule from the inside face it has
// just updated, the edge's thread works that inside face out again itself,
// from the same numbers: the same answer, no race.
//
// Layout: WaterSimPush in src/gpu_layout.h; all of the window's arrays in
// one buffer (`state`, read and written), at the byte offsets given, as in
// ShallowWater: cells at [j * width + i], u faces at [j * (width + 1) + i],
// w faces at [j * width + i]. Sources: (cell, flow as float bits) pairs,
// one cell at most once.
#include "giant/bindless.slang"

struct WaterSimPush {
    uint state; // write descriptor
    uint width;
    uint height;
    float spacing;
    float dt;
    float gravity;
    float roughness;
    float min_depth;
    float max_courant;
    uint edges; // open edges: 1 west, 2 east, 4 south, 8 north
    uint bed;   // byte offsets into state
    uint lift;
    uint depth;
    uint u;
    uint u2;
    uint qx;
    uint w;
    uint w2;
    uint qz;
    uint share;
    uint sources; // read descriptor
    uint source_offset;
    uint source_count;
    uint pad;
};
ConstantBuffer<WaterSimPush> push : register(b0);

float get(uint array, uint index) { return asfloat(write_buffer(push.state).Load(array + index * 4)); }
void put(uint array, uint index, float value) { write_buffer(push.state).Store(array + index * 4, asuint(value)); }

uint cell(uint i, uint j) { return j * push.width + i; }
uint face_x(uint i, uint j) { return j * (push.width + 1) + i; }
uint face_z(uint i, uint j) { return j * push.width + i; }
float level(uint c) { return get(push.bed, c) + get(push.lift, c) + get(push.depth, c); }
bool open_edge(uint side) { return (push.edges & (1u << side)) != 0; }

// ---- 1. Carry ----------------------------------------------------------------

// shallow_water.cpp's carried(): an upwind step, shares past one scaled down.
float carry_speed(float speed, float behind, float ahead, float across, float from_behind, float from_ahead,
                  float from_across) {
    const float total = from_behind + from_ahead + from_across;
    const float scale = total > 1.0 ? 1.0 / total : 1.0;
    return speed + scale * (from_behind * (behind - speed) + from_ahead * (ahead - speed) +
                            from_across * (across - speed));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_carry(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x, j = id.y;
    const uint W = push.width, H = push.height;
    const float k = push.dt / push.spacing;
    if (i <= W && j < H) {
        const uint f = face_x(i, j);
        const float u = get(push.u, f);
        float carried = u;
        if (i > 0 && i < W) {
            const float h = 0.5 * (get(push.depth, cell(i - 1, j)) + get(push.depth, cell(i, j)));
            if (h > push.min_depth) {
                const float q_behind = 0.5 * (get(push.qx, face_x(i - 1, j)) + get(push.qx, f));
                const float q_ahead = 0.5 * (get(push.qx, f) + get(push.qx, face_x(i + 1, j)));
                const float u_behind = get(push.u, face_x(i - 1, j));
                const float u_ahead = get(push.u, face_x(i + 1, j));
                const float w = 0.25 * (get(push.w, face_z(i - 1, j)) + get(push.w, face_z(i, j)) +
                                        get(push.w, face_z(i - 1, j + 1)) + get(push.w, face_z(i, j + 1)));
                float across = u;
                if (w > 0.0 && j > 0) {
                    across = get(push.u, face_x(i, j - 1));
                } else if (w < 0.0 && j + 1 < H) {
                    across = get(push.u, face_x(i, j + 1));
                }
                carried = carry_speed(u, u_behind, u_ahead, across, k * max(q_behind, 0.0) / h,
                                      k * max(-q_ahead, 0.0) / h, k * abs(w));
            }
        }
        put(push.u2, f, carried);
    }
    if (i < W && j <= H) {
        const uint f = face_z(i, j);
        const float w = get(push.w, f);
        float carried = w;
        if (j > 0 && j < H) {
            const float h = 0.5 * (get(push.depth, cell(i, j - 1)) + get(push.depth, cell(i, j)));
            if (h > push.min_depth) {
                const float q_behind = 0.5 * (get(push.qz, face_z(i, j - 1)) + get(push.qz, f));
                const float q_ahead = 0.5 * (get(push.qz, f) + get(push.qz, face_z(i, j + 1)));
                const float w_behind = get(push.w, face_z(i, j - 1));
                const float w_ahead = get(push.w, face_z(i, j + 1));
                const float u = 0.25 * (get(push.u, face_x(i, j - 1)) + get(push.u, face_x(i + 1, j - 1)) +
                                        get(push.u, face_x(i, j)) + get(push.u, face_x(i + 1, j)));
                float across = w;
                if (u > 0.0 && i > 0) {
                    across = get(push.w, face_z(i - 1, j));
                } else if (u < 0.0 && i + 1 < W) {
                    across = get(push.w, face_z(i + 1, j));
                }
                carried = carry_speed(w, w_behind, w_ahead, across, k * max(q_behind, 0.0) / h,
                                      k * max(-q_ahead, 0.0) / h, k * abs(u));
            }
        }
        put(push.w2, f, carried);
    }
}

// ---- 2. Accelerate -----------------------------------------------------------

// A face between cells a (behind) and b (ahead), from its carried speed.
float face_speed(float speed, uint a, uint b) {
    const float most = push.max_courant * push.spacing / push.dt;
    const float friction = push.gravity * push.roughness * push.roughness;
    speed -= push.gravity * push.dt * (level(b) - level(a)) / push.spacing;
    const float upwind = speed > 0.0 ? get(push.depth, a) : get(push.depth, b);
    if (upwind <= push.min_depth) {
        return 0.0;
    }
    speed /= 1.0 + push.dt * friction * abs(speed) / pow(upwind, 4.0 / 3.0);
    return clamp(speed, -most, most);
}

// An edge face: shut, or letting out what the inside face carries out.
float edge_speed(uint side, float inside, uint c, float out_sign) {
    if (!open_edge(side) || get(push.depth, c) <= push.min_depth) {
        return 0.0;
    }
    const float most = push.max_courant * push.spacing / push.dt;
    const float out = max(inside * out_sign, 0.0);
    return min(out, most) * out_sign;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_accelerate(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x, j = id.y;
    const uint W = push.width, H = push.height;
    if (i <= W && j < H) {
        float speed;
        if (i > 0 && i < W) {
            speed = face_speed(get(push.u2, face_x(i, j)), cell(i - 1, j), cell(i, j));
        } else if (i == 0) {
            float inside = 0.0;
            if (W > 1) {
                inside = face_speed(get(push.u2, face_x(1, j)), cell(0, j), cell(1, j));
            }
            speed = edge_speed(0, inside, cell(0, j), -1.0);
        } else {
            float inside = 0.0;
            if (W > 1) {
                inside = face_speed(get(push.u2, face_x(W - 1, j)), cell(W - 2, j), cell(W - 1, j));
            }
            speed = edge_speed(1, inside, cell(W - 1, j), 1.0);
        }
        put(push.u, face_x(i, j), speed);
    }
    if (i < W && j <= H) {
        float speed;
        if (j > 0 && j < H) {
            speed = face_speed(get(push.w2, face_z(i, j)), cell(i, j - 1), cell(i, j));
        } else if (j == 0) {
            float inside = 0.0;
            if (H > 1) {
                inside = face_speed(get(push.w2, face_z(i, 1)), cell(i, 0), cell(i, 1));
            }
            speed = edge_speed(2, inside, cell(i, 0), -1.0);
        } else {
            float inside = 0.0;
            if (H > 1) {
                inside = face_speed(get(push.w2, face_z(i, H - 1)), cell(i, H - 2), cell(i, H - 1));
            }
            speed = edge_speed(3, inside, cell(i, H - 1), 1.0);
        }
        put(push.w, face_z(i, j), speed);
    }
}

// ---- 3. Flux and 5. scale ------------------------------------------------------

// The cell a u face's water comes from, for a flow (or speed) of that sign.
uint from_x(uint i, uint j, float sign_of) {
    return sign_of > 0.0 ? cell(i == 0 ? 0 : i - 1, j) : cell(i == push.width ? push.width - 1 : i, j);
}
uint from_z(uint i, uint j, float sign_of) {
    return sign_of > 0.0 ? cell(i, j == 0 ? 0 : j - 1) : cell(i, j == push.height ? push.height - 1 : j);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_flux(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x, j = id.y;
    if (i <= push.width && j < push.height) {
        const float u = get(push.u, face_x(i, j));
        put(push.qx, face_x(i, j), u * get(push.depth, from_x(i, j, u)));
    }
    if (i < push.width && j <= push.height) {
        const float w = get(push.w, face_z(i, j));
        put(push.qz, face_z(i, j), w * get(push.depth, from_z(i, j, w)));
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_scale(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x, j = id.y;
    if (i <= push.width && j < push.height) {
        const uint f = face_x(i, j);
        const float q = get(push.qx, f);
        put(push.qx, f, q * get(push.share, from_x(i, j, q)));
    }
    if (i < push.width && j <= push.height) {
        const uint f = face_z(i, j);
        const float q = get(push.qz, f);
        put(push.qz, f, q * get(push.share, from_z(i, j, q)));
    }
}

// ---- 4. Share and 6. apply -------------------------------------------------------

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_share(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x, j = id.y;
    if (i >= push.width || j >= push.height) {
        return;
    }
    const float k = push.dt / push.spacing;
    const float out = k * (max(get(push.qx, face_x(i + 1, j)), 0.0) + max(-get(push.qx, face_x(i, j)), 0.0) +
                           max(get(push.qz, face_z(i, j + 1)), 0.0) + max(-get(push.qz, face_z(i, j)), 0.0));
    const uint c = cell(i, j);
    const float depth = get(push.depth, c);
    put(push.share, c, out > depth ? depth / out : 1.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_apply(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x, j = id.y;
    if (i >= push.width || j >= push.height) {
        return;
    }
    const float k = push.dt / push.spacing;
    const uint c = cell(i, j);
    const float net = get(push.qx, face_x(i, j)) - get(push.qx, face_x(i + 1, j)) + get(push.qz, face_z(i, j)) -
                      get(push.qz, face_z(i, j + 1));
    put(push.depth, c, max(get(push.depth, c) + k * net, 0.0));
}

// ---- 7. Sources ------------------------------------------------------------------

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_sources(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.source_count) {
        return;
    }
    const uint2 source = read_buffer(push.sources).Load2(push.source_offset + id.x * 8);
    const uint c = source.x;
    if (c >= push.width * push.height) {
        return;
    }
    const float change = asfloat(source.y) * push.dt / (push.spacing * push.spacing);
    put(push.depth, c, max(get(push.depth, c) + change, 0.0));
}

