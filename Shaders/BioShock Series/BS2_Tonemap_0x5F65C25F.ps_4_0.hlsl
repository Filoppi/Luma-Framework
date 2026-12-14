#define LUT_3D 1

#include "Includes/Tonemap.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"

cbuffer _Globals : register(b0)
{
  float ImageSpace_hlsl_ToneMapPixelShader0000000000000000000000000000000b_4bits : packoffset(c0) = {0};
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
  float4 textureToPixel : packoffset(c11);
  float4 pixelToTexture : packoffset(c12);
  float maxScale : packoffset(c13) = {0};
  float bloomAlpha : packoffset(c13.y) = {0};
  float sceneBias : packoffset(c13.z) = {1};
  float brightness : packoffset(c13.w) = {1};
  float3 gammaSettings : packoffset(c14); // This seems to be 1 at all times, it's unused
  float exposure : packoffset(c14.w) = {0};
  float deltaExposure : packoffset(c15) = {0};
  float4 ColorFill : packoffset(c16);
  float2 LowResTextureDimensions : packoffset(c17);
  float2 DownsizeTextureDimensions : packoffset(c17.z);
}

SamplerState s_framebuffer_s : register(s0); // Point sampler
SamplerState s_bloom_s : register(s1); // Linear sampler
SamplerState s_toneMapTable_s : register(s2); // Linear sampler
Texture2D<float4> s_framebuffer : register(t0);
Texture2D<float4> s_bloom : register(t1);
Texture3D<float4> s_toneMapTable : register(t2); // LUT

void main(
  float4 v0 : SV_Position0,
  float2 v1 : TEXCOORD0,
  float2 w1 : TEXCOORD1,
  out float4 outColor : SV_Target0)
{
  bool forceVanillaSDR = LumaSettings.DisplayMode == 1 && ShouldForceSDR(v1.xy);
  
  float4 sceneColor = s_framebuffer.Sample(s_framebuffer_s, v1.xy).xyzw;
  float4 bloomColor = s_bloom.Sample(s_bloom_s, w1.xy).xyzw;
  sceneColor.xyz += bloomColor.xyz * bloomAlpha * LumaSettings.GameSettings.BloomIntensity;
  
  outColor.w = saturate(sceneColor.w); // Keep the saturate on alpha, it's probably pointless anyway
  sceneColor.xyz *= sceneBias; // Exposure // Luma: removed a saturate from here
#if !ENABLE_LUMA
  sceneColor.xyz += brightness;
#endif

  float gamma = 1.0 / 2.2;
#if FIX_BLOOM_BLUR
  // Compensate for the crushed blacks in case we lowered the bloom intensity in the shadow, which helped with visibility
  gamma = 1.0 / 2.3; // BioShock 1 used 2.4, here we use 2.3 as the bloom is already weaker near black so it didn't raise blacks as much
#endif
#if ENABLE_LUMA
  // Adjust the exponent instead of raising the black level.
  gamma -= brightness * 5.0;
#endif
  // The image is encoded with "gamma" and displayed with 2.2, so display mapping acknowledges the custom gamma in its peak calculations
  const float displayGamma = gamma / (1.0 / 2.2);
  bool displayMapped = false;

#if LUT_SAMPLING_ERROR_EMULATION_MODE // Do this even if "ENABLE_COLOR_GRADING" is false given the neutral LUT always applied with the error
  // Vanilla LUT sampling already applies the half-texel error, so ignore the correction here.
  if (!ENABLE_COLOR_GRADING || (TONEMAP_TYPE != 0 && !forceVanillaSDR))
  {
    // The vanilla LUT was sampled with the gamma 2.2 color as coordinates
    uint3 lutSize;
    s_toneMapTable.GetDimensions(lutSize.x, lutSize.y, lutSize.z);
    sceneColor.rgb = EmulateLUTHalfTexelError(sceneColor.rgb, lutSize, true, 2.2);
  }
#endif // LUT_SAMPLING_ERROR_EMULATION_MODE

  // Tonemap and grade
  {
    // Map the color to the display before grading (as opposed to after it), so the LUT grades colors as they will be displayed,
    // and highlights keep the hue grading gives them (tonemapping by channel after grading would shift them).
    sceneColor.rgb = BioShockTonemap(sceneColor.rgb, forceVanillaSDR, false, displayGamma, true, false); // Note: ideally we'd apply "displayGamma" after LUT but whatever!!!
    displayMapped = true;
#if TONEMAP_TYPE == 0
    forceVanillaSDR = true;
#endif

#if ENABLE_COLOR_GRADING
    if (forceVanillaSDR)
    {
      sceneColor.xyz = pow(sceneColor.xyz, 1.0 / 2.2); // Linear to gamma
      outColor.xyz = s_toneMapTable.Sample(s_toneMapTable_s, sceneColor.xyz).xyz; // Broken sampling math, here we have not corrected this, it clips!
      outColor.xyz = pow(outColor.xyz, 2.2); // Gamma to linear
    }
    else if (LumaSettings.DisplayMode == 1) // HDR LUT Extrapolation (most LUTs seem to be neutral in this game)
    {
      // Grade an SDR version of the (display mapped) color, compressed by its max channel (keeping its hue) to the LUT's white,
      // then re-apply the LUT's change on the color in linear space, per channel from the LUT's black output.
      // As the SDR color is proportional to the HDR one, highlights keep the hue the LUT gives to the SDR color, only their brightness is extended.
      const float relativePeak = max(LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits, 1.0);
      const float colorPeak = pow(relativePeak, 1.0 / displayGamma); // The peak in the color's space
      // Where the SDR version of the color, graded through the LUT, starts being compressed (by max channel) to fit in it
      static const float GradingSDRShoulderStart = 0.5;
      const float colorMax = max(max3(sceneColor.rgb), GradingSDRShoulderStart);
      // A harder shoulder keeps the SDR color closer to the original one below the peak (at a peak of 1, the SDR range is left untouched)
      const float sdrRatio = Reinhard::ReinhardAdvanced(colorMax, GradingSDRShoulderStart, colorPeak, 1.0, 2.0).x / colorMax; // Note: the color max might actually be beyond "colorPeak" as we might have graded in BT.2020 for HDR output, however it's fine here, it will just clip it.
      const float3 sdr = saturate(CorrectOutOfRangeColor(sceneColor.rgb * sdrRatio, true, false)); // Desaturate negative channels back into the gamut

      uint3 lutSize;
      s_toneMapTable.GetDimensions(lutSize.x, lutSize.y, lutSize.z);
      const float3 black = s_toneMapTable.Load(int4(0, 0, 0, 0)).rgb;
#if 0 // Note: this is likely useless in BS2 as there's no inverted LUTs, but we never know.
      const float3 gray = SampleLUT(s_toneMapTable, s_toneMapTable_s, 0.5, lutSize, true);
      const float3 white = s_toneMapTable.Load(int4(lutSize - 1, 0)).rgb;
      // Inverted or flattened LUTs can't be extrapolated (e.g. a bright color would map to a negative one), so they clip like in vanilla.
      if (any(white <= gray) || any(gray <= black))
      {
        outColor.rgb = gamma_to_linear(SampleLUT(s_toneMapTable, s_toneMapTable_s, linear_to_gamma(saturate(sceneColor.rgb), GCT_NONE, 2.2), lutSize, true), GCT_NONE, 2.2);
      }
      else
#endif
      {
        const float3 gradedSDR = gamma_to_linear(SampleLUT(s_toneMapTable, s_toneMapTable_s, linear_to_gamma(sdr, GCT_NONE, 2.2), lutSize, true), GCT_NONE, 2.2);
        const float3 gradedBlack = gamma_to_linear(black, GCT_NONE, 2.2);
        const float raisedBlacksReduction = 0.0; // 0 to 1, 0 matches vanilla. We didn't change this as it's likely unnecessary in BS2 (until proven otherwise)
        outColor.rgb = RestorePostProcessFromBlack(sceneColor.rgb, sdr, gradedSDR, gradedBlack, raisedBlacksReduction);
#if TONEMAP_TYPE == 1
        outColor.rgb = CompressToPeakByMaxChannel(outColor.rgb, relativePeak, 1.0, displayGamma);
#endif
      }
    }
    else
    {
      sceneColor.rgb = CorrectOutOfRangeColor(sceneColor.rgb, true, true); // Desaturate negative channels back into the gamut (there was potentially some BT.2020 in SDR too)

      uint3 lutSize;
      s_toneMapTable.GetDimensions(lutSize.x, lutSize.y, lutSize.z);
      outColor.rgb = gamma_to_linear(SampleLUT(s_toneMapTable, s_toneMapTable_s, linear_to_gamma(saturate(sceneColor.rgb), GCT_NONE, 2.2), lutSize, true), GCT_NONE, 2.2);
    }
#else // !ENABLE_COLOR_GRADING // Skip LUT
    // Nothing to do, game was already in linear
    outColor.rgb = sceneColor.xyz;
#endif // ENABLE_COLOR_GRADING
  }

  // Display map now if it wasn't done before grading, and scale for the UI
  bool applyUIScaling = !LumaSettings.GameSettings.FXAAActive; //Delay UI scaling to FXAA if we know it's running, it will be better as intermediary passes won't run at a lower quality
  outColor.rgb = BioShockTonemap(outColor.rgb, forceVanillaSDR, false, displayGamma, !displayMapped, applyUIScaling);

  outColor.xyz = pow(abs(outColor.xyz), gamma) * Sign_Fast(outColor.xyz); // Linear to gamma (the game used 2.2)

  outColor.rgb = ApplyFP16StoreRoundingCorrection(outColor.rgb);
}