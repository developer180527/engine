// The output pass on wgpu (WO-146), ported from fs_output.sc: the scene's
// linear HDR colour, exposed, tone mapped and sRGB-encoded onto the target.
// The same arithmetic as core/output_transform.h (the CPU reference) and
// colour.sh. One triangle covering the target, no vertex buffer.
//
// The four steps in fs_output.sc's order: exposure, tone map, encode, then
// the optional grading LUT on the encoded [0,1] image. On an extended-range
// (HDR) surface: tone mapped to the display's peak and written linear, with
// no encode and no grade (core/output_transform.h says why).

struct Display {
    float4 params;   // x exposure, y tone mapper (0 none, 1 PBR Neutral), z grade on, w LUT size
    float4 lutMin;   // xyz: the LUT's DOMAIN_MIN
    float4 lutScale; // xyz: 1 / (DOMAIN_MAX - DOMAIN_MIN)
    float4 output;   // x encoding (0 SDR sRGB, 1 extended linear), y headroom, z unit scale
};

[[vk::binding(0, 0)]] ConstantBuffer<Display> display;
[[vk::binding(1, 0)]] Texture2D    hdr;
[[vk::binding(2, 0)]] SamplerState pointSampler;
[[vk::binding(3, 0)]] Texture3D    lut;          // an identity 2^3 when no grade is set
[[vk::binding(4, 0)]] SamplerState lutSampler;   // linear, clamped: the trilinear grade

struct VsOut {
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

[shader("vertex")]
VsOut vsMain(uint i : SV_VertexID) {
    float2 p = float2(float((i << 1) & 2), float(i & 2));
    VsOut o;
    o.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = float2(p.x, 1.0 - p.y);
    return o;
}

float3 linearToSrgb(float3 c) {
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, float3(0.0)), float3(1.0 / 2.4)) - 0.055;
    return lerp(lo, hi, step(float3(0.0031308), c));
}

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

// colour.sh's pbrNeutralPeak: the knee and ceiling scale with the peak, the
// toe offset does not.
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

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    float4 h = hdr.Sample(pointSampler, v.uv);
    float3 c = max(h.rgb * display.params.x, float3(0.0));
    float n = display.params.w;
    if (display.output.x > 0.5) {
        float peak = max(display.output.y, 1.0);
        c = display.params.y > 0.5 ? pbrNeutralPeak(c, peak) : min(c, float3(peak));
        return float4(c * display.output.z, h.a);
    }
    if (display.params.y > 0.5) c = pbrNeutral(c);
    c = clamp(linearToSrgb(c), 0.0, 1.0);
    // Domain, then texel CENTRES (fs_output.sc, core/cube_lut.h's applyCubeLut).
    // Sampled at level 0: no derivative, so no uniformity rule applies.
    if (display.params.z > 0.5) {
        float3 t = clamp((c - display.lutMin.xyz) * display.lutScale.xyz, 0.0, 1.0);
        c = clamp(lut.SampleLevel(lutSampler, t * ((n - 1.0) / n) + float3(0.5 / n), 0.0).rgb, 0.0, 1.0);
    }
    return float4(c, h.a);
}
