#include "../Includes/Math.hlsl"

#define cmp

cbuffer BFX_FXAA_PSConstants : register(b7)
{
  float4 mFrameBufferWidthHeight : packoffset(c0);
  float4 mAAQuality : packoffset(c1);
  float4 mPCConstant : packoffset(c2);
  float4 m360Constant : packoffset(c3);
  float4 m360Constant2 : packoffset(c4);
}

SamplerState backBuffer_sampler : register(s0);
Texture2D<float4> backBuffer : register(t0);

// FXAA fixes edges by bilinearly blending each edge pixel with its neighbor, which in linear HDR barely softens edges of very bright sources:
// in SDR a light at 1 next to a 0.5 halo blended to 0.75 (perceptually in between), while in HDR a light at 20 next to 0.5 blends to ~10, which still looks as bright as the light, so the step stays visible.
// Do the blend on colors compressed by "x/(1+max(rgb))" (hue preserving), so very bright texels don't dominate it. This is neutral for flat areas, and only runs on FXAA edges.
#ifndef ENABLE_COMPRESSED_FXAA_BLEND
#define ENABLE_COMPRESSED_FXAA_BLEND 1
#endif // ENABLE_COMPRESSED_FXAA_BLEND

float3 CompressForBlend(float3 color)
{
  return color / (1.0 + max(max(max(color.r, color.g), color.b), 0.0));
}
float3 DecompressFromBlend(float3 color)
{
  return color / max(1.0 - max(max(color.r, color.g), color.b), 1.0 / FLT16_MAX); // Avoid divisions by zero (e.g. from INF inputs), capping the output to the max value of FP16 textures
}
// Manual bilinear sample (matching the hardware one), blending in compressed space.
// Why this works: the eye perceives brightness roughly logarithmically, so a linear mix is dominated by the brightest texel (20 and 0.5 mix to ~10, log2 3.3, almost the light's 4.3, far from the halo's -1).
// Reinhard compression bounds each texel to 0-1 (20 -> 0.952, 0.5 -> 0.333) before the mix, so no texel dominates it: they mix to 0.643, which decompresses to ~1.8 (log2 0.85), about half way perceptually, like the SDR clipped mix was.
// The decompression is the exact inverse of the compression, so unblended colors (flat areas, light cores) keep their exact value, peak included.
// It isn't energy conserving though: blended edges of bright lights get some light removed, and the mix leans towards the darker texel's color.
float3 SampleBilinearCompressed(float2 uv)
{
  float2 size;
  backBuffer.GetDimensions(size.x, size.y);
  const float2 texelPos = uv * size - 0.5;
  const float2 texelBase = floor(texelPos);
  const float2 alpha = texelPos - texelBase;
  const float2 gatherUV = (texelBase + 1.0) / size; // The corner shared by the 4 texels
  // Gather order: x = (0,1), y = (1,1), z = (1,0), w = (0,0)
  const float4 red = backBuffer.GatherRed(backBuffer_sampler, gatherUV);
  const float4 green = backBuffer.GatherGreen(backBuffer_sampler, gatherUV);
  const float4 blue = backBuffer.GatherBlue(backBuffer_sampler, gatherUV);
  const float3 c00 = CompressForBlend(float3(red.w, green.w, blue.w));
  const float3 c10 = CompressForBlend(float3(red.z, green.z, blue.z));
  const float3 c01 = CompressForBlend(float3(red.x, green.x, blue.x));
  const float3 c11 = CompressForBlend(float3(red.y, green.y, blue.y));
  return DecompressFromBlend(lerp(lerp(c00, c10, alpha.x), lerp(c01, c11, alpha.x), alpha.y));
}

// Linear in/out
void main(
  float4 v0 : TEXCOORD0,
  out float4 o0 : SV_TARGET0)
{
  float4 r0;
  uint4 r1,r2,r3,r4,r5;

  r0.xyzw = backBuffer.SampleLevel(backBuffer_sampler, v0.xy, 0.0).xyzw;
  r1.xyz = asuint((float3)(backBuffer.GatherAlpha(backBuffer_sampler, v0.xy).xyz));
  r2.xyz = asuint((float3)(backBuffer.GatherAlpha(backBuffer_sampler, v0.xy, int2(-1, -1)).xzw));
  r1.w = asuint((float)(max(asfloat(r1.x), r0.w)));
  r2.w = asuint((float)(min(asfloat(r1.x), r0.w)));
  r1.w = asuint((float)(max(asfloat(r1.z), asfloat(r1.w))));
  r2.w = asuint((float)(min(asfloat(r2.w), asfloat(r1.z))));
  r3.x = asuint((float)(max(asfloat(r2.y), asfloat(r2.x))));
  r3.y = asuint((float)(min(asfloat(r2.y), asfloat(r2.x))));
  r1.w = asuint((float)(max(asfloat(r3.x), asfloat(r1.w))));
  r2.w = asuint((float)(min(asfloat(r3.y), asfloat(r2.w))));
  r3.x = asuint((float)(0.125 * asfloat(r1.w)));
  r1.w = asuint((float)(-asfloat(r2.w) + asfloat(r1.w)));
  r2.w = asuint((float)(max(0.0625, asfloat(r3.x))));
  r2.w = cmp(asfloat(r1.w) >= asfloat(r2.w)) ? ~0u : 0u;
  if (r2.w != 0) {
    r2.w = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, v0.xy, 0.0, int2(1, -1)).w));
    r3.x = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, v0.xy, 0.0, int2(-1, 1)).w));
    r3.yz = asuint((float2)(asfloat(r2.yx) + asfloat(r1.xz)));
    r1.w = asuint((float)(1.0 / asfloat(r1.w)));
    r3.w = asuint((float)(asfloat(r3.y) + asfloat(r3.z)));
    r3.yz = asuint((float2)(r0.ww * float2(-2.0,-2.0) + asfloat(r3.yz)));
    r4.x = asuint((float)(asfloat(r2.w) + asfloat(r1.y)));
    r2.w = asuint((float)(asfloat(r2.z) + asfloat(r2.w)));
    r4.y = asuint((float)(asfloat(r1.z) * -2.0 + asfloat(r4.x)));
    r2.w = asuint((float)(asfloat(r2.y) * -2.0 + asfloat(r2.w)));
    r2.z = asuint((float)(asfloat(r3.x) + asfloat(r2.z)));
    r1.y = asuint((float)(asfloat(r3.x) + asfloat(r1.y)));
    r3.x = asuint((float)(abs(asfloat(r3.y)) * 2.0 + abs(asfloat(r4.y))));
    r2.w = asuint((float)(abs(asfloat(r3.z)) * 2.0 + abs(asfloat(r2.w))));
    r3.y = asuint((float)(asfloat(r2.x) * -2.0 + asfloat(r2.z)));
    r1.y = asuint((float)(asfloat(r1.x) * -2.0 + asfloat(r1.y)));
    r3.x = asuint((float)(abs(asfloat(r3.y)) + asfloat(r3.x)));
    r1.y = asuint((float)(abs(asfloat(r1.y)) + asfloat(r2.w)));
    r2.z = asuint((float)(asfloat(r2.z) + asfloat(r4.x)));
    r1.y = cmp(asfloat(r3.x) >= asfloat(r1.y)) ? ~0u : 0u;
    r2.z = asuint((float)(asfloat(r3.w) * 2.0 + asfloat(r2.z)));
    r2.x = (uint)(r1.y ? r2.y : r2.x);
    r1.x = (uint)(r1.y ? r1.x : r1.z);
    r1.z = (uint)(r1.y ? asuint(mFrameBufferWidthHeight.w) : asuint(mFrameBufferWidthHeight.z));
    r2.y = asuint((float)(asfloat(r2.z) * 0.0833333358 + -r0.w));
    r2.z = asuint((float)(asfloat(r2.x) + -r0.w));
    r2.w = asuint((float)(asfloat(r1.x) + -r0.w));
    r2.x = asuint((float)(asfloat(r2.x) + r0.w));
    r1.x = asuint((float)(asfloat(r1.x) + r0.w));
    r3.x = cmp(abs(asfloat(r2.z)) >= abs(asfloat(r2.w))) ? ~0u : 0u;
    r2.z = asuint((float)(max(abs(asfloat(r2.z)), abs(asfloat(r2.w)))));
    r1.z = (uint)(r3.x ? asuint(-asfloat(r1.z)) : r1.z);
    r1.w = asuint((float)(saturate(abs(asfloat(r2.y)) * asfloat(r1.w))));
    r2.y = (uint)(asint(r1.y) & asint(mFrameBufferWidthHeight.z));
    r2.w = (uint)(r1.y ? asuint(0) : asuint(mFrameBufferWidthHeight.w));
    r3.yz = asuint((float2)(asfloat(r1.zz) * float2(0.5,0.5) + v0.xy));
    r3.y = (uint)(r1.y ? asuint(v0.x) : r3.y);
    r3.z = (uint)(r1.y ? r3.z : asuint(v0.y));
    r4.xy = asuint((float2)(asfloat(r3.yz) + -asfloat(r2.yw)));
    r5.xy = asuint((float2)(asfloat(r3.yz) + asfloat(r2.yw)));
    r3.y = asuint((float)(asfloat(r1.w) * -2.0 + 3.0));
    r3.z = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r4.xy), 0.0).w));
    r1.w = asuint((float)(asfloat(r1.w) * asfloat(r1.w)));
    r3.w = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r5.xy), 0.0).w));
    r1.x = (uint)(r3.x ? r2.x : r1.x);
    r2.x = asuint((float)(0.25 * asfloat(r2.z)));
    r2.z = asuint((float)(-asfloat(r1.x) * 0.5 + r0.w));
    r1.w = asuint((float)(asfloat(r3.y) * asfloat(r1.w)));
    r2.z = cmp(asfloat(r2.z) < 0.0) ? ~0u : 0u;
    r3.x = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.z)));
    r3.y = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.w)));
    r3.zw = cmp(abs(asfloat(r3.xy)) >= asfloat(r2.xx)) ? ~0u : 0u;
    r4.z = asuint((float)(-asfloat(r2.y) * 1.5 + asfloat(r4.x)));
    r4.x = (uint)(r3.z ? r4.x : r4.z);
    r4.w = asuint((float)(-asfloat(r2.w) * 1.5 + asfloat(r4.y)));
    r4.z = (uint)(r3.z ? r4.y : r4.w);
    r4.yw = (uint2)(~asint(r3.zw));
    r4.y = (uint)(asint(r4.w) | asint(r4.y));
    r4.w = asuint((float)(asfloat(r2.y) * 1.5 + asfloat(r5.x)));
    r5.x = (uint)(r3.w ? r5.x : r4.w);
    r4.w = asuint((float)(asfloat(r2.w) * 1.5 + asfloat(r5.y)));
    r5.z = (uint)(r3.w ? r5.y : r4.w);
    if (r4.y != 0) {
      if (r3.z == 0) {
        r3.x = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r4.xz), 0.0).w));
      }
      if (r3.w == 0) {
        r3.y = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r5.xz), 0.0).w));
      }
      r4.y = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.x)));
      r3.x = (uint)(r3.z ? r3.x : r4.y);
      r3.z = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.y)));
      r3.y = (uint)(r3.w ? r3.y : r3.z);
      r3.zw = cmp(abs(asfloat(r3.xy)) >= asfloat(r2.xx)) ? ~0u : 0u;
      r4.y = asuint((float)(-asfloat(r2.y) * 2.0 + asfloat(r4.x)));
      r4.x = (uint)(r3.z ? r4.x : r4.y);
      r4.y = asuint((float)(-asfloat(r2.w) * 2.0 + asfloat(r4.z)));
      r4.z = (uint)(r3.z ? r4.z : r4.y);
      r4.yw = (uint2)(~asint(r3.zw));
      r4.y = (uint)(asint(r4.w) | asint(r4.y));
      r4.w = asuint((float)(asfloat(r2.y) * 2.0 + asfloat(r5.x)));
      r5.x = (uint)(r3.w ? r5.x : r4.w);
      r4.w = asuint((float)(asfloat(r2.w) * 2.0 + asfloat(r5.z)));
      r5.z = (uint)(r3.w ? r5.z : r4.w);
      if (r4.y != 0) {
        if (r3.z == 0) {
          r3.x = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r4.xz), 0.0).w));
        }
        if (r3.w == 0) {
          r3.y = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r5.xz), 0.0).w));
        }
        r4.y = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.x)));
        r3.x = (uint)(r3.z ? r3.x : r4.y);
        r3.z = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.y)));
        r3.y = (uint)(r3.w ? r3.y : r3.z);
        r3.zw = cmp(abs(asfloat(r3.xy)) >= asfloat(r2.xx)) ? ~0u : 0u;
        r4.y = asuint((float)(-asfloat(r2.y) * 2.0 + asfloat(r4.x)));
        r4.x = (uint)(r3.z ? r4.x : r4.y);
        r4.y = asuint((float)(-asfloat(r2.w) * 2.0 + asfloat(r4.z)));
        r4.z = (uint)(r3.z ? r4.z : r4.y);
        r4.yw = (uint2)(~asint(r3.zw));
        r4.y = (uint)(asint(r4.w) | asint(r4.y));
        r4.w = asuint((float)(asfloat(r2.y) * 2.0 + asfloat(r5.x)));
        r5.x = (uint)(r3.w ? r5.x : r4.w);
        r4.w = asuint((float)(asfloat(r2.w) * 2.0 + asfloat(r5.z)));
        r5.z = (uint)(r3.w ? r5.z : r4.w);
        if (r4.y != 0) {
          if (r3.z == 0) {
            r3.x = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r4.xz), 0.0).w));
          }
          if (r3.w == 0) {
            r3.y = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r5.xz), 0.0).w));
          }
          r4.y = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.x)));
          r3.x = (uint)(r3.z ? r3.x : r4.y);
          r3.z = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.y)));
          r3.y = (uint)(r3.w ? r3.y : r3.z);
          r3.zw = cmp(abs(asfloat(r3.xy)) >= asfloat(r2.xx)) ? ~0u : 0u;
          r4.y = asuint((float)(-asfloat(r2.y) * 4.0 + asfloat(r4.x)));
          r4.x = (uint)(r3.z ? r4.x : r4.y);
          r4.y = asuint((float)(-asfloat(r2.w) * 4.0 + asfloat(r4.z)));
          r4.z = (uint)(r3.z ? r4.z : r4.y);
          r4.yw = (uint2)(~asint(r3.zw));
          r4.y = (uint)(asint(r4.w) | asint(r4.y));
          r4.w = asuint((float)(asfloat(r2.y) * 4.0 + asfloat(r5.x)));
          r5.x = (uint)(r3.w ? r5.x : r4.w);
          r4.w = asuint((float)(asfloat(r2.w) * 4.0 + asfloat(r5.z)));
          r5.z = (uint)(r3.w ? r5.z : r4.w);
          if (r4.y != 0) {
            if (r3.z == 0) {
              r3.x = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r4.xz), 0.0).w));
            }
            if (r3.w == 0) {
              r3.y = asuint((float)(backBuffer.SampleLevel(backBuffer_sampler, asfloat(r5.xz), 0.0).w));
            }
            r4.y = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.x)));
            r3.x = (uint)(r3.z ? r3.x : r4.y);
            r1.x = asuint((float)(-asfloat(r1.x) * 0.5 + asfloat(r3.y)));
            r3.y = (uint)(r3.w ? r3.y : r1.x);
            r3.zw = cmp(abs(asfloat(r3.xy)) >= asfloat(r2.xx)) ? ~0u : 0u;
            r1.x = asuint((float)(-asfloat(r2.y) * 12.0 + asfloat(r4.x)));
            r4.x = (uint)(r3.z ? r4.x : r1.x);
            r1.x = asuint((float)(-asfloat(r2.w) * 12.0 + asfloat(r4.z)));
            r4.z = (uint)(r3.z ? r4.z : r1.x);
            r1.x = asuint((float)(asfloat(r2.y) * 12.0 + asfloat(r5.x)));
            r5.x = (uint)(r3.w ? r5.x : r1.x);
            r1.x = asuint((float)(asfloat(r2.w) * 12.0 + asfloat(r5.z)));
            r5.z = (uint)(r3.w ? r5.z : r1.x);
          }
        }
      }
    }
    r1.x = asuint((float)(v0.x + -asfloat(r4.x)));
    r2.y = asuint((float)(v0.y + -asfloat(r4.z)));
    r1.x = (uint)(r1.y ? r1.x : r2.y);
    r2.xy = asuint((float2)(-v0.xy + asfloat(r5.xz)));
    r2.x = (uint)(r1.y ? r2.x : r2.y);
    r2.yw = cmp(asfloat(r3.xy) < float2(0.0,0.0)) ? ~0u : 0u;
    r3.x = asuint((float)(asfloat(r2.x) + asfloat(r1.x)));
    r2.yz = cmp(asint(r2.yw) != asint(r2.zz)) ? ~0u : 0u;
    r2.w = asuint((float)(1.0 / asfloat(r3.x)));
    r3.x = cmp(asfloat(r1.x) < asfloat(r2.x)) ? ~0u : 0u;
    r1.x = asuint((float)(min(asfloat(r2.x), asfloat(r1.x))));
    r2.x = (uint)(r3.x ? r2.y : r2.z);
    r1.w = asuint((float)(asfloat(r1.w) * asfloat(r1.w)));
    r1.x = asuint((float)(asfloat(r1.x) * -asfloat(r2.w) + 0.5));
    r1.w = asuint((float)(0.75 * asfloat(r1.w)));
    r1.x = (uint)(asint(r1.x) & asint(r2.x));
    r1.x = asuint((float)(max(asfloat(r1.x), asfloat(r1.w))));
    r1.xz = asuint((float2)(asfloat(r1.xx) * asfloat(r1.zz) + v0.xy));
    r2.x = (uint)(r1.y ? asuint(v0.x) : r1.x);
    r2.y = (uint)(r1.y ? r1.z : asuint(v0.y));
#if ENABLE_COMPRESSED_FXAA_BLEND
    r0.xyz = SampleBilinearCompressed(asfloat(r2.xy));
#else
    r0.xyz = backBuffer.SampleLevel(backBuffer_sampler, asfloat(r2.xy), 0.0).xyz;
#endif
  }
  o0.xyzw = r0.xyzw;

  o0 = ApplyFP16StoreRoundingCorrection(o0);
}