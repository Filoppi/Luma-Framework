#include "../Includes/Common.hlsl"

cbuffer BFX_CinemaFilters_PSConstants : register(b7)
{
  float4 mTintAmountBrightnessContrast : packoffset(c0);
  float4 mTintColor : packoffset(c1);
  float3 mBloomLuminanceThresholdAndSlope : packoffset(c2);
  float mBloomBandSrcWeight : packoffset(c2.w);
  float mBloomBandDstWeight : packoffset(c3);
  float4 mPoissonTaps[8] : packoffset(c4);
  float4 mGaussianData[25] : packoffset(c12);
  float2 mOOTexSize : packoffset(c37);
  float mCurveLookupLerpAmount : packoffset(c37.z);
  float4 mToViewScales : packoffset(c38);
  float mMirrorDistance : packoffset(c39);
  float mMirrorMaxMip : packoffset(c39.y);
  float4 mNoise : packoffset(c40);
  float4 mPosterize : packoffset(c41);
  float mAddExclusionMasks : packoffset(c42);
}

SamplerState texture0_sampler : register(s0); // Point sampler
Texture2D<float4> texture0 : register(t0);

void main(
  linear noperspective float4 v0 : SV_POSITION0,
  out float4 o0 : SV_TARGET0)
{
  float4 r0,r1,r2,r3;
  r0.xw = mOOTexSize.xy;
  r0.yz = float2(0.0,0.0);
  r1.xy = mOOTexSize.xy * v0.xy;
#if 1 // Luma: the game sampled the corner between source texels "2x" and "2x+1" (which point sampling resolved to "2x+1"), and then "2x+2", shifting the bloom by one source texel to the bottom right. Move to the center of texel "2x" so we average texels "2x" and "2x+1", centered on the destination pixel (this is pre-multiplied by 2 below).
  r1.xy -= mOOTexSize.xy * 0.25;
#endif
  r0.xyzw = r1.xyxy * float4(2.0,2.0,2.0,2.0) + r0.xyzw;
  r2.xyz = texture0.Sample(texture0_sampler, r0.xy).xyz;
  r0.xyz = texture0.Sample(texture0_sampler, r0.zw).xyz;
  r2.xyz = r2.xyz * r2.xyz;
  r1.zw = r1.xy + r1.xy;
  r1.xy = r1.xy * float2(2.0,2.0) + mOOTexSize.xy;
  r3.xyz = texture0.Sample(texture0_sampler, r1.xy).xyz;
  r1.xyz = texture0.Sample(texture0_sampler, r1.zw).xyz;
  r1.xyz = r1.xyz * r1.xyz + r2.xyz;
  r0.xyz = r0.xyz * r0.xyz + r1.xyz;
  r0.xyz = r3.xyz * r3.xyz + r0.xyz;
  r1.xyz = float3(0.25,0.25,0.25) * r0.xyz;
  r0.w = GetLuminance(r1.xyz); // Luma: fixed BT.601 luminance
  r0.xyz = r0.xyz * float3(0.25,0.25,0.25) + -r0.www;
  r0.w = -mBloomLuminanceThresholdAndSlope.x + r0.w;
  r0.w = max(0.0, r0.w);
  r1.x = mBloomLuminanceThresholdAndSlope.x * 10.0 + 1.0;
  r1.x = 1.0 / r1.x;
  r0.xyz = r0.xyz * r1.xxx + r0.www;
  r0.xyz = max(0.0, r0.xyz);
  o0.xyz = sqrt(r0.xyz);
  o0.w = 1.0;
  
  o0.rgb = ApplyFP16StoreRoundingCorrection(o0.rgb);
}