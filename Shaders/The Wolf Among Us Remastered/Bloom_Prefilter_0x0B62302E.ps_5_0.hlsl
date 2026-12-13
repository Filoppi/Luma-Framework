// The Wolf Among Us Remastered - bloom prefilter 0x0B62302E.
// Vanilla writes RGBM: rgb = color * 0.5 / M, a = M, where M is the max channel quantized to 8 bits, so the blur passes blur encoded values.
// TONEMAP_TYPE == 0 is the exact vanilla dump.
// TONEMAP_TYPE != 0 writes plain linear color with a constant a = 0.5, so the decode rgb * 2 * a in the composite returns the color exactly
// and the blurs run on real color values.

#include "Includes/Common.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[8];
}

cbuffer cb1 : register(b1)
{
  float4 cb1[10];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
#if TONEMAP_TYPE == 0
  float mask = t1.Sample(s1, v0.xy).x * cb0[7].z;
  float3 scene = t0.Sample(s0, v0.xy).xyz * cb0[7].z;
  float avg = dot(scene, float3(0.333333, 0.333333, 0.333333));
  float w = max(mask, saturate(avg - cb1[9].z) * cb1[9].w);
  float3 color = (scene * w) * 0.5;
  float m = max(color.x, max(color.y, max(color.z, 0.000001)));
  float M = ceil(min(m, 1.0) * 255.0) * 0.003922;
  o0.xyz = color / M;
  o0.w = M;
#else
  float3 scene = t0.Sample(s0, v0.xy).xyz;
  // Vanilla's source was an 8-bit buffer, so values above 1 never existed there. Clamp them to match the vanilla look.
  // SDR always uses the vanilla range (the original had no HDR range to keep).
  if (LumaSettings.GameSettings.BloomMatchVanilla != 0 || LumaSettings.DisplayMode != 1)
  {
    scene = min(scene, 1.0);
  }
  scene *= cb0[7].z;

  // The glow mask is drawn with the scene, in the top left render rect when render scale is on (1,1 otherwise)
  float2 maskUV = min(v0.xy * float2(LumaSettings.GameSettings.RenderScaleX, LumaSettings.GameSettings.RenderScaleY), float2(LumaSettings.GameSettings.RenderUVMaxX, LumaSettings.GameSettings.RenderUVMaxY));
  float mask = t1.Sample(s1, maskUV).x * cb0[7].z;
  float avg = dot(scene, float3(0.333333, 0.333333, 0.333333));
  float w = max(mask, saturate(avg - cb1[9].z) * cb1[9].w);
  float3 bloom = scene * w;
  // Vanilla's RGBM encode maxed out at 2 (M <= 1 with color * 0.5), so the vanilla bloom never exceeded 2. SDR always uses the vanilla range.
  if (LumaSettings.GameSettings.BloomMatchVanilla != 0 || LumaSettings.DisplayMode != 1)
  {
    bloom = min(bloom, 2.0);
  }

  o0.rgb = bloom;
  o0.a = 0.5;
#endif
}
