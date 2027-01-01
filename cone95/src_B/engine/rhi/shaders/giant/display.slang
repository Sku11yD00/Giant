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

// What srgb_to_linear undoes (0 to 1).
float3 srgb_from_linear(float3 c) {
    c = saturate(c);
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, float3(1.0 / 2.4, 1.0 / 2.4, 1.0 / 2.4)) - 0.055);
}

// A colour-blind filter on a shown colour (linear; 1 the paper white).
// `kind`: 1 protanopia, 2 deuteranopia, 3 tritanopia (anything else: none);
// `amount`: how much of it, 0 to 1. What such eyes lose of the colour (it
// less what they see of it) is moved into the channels they see. Greys lose
// nothing. The numbers are renderer.cpp's colour_filtered. Shared by the
// renderer's last pass (the picture) and the UI (a game's HUD and menus).
float3 colour_filter_by(float3 shown, uint kind, float amount) {
    if (kind == 0u || kind > 3u) {
        return shown;
    }
    float3 lms = float3(17.8824 * shown.r + 43.5161 * shown.g + 4.11935 * shown.b,
                        3.45565 * shown.r + 27.1554 * shown.g + 3.86714 * shown.b,
                        0.0299566 * shown.r + 0.184309 * shown.g + 1.46709 * shown.b);
    if (kind == 1u) {
        lms.x = 2.02344 * lms.y - 2.52581 * lms.z;
    } else if (kind == 2u) {
        lms.y = 0.494207 * lms.x + 1.24827 * lms.z;
    } else {
        lms.z = -0.0122449719 * lms.x + 0.0720345190 * lms.y;
    }
    const float3 seen = float3(0.0809444479 * lms.x - 0.130504409 * lms.y + 0.116721066 * lms.z,
                               -0.0102485335 * lms.x + 0.0540193266 * lms.y - 0.113614708 * lms.z,
                               -0.000365296938 * lms.x - 0.00412161469 * lms.y + 0.693511405 * lms.z);
    const float3 lost = shown - seen;
    const float3 moved = kind == 3u ? float3(0.7 * lost.b, 0.0, 0.0) : float3(0.0, 0.7 * lost.r + lost.g, 0.7 * lost.r + lost.b);
    const float top = max(1.0, max(shown.r, max(shown.g, shown.b)));
    return clamp(shown + amount * moved, float3(0.0, 0.0, 0.0), float3(top, top, top));
}
