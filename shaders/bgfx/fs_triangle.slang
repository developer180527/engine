// The standard program's fragment shader on bgfx: shaders/surface.slang's
// shadeSurface, given bgfx's uniforms and the shadow map at stage 2.
import surface;
import varyings;

[[vk::binding(1, 0)]] cbuffer UniformBlock : register(b0) {
    // MATERIAL-OWNED. A cooked material writes this whole vec4, so nothing
    // engine-driven may live here: a material's uniform block covers the
    // entire register and would zero anything it does not know about.
    float4 u_params;        // y roughness, z metallic (x, w reserved)
    // ENGINE-DRIVEN: which optional textures the renderer bound, derived from
    // what is resident, never authored, so kept out of u_params.
    float4 u_texFlags;      // x has base colour, y has normal map
    float4 u_colorFactor;
    float4 u_lightParams;   // x ambient, y light count
    float4 u_camPos;
    float4 u_lights[kMaxLights * 4];
    float4x4 u_shadowMtx;   // a Mat4 uniform (the engine makes it one); columns below
    float4 u_shadowParams;  // x enabled, y bias, z texel, w the light's packed index
};
[[vk::binding(2, 0)]]  Texture2D    s_baseColorTexture : register(t0);
[[vk::binding(18, 0)]] SamplerState s_baseColorSampler : register(s0);
[[vk::binding(3, 0)]]  Texture2D    s_normalMapTexture : register(t1);
[[vk::binding(19, 0)]] SamplerState s_normalMapSampler : register(s1);
[[vk::binding(4, 0)]]  Texture2D    s_shadowMapTexture : register(t2);   // loaded, not sampled

struct BgfxScene : IScene {
    float4 camPos() { return u_camPos; }
    float4 lightParams() { return u_lightParams; }
    float4 light(int i) { return u_lights[i]; }
    float4 shadowParams() { return u_shadowParams; }
    // Column c, the memory's c-th float4: the build pins column-major layout.
    float4 shadowMtx(int c) { return float4(u_shadowMtx[0][c], u_shadowMtx[1][c], u_shadowMtx[2][c], u_shadowMtx[3][c]); }
    float shadowDepth(int2 t) { return s_shadowMapTexture.Load(int3(t, 0)).x; }
};

[shader("fragment")]
float4 main(SurfaceVaryings v) : SV_Target {
    float4 baseTex = s_baseColorTexture.Sample(s_baseColorSampler, v.v_texcoord0);
    float3 normalTex = s_normalMapTexture.Sample(s_normalMapSampler, v.v_texcoord0).xyz;
    Material m;
    m.colorFactor = u_colorFactor;
    m.params = u_params;
    m.texFlags = u_texFlags;
    BgfxScene scene;
    float4 c = shadeSurface(scene, m, baseTex, normalTex, v.v_worldPos, v.v_worldNormal, v.v_worldTangent);
    if (c.a < 0.01) discard;
    return c;
}
