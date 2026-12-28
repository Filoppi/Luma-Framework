#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float PostProcessEffectCommon_hlsl_Desaturate_PSMain00_0bits : packoffset(c0) = {0};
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

SamplerState s_framebuffer_s : register(s0);
Texture2D<float4> s_framebuffer : register(t0);

void main(
  float2 v0 : TEXCOORD6,
  float2 w0 : TEXCOORD7,
  out float4 o0 : SV_Target0)
{
  const float4 scene = s_framebuffer.Sample(s_framebuffer_s, v0.xy);
  const float3 linearColor = gamma_to_linear(scene.rgb, GCT_MIRROR);
  const float3 desaturated = lerp(linearColor, GetLuminance(linearColor), SaturationLevel * Alpha); // Luma: fix BT.601 luminance and calculate+lerp desaturation in linear space as opposed to gamma space
  o0 = float4(linear_to_gamma(desaturated, GCT_MIRROR), scene.a);
}