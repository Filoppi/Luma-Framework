// Batman The Telltale Series - bloom prefilter 0x82CC606A.
// Vanilla writes RGBM: rgb = color * 0.5 / M, a = M, where M is the max channel quantized to 8 bits, so the blur passes blur encoded values.
// TONEMAP_TYPE == 0 is the exact vanilla dump.
// TONEMAP_TYPE != 0 writes plain linear color with a constant a = 0.5, so the decode rgb * 2 * a in the composite returns the color exactly
// and the blurs run on real color values.
// It uses a 13-tap Karis-weighted downsample. In HDR, a soft shoulder (BloomHDRRange) limits each tap's range; SDR keeps the vanilla range.
// TONEMAP_TYPE != 0 also boosts emissive (glow mask t1 .x) scene taps by EmissiveBoost before the range limit (Includes/EmissiveBoost.hlsl).

#include "Includes/Common.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[7];
}

cbuffer cb1 : register(b1)
{
  float4 cb1[10];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);

#if TONEMAP_TYPE != 0
#include "Includes/EmissiveBoost.hlsl"

// One bloom tap: emissive boost (glow mask), range limit (s = 0 vanilla clamp, 0..1 soft shoulder, 1 uncapped), then the vanilla weighting.
float3 BloomTap(float2 uv, float s)
{
  float3 scene = t0.SampleLevel(s0, uv, 0).xyz;
  float rawMask = t1.SampleLevel(s1, uv, 0).x;
  scene = ApplyEmissiveBoost(scene, rawMask);
  scene = max(scene, 0.0);
  if (s <= 0.0)
  {
    scene = min(scene, 1.0);
  }
  else if (s < 1.0)
  {
    float m = max(scene.x, max(scene.y, scene.z));
    if (m > 1.0)
    {
      float H = s / (1.0 - s);
      float m2 = 1.0 + (m - 1.0) / (1.0 + (m - 1.0) / H);
      scene *= m2 / m;
    }
  }
  scene *= cb0[6].z;

  float mask = rawMask * cb0[6].z;
  float avg = dot(scene, float3(0.333333, 0.333333, 0.333333));
  float w = max(mask, saturate(avg - cb1[9].z) * cb1[9].w);
  return scene * w;
}
#endif

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
#if TONEMAP_TYPE == 0
  float mask = t1.Sample(s1, v0.xy).x * cb0[6].z;
  float3 scene = t0.Sample(s0, v0.xy).xyz * cb0[6].z;
  float avg = dot(scene, float3(0.333333, 0.333333, 0.333333));
  float w = max(mask, saturate(avg - cb1[9].z) * cb1[9].w);
  float3 color = (scene * w) * 0.5;
  float m = max(color.x, max(color.y, max(color.z, 0.000001)));
  float M = ceil(min(m, 1.0) * 255.0) * 0.003922;
  o0.xyz = color / M;
  o0.w = M;
#else
  uint texW, texH;
  t0.GetDimensions(texW, texH);
  float2 texel = 1.0 / float2(texW, texH);
  // SDR always uses the vanilla range (s = 0).
  float s = (LumaSettings.DisplayMode == 1) ? saturate(LumaSettings.GameSettings.BloomHDRRange) : 0.0;

  // 13-tap downsample: inner group (+-1,+-1) weight 0.5; four outer groups (corner, two edges, center) weight 0.125 each.
  float3 center = BloomTap(v0, s);
  float3 gInner = (BloomTap(v0 + float2(-1.0, -1.0) * texel, s) + BloomTap(v0 + float2(1.0, -1.0) * texel, s)
                 + BloomTap(v0 + float2(-1.0, 1.0) * texel, s) + BloomTap(v0 + float2(1.0, 1.0) * texel, s)) * 0.25;
  float3 gTL = (BloomTap(v0 + float2(-2.0, -2.0) * texel, s) + BloomTap(v0 + float2(-2.0, 0.0) * texel, s)
              + BloomTap(v0 + float2(0.0, -2.0) * texel, s) + center) * 0.25;
  float3 gTR = (BloomTap(v0 + float2(2.0, -2.0) * texel, s) + BloomTap(v0 + float2(2.0, 0.0) * texel, s)
              + BloomTap(v0 + float2(0.0, -2.0) * texel, s) + center) * 0.25;
  float3 gBL = (BloomTap(v0 + float2(-2.0, 2.0) * texel, s) + BloomTap(v0 + float2(-2.0, 0.0) * texel, s)
              + BloomTap(v0 + float2(0.0, 2.0) * texel, s) + center) * 0.25;
  float3 gBR = (BloomTap(v0 + float2(2.0, 2.0) * texel, s) + BloomTap(v0 + float2(2.0, 0.0) * texel, s)
              + BloomTap(v0 + float2(0.0, 2.0) * texel, s) + center) * 0.25;

  // Karis average: each group is weighted by 1 / (1 + luma), so single bright taps cannot dominate.
  float3 lumaW = float3(0.2126, 0.7152, 0.0722);
  float kInner = 0.5 / (1.0 + max(dot(gInner, lumaW), 0.0));
  float kTL = 0.125 / (1.0 + max(dot(gTL, lumaW), 0.0));
  float kTR = 0.125 / (1.0 + max(dot(gTR, lumaW), 0.0));
  float kBL = 0.125 / (1.0 + max(dot(gBL, lumaW), 0.0));
  float kBR = 0.125 / (1.0 + max(dot(gBR, lumaW), 0.0));
  float3 bloom = (gInner * kInner + gTL * kTL + gTR * kTR + gBL * kBL + gBR * kBR)
               / (kInner + kTL + kTR + kBL + kBR);

  // Vanilla's RGBM encode maxed out at 2, so with no HDR range (s = 0) the result is clamped to 2.
  if (s <= 0.0)
  {
    bloom = min(bloom, 2.0);
  }

  o0.rgb = bloom;
  o0.a = 0.5;
#endif
}
