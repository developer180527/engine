// ── The output pass: linear HDR scene -> the display image ───────────────────
// Colour pipeline stages A and B, for both renderers (WO-147): bgfx's entry
// points are shaders/bgfx/{vs,fs}_output.slang, wgpu's shaders/output.slang.
// The scene renders into a float target holding LINEAR light with no upper
// bound; the display, the UI and the editor's panels expect sRGB-ENCODED
// values in [0,1]. This is the one place that boundary is crossed, in four
// steps whose ORDER is the design (colour-pipeline.md §2):
//
//   1. exposure    scene-referred: scale radiance            display.x
//   2. tone map    scene -> display-referred, still linear   display.y
//   3. encode      linear -> sRGB, then clip to [0,1]
//   4. grade       an optional 3D LUT, which sees encoded    display.zw
//                  [0,1] — the domain a Resolve or OCIO
//                  "Rec.709 / sRGB" .cube export expects
//
// On an extended-range (HDR) surface: tone mapped to the display's peak and
// written linear, with no encode and no grade (the LUT's domain is
// display-referred sRGB; core/output_transform.h says why). Stage C.
//
// The CPU references are core/output_transform.h, core/colour.h and
// core/cube_lut.h.
//
// ENCODE IN THE SHADER, not with an sRGB render target: the editor shows this
// image as a texture, and sampling an sRGB-format texture decodes it back to
// linear on read — the panel would come out dark.
import colour;

// display:  x exposure, y tone mapper (0 None, 1 PBR Neutral), z grade on, w LUT size
// lutMin:   xyz: the LUT's DOMAIN_MIN
// lutScale: xyz: 1 / (DOMAIN_MAX - DOMAIN_MIN)
// output:   x encoding (0 SDR sRGB, 1 extended linear), y headroom (SDR-white
//           units), z unit scale
float4 outputPass(float4 hdr, float4 display, float4 lutMin, float4 lutScale, float4 output,
                  Texture3D lut, SamplerState lutSampler) {
    float3 c = max(hdr.rgb * display.x, float3(0.0));
    if (output.x > 0.5) {
        float peak = max(output.y, 1.0);
        c = display.y > 0.5 ? pbrNeutralPeak(c, peak) : min(c, float3(peak));
        return float4(c * output.z, hdr.a);
    }
    // A uniform branch, not a variant per tone mapper: two cases do not earn a
    // shader permutation, and the output pass draws one triangle per view.
    if (display.y > 0.5) c = pbrNeutral(c);
    c = clamp(linearToSrgb(c), 0.0, 1.0);
    if (display.z > 0.5) {
        // Domain, then texel CENTRES: a LUT of N entries spans [0.5/N, 1-0.5/N]
        // in texture space, and sampling [0,1] directly would stretch the
        // outermost cells by half a texel — a grade that is subtly wrong at
        // black and white. Mirrors applyCubeLut. Level 0: no derivative, so no
        // uniformity rule applies.
        float n = display.w;
        float3 t = clamp((c - lutMin.xyz) * lutScale.xyz, 0.0, 1.0);
        c = clamp(lut.SampleLevel(lutSampler, t * ((n - 1.0) / n) + float3(0.5 / n), 0.0).rgb, 0.0, 1.0);
    }
    return float4(c, hdr.a);
}
