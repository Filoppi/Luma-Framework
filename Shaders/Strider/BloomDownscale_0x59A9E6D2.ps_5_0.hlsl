#include "../Includes/Common.hlsl"

cbuffer M_Common_PSConstants_Framebuffer : register(b2)
{
  float2 mRenderTargetScale : packoffset(c0);
}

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

// First 2x2 bloom downscale (box filter, averaged in linear, as the scene is approximately gamma 2 encoded, hence the point sampler)
void main(
  linear noperspective float4 v0 : SV_POSITION0,
  out float4 o0 : SV_TARGET0)
{
  float2 uv = v0.xy * mRenderTargetScale.xy;
#if 1 // Luma: the game sampled the corner between source texels "2x" and "2x+1" (which point sampling resolved to "2x+1"), and then "2x+2", shifting the bloom by one source texel to the bottom right. Move to the center of texel "2x" so we average texels "2x" and "2x+1", centered on the destination pixel.
  uv -= mOOTexSize.xy * 0.5;
#endif

  float3 color = sqr(texture0.Sample(texture0_sampler, uv).rgb);
  color += sqr(texture0.Sample(texture0_sampler, uv + float2(mOOTexSize.x, 0.0)).rgb);
  color += sqr(texture0.Sample(texture0_sampler, uv + float2(0.0, mOOTexSize.y)).rgb);
  color += sqr(texture0.Sample(texture0_sampler, uv + mOOTexSize.xy).rgb);
  color *= 0.25;

  o0.rgb = sqrt(color);
  o0.a = 1.0;
  
  o0.rgb = ApplyFP16StoreRoundingCorrection(o0.rgb);
}
