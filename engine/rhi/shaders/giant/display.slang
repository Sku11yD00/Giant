// The screen's encodings, shared by the UI (rhi) and the renderer's last
// passes: sRGB, and HDR10 (BT.2020 colour, SMPTE ST 2084 "PQ" curve, as
// rgb10a2_unorm back buffers take it).
#pragma once

float3 srgb_to_linear(float3 c) {
    c = saturate(c);
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, float3(2.4, 2.4, 2.4)));
}

// Linear Rec.709 (sRGB's primaries) to linear BT.2020.
float3 rec709_to_rec2020(float3 c) {
    return float3(dot(c, float3(0.6274040, 0.3292820, 0.0433136)),
                  dot(c, float3(0.0690970, 0.9195400, 0.0113612)),
                  dot(c, float3(0.0163916, 0.0880132, 0.8955950)));
}

// Absolute light (nits, 0 to 10000) to the PQ signal (0 to 1).
float3 pq_encode(float3 nits) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    const float3 y = pow(saturate(nits / 10000.0), float3(m1, m1, m1));
    return pow((c1 + c2 * y) / (1.0 + c3 * y), float3(m2, m2, m2));
}

// The PQ signal (0 to 1) back to absolute light, nits.
float3 pq_decode(float3 signal) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    const float3 p = pow(saturate(signal), float3(1.0 / m2, 1.0 / m2, 1.0 / m2));
    return 10000.0 * pow(max(p - c1, float3(0.0, 0.0, 0.0)) / (c2 - c3 * p), float3(1.0 / m1, 1.0 / m1, 1.0 / m1));
}

// Linear Rec.709 light where 1 is the paper white (`paper_nits`) to what
// an HDR10 back buffer holds.
float3 hdr10_encode(float3 linear709, float paper_nits) {
    return pq_encode(max(rec709_to_rec2020(max(linear709, float3(0.0, 0.0, 0.0))), float3(0.0, 0.0, 0.0)) * paper_nits);
}
