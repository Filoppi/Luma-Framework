// ---- Created with 3Dmigoto v1.3.16 on Sat May 25 22:39:10 2024
#include "Includes/Common.hlsl"
#include "../Includes/Reinhard.hlsl"

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0)
{
  float4 cb0[1];
}




// 3Dmigoto declarations
#define cmp -

float Neutwo(float x, float peak, float clip) {
  float p = peak;
  float c = clip;
  float cc = c * c;
  float pp = p * p;
  float xx = x * x;

  float numerator = c * p * x;
  float denominator_squared = mad(xx, (cc - pp), cc * pp);

  return numerator * rsqrt(denominator_squared);
}

float3 Neutwo(float3 x, float peak, float clip) {
  x.x = Neutwo(x.x, peak, clip);
  x.y = Neutwo(x.y, peak, clip);
  x.z = Neutwo(x.z, peak, clip);
  return x;
}

void main(
  float4 v0 : SV_POSITION0,
  float2 v1 : TEXCOORD0,
  out float4 o0 : SV_TARGET0)
{
  float4 r0;
  uint4 bitmask, uiDest;
  float4 fDest;

  r0.xyzw = t0.SampleLevel(s0_s, v1.xy, 0).xyzw;
  o0.xyzw = r0.xyzw;

  // The vanilla game had no tonemapper, it clipped the scene to 1 in the color grading LUT pass.
  // Compress the range above the shoulder start into the display peak and leave the rest untouched, to keep the vanilla look in shadows and midtones.
  // In SDR the relative peak is 1, so this acts as a soft clip.
  const float relativePeak = PeakWhiteNits / GamePaperWhiteNits;
  const float shoulderStart = 0.5;
  o0.xyz = Reinhard::ReinhardAdvanced(o0.xyz, shoulderStart, FLT_MAX, relativePeak);

  o0.w = saturate(o0.w);
  return;
}