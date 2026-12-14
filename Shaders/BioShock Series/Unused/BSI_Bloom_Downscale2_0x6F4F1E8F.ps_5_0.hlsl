// ---- Created with 3Dmigoto v1.3.16 on Sun Dec 13 07:15:55 2026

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
  float2 BloomScaleAndThreshold : packoffset(c7.z);
  float4 PackedParameters : packoffset(c8);
  float4 PackedParameters2 : packoffset(c9);
  float4 MinMaxBlurClamp : packoffset(c10);
  float4x4 CameraDelta : packoffset(c11);
  float4 MotionBlurSettings : packoffset(c15);
}

SamplerState SmallSceneColorTexture_s : register(s0);
Texture2D<float4> SmallSceneColorTexture : register(t0);


// 3Dmigoto declarations
#define cmp -


void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD1,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1,
  out float4 o2 : SV_Target2)
{
  float4 r0,r1,r2,r3,r4;
  uint4 bitmask, uiDest;
  float4 fDest;

  o0.w = 0;
  r0.xyzw = SmallSceneColorTexture.Sample(SmallSceneColorTexture_s, v0.xy).xyzw;
  r0.xyzw = max(float4(0,0,0,0), r0.xyzw);
  r1.xyzw = SmallSceneColorTexture.Sample(SmallSceneColorTexture_s, v0.wz).xyzw;
  r1.xyzw = max(float4(0,0,0,0), r1.xyzw);
  r2.xyz = r1.xyz + r0.xyz;
  r3.xyzw = SmallSceneColorTexture.Sample(SmallSceneColorTexture_s, v1.xy).xyzw;
  r3.xyzw = max(float4(0,0,0,0), r3.xyzw);
  r2.xyz = r3.xyz + r2.xyz;
  r4.xyzw = SmallSceneColorTexture.Sample(SmallSceneColorTexture_s, v1.wz).xyzw;
  r4.xyzw = max(float4(0,0,0,0), r4.xyzw);
  r2.xyz = r4.xyz + r2.xyz;
  o0.xyz = float3(0.25,0.25,0.25) * r2.xyz;
  r2.x = max(r1.y, r1.z);
  r2.x = max(r2.x, r1.x);
  r2.x = -BloomScaleAndThreshold.y + r2.x;
  r2.x = saturate(0.5 * r2.x);
  r1.xyz = r2.xxx * r1.xyz;
  r1.w = DownsampledDepthScale.x * r1.w;
  r2.x = max(r0.y, r0.z);
  r2.x = max(r2.x, r0.x);
  r2.x = -BloomScaleAndThreshold.y + r2.x;
  r2.x = saturate(0.5 * r2.x);
  r0.xyz = r0.xyz * r2.xxx + r1.xyz;
  r0.w = DownsampledDepthScale.x * r0.w;
  r0.w = min(100000, r0.w);
  r0.w = min(r0.w, r1.w);
  r1.x = max(r3.y, r3.z);
  r1.x = max(r3.x, r1.x);
  r1.x = -BloomScaleAndThreshold.y + r1.x;
  r1.x = saturate(0.5 * r1.x);
  r0.xyz = r3.xyz * r1.xxx + r0.xyz;
  r1.x = DownsampledDepthScale.x * r3.w;
  r0.w = min(r1.x, r0.w);
  r1.x = max(r4.y, r4.z);
  r1.x = max(r4.x, r1.x);
  r1.x = -BloomScaleAndThreshold.y + r1.x;
  r1.x = saturate(0.5 * r1.x);
  r0.xyz = r4.xyz * r1.xxx + r0.xyz;
  r1.x = DownsampledDepthScale.x * r4.w;
  r0.w = min(r1.x, r0.w);
  r1.xy = saturate(r0.ww * PackedParameters.zw + PackedParameters.xy);
  r1.xy = MinMaxBlurClamp.xy * r1.xy;
  r0.w = r1.x + r1.y;
  r0.xyz = BloomScaleAndThreshold.xxx * r0.xyz;
  o1.xyz = float3(0.25,0.25,0.25) * r0.xyz;
  o1.w = 0;
  r0.x = log2(abs(r0.w));
  r0.y = cmp(abs(r0.w) < 9.99999997e-007);
  r0.x = PackedParameters2.x * r0.x;
  r0.x = exp2(r0.x);
  o2.z = r0.y ? 0 : r0.x;
  o2.xyw = float3(0,0,0);
  return;
}