#ifndef LUMA_UE_VERSION
#define LUMA_UE_VERSION 300
#endif
#ifndef UE3_TONEMAP_MODE
#define UE3_TONEMAP_MODE 1
#endif
#ifndef UE3_NOISE
#define UE3_NOISE 0
#endif
#ifndef UE3_TRANSLUCENCY
#define UE3_TRANSLUCENCY 0
#endif

#if GAME_SHADOWS_OF_THE_DAMNED || GAME_BULLETSTORM // Its older tonemapper has no grain nor translucency, both are done before tonemap, but their permutations might be registered anyway so we need to handle it
#undef UE3_NOISE
#define UE3_NOISE 0
#undef UE3_TRANSLUCENCY
#define UE3_TRANSLUCENCY 0
#endif

// Luma defines:
#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif
#ifndef ENABLE_BLOOM
#define ENABLE_BLOOM 1
#endif
#ifndef ENABLE_COLOR_GRADING
#define ENABLE_COLOR_GRADING 1
#endif

#include "Includes/Common.hlsl"
#if GAME_SHADOWS_OF_THE_DAMNED
// The baked mid-gray pivot folds FLT_MAX - 0.18; rounding to FLT_MAX is intentional.
#pragma warning(disable : 4122)
#endif
#include "../Includes/Reinhard.hlsl"
#include "Includes/LumaHDR.hlsl"
#if ENABLE_LUMA
#include "../Includes/ColorGradingLUT.hlsl"
#endif

#if GAME_BULLETSTORM
Texture2D<float4> Scene : register(t0);
Texture2D<float4> OutlineMask : register(t1);
Texture2D<float4> OutlineColor : register(t2);
Texture2D<float4> Bloom : register(t3);
Texture2D<float4> Dirt : register(t4);
Texture2D<float4> ColorGradingLUT : register(t5);
Texture2D<float4> HalfResEffects : register(t6);
SamplerState SceneSampler : register(s0);
SamplerState OutlineMaskSampler : register(s1);
SamplerState OutlineColorSampler : register(s2);
SamplerState BloomSampler : register(s3);
SamplerState DirtSampler : register(s4);
SamplerState ColorGradingLUTSampler : register(s5);
SamplerState HalfResSampler : register(s6);

cbuffer UberParameters : register(b0)
{
   float4 BloomTintAndThreshold : packoffset(c50);
   float Exposure : packoffset(c53.y);
   float4 HalfResBounds : packoffset(c54);
   float3 DirtMaskColorAndIntensity : packoffset(c56);
   float OutlineEnabled : packoffset(c57.z);
   float VignetteStrength : packoffset(c57.w);
};
#else

// Common defaults
#if GAME_GET_EVEN
Texture2D<float> SceneDepth : register(t0);
Texture2D<float4> Scene : register(t1);
SamplerState SceneDepthSampler : register(s0);
SamplerState SceneSampler : register(s1);
#else // !GAME_GET_EVEN
Texture2D<float4> Scene : register(t0);
Texture2D<float4> HalfResEffects : register(t1);
SamplerState SceneSampler : register(s0);
SamplerState BloomSampler : register(s1);
#endif // GAME_GET_EVEN

#if GAME_SHADOWS_OF_THE_DAMNED

Texture2D<float4> ColorGradingLUT : register(t2);
SamplerState ColorGradingLUTSampler : register(s2);

#else // !GAME_SHADOWS_OF_THE_DAMNED

// HLSL register annotations need a single token, so look up the successor before joining the register kind and slot.
#define UE3_JOIN_IMPL(a, b) a##b
#define UE3_JOIN(a, b) UE3_JOIN_IMPL(a, b)
#define UE3_SLOT_AFTER_2 3
#define UE3_SLOT_AFTER_3 4
#define UE3_SLOT_AFTER_4 5
#define UE3_SLOT_AFTER_5 6
#define UE3_NEXT_SLOT(slot) UE3_JOIN(UE3_SLOT_AFTER_, slot)
#define UE3_ADVANCE_SLOT_0(slot) slot
#define UE3_ADVANCE_SLOT_1(slot) UE3_NEXT_SLOT(slot)
#define UE3_ADVANCE_SLOT(slot, used) UE3_JOIN(UE3_ADVANCE_SLOT_, used)(slot)
#define UE3_REGISTER(kind, slot) register(UE3_JOIN(kind, slot))

#define UE3_TRANSLUCENCY_TEXTURE_SLOT 2
#define UE3_BLOOM_TEXTURE_SLOT UE3_ADVANCE_SLOT(UE3_TRANSLUCENCY_TEXTURE_SLOT, UE3_TRANSLUCENCY)
#define UE3_NOISE_TEXTURE_SLOT UE3_NEXT_SLOT(UE3_BLOOM_TEXTURE_SLOT)
#if GAME_GET_EVEN
// Keep the noise binding reserved in Get Even's fixed layout.
#define UE3_LUT_TEXTURE_SLOT UE3_NEXT_SLOT(UE3_NOISE_TEXTURE_SLOT)
#else
#define UE3_LUT_TEXTURE_SLOT UE3_ADVANCE_SLOT(UE3_NOISE_TEXTURE_SLOT, UE3_NOISE)
#endif

#if UE3_TRANSLUCENCY
Texture2D<float4> Translucency : UE3_REGISTER(t, UE3_TRANSLUCENCY_TEXTURE_SLOT);
#endif
Texture2D<float4> Bloom : UE3_REGISTER(t, UE3_BLOOM_TEXTURE_SLOT);
#if UE3_NOISE
Texture2D<float4> Noise : UE3_REGISTER(t, UE3_NOISE_TEXTURE_SLOT);
#endif
Texture2D<float4> ColorGradingLUT : UE3_REGISTER(t, UE3_LUT_TEXTURE_SLOT);

#if GAME_GET_EVEN

// Get Even pairs each sampler with its texture slot.
#define UE3_HALF_RES_SLOT UE3_NEXT_SLOT(UE3_LUT_TEXTURE_SLOT)
Texture2D<float4> HalfResEffects : UE3_REGISTER(t, UE3_HALF_RES_SLOT);
#if UE3_TRANSLUCENCY
SamplerState TranslucencySampler : UE3_REGISTER(s, UE3_TRANSLUCENCY_TEXTURE_SLOT);
#endif
SamplerState BloomSampler : UE3_REGISTER(s, UE3_BLOOM_TEXTURE_SLOT);
#if UE3_NOISE
SamplerState NoiseSampler : UE3_REGISTER(s, UE3_NOISE_TEXTURE_SLOT);
#endif
SamplerState ColorGradingLUTSampler : UE3_REGISTER(s, UE3_LUT_TEXTURE_SLOT);
SamplerState HalfResSampler : UE3_REGISTER(s, UE3_HALF_RES_SLOT);

#else // !GAME_GET_EVEN

// Stock UE3 places the optional noise sampler before the optional translucency sampler.
#define UE3_NOISE_SAMPLER_SLOT 2
#define UE3_TRANSLUCENCY_SAMPLER_SLOT UE3_ADVANCE_SLOT(UE3_NOISE_SAMPLER_SLOT, UE3_NOISE)
#define UE3_LUT_SAMPLER_SLOT UE3_ADVANCE_SLOT(UE3_TRANSLUCENCY_SAMPLER_SLOT, UE3_TRANSLUCENCY)
#if UE3_NOISE
SamplerState NoiseSampler : UE3_REGISTER(s, UE3_NOISE_SAMPLER_SLOT);
#endif
#if UE3_TRANSLUCENCY
SamplerState TranslucencySampler : UE3_REGISTER(s, UE3_TRANSLUCENCY_SAMPLER_SLOT);
#endif
SamplerState ColorGradingLUTSampler : UE3_REGISTER(s, UE3_LUT_SAMPLER_SLOT);
SamplerState HalfResSampler : UE3_REGISTER(s, UE3_NEXT_SLOT(UE3_LUT_SAMPLER_SLOT));

#endif // GAME_GET_EVEN

#endif // GAME_SHADOWS_OF_THE_DAMNED

#if GAME_SHADOWS_OF_THE_DAMNED
cbuffer UberParameters : register(b0)
{
   float4 ScaleAndInverseGamma : packoffset(c4);
   float4 DepthOfFieldParameters : packoffset(c7);
   float4 BlurLimits : packoffset(c8);
};
cbuffer DepthParameters : register(b2)
{
   float4 DepthConversion : packoffset(c1);
};
static const float4 TonemapperParams1 = float4(0.187, 1.035, 0.0, 0.0);
static const float TonemapperParams2 = 0.0;
#elif GAME_GET_EVEN
cbuffer UberParameters : register(b0)
{
   float4 BloomTintAndThreshold : packoffset(c55);
   float4 GrainOffsetAndScale : packoffset(c56);
   float4 TonemapperParams1 : packoffset(c57);
   float TonemapperParams2 : packoffset(c58);
   float4 HalfResBounds : packoffset(c59);
};
cbuffer DepthParameters : register(b2)
{
   float2 DepthConversion : packoffset(c1.z);
};
#else
cbuffer UberParameters : register(b0)
{
   float4 BloomTintAndThreshold : packoffset(c47);
   float4 GrainOffsetAndScale : packoffset(c48);
   float4 TonemapperParams1 : packoffset(c49);
   float TonemapperParams2 : packoffset(c50);
   float4 HalfResBounds : packoffset(c51);
};

#endif
#endif // GAME_BULLETSTORM

static const float GradingGamma = 2.2;

// Peak in the grading domain, before any powers applied after the LUT.
float GetGammaAdjustedRelativePeak()
{
   const float relativePeak = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
#if GAME_SHADOWS_OF_THE_DAMNED
   // Mirror the user gamma adjustment as it adjusts peak
   const float outputGamma = 2.2 * ScaleAndInverseGamma.w * ScaleAndInverseGamma.w;
   return pow(relativePeak, rcp(outputGamma));
#endif
   // The generic UE3 interface bakes gamma into its SDR LUT, before HDR restoration.
   return relativePeak;
}

#if GAME_BULLETSTORM
// Somehow this game has a custom tonemapper
float3 TonemapAndEncode(float3 color, out float3 SDROutput)
{
   const float power = 0.564518631;
   const float decay = 0.98255378 / 1.7;
   color *= Exposure;
   const float3 x = clamp(color, 0.0, 1.7);
   SDROutput = pow(x, power) * (1.44580638 * exp2(-decay * x));
#if ENABLE_LUMA
   // The stock curve starts getting darker past 1.41. Extend its tangent where it first reaches 0.5 linear.
   const float inputPivot = 0.39390834;
   const float outputPivot = 0.5;
   const float slope = outputPivot * GradingGamma * (power / inputPivot - decay * log(2.0));
   return LumaHDR::ExtendLinearShoulderHDR(color, SDROutput, slope, outputPivot - inputPivot * slope, inputPivot, GetGammaAdjustedRelativePeak(), LumaSettings.GameSettings.HDRHighlightsSoftening, GradingGamma);
#else
   return SDROutput;
#endif
}
#else
// Follows the stock curve up to the pivot (the shoulder start output), then continues along its tangent in linear space, and compresses that to the display peak.
// Both the value and the slope match at the pivot.
float3 ExtendShoulderHDR(float3 color, float3 encodedShoulder)
{
   const float gamma = GradingGamma;
   const float relativePeakWhite = GetGammaAdjustedRelativePeak();
#if 1 // Matches vanilla up to highlights much more closely
   const float shoulderStart = 0.5;
#else
   const float shoulderStart = MidGray;
#endif
   const float encodedShoulderStart = pow(shoulderStart, 1.0 / gamma);
   const float a = TonemapperParams1.x;
   const float b = TonemapperParams1.y;
   // The stock shoulder is b*x/(x+a), in gamma space. It needs to reach the shoulder start to be joined there.
   if (a <= 0.0 || b <= encodedShoulderStart)
      return encodedShoulder;

   // The input that the stock shoulder maps to the shoulder start
   float inputPivot = a * encodedShoulderStart / (b - encodedShoulderStart);
#if UE3_TONEMAP_MODE == 2
   // The toe is blended in below this threshold, with the stock shoulder, so joining any earlier would add a step there
   inputPivot = max(inputPivot, TonemapperParams1.z);
#endif
   const float outputPivot = pow(b * inputPivot / (inputPivot + a), gamma);

   // Derivative of the linear output, (b*x/(x+a))^gamma, at the pivot.
   // It carries the contrast of the curve, so the tangent grows a lot faster than the stock highlights, and they'd end up overly bright without a softer shoulder.
   const float slope = outputPivot * gamma * a / (inputPivot * (inputPivot + a));
   return LumaHDR::ExtendLinearShoulderHDR(color, encodedShoulder, slope, outputPivot - inputPivot * slope, inputPivot, relativePeakWhite, LumaSettings.GameSettings.HDRHighlightsSoftening, gamma);
}

// Returns the HDR upgraded value in HDR
float3 TonemapAndEncode(float3 color, out float3 SDROutput)
{
#if ENABLE_LUMA
   color = max(color, 0.0); // Negative values would have been garbage (e.g. bloom negative colors etc, or NaNs), though vanilla UE left them in (there likely aren't any usually)
#endif

   // This is a cheap curve that approximates tonemapping and gamma at the same time
   // Some games, like "GAME_SHADOWS_OF_THE_DAMNED" don't have "abs" in there, but it'd make no difference.
   const float3 cheapTonemapEncodeSDR = color / abs(color + TonemapperParams1.x) * TonemapperParams1.y;
   float3 cheapTonemapEncode = cheapTonemapEncodeSDR;
#if ENABLE_LUMA
   // Extend the highlights in HDR, compressing to a dynamic peak
   cheapTonemapEncode = ExtendShoulderHDR(color, cheapTonemapEncode);
#endif

#if UE3_TONEMAP_MODE == 0

   // No tonemapper
   color = linear_to_gamma(color);
   SDROutput = color;
   return color;

#elif UE3_TONEMAP_MODE == 1

   SDROutput = cheapTonemapEncodeSDR;
   return cheapTonemapEncode;

#else // UE3_TONEMAP_MODE == 2

   float3 encodedToe = linear_to_gamma(color * TonemapperParams1.w, GCT_POSITIVE);
   float3 encodedShoulder = cheapTonemapEncode;
   float3 encodedToeSDR = encodedToe;
   float3 encodedShoulderSDR = cheapTonemapEncodeSDR;

   // Hard switch from the (linear) toe to the shoulder, at the input where the engine expects them to meet
   float3 shoulderWeight = saturate((color - TonemapperParams1.z) * 10000.0);
   // 0 = linear toe, 1 = shoulder curve only (same as mode 1)
   float toeInvWeight = TonemapperParams2.x;
#if ENABLE_LUMA
   // The two curves don't actually meet at the switch, the shoulder is already above the toe there (by as much as its scale is above 1), leaving a step in gradients.
   // They do cross a bit earlier, so move over to the shoulder from there.
   encodedToe = max(encodedToe, encodedShoulder);
   encodedToeSDR = max(encodedToeSDR, encodedShoulderSDR);
#endif
   SDROutput = lerp(lerp(encodedToeSDR, encodedShoulderSDR, shoulderWeight), encodedShoulderSDR, toeInvWeight);
   return lerp(lerp(encodedToe, encodedShoulder, shoulderWeight), encodedShoulder, toeInvWeight);

#endif
}
#endif // GAME_BULLETSTORM

// Every sampled value, including HDR probes, must use the same channel order.
float3 SwizzleLUTColor(float3 color)
{
#if GAME_SHADOWS_OF_THE_DAMNED
   return color.bgr;
#else
   return color;
#endif
}

static const float LUTSize = 16.0;

// Shared with Legacy UE4
float3 ApplyColorGradingLUT(float3 InColor, float InLUTSize = LUTSize)
{
#if ENABLE_LUMA

	float3 LUTInColor = gamma_to_linear(InColor, GCT_MIRROR, GradingGamma);
	// This path looks a lot better (smoother) if we have already tonemapped to a dynamic/high peak before, or if we didn't tonemap at all.
	// If we previously tonemapped to SDR, it'd almost turn to a NOP.
	float LUTInColorMax = max(max3(LUTInColor), MidGray); // Reinhard is neutral below mid gray, so colors below it aren't compressed
   float RelativePeakWhite = GetGammaAdjustedRelativePeak();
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

#if GAME_SHADOWS_OF_THE_DAMNED
   // Shadows of the Damned exclusive bug that accidentally slightly bloosted blue and broke gradients (the depth blue slice was not selected properly)
   const float blue = EncodedLUTInColor.b * InLUTSize;
   const float slice = floor(EncodedLUTInColor.b * (LUTSize - 1.0001));
#else
   // Luma: slightly improved vanilla code precision (in all cases)
   const float blue = EncodedLUTInColor.b * (InLUTSize - 1.0);
   const float slice = min(floor(blue), InLUTSize - 2.0);
#endif
   const float2 uv = (EncodedLUTInColor.rg * (InLUTSize - 1.0) + 0.5 + float2(slice * InLUTSize, 0.0)) / float2(InLUTSize * InLUTSize, InLUTSize);
   // Sampler is always bilinear
   const float3 lower = ColorGradingLUT.Sample(ColorGradingLUTSampler, uv).rgb;
   const float3 upper = ColorGradingLUT.Sample(ColorGradingLUTSampler, uv + float2(1.0 / InLUTSize, 0.0)).rgb;
   float3 EncodedLUTOutColor = lerp(lower, upper, blue - slice);
   EncodedLUTOutColor = SwizzleLUTColor(EncodedLUTOutColor);
   return EncodedLUTOutColor;

#else // ENABLE_LUMA

   // Some games actually used LUTs that are bigger that are bigger or smaller than what they are meant to be,
   // as they could be freely selected by artists, so read back the correct size to not clip the edges.
   // NOTE: this might affect shadow crush. For now we don't correct for it. Check out the BioShock 2 mod for the correction code.
   float2 LUTSize2D;
   ColorGradingLUT.GetDimensions(LUTSize2D.x, LUTSize2D.y);
   InLUTSize = LUTSize2D.y;
   

   // Use tetrahedral interpolation due to the low size, we can't do anything about it as they are from assets
   static bool tetrahedralInterpolation = true; // Note: this can slightly raise blacks just due to the nature of its math (especially with 16x LUTs)
   float3 EncodedLUTOutColor = SampleLUT(ColorGradingLUT, ColorGradingLUTSampler, EncodedLUTInColor, (uint)InLUTSize, tetrahedralInterpolation).rgb;
   EncodedLUTOutColor = SwizzleLUTColor(EncodedLUTOutColor);
   
	// If the LUT is inverted we can't extrapolate HDR back from it, otherwise a bright color would map to negative values and a deep shadow to extremely high values.
	// Some LUTs do multiple inversions (e.g. 0->1, 0.5->0, 1->1), so we need to check against grey too.
   float3 BlackGammaColor = ColorGradingLUT.Load(int3(0, 0, 0)).rgb;
   BlackGammaColor = SwizzleLUTColor(BlackGammaColor);
   float3 WhiteGammaColor = ColorGradingLUT.Load(int3((uint)(InLUTSize * InLUTSize) - 1, (uint)InLUTSize - 1, 0)).rgb;
   WhiteGammaColor = SwizzleLUTColor(WhiteGammaColor);
	bool InvertedLUT = any(WhiteGammaColor <= BlackGammaColor);

	if (!InvertedLUT)
	{
      float3 GreyGammaColor = SampleLUT(ColorGradingLUT, ColorGradingLUTSampler, 0.5, (uint)InLUTSize, tetrahedralInterpolation).rgb;
      GreyGammaColor = SwizzleLUTColor(GreyGammaColor);
      // If mid grey falls between 0-0.25 or 0.75-1, consider the LUT as flattened and gradually restore less of our HDR ratio. This preserves fades to white/black without weird edges
      static float FlattenedLUTThreshold = 0.25;
      float3 FlattenedLUTAmount = saturate((abs(GreyGammaColor - 0.5) - FlattenedLUTThreshold) * (1.0 / FlattenedLUTThreshold));

	   float3 LUTOutColor = gamma_to_linear(EncodedLUTOutColor, GCT_MIRROR, GradingGamma);

      // Carry the LUT look over to the HDR color (in SDR, only the raised blacks change)
		float3 LUTTargetColor = LumaSettings.DisplayMode == 1 ? gamma_to_linear(InColor, GCT_MIRROR, GradingGamma) : LUTInColor;
		float3 LUTOutBlackColor = gamma_to_linear(BlackGammaColor, GCT_MIRROR, GradingGamma);
      float RaisedBlacksReduction = LumaSettings.GameSettings.RaisedBlacksReduction * (1 - max3(FlattenedLUTAmount));
		LUTOutColor = LumaHDR::F3(LUTTargetColor, LUTInColor, LUTOutColor, LUTOutBlackColor, RaisedBlacksReduction, BT709_2_BT2020, BT2020_2_BT709, Rec2020_Luminance);
		EncodedLUTOutColor = linear_to_gamma(LUTOutColor, GCT_MIRROR, GradingGamma);
	}
	
   return EncodedLUTOutColor;
#endif // !ENABLE_LUMA
}

// Some kind of encoding (1/exp?) factor to preserve more quality or range in float buffers
static const float SceneNormalizationFactor = 4.0;

#if GAME_SHADOWS_OF_THE_DAMNED
float4 main(float4 screen : TEXCOORD0, float2 blurUV : TEXCOORD1) : SV_Target0
#elif GAME_BULLETSTORM
float4 main(float4 screen : TEXCOORD0, float4 filterUV : TEXCOORD1, float4 screenUV : TEXCOORD2, float2 outlineStep : TEXCOORD3) : SV_Target0
#else
float4 main(float4 screen : TEXCOORD0, float4 filterUV : TEXCOORD1, float2 pixelPos : TEXCOORD2) : SV_Target0
#endif
{
#if GAME_SHADOWS_OF_THE_DAMNED
   const float2 sceneUV = screen.zw;

   float4 sceneSample = Scene.Sample(SceneSampler, sceneUV);

   // Depth of field: blend in the (half res) blurred scene by the distance from the focus plane (the scene alpha has the depth)
   float depth = rcp(min(sceneSample.a, 65503.0) * DepthConversion.z - DepthConversion.w);
   float distance = depth - DepthOfFieldParameters.x;
   float blur = saturate(abs(distance) * DepthOfFieldParameters.y);
   blur = blur < 1e-6 ? 0.0 : pow(blur, DepthOfFieldParameters.z);
   float sceneWeight = saturate(1.0 - min(blur, distance < 0.0 ? BlurLimits.x : BlurLimits.y));
   float4 blurred = HalfResEffects.Sample(BloomSampler, blurUV) * SceneNormalizationFactor; // The weight (alpha) is scaled too
   float3 sceneColor = (sceneSample.rgb * sceneWeight + blurred.rgb) / (blurred.a + sceneWeight);
#else
   const float2 sceneUV = filterUV.xy;
   const float2 effectsUV = filterUV.zw;
   const float2 bloomUV = screen.zw;

   float4 sceneSample = Scene.SampleLevel(SceneSampler, sceneUV, 0);
   float3 sceneColor = sceneSample.rgb;

   float4 effects = HalfResEffects.Sample(HalfResSampler, clamp(effectsUV, HalfResBounds.xy, HalfResBounds.zw));
   effects.rgb *= SceneNormalizationFactor;
   sceneColor = lerp(effects.rgb, sceneColor, effects.a);

   // Prevent NaNs and INF
	sceneColor.rgb = min(sceneColor.rgb, 65504.0); // Original was "65503.0" for some reason, might have been a workaround for driver bugs or a mistake

#if UE3_TRANSLUCENCY
   const float4 translucency = Translucency.Sample(TranslucencySampler, sceneUV);
   // Add translucent color and darken the background
   sceneColor = sceneColor * translucency.a + translucency.rgb;
#endif

#if ENABLE_BLOOM
#if ENABLE_LUMA
   float bloomLuminance = GetLuminance(sceneColor); // Fixed BT.601 luminance
#else
   float bloomLuminance = dot(sceneColor, float3(0.3, 0.59, 0.11));
#endif // ENABLE_LUMA
   // Add less bloom in highlights (helps avoid clipping)
   float bloomWeight = saturate(BloomTintAndThreshold.a * exp2(-3.0 * bloomLuminance));
   float3 bloomTint = BloomTintAndThreshold.rgb;
#if GAME_BULLETSTORM
   bloomTint += Dirt.Sample(DirtSampler, screenUV.zw).rgb * DirtMaskColorAndIntensity;
#endif
   float3 bloom = Bloom.Sample(BloomSampler, bloomUV).rgb * SceneNormalizationFactor * bloomTint;
#if ENABLE_HIGHLIGHTS_SOFTENING
   {
#if GAME_BULLETSTORM
      const float exposure = Exposure; // Applied later, in "TonemapAndEncode()"
#else
      const float exposure = 1.0;
#endif
      if (exposure > 0.0)
         sceneColor = LumaHDR::SoftenHighlights(sceneColor * exposure) / exposure;
   }
#endif // ENABLE_HIGHLIGHTS_SOFTENING
   sceneColor += bloom * bloomWeight;
#endif // ENABLE_BLOOM
#endif // GAME_SHADOWS_OF_THE_DAMNED

#if GAME_BULLETSTORM
   if (OutlineEnabled > 0.0)
   {
#if ENABLE_LUMA
      // Fix outlines side getting smaller at higher resolutions, we preserve the original 1080p size
      float2 sceneSize;
      Scene.GetDimensions(sceneSize.x, sceneSize.y);
      outlineStep *= max(sceneSize.y / 1080.0, 1.0);
#endif
      // Red is coverage, green selects the outline color.
      const float2 center = OutlineMask.Sample(OutlineMaskSampler, sceneUV).rg;
      float coverage = center.r;
      float colorIndex = max(center.g, 0.0);
      [unroll]
      for (int y = -1; y <= 1; ++y)
      {
         [unroll]
         for (int x = -1; x <= 1; ++x)
         {
            if (x == 0 && y == 0) continue;
            const float2 mask = OutlineMask.Sample(OutlineMaskSampler, sceneUV + float2(x, y) * outlineStep).rg;
            coverage += mask.r;
            colorIndex = max(colorIndex, mask.g);
         }
      }
      const float3 outline = OutlineColor.Sample(OutlineColorSampler, float2(colorIndex, 0.0)).rgb * 2.0;
      sceneColor = lerp(sceneColor, outline, saturate(coverage / 9.0 - center.r));
   }
#endif

   float3 tonemappedEncodedColorSDR;
   float3 tonemappedEncodedColor = TonemapAndEncode(sceneColor, tonemappedEncodedColorSDR); // Note: vanilla UE3 saturated this output, but we don't do it as it serves no purpose, the LUT sampling will clamp it anyway, or UNORM output.

#if ENABLE_LUMA && UE3_TONEMAP_MODE != 0
   // Use the stock clamped SDR color as the reference and increase restoration with HDR headroom.
   const float restoration = 1.0 - rcp(max(GetGammaAdjustedRelativePeak(), 1.0));
   const float hue = LumaSettings.GameSettings.HDRHighlightsHuePreservation * restoration;
   const float chroma = LumaSettings.GameSettings.HDRHighlightsChrominancePreservation * restoration;
   if ((hue > 0.0 || chroma > 0.0) && any(tonemappedEncodedColor != tonemappedEncodedColorSDR))
   {
      const float3 sdrLinear = gamma_to_linear(saturate(tonemappedEncodedColorSDR), GCT_NONE, GradingGamma);
      const float3 hdr = gamma_to_linear(tonemappedEncodedColor, GCT_MIRROR, GradingGamma);
      // Luma: Fade both weights before Spectre skips hue and chroma restoration on grays.
      const float sdrMax = max3(sdrLinear);
      const float sdrSaturation = (sdrMax - min3(sdrLinear)) / max(sdrMax, 1e-6);
      const float weight = smoothstep(0.005, 0.05, sdrSaturation);
      const float3 restored = Spectre::RestoreHueChromaLuminanceRGB(0, sdrLinear, hdr, true, hue * weight, chroma * weight, 0.0);
      tonemappedEncodedColor = linear_to_gamma(restored, GCT_MIRROR, GradingGamma);
   }
#endif

#if UE3_NOISE
   // From -0.5 to 0.5
   float noise = Noise.Sample(NoiseSampler, (pixelPos + GrainOffsetAndScale.xy) / 64.0).r - 0.5;
   float3 maxColor = max(max3(tonemappedEncodedColor), 1.0); // Improve it for HDR, otherwise any color above 1 would never get any grain at all
   float3 shadowAmount = 1.0 - saturate(tonemappedEncodedColor / maxColor);
   float sceneDepthScale = 1.0;

#if GAME_GET_EVEN
   const float deviceDepth = min(SceneDepth.SampleLevel(SceneDepthSampler, sceneUV, 0), 0.999999523);
   sceneDepthScale = min(rcp(deviceDepth * DepthConversion.x - DepthConversion.y), 2500.0);
#endif

   // Film grain is exclusively focused on shadow
   float3 filmGrain = noise * (sqr(shadowAmount) * sceneDepthScale * GrainOffsetAndScale.a);

#if ENABLE_LUMA
   // Prevent gamut from expanding given we don't saturate
   tonemappedEncodedColor = max(tonemappedEncodedColor + filmGrain, min(tonemappedEncodedColor, 0.0));
#else
   tonemappedEncodedColor += filmGrain;
#endif // ENABLE_LUMA
#endif // UE3_NOISE

#if ENABLE_COLOR_GRADING
   float3 tonemappedGradedEncodedColor = ApplyColorGradingLUT(tonemappedEncodedColor);
#else
   float3 tonemappedGradedEncodedColor = tonemappedEncodedColor;
#endif

#if GAME_SHADOWS_OF_THE_DAMNED
   // This is the user brightness adjustment, but tweaked so that it does ~nothing by default. ScaleAndInverseGamma.w is 0.680272 by default.
#if ENABLE_LUMA
   tonemappedGradedEncodedColor = pow(abs(tonemappedGradedEncodedColor), 2.2 * ScaleAndInverseGamma.w * ScaleAndInverseGamma.w) * Sign_Fast(tonemappedGradedEncodedColor);
#else
   tonemappedGradedEncodedColor = pow(saturate(tonemappedGradedEncodedColor), 2.2 * ScaleAndInverseGamma.w); // Luma addition to make sure we stay within 0-1 even if we write to FLOAT textures
   tonemappedGradedEncodedColor = pow(max(tonemappedGradedEncodedColor, 1e-6), ScaleAndInverseGamma.w);
#endif
#endif // GAME_SHADOWS_OF_THE_DAMNED

#if ENABLE_LUMA
   float luminance = linear_to_gamma1(GetLuminance(gamma_to_linear(tonemappedGradedEncodedColor, GCT_MIRROR)), GCT_POSITIVE); // Fixed BT.601 luma to BT.709 luminance
#else
   float luminance = dot(tonemappedGradedEncodedColor, float3(0.299, 0.587, 0.114)); // Might be used for FXAA or post process effects?
#endif

#if UE3_NOISE
   // Luma: this was originally with the rest of the film grain above, but doing it before the LUT and luminance calculations makes no sense (it'd also over sharpen FXAA)
#if ENABLE_LUMA
   // 10 bit dither
   // Don't allow it to go over the min/max range it already had or it'd generate invalid luminance colors, or brightnesses beyond peak
   const float relativePeakWhite = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
   tonemappedGradedEncodedColor = clamp(tonemappedGradedEncodedColor + (noise * (1.0 / 1023.0)), min(tonemappedGradedEncodedColor, 0.0), pow(relativePeakWhite, 1.0 / 2.2));
#else
   // 8 bit dither
   tonemappedGradedEncodedColor += noise * (1.0 / 255.0); // Original was 256 but that's less correct, it was likely a mistake
#endif
#endif

#if GAME_BULLETSTORM
   const float2 offset = screenUV.zw - float2(0.5, 0.7);
   const float weight = VignetteStrength * sqr(saturate(1.5 * dot(offset, offset)));
   const float3 tint = float3(0.25, 0.25, 0.18) + (1.0 - screenUV.w) * float3(0.31, 0.09, 0.02);
#if ENABLE_LUMA // Fix vignette depending on the SDR output brightness, breaking gradients or going crazy high/low in HDR
   // Roll off the brightest channel above 85% of paper white, in the same gamma space as the vignette.
   const float shoulder = pow(0.85, 1.0 / GradingGamma);
   const float peak = max(max3(tonemappedGradedEncodedColor), shoulder);
   const float scale = Reinhard::ReinhardRanged(peak, shoulder).x / peak;
   const float3 color = 1.2 * max(tonemappedGradedEncodedColor, 0.0);
   // Leave one factor uncompressed to restore HDR brightness after cubing.
   float3 vignette = color * sqr(color * scale);
#else
   float3 vignette = 1.2 * saturate(tonemappedGradedEncodedColor);
   vignette = vignette * vignette * vignette;
#endif
   vignette = lerp(vignette, GetLuminance(vignette), 0.5); // Luma: fixed BT.601 luminance
   tonemappedGradedEncodedColor = lerp(tonemappedGradedEncodedColor, (vignette + 0.1) * tint, weight);
#endif

   return PrepareOutputForStorage(float4(tonemappedGradedEncodedColor, luminance)); // Some games, like "GAME_SHADOWS_OF_THE_DAMNED" output 0 instead of luminance but it shouldn't matter
}