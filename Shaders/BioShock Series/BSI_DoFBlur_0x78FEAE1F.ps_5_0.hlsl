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
  float4 SampleWeights[14] : packoffset(c8);
  float4 SampleMaskRect : packoffset(c22);
  float4 PackedParameters : packoffset(c23);
  float4 PackedParameters2 : packoffset(c24);
  float4 MinMaxBlurClamp : packoffset(c25);
  float4x4 CameraDelta : packoffset(c26);
  float4 MotionBlurSettings : packoffset(c30);
}

SamplerState RGBMTexture_s : register(s0);
SamplerState InfoTexture_s : register(s1);
Texture2D<float4> InfoTexture : register(t0);
Texture2D<float4> RGBMTexture : register(t1);

// Luma: Resolve the thirteen bilinear pairs explicitly, as in the bloom blur.
#define BLUR_TAP_COUNT 14
#include "Includes/BSI_DoFBlur.hlsl"
