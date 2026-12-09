// Debug lines on wgpu (WO-146), ported from vs_line.sc + fs_line.sc: world
// positions through the frame's view-projection, the vertex colour authored as
// sRGB and decoded, so the output pass's encode gives back the colour picked.
// Drawn into the opaque pass's HDR target, depth-tested, not depth-written.

struct Frame {
    float4 viewProj[4];   // columns: the first member of standard.slang's Frame
};

[[vk::binding(0, 0)]] ConstantBuffer<Frame> frame;

struct VsIn {
    float3 position : POSITION;
    float4 color    : COLOR0;
};

struct VsOut {
    float4 position : SV_Position;
    float4 color    : COLOR0;
};

[shader("vertex")]
VsOut vsMain(VsIn i) {
    float4 p = float4(i.position, 1.0);
    VsOut o;
    o.position = frame.viewProj[0] * p.x + frame.viewProj[1] * p.y + frame.viewProj[2] * p.z + frame.viewProj[3];
    o.color = i.color;
    return o;
}

float3 srgbToLinear(float3 c) {
    float3 lo = c / 12.92;
    float3 hi = pow((max(c, float3(0.0)) + 0.055) / 1.055, float3(2.4));
    return lerp(lo, hi, step(float3(0.04045), c));
}

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    return float4(srgbToLinear(v.color.rgb), v.color.a);
}
