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
#if ENABLE_LUMA && _700B656C
static const int SampleCount = 48;
static const float TapDecay = sqrt(0.974679410);
static const float PairDecay = 0.974679410;
static const float WeightScale = 0.0550878271 / (1.0 + TapDecay);
#elif ENABLE_LUMA || _700B656C
static const int SampleCount = 24;
static const float TapDecay = 0.974679410;
static const float PairDecay = 0.949999988;
static const float WeightScale = 0.0550878271;
#else
static const int SampleCount = 12;
static const float TapDecay = 0.949999988;
static const float PairDecay = 0.902499974;
static const float WeightScale = 0.108780801;
#endif

void main(
  float2 v0 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3,r4,r5,r6,r7;
  r0.xyzw = AspectRatioAndInvAspectRatio.zwzw * v0.xyxy;
  r1.xyzw = -v0.xyxy * AspectRatioAndInvAspectRatio.zwzw + TextureSpaceBlurOrigin.xyxy;
  r2.x = dot(r1.zw, r1.zw);
  r2.x = sqrt(r2.x);
  r2.x = 0.5 * r2.x;
#if ENABLE_LUMA
  // UE3 measures radial distances in screen widths. Keep the 16:9 falloff at the same height.
  r2.x *= AspectRatioAndInvAspectRatio.y / (16.0 / 9.0);
#endif
  r1.xyzw *= rsqrt(max(1.0, 4.0 * r2.x)); // Luma: Same curve, also defined at the light origin.
  r0.zw += r1.zw * (0.5 / SampleCount);
  r1.xyzw = AspectRatioAndInvAspectRatio.xyxy * r1.xyzw;
  r0.xyzw = AspectRatioAndInvAspectRatio.xyxy * r0.xyzw;
  r3.xyzw = float4(0,0,0,0);
  r4.xyzw = r0.xyzw;
  r5.xy = float2(1, TapDecay);
  int4 r2i;
  r2i.y = 0;
  while (true) {
    if (r2i.y >= SampleCount) break;
    r6.xyzw = max(UVMinMax.xyxy, r4.xyzw);
    r6.xyzw = min(UVMinMax.zwzw, r6.xyzw);
    r7.xyzw = SourceTexture.Sample(SourceTexture_s, r6.xy).xyzw;
    r7.xyzw = r7.xyzw * r5.x + r3.xyzw;
    r6.xyzw = SourceTexture.Sample(SourceTexture_s, r6.zw).xyzw;
    r3.xyzw = r6.xyzw * r5.y + r7.xyzw;
    r5.xy = PairDecay * r5.xy;
    r4.xyzw = r1.xyzw * (1.0 / SampleCount) + r4.xyzw;
    r2i.y += 2;
  }
  r0.xyz = BloomTintAndThreshold.xyz * r3.xyz;
  r0.w = WeightScale * r3.w;
  r1.x = -LightShaftParameters.w * 0.5 + 1.5;
  r0.w = r0.w * r0.w;
  r1.x = -LightShaftParameters.w + r1.x;
  r0.w = r0.w * r1.x + LightShaftParameters.w;
  r1.x = min(1, r2.x);
  r1.y = 1 + -r0.w;
  r0.w = r1.x * r1.y + r0.w;
  r1.x = DistanceFade * DistanceFade;
  r1.x = DistanceFade * r1.x;
  r1.y = 1 + -r0.w;
  o0.w = saturate(r1.x * r1.y + r0.w); // Luma: Preserve the UNORM alpha clamp before the trail pass.
  o0.xyz = WeightScale * r0.xyz;
}