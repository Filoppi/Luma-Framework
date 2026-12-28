#define FXAA_HLSL_5 1
#if 1 // Optional: force max quality (otherwise it falls back on the default)
#define FXAA_QUALITY__PRESET 39
#endif

#include "Includes/Common.hlsl"
#include "../Includes/FXAA.hlsl"

#ifndef ENABLE_FXAA
#define ENABLE_FXAA 1
#endif

cbuffer _Globals : register(b0)
{
  float2 fxaaQualityRcpFrame : packoffset(c0);
  float4 fxaaConstDir : packoffset(c1) = {1,-1,0.25,-0.25};
  float4 fxaaConsoleRcpFrameOpt : packoffset(c2);
  float4 fxaaConsoleRcpFrameOpt2 : packoffset(c3);
  float4 fxaaConsole360RcpFrameOpt2 : packoffset(c4);
  float fxaaQualitySubpix : packoffset(c5);
  float fxaaQualityEdgeThreshold : packoffset(c5.y);
  float fxaaQualityEdgeThresholdMin : packoffset(c5.z);
  float fxaaConsoleEdgeSharpness : packoffset(c5.w);
  float fxaaConsoleEdgeThreshold : packoffset(c6);
  float fxaaConsoleEdgeThresholdMin : packoffset(c6.y);
  float4 fxaaConsole360ConstDir : packoffset(c7);
}

SamplerState SceneColorTextureSampler_s : register(s0);
Texture2D<float4> SceneColorTexture : register(t0);

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD1,
  out float4 o0 : SV_Target0)
{
  float2 uv = v1.xy;

#if ENABLE_FXAA
  FxaaTex tex;
  tex.tex = SceneColorTexture; // We store the perceptually encoded luminance in the alpha channel!
  tex.smpl = SceneColorTextureSampler_s;
  FxaaFloat2 fxaaQualityRcpFrame = LumaSettings.SwapchainInvSize;
  FxaaFloat fxaaQualitySubpix = FxaaFloat(0.75);
#if FXAA_QUALITY__PRESET >= 39
  FxaaFloat fxaaQualityEdgeThreshold = FxaaFloat(0.125); // Increase default quality
  FxaaFloat fxaaQualityEdgeThresholdMin = FxaaFloat(0.0312); // Increase default quality
#else
  FxaaFloat fxaaQualityEdgeThreshold = FxaaFloat(0.166);
  FxaaFloat fxaaQualityEdgeThresholdMin = FxaaFloat(0.0833);
#endif

  // The 0 params are console exclusive
  o0.xyz = FxaaPixelShader(
    uv,
    0.0,
    tex,
    tex,
    tex,
    fxaaQualityRcpFrame,
    0.0,
    0.0,
    0.0,
    fxaaQualitySubpix,
    fxaaQualityEdgeThreshold,
    fxaaQualityEdgeThresholdMin).rgb;
#else
  o0.xyz = SceneColorTexture.Sample(SceneColorTextureSampler_s, uv).rgb;
#endif
  o0.w = 1;
}