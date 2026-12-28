#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float Canvas_hlsl_PSMain03_2bits : packoffset(c0) = {0};
  float4 fogColor : packoffset(c1);
  float3 fogTransform : packoffset(c2);
  float4x3 screenDataToCamera : packoffset(c3);
  float globalScale : packoffset(c6);
  float sceneDepthAlphaMask : packoffset(c6.y);
  float globalOpacity : packoffset(c6.z);
  float distortionBufferScale : packoffset(c6.w);
  float2 wToZScaleAndBias : packoffset(c7);
  float4 screenTransform[2] : packoffset(c8);
  float4x4 worldViewProj : packoffset(c10);
  float3 localEyePos : packoffset(c14);
  float4 vertexClipPlane : packoffset(c15);
  float4 globalColor : packoffset(c16);
}

SamplerState mtbSampleSlot1_s : register(s0);
Texture2D<float4> mtbSampleSlot1 : register(t0);

// Luma: unchanged
void main(
  float4 v0 : TEXCOORD6,
  float4 v1 : TEXCOORD7,
  float2 v2 : TEXCOORD0,
  float4 v3 : COLOR0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  r0.x = globalOpacity * v1.w;
  r1.xyzw = mtbSampleSlot1.Sample(mtbSampleSlot1_s, v2.xy).xyzw;
  r1.xyzw = v3.xyzw * r1.xyzw;
  o0.w = r1.w * r0.x;
  o0.xyz = globalScale * r1.xyz; // Note: scale here if we wanted to make the cursor more visible in HDR
}