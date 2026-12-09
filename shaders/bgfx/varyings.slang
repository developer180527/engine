// The varyings between bgfx's vertex and fragment shaders (WO-147): one
// struct per pair, so a vertex shader's outputs are its fragment shader's
// inputs by construction (bgfx refuses a program whose hashes differ).
// Semantics are bgfx's (varying.def.sc's, D3D's input signature).

struct SurfaceVaryings {
    float4 position       : SV_Position;
    float3 v_worldPos     : TEXCOORD0;
    float3 v_worldNormal  : TEXCOORD1;
    float4 v_worldTangent : TEXCOORD2;
    float2 v_texcoord0    : TEXCOORD3;
};

struct LineVaryings {
    float4 position : SV_Position;
    float4 v_color0 : COLOR0;
};
