#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4 SceneShadowsAndDesaturation : packoffset(c0);
  float4 SceneInverseHighLights : packoffset(c1);
  float4 SceneMidTones : packoffset(c2);
  float4 SceneScaledLuminanceWeights : packoffset(c3);
  float4 GammaColorScaleAndInverse : packoffset(c4);
  float4 GammaOverlayColor : packoffset(c5);
  float4 RenderTargetExtent : packoffset(c6);
  float2 DownsampledDepthScale : packoffset(c7);
#if _CB14A3B4
  float4 SampleWeights[10] : packoffset(c8);
  float4 SampleMaskRect : packoffset(c18);
  float4 PackedParameters : packoffset(c19);
  float4 PackedParameters2 : packoffset(c20);
  float4 MinMaxBlurClamp : packoffset(c21);
  float4x4 CameraDelta : packoffset(c22);
  float4 MotionBlurSettings : packoffset(c26);
#elif _80F23220
  float4 SampleWeights[15] : packoffset(c8);
  float4 SampleMaskRect : packoffset(c23);
  float4 PackedParameters : packoffset(c24);
  float4 PackedParameters2 : packoffset(c25);
  float4 MinMaxBlurClamp : packoffset(c26);
  float4x4 CameraDelta : packoffset(c27);
  float4 MotionBlurSettings : packoffset(c31);
#else
  float4 SampleWeights[16] : packoffset(c8);
  float4 SampleMaskRect : packoffset(c24);
  float4 PackedParameters : packoffset(c25);
  float4 PackedParameters2 : packoffset(c26);
  float4 MinMaxBlurClamp : packoffset(c27);
  float4x4 CameraDelta : packoffset(c28);
  float4 MotionBlurSettings : packoffset(c32);
#endif
}

SamplerState RGBMTexture_s : register(s0);
Texture2D<float4> RGBMTexture : register(t0);

void main(
#if _CB14A3B4
  float4 v[5] : TEXCOORD0,
#else
  float4 v[8] : TEXCOORD0,
#endif
  out float4 o0 : SV_Target0)
{
  float3 color = 0.0;
#if _CB14A3B4
  const int tapCount = 10;
#elif _80F23220
  const int tapCount = 15;
#else
  const int tapCount = 16;
#endif

#if ENABLE_LUMA
  // Luma: UE3 packs two Gaussian weights into each bilinear sample, except the last.
  // Resolve the 19, 29 or 31 texels explicitly so the sampler doesn't round the interpolation weights.
  uint2 size;
  RGBMTexture.GetDimensions(size.x, size.y);
  float2 span = abs(v[0].xy - v[0].wz);
  int2 axis = span.x > span.y ? int2(1, 0) : int2(0, 1);
  int4 bounds = clamp(int4(SampleMaskRect * size.xyxy), 0, int4(size.xyxy) - 1);

  [loop]
  for (int i = 0; i < tapCount - 1; ++i)
  {
    float4 pair = v[(uint)i >> 1];
    float2 uv = (i & 1) ? pair.wz : pair.xy;
    float2 texel = uv * size - 0.5 * axis;
    int2 p = int2(floor(texel));
    float fraction = dot(frac(texel), axis);
    float3 a = RGBMTexture.Load(int3(clamp(p, bounds.xy, bounds.zw), 0)).xyz;
    float3 b = RGBMTexture.Load(int3(clamp(p + axis, bounds.xy, bounds.zw), 0)).xyz;
    color += lerp(a, b, fraction) * SampleWeights[i].xyz;
  }
#if _80F23220
  float2 lastUV = v[7].xy;
#else
  float2 lastUV = v[tapCount / 2 - 1].wz;
#endif
  int2 last = clamp(int2(floor(lastUV * size)), bounds.xy, bounds.zw);
  color += RGBMTexture.Load(int3(last, 0)).xyz * SampleWeights[tapCount - 1].xyz;
#else
  // Luma: Keep the original pair loop and its integer indexing.
  [loop]
  for (int i = 0; i < tapCount - 1; i += 2)
  {
    float4 taps = clamp(v[(uint)i >> 1].xywz, SampleMaskRect.xyxy, SampleMaskRect.zwzw);
    color += RGBMTexture.Sample(RGBMTexture_s, taps.xy).xyz * SampleWeights[i].xyz;
    color += RGBMTexture.Sample(RGBMTexture_s, taps.zw).xyz * SampleWeights[i + 1].xyz;
  }
#if _80F23220
  float2 lastUV = clamp(v[7].xy, SampleMaskRect.xy, SampleMaskRect.zw);
  color += RGBMTexture.Sample(RGBMTexture_s, lastUV).xyz * SampleWeights[14].xyz;
#endif
#endif
  o0 = color.xyzz;
}