// Modified from Unreal Engine source code. Copyright Epic Games, Inc. All Rights Reserved.
// Licensed under the Unreal Engine EULA, not under the Luma license: see "Shaders/Unreal Engine/Unreal Engine EULA.md".
// The HDR code it calls is in "Includes/LumaHDR.hlsl", which isn't covered by the Unreal Engine EULA (see that file's license).

#include "Includes/Common.hlsl"
#include "../Includes/Reinhard.hlsl"
#include "Includes/LumaHDR.hlsl"

// Desktop UE 4.0-4.7 fullscreen tonemapper. Match the game shader's feature set
// and bindings before opting in via Luma's hash-based shader replacement.
// Select LUMA_UE_VERSION (400 through 407), the feature mask, LUT dimensions,
// and exposure source to match the original permutation before including this file.
// For example: Tonemap_UE4_Legacy_0x12345678.ps_5_0.hlsl

#ifndef LUMA_UE_VERSION
#define LUMA_UE_VERSION 407
#endif
#if LUMA_UE_VERSION < 400 || LUMA_UE_VERSION > 407
#error Unsupported legacy UE4 tonemapper version
#endif
#if LUMA_UE_VERSION < 403
// Early gamma-only permutations apply pow to the original RGBA sample.
#pragma warning(disable: 3571)
#endif

#define UE4_GAMMA_ONLY          0x0001
#define UE4_COLOR_MATRIX        0x0002
#define UE4_SHADOW_TINT         0x0004
#define UE4_CONTRAST            0x0008
#define UE4_GRAIN_JITTER        0x0010
#define UE4_GRAIN_INTENSITY     0x0020
#define UE4_GRAIN_QUANTIZATION  0x0040
#define UE4_BLOOM               0x0080
#define UE4_VIGNETTE            0x0200
#define UE4_COLORED_VIGNETTE    0x0400
#define UE4_FRINGE              0x2000
#define UE4_GRADING             0x4000

#ifndef UE4_TONEMAP_FEATURES
#define UE4_TONEMAP_FEATURES (UE4_CONTRAST | UE4_GRAIN_QUANTIZATION | UE4_BLOOM | UE4_GRADING)
#endif
#ifndef UE4_VOLUME_LUT
#define UE4_VOLUME_LUT 1
#endif
#ifndef UE4_VERTEX_EXPOSURE
#define UE4_VERTEX_EXPOSURE 1
#endif
#define UE4_HAS(feature) ((UE4_TONEMAP_FEATURES & UE4_##feature) != 0)

#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif

// UE 4.3 moved the dirt-mask uniform ahead of the post-process resources.
// Keep declaration order: FXC packs the active texture/sampler slots.
#if LUMA_UE_VERSION >= 403
Texture2D<float4> DirtMask;
SamplerState DirtSampler;
#endif
Texture2D<float4> SceneTexture;
SamplerState SceneSampler;
Texture2D<float4> BloomTexture;
SamplerState BloomSampler;
#if !UE4_VOLUME_LUT
Texture2D<float4> ColorGradingLUT;
SamplerState ColorGradingLUTSampler;
#endif
#if LUMA_UE_VERSION < 403
Texture2D<float4> DirtMask;
SamplerState DirtSampler;
#endif
#if UE4_VOLUME_LUT
Texture3D<float4> ColorGradingLUT;
SamplerState ColorGradingLUTSampler;
#define LUT_3D 1
#endif

// Needs to be included after "LUT_3D"
#include "../Includes/ColorGradingLUT.hlsl"

cbuffer TonemapParameters : register(b0)
{
   float2 InverseGamma          : packoffset(c18);
   float4 FilmRed               : packoffset(c19);
   float4 FilmGreen             : packoffset(c20);
   float4 FilmBlue              : packoffset(c21);
   float4 FilmBreakpoints       : packoffset(c22);
   float2 FilmShoulder          : packoffset(c23);
   float3 ShadowLuma            : packoffset(c24);
   float3 ShadowBase            : packoffset(c25);
   float3 ShadowStrength        : packoffset(c26);
   float4 SceneTint             : packoffset(c27); // w is unused in stock UE
   float3 BloomTint             : packoffset(c28);
#if LUMA_UE_VERSION < 403
   float4 DirtTintExposure      : packoffset(c29);
   float4 Vignette              : packoffset(c31);
   float3 GrainScaleBiasJitter  : packoffset(c33);
#else
   float4 Vignette              : packoffset(c30);
   float3 GrainScaleBiasJitter  : packoffset(c32);
#endif
};

#if LUMA_UE_VERSION >= 403
cbuffer BloomDirtParameters : register(b1)
{
   float4 DirtTintExposure;
};
#endif

// Follows the stock curve up to the pivot (the start of its shoulder), then continues along its linear section, and compresses that to the display peak.
// The engine builds the linear section to go through mid gray, and the shoulder to leave it at the same slope, so it's the tangent of the curve there, and both the value and the slope match at the pivot.
float3 ExtendShoulderHDR(float3 color, float3 tonemappedColor)
{
#if UE4_HAS(CONTRAST)
   const float slope = FilmBlue.w;
   const float offset = FilmGreen.w;
#else
   const float slope = 1.0;
   const float offset = 0.0;
#endif
   // The output is raised to "InverseGamma.y" when encoding, so the peak needs to be the one that lands on the display peak after that
   const float relativePeakWhite = pow(LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits, 1.0 / InverseGamma.y);
   // The stock curve is linear from mid gray up to here, so anything below is left untouched
   const float inputPivot = FilmBreakpoints.z;
   return LumaHDR::ExtendLinearShoulderHDR(color, tonemappedColor, slope, offset, inputPivot, relativePeakWhite, LumaSettings.GameSettings.HDRHighlightsSoftening);
}

// Note: mostly matches "LegacyFilmicToneMapLuma"
float3 Tonemap(float3 color)
{
   const float3 inputColor = color;
#if UE4_HAS(COLOR_MATRIX)
   color = mul(float3x3(FilmRed.rgb, FilmGreen.rgb, FilmBlue.rgb), color);
#elif !UE4_HAS(SHADOW_TINT)
   color *= FilmBlue.rgb;
#endif
#if UE4_HAS(SHADOW_TINT)
   const float3 tint = ShadowBase + ShadowStrength / (1.0 + dot(inputColor, ShadowLuma)); // The luma comes from the color before the matrix
   color = MultiplyExtendedGamutColor(color, tint, ENABLE_LUMA != 0, true, Rec709_Luminance);
#endif
#if ENABLE_LUMA && (UE4_HAS(COLOR_MATRIX) || UE4_HAS(SHADOW_TINT))
   color = CorrectNegativeLuminance(color, Rec709_Luminance); // Prevent valid negative colors from being clipped away, the matrix above could generate them
#elif UE4_HAS(COLOR_MATRIX)
   color = max(color, 0.0);
#endif

   float3 highlights = max(color, FilmBreakpoints.z);
   float3 shoulder = (highlights * FilmShoulder.x + FilmShoulder.y) / (highlights + FilmBreakpoints.w);
#if UE4_HAS(CONTRAST)
   float3 shadows = max(FilmBreakpoints.x - color, 0.0);
   float3 midtones = clamp(color, FilmBreakpoints.x, FilmBreakpoints.z);
   float3 toe = shadows * FilmRed.w / (shadows + FilmBreakpoints.y) + FilmGreen.w;
   float3 tonemappedColor = shoulder + midtones * FilmBlue.w + toe;
#else
   float3 tonemappedColor = shoulder + min(color, FilmBreakpoints.z);
#endif

#if ENABLE_LUMA
   // Extend the highlights in HDR, compressing to a dynamic peak
   tonemappedColor = ExtendShoulderHDR(color, tonemappedColor);
#endif
   return tonemappedColor;
}

float3 OutputEncode(float3 color)
{
#if ENABLE_LUMA
   color = pow(abs(color), InverseGamma.y) * Sign_Fast(color); // User brightness control (usually) (defaults to 1)
   return linear_to_sRGB_gamma(color, GCT_MIRROR);
#else
   color = pow(max(color, 0.0), InverseGamma.y);
   return linear_to_sRGB_gamma(color, GCT_NONE); // Some versions might have used slightly different approximations that introduced kinks or raised blacks, we always just apply the proper formula here, no point in replicating the bad ones
#endif

}

static const float LUTSize = 16.0;

// Shared with UE3
float3 ApplyColorGradingLUT(float3 InColor, float InLUTSize = LUTSize)
{
   static const float GradingGamma = 2.2;

#if ENABLE_LUMA

	float3 LUTInColor = gamma_to_linear(InColor, GCT_MIRROR, GradingGamma);
	// This path looks a lot better (smoother) if we have already tonemapped to a dynamic/high peak before, or if we didn't tonemap at all.
	// If we previously tonemapped to SDR, it'd almost turn to a NOP.
	float LUTInColorMax = max(max3(LUTInColor), MidGray); // Reinhard is neutral below mid gray, so colors below it aren't compressed
   float RelativePeakWhite = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
	// Make highlights less soft given that we already tonemapped
	float HighlightsHardness = 2.0;
	float LUTBrightnessRatio = Reinhard::ReinhardAdvanced(LUTInColorMax, MidGray, RelativePeakWhite, 1.0, HighlightsHardness).x / LUTInColorMax;
	LUTInColor *= LUTBrightnessRatio;

	LUTInColor = CorrectOutOfRangeColor(LUTInColor, true, true);
	LUTInColor = saturate(LUTInColor); // Prevent overflows
   float3 EncodedLUTInColor = linear_to_gamma(LUTInColor, GCT_NONE, GradingGamma);

#else

   float3 EncodedLUTInColor = saturate(InColor); // Prevent overflows

#endif

#if !ENABLE_LUMA

#if UE4_VOLUME_LUT
   return ColorGradingLUT.Sample(ColorGradingLUTSampler, (EncodedLUTInColor * (InLUTSize - 1.0) + 0.5) / InLUTSize).rgb;
#else
   const float blue = EncodedLUTInColor.b * (InLUTSize - 1.0);
   const float slice = min(floor(blue), InLUTSize - 2.0);
   const float2 uv = (EncodedLUTInColor.rg * (InLUTSize - 1.0) + 0.5 + float2(slice * InLUTSize, 0.0)) / float2(InLUTSize * InLUTSize, InLUTSize);
   // Sampler is always bilinear
   const float3 lower = ColorGradingLUT.Sample(ColorGradingLUTSampler, uv).rgb;
   const float3 upper = ColorGradingLUT.Sample(ColorGradingLUTSampler, uv + float2(1.0 / InLUTSize, 0.0)).rgb;
   float3 graded = lerp(lower, upper, blue - slice);
   return graded;
#endif

#else // ENABLE_LUMA

   // Some games actually used LUTs that are bigger that are bigger or smaller than what they are meant to be,
   // as they could be freely selected by artists, so read back the correct size to not clip the edges.
   // NOTE: this might affect shadow crush. For now we don't correct for it. Check out the BioShock 2 mod for the correction code.
#if UE4_VOLUME_LUT
   float3 LUTSize;
   ColorGradingLUT.GetDimensions(LUTSize.x, LUTSize.y, LUTSize.z);
#else
   float2 LUTSize;
   ColorGradingLUT.GetDimensions(LUTSize.x, LUTSize.y);
#endif
   InLUTSize = LUTSize.y;

   // Use tetrahedral interpolation due to the low size, we can't do anything about it as they are from assets
   static bool tetrahedralInterpolation = true; // Note: this can slightly raise blacks just due to the nature of its math (especially with 16x LUTs)
   float3 EncodedLUTOutColor = SampleLUT(ColorGradingLUT, ColorGradingLUTSampler, EncodedLUTInColor, (uint)InLUTSize, tetrahedralInterpolation).rgb;
   
	// If the LUT is inverted we can't extrapolate HDR back from it, otherwise a bright color would map to negative values and a deep shadow to extremely high values.
	// Some LUTs do multiple inversions (e.g. 0->1, 0.5->0, 1->1), so we need to check against grey too.
#if UE4_VOLUME_LUT
   float3 BlackGammaColor = ColorGradingLUT.Load(int4(0, 0, 0, 0)).rgb;
   float3 WhiteGammaColor = ColorGradingLUT.Load(int4((uint)InLUTSize - 1, (uint)InLUTSize - 1, (uint)InLUTSize - 1, 0)).rgb;
#else
   float3 BlackGammaColor = ColorGradingLUT.Load(int3(0, 0, 0)).rgb;
   float3 WhiteGammaColor = ColorGradingLUT.Load(int3((uint)(InLUTSize * InLUTSize) - 1, (uint)InLUTSize - 1, 0)).rgb;
#endif
	bool InvertedLUT = any(WhiteGammaColor <= BlackGammaColor);

	if (!InvertedLUT)
	{
      float3 GreyGammaColor = SampleLUT(ColorGradingLUT, ColorGradingLUTSampler, 0.5, (uint)InLUTSize, tetrahedralInterpolation).rgb;
      // If mid grey falls between 0-0.25 or 0.75-1, consider the LUT as flattened and gradually restore less of our HDR ratio. This preserves fades to white/black without weird edges
      static float FlattenedLUTThreshold = 0.25;
      float3 FlattenedLUTAmount = saturate((abs(GreyGammaColor - 0.5) - FlattenedLUTThreshold) * (1.0 / FlattenedLUTThreshold));

	   float3 LUTOutColor = gamma_to_linear(EncodedLUTOutColor, GCT_MIRROR, GradingGamma);

      // Carry the LUT look over to the HDR color (in SDR, only the raised blacks change)
		float3 LUTTargetColor = LumaSettings.DisplayMode == 1 ? gamma_to_linear(InColor, GCT_MIRROR, GradingGamma) : LUTInColor;
		float3 LUTOutBlackColor = gamma_to_linear(BlackGammaColor, GCT_MIRROR, GradingGamma);
      float RaisedBlacksReduction = LumaSettings.GameSettings.RaisedBlacksReduction * (1 - max3(FlattenedLUTAmount));
		LUTOutColor = LumaHDR::F3(LUTTargetColor, LUTInColor, LUTOutColor, LUTOutBlackColor, RaisedBlacksReduction);
		EncodedLUTOutColor = linear_to_gamma(LUTOutColor, GCT_MIRROR, GradingGamma);
	}
	
   return EncodedLUTOutColor;
#endif // !ENABLE_LUMA
}

float4 main(float4 uvAndScreen : TEXCOORD0, float3 exposureAndVignette : TEXCOORD1,
            float4 grainUV : TEXCOORD2
#if LUMA_UE_VERSION >= 403
            , float4 fringeUV : TEXCOORD3
#endif
            ) : SV_Target0
{
   float2 uv = uvAndScreen.xy;
   float2 sceneUV = uv;
#if UE4_HAS(GRAIN_JITTER) || UE4_HAS(GRAIN_INTENSITY) || UE4_HAS(GRAIN_QUANTIZATION)
   float noise = frac(493013.0 * sin(grainUV.z + 543.31 * grainUV.w));
#endif
#if LUMA_UE_VERSION >= 403 && UE4_HAS(GRAIN_JITTER)
   sceneUV += (grainUV.xy - uv) * ((1.0 - noise * noise) * GrainScaleBiasJitter.z);
#endif

   float4 sceneSample = SceneTexture.Sample(SceneSampler, sceneUV);
   float3 sceneColor = sceneSample.rgb;

#if LUMA_UE_VERSION >= 403 && UE4_HAS(FRINGE) // TODO: fix UW scaling // TODO: rename all defines etc
   float2 jitter = sceneUV - uv;
   sceneColor.g = SceneTexture.Sample(SceneSampler, fringeUV.xy + jitter).g;
   sceneColor.b = SceneTexture.Sample(SceneSampler, fringeUV.zw + jitter).b;
#endif // FRINGE

#if UE4_HAS(GAMMA_ONLY) // Likely never used by games

#if ENABLE_LUMA
   return PrepareOutputForStorage(float4(pow(abs(sceneColor), InverseGamma.x) * sign(abs(sceneColor)), 0.0));
#else
   return PrepareOutputForStorage(float4(pow(max(sceneColor, 0.0), InverseGamma.x), 0.0)); // Versions before 4.3 might have outputted the scene sample alpha instead of 0 but we likely don't need to replicate that
#endif

#else // !GAMMA_ONLY

#if LUMA_UE_VERSION < 403 && UE4_HAS(GRAIN_JITTER)
   // Early versions blend two filtered colors instead of jittering the sample UV.
   float3 grainColor = SceneTexture.Sample(SceneSampler, grainUV.xy).rgb;
   sceneColor = lerp(sceneColor, grainColor, (1.0 - noise * noise) * GrainScaleBiasJitter.z);
#endif // GRAIN_JITTER
   
   // Tint
   sceneColor *= SceneTint.rgb;

#if UE4_HAS(BLOOM)
   float2 dirtUV = uvAndScreen.zw * float2(0.5, -0.5) + 0.5;
   float3 dirt = DirtMask.Sample(DirtSampler, dirtUV).rgb * DirtTintExposure.rgb;
   float3 bloomColor = BloomTexture.Sample(BloomSampler, uv).rgb * (BloomTint + dirt);
#if ENABLE_HIGHLIGHTS_SOFTENING
   {
      // Exposure is applied after the bloom (see below), and SDR white only means something after it
#if UE4_VERTEX_EXPOSURE
      float exposure = exposureAndVignette.x;
#else
      float exposure = DirtTintExposure.w;
#endif
#if GAME_ETHAN_CARTER_REDUX
      exposure *= SceneTint.w;
#endif
      if (exposure > 0.0)
         sceneColor = LumaHDR::SoftenHighlights(sceneColor * exposure) / exposure;
   }
#endif // ENABLE_HIGHLIGHTS_SOFTENING
   sceneColor += bloomColor;
#endif // BLOOM

#if GAME_ETHAN_CARTER_REDUX
   // The game scales the scene and bloom by the otherwise unused tint w
   sceneColor *= SceneTint.w;
#endif

   // Exposure
#if UE4_VERTEX_EXPOSURE
   sceneColor *= exposureAndVignette.x;
#else
   sceneColor *= DirtTintExposure.w;
#endif

#if UE4_HAS(VIGNETTE)
#if GAME_ETHAN_CARTER_REDUX
   // UE 4.8's natural (cos^4) vignette, where the intensity scales the position
   float2 vignettePos = exposureAndVignette.yz * Vignette.a;
   float vignetteWeight = sqr(rcp(dot(vignettePos, vignettePos) + 1.0));
#else
   float2 vignetteUV = exposureAndVignette.yz / 1.3;
   float vignetteMask = saturate(1.0 - dot(vignetteUV, vignetteUV));
   float vignetteWeight = lerp(1.0, vignetteMask * vignetteMask, Vignette.a);
#endif
#if UE4_HAS(COLORED_VIGNETTE)
   sceneColor = lerp(Vignette.rgb, sceneColor, vignetteWeight);
#else
   sceneColor *= vignetteWeight;
#endif // COLORED_VIGNETTE
#endif // VIGNETTE

#if UE4_HAS(GRAIN_INTENSITY)
   sceneColor *= noise * GrainScaleBiasJitter.x + GrainScaleBiasJitter.y;
#endif // GRAIN_INTENSITY

   float3 tonemappedColor = Tonemap(sceneColor);

   float3 tonemappedEncodedColor = OutputEncode(tonemappedColor);

// Before UE 4.5, every non-gamma-only desktop permutation applies grading.
   float3 tonemappedGradedEncodedColor = tonemappedEncodedColor;
#if LUMA_UE_VERSION < 405 || UE4_HAS(GRADING)
   tonemappedGradedEncodedColor = ApplyColorGradingLUT(tonemappedEncodedColor);
#endif // GRADING
   
   // Luma: moved it after the grading LUT given that it'd make no sense to do it before
#if ENABLE_LUMA
   float luminance = linear_to_gamma1(GetLuminance(gamma_to_linear(tonemappedGradedEncodedColor, GCT_MIRROR)), GCT_POSITIVE); // Fixed BT.601 luma to BT.709 luminance
#else
   float luminance = dot(tonemappedGradedEncodedColor, float3(0.299, 0.587, 0.114)); // Might be used for FXAA or post process effects?
#endif

#if UE4_HAS(GRAIN_QUANTIZATION)
   // Luma: this was originally before the grading LUT, but it'd make no sense
#if ENABLE_LUMA
   // 10 bit dither
   // Don't allow it to go over the min/max range it already had or it'd generate invalid luminance colors, or brightnesses beyond peak
   const float relativePeakWhite = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
   tonemappedGradedEncodedColor = clamp(tonemappedGradedEncodedColor + (noise * (1.0 / 1023.0)), min(tonemappedGradedEncodedColor, 0.0), pow(relativePeakWhite, 1.0 / 2.2));
#else
   // 8 bit dither
   tonemappedGradedEncodedColor += (noise - 0.5) / 256.0;
#endif
#endif // GRAIN_QUANTIZATION

   return PrepareOutputForStorage(float4(tonemappedGradedEncodedColor, luminance));
   
#endif // GAMMA_ONLY
}
