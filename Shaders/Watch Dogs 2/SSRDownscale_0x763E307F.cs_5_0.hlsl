#include "Includes/Common.hlsl"

cbuffer SSRCompute : register(b0)
{
  float2 OneOverDestTextureSize : packoffset(c0);
  float DepthScale : packoffset(c0.z);
  uint SampleIndex : packoffset(c0.w);
  uint2 DestTextureSize : packoffset(c1);
  uint2 SourceTextureSize : packoffset(c1.z);
}

Texture2D<float4> SSRCompute__DepthTexture : register(t0);
Texture2D<float4> SSRCompute__InputTextureIndirect : register(t1);
RWTexture2D<float4> SSRCompute__OutputTextureRW : register(u0);

// 0 Vanilla (dimmed and clipped)
// 1 None (HDR unconstrained, get very bright)
// 2 Tonemap to 0-1 (similar to vanilla but with no jue shifts)
// 3 Soften highlights (best compromise)
#ifndef SSR_TONEMAP_TYPE
#define SSR_TONEMAP_TYPE 3
#endif

[numthreads(8, 8, 1)]
void main(uint3 threadID : SV_DispatchThreadID)
{
  if (any(threadID.xy >= DestTextureSize))
    return;

  float2 sourcePos = (threadID.xy + 0.5) * OneOverDestTextureSize * SourceTextureSize;
  float4 color;
  // SSR always runs before the temporal resolve, and in the next frame will be sampled through a current-prev projection offset, however it won't acknowledge the jitters difference so it's expected to be dejittered.
  // This compute pass has no sampler.
#if ENABLE_LUMA
  float2 jitter = GetSceneJitterPixels();
  [branch]
  if (any(jitter != 0.0))
  {
    sourcePos += jitter;
    float2 texel = sourcePos - 0.5;
    float2 weight = frac(texel);
    int2 base = int2(floor(texel));
    int2 last = int2(SourceTextureSize) - 1;
    int2 lo = clamp(base, 0, last);
    int2 hi = clamp(base + 1, 0, last);
    // TODO: this downscales to 540p from the rendering resolution, so a lot of mid samples end up missing. Theoretically we should integrate them for stable reflections. Area resampling.
    float4 a = SSRCompute__InputTextureIndirect.Load(int3(lo, 0));
    float4 b = SSRCompute__InputTextureIndirect.Load(int3(hi.x, lo.y, 0));
    float4 c = SSRCompute__InputTextureIndirect.Load(int3(lo.x, hi.y, 0));
    float4 d = SSRCompute__InputTextureIndirect.Load(int3(hi, 0));
    color = lerp(lerp(a, b, weight.x), lerp(c, d, weight.x), weight.y);
  }
  else
#endif
  {
    color = SSRCompute__InputTextureIndirect.Load(int3(sourcePos, 0));
  }

#if ENABLE_LUMA
#if SSR_TONEMAP_TYPE == 0
  color.xyz = saturate(color.xyz);
#elif SSR_TONEMAP_TYPE == 1
  color.xyz = max(color.xyz, 0.0); // Fix NaNs and potential negatives
#elif SSR_TONEMAP_TYPE == 2
  color.xyz = saturate(Reinhard::ReinhardSimple(color.xyz));
#elif SSR_TONEMAP_TYPE >= 3
  color.xyz = max(color.xyz, 0.0); // Fix NaNs and potential negatives
  // Keep everything below 1 (the vanilla clip point, this is before exposure) as it was, and compress what's above it with a per channel log curve,
  // starting with a slope of 1 (no kink) and without a max, so bright reflections still read as bright, without being as strong as the source.
  const float strength = 0.85;
  const float shoulderStart = 1.0;
  float3 compressedColor = shoulderStart + (shoulderStart * log(1.0 + (strength * ((color.xyz / shoulderStart) - 1.0))) / strength);
  color.xyz = color.xyz > shoulderStart ? compressedColor : color.xyz;
#endif
  color.w = saturate(color.w);
#else
  color = saturate(color);
#endif // ENABLE_LUMA

  // Keep the sky test point sampled at the same location as color.
  float depth = SSRCompute__DepthTexture.Load(int3(sourcePos * DepthScale, 0)).x;
  if (depth <= 9.99999972e-10)
    color.rgb = 0.0;
  SSRCompute__OutputTextureRW[threadID.xy] = color;
}
