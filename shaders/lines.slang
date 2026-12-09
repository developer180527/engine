// Debug lines on wgpu (WO-146), as bgfx's {vs,fs}_line.slang: world
// positions through the frame's view-projection, the vertex colour authored as
// sRGB and decoded (colour.slang), so the output pass's encode gives back the
// colour picked. Drawn into the opaque pass's HDR target, depth-tested, not
// depth-written.
import colour;
import surface;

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
    o.position = apply(frame.viewProj, p);
    o.color = i.color;
    return o;
}

[shader("fragment")]
float4 fsMain(VsOut v) : SV_Target {
    return float4(srgbToLinear(v.color.rgb), v.color.a);
}
