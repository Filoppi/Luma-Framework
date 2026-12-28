#include "../Includes/Common.hlsl"

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0)
{
  float4 cb0[3];
}

// Luma: unmodified
// Note: this sometimes accidentally writes to UNORM non sRGB textures, carrying over linear values stored in UNORM, causing a lot of quantization
void main(
  float4 v0 : SV_POSITION0,
  float2 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0;
  r0.xyzw = t0.Sample(s0_s, v1.xy).xyzw;
#if 0 // Luma: see the video shader. Not needed anymore.
  r0.rgb = linear_to_sRGB_gamma(r0.xyz, GCT_MIRROR);
#endif
  o0.w = cb0[2].x * r0.w;
  o0.xyz = r0.xyz;
}