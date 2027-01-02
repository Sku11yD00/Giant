// A skinned vertex posed: its morphs, then its joints (skin.slang's cs_skin and skin_wet.slang's cs_wet,
// so what water touches is where the mesh is drawn). The source's layout: skin.slang.
static const uint k_skin_vertex_bytes = 32;
static const uint k_skin_matrix_bytes = 48;
static const uint k_skin_dispatch_width = 65535; // groups along x

static const uint k_morph_entry_bytes = 20;
static const float k_morph_normal_range = 2.0;
// A vertex's moves at most: one a target (geometry::k_max_morph_targets).
static const uint k_morph_vertex_entries = 2048;

// A signed 10-bit number (bits `shift` up) over -1..1.
float snorm10(uint packed, uint shift) {
    const int v = int(packed << (22u - shift)) >> 22;
    return max(float(v) / 511.0, -1.0);
}

float3 row_apply(float4 r0, float4 r1, float4 r2, float3 p, float w) {
    const float4 h = float4(p, w);
    return float3(dot(r0, h), dot(r1, h), dot(r2, h));
}

// What poses a vertex (SkinPush's, and WetPush's).
struct Pose {
    uint source;
    uint matrices;
    uint matrix_offset;
    uint joint_count;
    uint morph_ranges;
    uint morph_entries;
    uint weight_offset;
    uint morph_count;
};
struct PosedVertex {
    float3 p;
    float3 n;
    float4 t; // the tangent, and the bitangent's sign
};
// The skin source's vertex `at`, posed, in the mesh's space.
PosedVertex posed(Pose pose, uint at) {
    ByteAddressBuffer source = read_buffer(pose.source);
    const uint s = at * k_skin_vertex_bytes;
    const float3 rest = asfloat(source.Load3(s)); // (unmorphed)
    float3 bind = rest;
    const uint2 frame = source.Load2(s + 12);
    float3 bind_normal = unpack_vertex_normal(frame.x);
    if (pose.morph_count > 0) {
        // Its morphs' moves, by their weights, before the joints.
        ByteAddressBuffer morph_weights = read_buffer(pose.matrices);
        const uint2 range = read_buffer(pose.morph_ranges).Load2(at * 8);
        ByteAddressBuffer entries = read_buffer(pose.morph_entries);
        const uint count = min(range.y, k_morph_vertex_entries);
        for (uint k = 0; k < count; ++k) {
            const uint e = (range.x + k) * k_morph_entry_bytes;
            const uint target = entries.Load(e + 16);
            if (target >= pose.morph_count) continue;
            const float w = asfloat(morph_weights.Load(pose.weight_offset + target * 4));
            if (w == 0.0) continue;
            const uint turn = entries.Load(e + 12);
            bind += asfloat(entries.Load3(e)) * w;
            bind_normal += float3(snorm10(turn, 0u), snorm10(turn, 10u), snorm10(turn, 20u)) * (k_morph_normal_range * w);
        }
    }
    const float4 bind_tangent = unpack_vertex_tangent(frame.y);
    const uint2 joints = source.Load2(s + 20);
    const uint weights = source.Load(s + 28);
    ByteAddressBuffer matrices = read_buffer(pose.matrices);
    float3 p = float3(0.0, 0.0, 0.0);
    float3 n = float3(0.0, 0.0, 0.0);
    float3 t = float3(0.0, 0.0, 0.0);
    // The first weighted joint mirroring turns the bitangent (as the CPU
    // rest pose does with slot 0, which glTF import always weights).
    float handedness = 0.0;
    for (uint k = 0; k < 4; ++k) {
        const float w = float((weights >> (8 * k)) & 0xFFu) / 255.0;
        const uint joint = ((k < 2 ? joints.x : joints.y) >> (16 * (k & 1))) & 0xFFFFu;
        if (w == 0.0 || joint >= pose.joint_count) {
            continue;
        }
        const uint m = pose.matrix_offset + joint * k_skin_matrix_bytes;
        const float4 r0 = asfloat(matrices.Load4(m));
        const float4 r1 = asfloat(matrices.Load4(m + 16));
        const float4 r2 = asfloat(matrices.Load4(m + 32));
        p += row_apply(r0, r1, r2, bind, 1.0) * w;
        n += row_apply(r0, r1, r2, bind_normal, 0.0) * w;
        t += row_apply(r0, r1, r2, bind_tangent.xyz, 0.0) * w;
        if (handedness == 0.0) {
            handedness = dot(r0.xyz, cross(r1.xyz, r2.xyz)) < 0.0 ? -1.0 : 1.0;
        }
    }
    handedness = handedness < 0.0 ? -1.0 : 1.0;
    const float len2 = dot(n, n);
    n = len2 > 1e-24 ? n * rsqrt(len2) : float3(0.0, 1.0, 0.0);
    // The tangent stays perpendicular to the posed normal.
    t -= n * dot(n, t);
    const float tlen2 = dot(t, t);
    t = tlen2 > 1e-24 ? t * rsqrt(tlen2) : (abs(n.x) < 0.9 ? normalize(float3(1.0, 0.0, 0.0) - n * n.x)
                                                            : normalize(float3(0.0, 1.0, 0.0) - n * n.y));
    if (!all(isfinite(p))) {
        p = rest; // a broken matrix: left at bind rather than spread over the screen
    }
    PosedVertex v;
    v.p = p;
    v.n = n;
    v.t = float4(t, bind_tangent.w * handedness);
    return v;
}
