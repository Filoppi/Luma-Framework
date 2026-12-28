#include "Includes/Common.hlsl"
#include "Includes/Tonemap.hlsl"

cbuffer _Globals : register(b0)
{
  float ImageSpace_hlsl_ToneMapPixelShader011_4bits : packoffset(c0) = {0};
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
  float brightness : packoffset(c12.w);
  float exposure : packoffset(c13) = {0};
  float deltaExposure : packoffset(c13.y) = {0};
  float4 ColorFill : packoffset(c14);
}

SamplerState s_framebuffer_s : register(s0);
SamplerState s_bloom_s : register(s1);
Texture2D<float4> s_framebuffer : register(t0);
Texture2D<float4> s_bloom : register(t1);

void main(
  float4 v0 : SV_Position0,
  float2 v1 : TEXCOORD0,
  float2 w1 : TEXCOORD1,
  out float4 outColor : SV_Target0)
{
  const bool forceVanillaSDR = LumaSettings.DisplayMode == 1 && ShouldForceSDR(v1.xy);
  float3 bloomColor = s_bloom.Sample(s_bloom_s, w1.xy).rgb;
  float4 sceneColor = s_framebuffer.Sample(s_framebuffer_s, v1.xy).rgba;
  bloomColor *= bloomAlpha * LumaSettings.GameSettings.BloomIntensity; // Scale down (or up) the bloom intensity
  sceneColor.rgb += bloomColor; // Bloom is 100% additive here
   // Exposure (usually 0.125 e.g.) and user brightness offset:
  sceneColor.rgb *= sceneBias;
#if !ENABLE_LUMA
  sceneColor.rgb += brightness; // Luma: removed saturate
#endif

  if (forceVanillaSDR)
    sceneColor.rgb = saturate(sceneColor.rgb);

  float gamma = 1.0 / 2.2;
#if FIX_BLOOM_BLUR
  // Compensate for the crushed blacks in case we lowered the bloom intensity in the shadow, which helped with visibility
  gamma = 1.0 / 2.4;
#endif
#if ENABLE_LUMA // Luma: shift the brightness to act as gamma, even if it's still bad, it defaults to neutral (0) on first boot (the menu doesn't have a reset though!).
  gamma -= brightness * 5;
#endif

  // Anticipate tonemapping before FXAA and some other post process effects if FXAA isn't enabled
  if (!LumaSettings.GameSettings.FXAAActive)
  {
    sceneColor.rgb = BioShockTonemap(sceneColor.rgb, forceVanillaSDR, false, gamma / (1.0 / 2.2)); // Acknowledge custom gamma in peak calculations
  }

  outColor = float4(pow(abs(sceneColor.rgb), gamma) * Sign_Fast(sceneColor.rgb), sceneColor.a); // Linear to gamma (the game used 2.2)

  outColor.rgb = ApplyFP16StoreRoundingCorrection(outColor.rgb);
}