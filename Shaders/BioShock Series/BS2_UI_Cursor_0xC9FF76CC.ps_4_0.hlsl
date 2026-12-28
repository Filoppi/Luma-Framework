#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float Canvas_hlsl_PSMain00000000000000000000000000000003_2bits : packoffset(c0) = {0};
  float4 fogColor : packoffset(c1);
  float3 fogTransform : packoffset(c2);
  float2 fogLuminance : packoffset(c3);
  row_major float3x4 screenDataToCamera : packoffset(c4);
  float globalScale : packoffset(c7);
  float sceneDepthAlphaMask : packoffset(c7.y);
  float globalOpacity : packoffset(c7.z);
  float distortionBufferScale : packoffset(c7.w);
  float3 wToZScaleAndBias : packoffset(c8);
  float4 screenTransform[2] : packoffset(c9);
  row_major float4x4 worldViewProj : packoffset(c11);
  float3 localEyePos : packoffset(c15);
  float4 vertexClipPlane : packoffset(c16);
  float4 globalColor : packoffset(c17);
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