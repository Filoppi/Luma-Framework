#include "../Includes/Common.hlsl"

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0)
{
  float4 cb0[4];
}

void main(
  float4 v0 : SV_POSITION0,
  float2 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  o0.xyzw = t0.Sample(s0_s, v1.xy).xyzw;
  o0.xyzw = cb0[3].xyzw * o0.xyzw;
  
  // Luma: see c++.
  bool isScreenshotDownscale = LumaData.CustomData1 != 0;
  if (isScreenshotDownscale)
  {
    o0.rgb = linear_to_sRGB_gamma(o0.xyz, GCT_SATURATE);
  }
}