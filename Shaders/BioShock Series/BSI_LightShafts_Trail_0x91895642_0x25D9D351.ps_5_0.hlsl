#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4x4 ScreenToWorld : packoffset(c0);
  float2 TextureSpaceBlurOrigin : packoffset(c4);
  float4 WorldSpaceBlurOriginAndRadius : packoffset(c5);
  float4 WorldSpaceCameraPositionAndDistance : packoffset(c6);
  float4 UVMinMax : packoffset(c7);
  float4 AspectRatioAndInvAspectRatio : packoffset(c8);
  float4 LightShaftParameters : packoffset(c9);
  float4 BloomTintAndThreshold : packoffset(c10);
  float DistanceFade : packoffset(c11);
  float4 SampleOffsets[2] : packoffset(c12);
  float BlurPassIndex : packoffset(c14);
}

SamplerState SourceTexture_s : register(s0);
Texture2D<float4> SourceTexture : register(t0);

// Luma: Double the taps without changing the blur extent or the exponential falloff.
#if ENABLE_LUMA && _25D9D351
static const int SampleCount = 24;
static const float TapDecay = sqrt(0.756900012);
static const float PairDecay = 0.756900012;
static const float WeightScale = 0.252010047 / (1.0 + TapDecay);
#elif ENABLE_LUMA || _25D9D351
static const int SampleCount = 12;
static const float TapDecay = 0.756900012;
static const float PairDecay = 0.572897613;
static const float WeightScale = 0.252010047;
#else
static const int SampleCount = 6;
static const float TapDecay = 0.572897613;
static const float PairDecay = 0.328211665;
static const float WeightScale = 0.442756444;
#endif

void main(
  float2 v0 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3,r4,r5,r6;
  r0.xyzw = AspectRatioAndInvAspectRatio.zwzw * v0.xyxy;
  r1.xyzw = -v0.xyxy * AspectRatioAndInvAspectRatio.zwzw + TextureSpaceBlurOrigin.xyxy;
  r2.x = dot(r1.zw, r1.zw);
  r2.x = sqrt(r2.x);
  r2.x = 0.5 * r2.x;
#if ENABLE_LUMA
  // UE3 measures radial distances in screen widths. Keep the 16:9 falloff at the same height.
  // Scale the distance, keeping the direction towards the light.
  r2.x *= AspectRatioAndInvAspectRatio.y / (16.0 / 9.0);
#endif
  r1.xyzw *= rsqrt(max(1.0, 4.0 * r2.x)); // Luma: Same curve, also defined at the light origin.
  r0.zw += r1.zw * (1.0 / SampleCount);
  r1.xyzw = AspectRatioAndInvAspectRatio.xyxy * r1.xyzw;
  r0.xyzw = AspectRatioAndInvAspectRatio.xyxy * r0.xyzw;
  r2.xyzw = float4(0,0,0,0);
  r3.xyzw = r0.xyzw;
  r4.xy = float2(1, TapDecay);
  int4 r4i;
  r4i.z = 0;
  while (true) {
    if (r4i.z >= SampleCount) break;
    r5.xyzw = max(UVMinMax.xyxy, r3.xyzw);
    r5.xyzw = min(UVMinMax.zwzw, r5.xyzw);
    r6.xyzw = SourceTexture.Sample(SourceTexture_s, r5.xy).xyzw;
    r6.xyzw = r6.xyzw * r4.x + r2.xyzw;
    r5.xyzw = SourceTexture.Sample(SourceTexture_s, r5.zw).xyzw;
    r2.xyzw = r5.xyzw * r4.y + r6.xyzw;
    r4.xy = PairDecay * r4.xy;
    r3.xyzw = r1.xyzw * (2.0 / SampleCount) + r3.xyzw;
    r4i.z += 2;
  }
  o0.xyzw = WeightScale * r2.xyzw;
}