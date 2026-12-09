// ── colour.slang — the sRGB transfer function and tone curves, GPU side ─────
// The per-pixel twin of src/core/colour.h and core/display_transform.h, for
// both renderers (WO-147). Its constants MUST match those files;
// tests/colour_test.cpp reads this file and fails if they do not, because a
// drifted constant here renders a subtly wrong image that no other test sees.
//
// Written branch-free with step(), so it is one expression per channel.

float3 linearToSrgb(float3 c) {
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, float3(0.0)), float3(1.0 / 2.4)) - 0.055;
    return lerp(lo, hi, step(float3(0.0031308), c));
}

float3 srgbToLinear(float3 c) {
    float3 lo = c / 12.92;
    float3 hi = pow((max(c, float3(0.0)) + 0.055) / 1.055, float3(2.4));
    return lerp(lo, hi, step(float3(0.04045), c));
}

// Khronos PBR Neutral (stage B). Constants mirror core/display_transform.h,
// which cites the reference file; colour_test checks them. 0.76 is the source's
// `0.8 - 0.04` written out, because the literal check compares numbers.
float3 pbrNeutral(float3 color) {
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= float3(offset);
    float peak = max(color.r, max(color.g, color.b));
    if (peak < 0.76) return color;
    float d = 1.0 - 0.76;
    float newPeak = 1.0 - d * d / (peak + d - 0.76);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (0.15 * (peak - newPeak) + 1.0);
    return lerp(color, float3(newPeak), g);
}

// The same curve aimed at a display brighter than SDR white (stage C). Mirrors
// core/display_transform.h's pbrNeutralPeak: the knee and ceiling scale with the
// peak, the toe offset does NOT — it is a black level in SDR units.
float3 pbrNeutralPeak(float3 color, float peak) {
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= float3(offset);
    float pk = max(color.r, max(color.g, color.b));
    float s = 0.76 * peak;
    if (pk < s) return color;
    float d = peak - s;
    float newPeak = peak - d * d / (pk + d - s);
    color *= newPeak / pk;
    float g = 1.0 - 1.0 / (0.15 * (pk - newPeak) / peak + 1.0);
    return lerp(color, float3(newPeak), g);
}
