// The shadow pass writes depth only; the colour it returns is never stored.
[shader("fragment")]
float4 main() : SV_Target {
    return float4(1.0);
}
