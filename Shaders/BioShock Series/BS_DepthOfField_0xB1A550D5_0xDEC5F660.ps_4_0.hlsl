#include "Includes/Common.hlsl"

#ifndef ENABLE_DEPTH_OF_FIELD
#define ENABLE_DEPTH_OF_FIELD 1
#endif // ENABLE_DEPTH_OF_FIELD

// "DOF" and "CAM_DOF" (identical code)
cbuffer _Globals : register(b0)
{
  float PostProcessEffectCommon_hlsl_DOF_PSMain00_0bits : packoffset(c0) = {0};
  float4 fogColor : packoffset(c1);
  float3 fogTransform : packoffset(c2);
  float4x3 screenDataToCamera : packoffset(c3);
  float globalScale : packoffset(c6);
  float sceneDepthAlphaMask : packoffset(c6.y);
  float globalOpacity : packoffset(c6.z);
  float distortionBufferScale : packoffset(c6.w);
  float2 wToZScaleAndBias : packoffset(c7);
  float4 screenTransform[2] : packoffset(c8);
  float Alpha : packoffset(c10);
  float Time : packoffset(c10.y);
  float DistanceFromSource : packoffset(c10.z);
  float MaxBlurNearDepth : packoffset(c10.w);
  float MaxBlurFarDepth : packoffset(c11);
  float FocalDepth : packoffset(c11.y);
  float BlurMultiplier : packoffset(c11.z);
  float4x4 NightVisionColorTransform : packoffset(c12);
  float NightVisionBrightness : packoffset(c16);
  float4 NightVisionColor : packoffset(c17);
  float SaturationLevel : packoffset(c18);
  float ManualToneMapExposure : packoffset(c18.y);
  float DoubleVisionConstantMagnitude : packoffset(c18.z);
  float DoubleVisionVariableMagnitude : packoffset(c18.w);
  float DoubleVisionSpinSpeed : packoffset(c19);
  float Desaturation : packoffset(c19.y);
  float Toning : packoffset(c19.z);
  float4 LightColor : packoffset(c20);
  float4 DarkColor : packoffset(c21);
}

SamplerState s_sceneDepth_s : register(s0);
SamplerState s_framebuffer_s : register(s1);
Texture2D<float4> s_sceneDepth : register(t0);
Texture2D<float4> s_framebuffer : register(t1);

float GetLinearDepth(float2 uv)
{
  return wToZScaleAndBias.y / (s_sceneDepth.Sample(s_sceneDepth_s, uv).x - wToZScaleAndBias.x);
}

float GetBlurAmount(float depth)
{
  return saturate((FocalDepth - depth) / (FocalDepth - MaxBlurNearDepth)) + saturate((depth - FocalDepth) / (MaxBlurFarDepth - FocalDepth));
}

void main(
  float2 v0 : TEXCOORD6,
  float2 w0 : TEXCOORD7,
  out float4 o0 : SV_Target0)
{
  const float2 icb[] = { float2(0.1, -1.0),
                         float2(0.8, -0.2),
                         float2(0.8, 0.4),
                         float2(0.2, 0.8),
                         float2(-0.8, 0.4),
                         float2(-0.3, 0.6),
                         float2(-0.8, -0.4),
                         float2(-0.4, 0.6) };

  // Blur radius (in UV space) from the depth distance to the focal plane
  float depth = GetLinearDepth(v0.xy);
  float blur = GetBlurAmount(depth);
  float2 radius = (Alpha * BlurMultiplier) * blur;

#if ENABLE_LUMA
  // The taps are in UV space, so horizontally they were relative to the screen width, and the blur got wider the wider the aspect ratio was.
  // Keep them as wide (in pixels) as in 16:9, the vertical axis already matches it (the FOV is Hor+).
  float2 sourceSize;
  s_framebuffer.GetDimensions(sourceSize.x, sourceSize.y);
  radius.x *= (16.0 / 9.0) / (sourceSize.x / sourceSize.y);
#endif

  float4 color = s_framebuffer.Sample(s_framebuffer_s, v0.xy);
#if ENABLE_DEPTH_OF_FIELD
  static const int iterations = 8;
  float totalWeight = 1.0;
  [loop]
  for (int i = 0; i < iterations; i++)
  {
    float2 uv = icb[i] * radius + v0.xy;
    float weight = 1.0;
#if ENABLE_LUMA
    // Things in front of this pixel only smear into its blur as far as their own blur reaches, so sharp foreground edges don't leak halos into the blurred background
    float tapDepth = GetLinearDepth(uv);
    float foreground = smoothstep(0.01, 0.03, (depth - tapDepth) / depth);
    float coverage = saturate(GetBlurAmount(tapDepth) / max(blur * length(icb[i]), 1e-4));
    weight = lerp(1.0, coverage, foreground);
#endif
    color += s_framebuffer.Sample(s_framebuffer_s, uv) * weight;
    totalWeight += weight;
  }
  o0 = color / totalWeight;
#else
  o0 = color;
#endif
}
