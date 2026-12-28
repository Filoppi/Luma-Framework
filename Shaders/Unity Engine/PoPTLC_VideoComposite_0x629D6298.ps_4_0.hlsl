#include "../Includes/Common.hlsl"

Texture2D<float4> t1 : register(t1);
Texture2D<float4> t0 : register(t0);

SamplerState s1_s : register(s1);
SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0)
{
  float4 cb0[3];
}

// Luma: unmodified
void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_POSITION0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;

  r0.x = 1.0 + -cb0[2].x;
  r1.xyzw = t1.Sample(s1_s, v0.xy).xyzw;
#if 0 // Luma: yes, even the alpha mask was stored in sRGB and needs gammification to be decoded
  r1.rgb = linear_to_sRGB_gamma(saturate(r1.xyz), GCT_NONE);
#endif
  o0.w = saturate(r1.x) * cb0[2].x + r0.x;
  r0.xyzw = t0.Sample(s0_s, v0.xy).xyzw;
#if 0 // Luma: see the video shader
  r0.rgb = linear_to_sRGB_gamma(r0.xyz, GCT_MIRROR);
#endif
  o0.xyz = r0.xyz;
}