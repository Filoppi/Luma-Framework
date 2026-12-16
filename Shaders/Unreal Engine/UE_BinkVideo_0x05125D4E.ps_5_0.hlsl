#include "Includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"

Texture2D<float4> t2 : register(t2);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t0 : register(t0);

SamplerState s2_s : register(s2);
SamplerState s1_s : register(s1);
SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0)
{
  float4 cb0[10];
}

float3 SRGBToLinear(float3 srgb)
{
    return srgb * (srgb * (srgb * 0.305306011 + 0.682171111) + 0.012522878);
}

void main(
  linear noperspective float4 v0 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  r0.x = t1.Sample(s1_s, v0.zw).x;
  r0.xyzw = cb0[6].xyzw * r0.xxxx;
  r1.x = t0.Sample(s0_s, v0.xy).x;
  r0.xyzw = r1.xxxx * cb0[9].xyzw + r0.xyzw;
  r1.x = t2.Sample(s2_s, v0.zw).x;
  r0.xyzw = r1.xxxx * cb0[7].xyzw + r0.xyzw;
  r0.xyzw = cb0[8].xyzw + r0.xyzw;
  r0.xyzw = cb0[5].xyzw * r0.xyzw;

#if 1 // Luma: fix approximate sRGB encoding on bink videos (they write on UNORM_SRGB textures, given that UI textures are expected to be linear in read)
  o0.xyz = gamma_sRGB_to_linear(r0.xyz);
#else
  r1.xyz = r0.xyz * float3(0.305306017,0.305306017,0.305306017) + float3(0.682171106,0.682171106,0.682171106); // TODO: scan pattern and fix in all UE games
  r1.xyz = r0.xyz * r1.xyz + float3(0.0125228781,0.0125228781,0.0125228781);
  o0.xyz = r1.xyz * r0.xyz;
#endif
  
#if ENABLE_AUTO_HDR // TODO: expose, and force upgrade textures
  o0.rgb = gamma_to_linear(o0.rgb);
  o0.rgb = PumboAutoHDR(o0.rgb, 250.0, LumaSettings.GamePaperWhiteNits, 2.25); // TODO: peak?
  o0.rgb = linear_to_gamma(o0.rgb);
#endif

  o0.w = r0.w;
}