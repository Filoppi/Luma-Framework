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

SamplerState texture0_sampler : register(s0);
SamplerState texture1_sampler : register(s1);
Texture2D<float4> texture0 : register(t0); // 256x32
Texture2D<float4> texture1 : register(t1); // 256x32

#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif // ENABLE_LUMA

// Picks one of the 32 input stripes (likely fixes and contains data for all levels)
// Out 256x1
void main(
  float2 v0 : TEXCOORD0,
  out float4 o0 : SV_TARGET0)
{
  float4 r0 = texture1.Sample(texture1_sampler, v0.xy).xyzw;
  float4 r1 = texture0.Sample(texture0_sampler, v0.xy).xyzw;
  o0.xyzw = lerp(r1.xyzw, r0.xyzw, mCurveLookupLerpAmount.x);

#if ENABLE_LUMA // Luma: smooth the LUT, as its texels were quantized to 8 bit, and then the gradients have flat steps (banding), see "Sample1DLUTWithSmoothing()".
  // Each output texel is replaced by the average of its previous and next texels, the tonemapper then (linearly) interpolates between them, which is what "Sample1DLUTWithSmoothing()" does on the fly.
  // The output texels match the input ones (same width), and the mix is linear, so we can mix the neighbors first and smooth after.
  uint width, height;
  texture0.GetDimensions(width, height);
  const int texel = int(v0.x * width);
  // Disable smoothing around edges, we'd average the edge value with the texel after it (the more central one), which mean 0/black would get raised and 1/white would get lowered (same as "Sample1DLUTWithSmoothing()")
  if (texel > 0 && texel < int(width) - 2)
  {
    const float2 texelOffset = float2(1.0 / width, 0.0);
    float4 previous = lerp(texture0.Sample(texture0_sampler, v0.xy - texelOffset), texture1.Sample(texture1_sampler, v0.xy - texelOffset), mCurveLookupLerpAmount.x);
    float4 next = lerp(texture0.Sample(texture0_sampler, v0.xy + texelOffset), texture1.Sample(texture1_sampler, v0.xy + texelOffset), mCurveLookupLerpAmount.x);
    o0.xyzw = lerp(previous, next, 0.5);
  }
#endif

  // LUT textures are upgraded to FLOAT 16
  o0 = ApplyFP16StoreRoundingCorrection(o0);
}