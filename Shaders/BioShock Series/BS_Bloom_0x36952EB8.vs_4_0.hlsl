#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float ImageSpace_hlsl_BlurVertexShader03_2bits : packoffset(c0) = {0};
  float4 fogColor : packoffset(c1);
  float3 fogTransform : packoffset(c2);
  float4x3 screenDataToCamera : packoffset(c3);
  float globalScale : packoffset(c6);
  float sceneDepthAlphaMask : packoffset(c6.y);
  float globalOpacity : packoffset(c6.z);
  float distortionBufferScale : packoffset(c6.w);
  float2 wToZScaleAndBias : packoffset(c7);
  float4 screenTransform[2] : packoffset(c8);
  float4 textureToPixel : packoffset(c10);
  float4 pixelToTexture : packoffset(c11);
  float maxScale : packoffset(c12) = {0};
  float bloomAlpha : packoffset(c12.y) = {0};
  float sceneBias : packoffset(c12.z) = {1};
  float brightness : packoffset(c12.w) = {1};
  float exposure : packoffset(c13) = {0};
  float deltaExposure : packoffset(c13.y) = {0};
  float4 SampleOffsets[2] : packoffset(c14);
  float4 SampleWeights[3] : packoffset(c16);
  float4 PWLConstants : packoffset(c19);
  float PWLThreshold : packoffset(c20);
  float ShadowEdgeDetectThreshold : packoffset(c20.y);
  float4 ColorFill : packoffset(c21);
}

void main(
  float4 v0 : POSITION0,
  float2 v1 : TEXCOORD0,
  float2 v2 : TEXCOORD1,
  out float4 o0 : TEXCOORD0,
  out float4 o1 : TEXCOORD1,
  out float4 o2 : SV_Position0)
{
  o0.xyzw = SampleOffsets[0].xyzw * LumaSettings.GameSettings.BloomRadius + v1.xyyx;
  o1.xyzw = SampleOffsets[1].xyzw * LumaSettings.GameSettings.BloomRadius + v1.xyyx;
  o2.xyzw = v0.xyzw;
}