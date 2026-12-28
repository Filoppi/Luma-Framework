#define LUT_SIZE 16.0

#include "../Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4x4 ScreenToWorldMatrix : packoffset(c0);
  bool bDecompressSceneColor : packoffset(c4);
  float4 SceneShadowsAndDesaturation : packoffset(c5);
  float4 SceneInverseHighLights : packoffset(c6);
  float4 SceneMidTones : packoffset(c7);
  float4 SceneScaledLuminanceWeights : packoffset(c8);
  float4 SceneColorize : packoffset(c9);
  float4 GammaColorScaleAndInverse : packoffset(c10);
  float4 GammaOverlayColor : packoffset(c11);
  float4 RenderTargetExtent : packoffset(c12);
  float4 PackedParameters : packoffset(c13);
  float4 MinMaxBlurClamp : packoffset(c14);
  float4x4 DOFProjectionMatrix : packoffset(c15);
  float4x4 DOFInvProjectionMatrix : packoffset(c19);
  float4 RenderTargetClampParameter : packoffset(c23);
  float4 MotionBlurMaskScaleAndBias : packoffset(c24);
  float4x4 ScreenToWorld : packoffset(c25);
  float4x4 PrevViewProjMatrix : packoffset(c29);
  float4 StaticVelocityParameters : packoffset(c33) = {0.5,-0.5,0.0125000002,0.0222222228};
  float4 DynamicVelocityParameters : packoffset(c34) = {0.0250000004,-0.0444444455,-0.0500000007,0.088888891};
  float StepOffsetsOpaque[5] : packoffset(c35);
  float StepWeightsOpaque[5] : packoffset(c40);
  float StepOffsetsTranslucent[5] : packoffset(c45);
  float StepWeightsTranslucent[5] : packoffset(c50);
  float4 BloomTintAndScreenBlendThreshold : packoffset(c55);
  float4 ImageAdjustments1 : packoffset(c56);
  float4 ImageAdjustments2 : packoffset(c57);
  float4 ImageAdjustments3 : packoffset(c58);
  float4 HalfResMaskRect : packoffset(c59);
  float4 DOFKernelSize : packoffset(c60);
}

cbuffer PSOffsetConstants : register(b2)
{
  float4 ScreenPositionScaleBias : packoffset(c0);
  float4 MinZ_MaxZRatio : packoffset(c1);
  float NvStereoEnabled : packoffset(c2);
  float4 DiffuseOverrideParameter : packoffset(c3);
  float4 SpecularOverrideParameter : packoffset(c4);
  float4 CameraPositionPS : packoffset(c5);
  float4 ScreenAndTexelSize : packoffset(c6);
}

SamplerState SceneDepthTextureSampler_s : register(s0);
SamplerState SceneColorTextureSampler_s : register(s1);
SamplerState FilterColor1TextureSampler_s : register(s2);
SamplerState NoiseTextureSampler_s : register(s3);
SamplerState ColorGradingLUTSampler_s : register(s4);
SamplerState LowResPostProcessBufferSampler_s : register(s5);
Texture2D<float4> SceneDepthTexture : register(t0);
Texture2D<float4> SceneColorTexture : register(t1);
Texture2D<float4> FilterColor1Texture : register(t2);
Texture2D<float4> NoiseTexture : register(t3);
Texture2D<float4> ColorGradingLUT : register(t4);
Texture2D<float4> LowResPostProcessBuffer : register(t5);

void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD1,
  float2 v2 : TEXCOORD2,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2;
  r0.xyz = SceneColorTexture.SampleLevel(SceneColorTextureSampler_s, v1.xy, 0).xyz;
  r1.xy = max(HalfResMaskRect.xy, v1.zw);
  r1.xy = min(HalfResMaskRect.zw, r1.xy);
  r1.xyzw = LowResPostProcessBuffer.Sample(LowResPostProcessBufferSampler_s, r1.xy).xyzw;
  r0.xyzw = -r1.zzxy * float4(4,4,4,4) + r0.zzxy;
  r2.xyzw = float4(4,4,4,4) * r1.zzxy;
  r0.xyzw = r1.w * r0.xyzw + r2.xyzw;
  r0.xyzw = min(float4(65503,65503,65503,65503), r0.xyzw); // Luma: we can keep this in, whatever
  r1.x = GetLuminance(r0.zwy); // Luma: fix BT.601 luminance
  r1.x = -3 * r1.x;
  r1.x = exp2(r1.x);
  r1.x = saturate(BloomTintAndScreenBlendThreshold.w * r1.x);
  r1.yzw = FilterColor1Texture.Sample(FilterColor1TextureSampler_s, v0.zw).xyz;
  r2.xyzw = BloomTintAndScreenBlendThreshold.zzxy * r1.wwyz;
  r2.xyzw = float4(4,4,4,4) * r2.xyzw;
  r0.xyzw = r2.xyzw * r1.x + r0.xyzw;
  r1.xyzw = ImageAdjustments2.x + r0.yyzw;
  r0.xyzw = r0.xyzw / abs(r1.xyzw);
  r0.xyzw = saturate(ImageAdjustments2.y * r0.xyzw);
  r1.xyzw = float4(1,1,1,1) + -r0.yyzw;
  r1.xyzw = r1.xyzw * r1.xyzw;

  r2.x = SceneDepthTexture.SampleLevel(SceneDepthTextureSampler_s, v1.xy, 0).x;
  r2.x = min(0.999999523, r2.x);
  r2.x = r2.x * MinZ_MaxZRatio.z + -MinZ_MaxZRatio.w;
  r2.x = 1 / r2.x;
  r2.x = min(2500, r2.x);
  r2.x = ImageAdjustments1.w * r2.x;
  
  r1.xyzw = r1.xyzw * r2.x + float4(0.00390625,0.00390625,0.00390625,0.00390625);
  r2.xy = ImageAdjustments1.xy + v2.xy;
  r2.xy = float2(0.015625,0.015625) * r2.xy;
  r2.x = NoiseTexture.Sample(NoiseTextureSampler_s, r2.xy).x;
  r2.x = -0.5 + r2.x;

  r0.xyzw = saturate(r2.x * r1.xyzw + r0.xyzw);
  r1.xyw = float3(14.9998999,0.9375,0.05859375) * r0.xwz; // TODO: fix ugly lut sampling math. "LUT_SIZE" is 16.
  r0.x = floor(r1.x);
  r1.x = r0.x * 0.0625 + r1.w;
  r1.xyzw = float4(0.001953125,0.03125,0.064453125,0.03125) + r1.xyxy;
  r0.x = r0.y * 15 + -r0.x;
  r0.yzw = ColorGradingLUT.Sample(ColorGradingLUTSampler_s, r1.zw).xyz;
  r1.xyz = ColorGradingLUT.Sample(ColorGradingLUTSampler_s, r1.xy).xyz;

  r0.yzw = -r1.xyz + r0.yzw;
  r0.xyz = r0.xxx * r0.yzw + r1.xyz;
  o0.w = GetLuminance(r0.xyz); // Luma: fix BT.601 luminance
  o0.xyz = r0.xyz;
}