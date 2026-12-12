// The Wolf Among Us Remastered - depth aware blur 0xD3A79CD1 (vertical taps, thresholded alpha output).
// Faithful translation of the dump. Every t0/t1 tap UV is v0.xy * RenderScale plus the original tap offset,
// clamped to the render rect. TWAU_VANILLA_UV gives the exact vanilla UVs.

#include "Includes/Common.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[37];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);

#ifndef TWAU_VANILLA_UV
float2 TWAU_BaseUV(float2 uv)
{
  return uv * float2(LumaSettings.GameSettings.RenderScaleX, LumaSettings.GameSettings.RenderScaleY);
}
float2 TWAU_TapUV(float2 uv)
{
  return min(max(uv, float2(0.0, 0.0)), float2(LumaSettings.GameSettings.RenderUVMaxX, LumaSettings.GameSettings.RenderUVMaxY));
}
#else
float2 TWAU_BaseUV(float2 uv)
{
  return uv;
}
float2 TWAU_TapUV(float2 uv)
{
  return uv;
}
#endif

float4 SampleBlurT1(float2 uv)
{
  return t1.Sample(s1, TWAU_TapUV(uv));
}

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float2 uv = TWAU_BaseUV(v0.xy);
  float depth = t0.Sample(s0, TWAU_TapUV(uv)).x;
  float x = min(cb0[36].y / depth, cb0[9].w);

  float4 tm2 = SampleBlurT1(uv + float2(0.0, -2.0 * x));
  float4 tm1 = SampleBlurT1(uv + float2(0.0, -x));
  float4 tp1 = SampleBlurT1(uv + float2(0.0, x));
  float4 tp2 = SampleBlurT1(uv + float2(0.0, 2.0 * x));
  float4 c = SampleBlurT1(uv);

  float4 dTap = float4(
    tm2.x + tm2.y * 0.003922,
    tm1.x + tm1.y * 0.003922,
    tp1.x + tp1.y * 0.003922,
    tp2.x + tp2.y * 0.003922);
  float4 zTap = float4(tm2.z, tm1.z, tp1.z, tp2.z);

  float4 wDepth = depth - dTap;
  float4 wZ = c.z - zTap;
  float4 w = max(1.0 - 2.0 * abs(wZ) - 8000.0 * abs(wDepth), 0.0);

  float num = c.w + tm2.w * w.x + tm1.w * w.y + tp1.w * w.z + tp2.w * w.w;
  float res = num / (dot(w, float4(1.0, 1.0, 1.0, 1.0)) + 1.0);

  o0.xyz = c.xyz;
  o0.w = (0.5 < res) ? 1.0 : 0.0;
}
