// Atmospheric overlay / screen fade pass replacement (0xA4311A98).
//
// In "全世纪录 最深处" (final boss area), the engine passes a tiny negative float
// (measured: -5.9605e-08) in DiffuseColor.g with ColorDegammaValue = (1, 1, 1, 1).
// The original shader evaluates pow(t0 * DiffuseColor * vColor, ColorDegammaValue)
// via unguarded log/mul/exp: log(negative) = NaN -> exp(NaN) = NaN.
// On vanilla UNORM render targets NaN is silently coerced to 0, whereas on Luma's
// upgraded R16G16B16A16_FLOAT render target G=NaN survives through every subsequent
// 2D UI alpha blend and finally becomes G=0.0 in Composite_0xC0858664, leaving a
// persistent magenta diagonal band across both the 3D scene and 2D UI.
//
// Guarding the base with max(0.0) before pow() preserves >1.0 HDR values and exact
// output for all valid inputs while eliminating the NaN completely.

cbuffer EngineParams : register(b0)
{
    float4 DiffuseColor;
    float4 ColorDegammaValue;
};

Texture2D<float4> tColor : register(t0);
SamplerState sColor : register(s0);

struct PSIn
{
    float2 uv    : TEXCOORD0;
    float4 v1    : TEXCOORD1;
    float4 color : COLOR0;
    float4 pos   : SV_POSITION;
};

float4 main(PSIn input) : SV_Target0
{
    float4 c = tColor.Sample(sColor, input.uv) * DiffuseColor * input.color;
    float3 rgb = max(c.rgb, 0.0);
    // Avoid pow(0, 0) / log(0) edge cases when ColorDegammaValue is 1.0 or 0.0.
    rgb = float3(
        (ColorDegammaValue.x == 1.0) ? rgb.x : ((ColorDegammaValue.x == 0.0) ? 1.0 : pow(rgb.x, ColorDegammaValue.x)),
        (ColorDegammaValue.y == 1.0) ? rgb.y : ((ColorDegammaValue.y == 0.0) ? 1.0 : pow(rgb.y, ColorDegammaValue.y)),
        (ColorDegammaValue.z == 1.0) ? rgb.z : ((ColorDegammaValue.z == 0.0) ? 1.0 : pow(rgb.z, ColorDegammaValue.z)));
    return float4(max(rgb, 0.0), c.a);
}
