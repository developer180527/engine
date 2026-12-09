// Debug lines on bgfx: the colour is authored in sRGB, the target is linear.
import colour;
import varyings;

[shader("fragment")]
float4 main(LineVaryings v) : SV_Target {
    return float4(srgbToLinear(v.v_color0.rgb), v.v_color0.a);
}
