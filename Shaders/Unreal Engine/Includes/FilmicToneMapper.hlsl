#ifndef LUMA_FILMIC_TONE_MAPPER_HLSL
#define LUMA_FILMIC_TONE_MAPPER_HLSL
// Modified from Unreal Engine source code. Copyright Epic Games, Inc. All Rights Reserved. HDR changes Copyright Gamma Studios.
// Licensed under the Unreal Engine EULA, not under the Luma license: see "Shaders/Unreal Engine/Unreal Engine EULA.md".
// The HDR code it calls is in "LumaHDR.hlsl", which isn't covered by the Unreal Engine EULA (see that file's license).

#if LUMA_UE_VERSION >= 408
#include "../../Includes/ColorGradingLUT.hlsl"
#include "../../Includes/Reinhard.hlsl"
#include "LumaHDR.hlsl"
#include "GameCBuffers.hlsl"
#include "../../Includes/Settings.hlsl"
#endif

#if LUMA_UE_VERSION >= 408
float3 FilmicToneMap(float3 ColorAP1) // TODO: input wasn't always AP1... Unify the different versions, now the code is a mess (though it works perfectly)
{
#if LUMA_UE_VERSION < 416
  // 4.8-4.15: red modifier, without the later glow module.
#if GAME_STATE_OF_DECAY_2
  float3x3 srgbToAP0 = mul(AP1_2_AP0_MAT, WorkingToAP1()); // Its input is in the selectable working color space
#else
  float3x3 srgbToAP0 = mul(XYZ_2_AP0_MAT, mul(D65_2_D60_CAT, sRGB_2_XYZ_MAT));
#endif
  float3 ColorAP0 = mul(srgbToAP0, ColorAP1);
  float saturation = rgb_2_saturation(ColorAP0);
#elif LUMA_UE_VERSION < 419
  float3 WorkingColor = mul(SRGBToAP1(), ColorAP1);
#else
  float3 ColorAP0 = mul(AP1_2_AP0_MAT, ColorAP1);
  float saturation = rgb_2_saturation(ColorAP0);
  float yc = rgb_2_yc(ColorAP0);
  float glow = glow_fwd(yc, 0.05 * sigmoid_shaper((saturation - 0.4) / 0.2), 0.08);
  ColorAP0 *= 1.0 + glow;
#endif
#if LUMA_UE_VERSION < 416 || LUMA_UE_VERSION >= 419 // For some reason the ACES sweeteners were temporarily removed in some versions
  float hue = center_hue(rgb_2_hue(ColorAP0), 0.0);
  float weight = Square(smoothstep(0, 1, 1 - abs(2 * hue / 135.0)));
  ColorAP0.r += weight * saturation * (0.03 - ColorAP0.r) * (1 - 0.82);
  float3 WorkingColor = mul(AP0_2_AP1_MAT, ColorAP0);
#endif
  WorkingColor = max( 0, WorkingColor );

  // Pre desaturate
  WorkingColor = lerp( dot( WorkingColor, AP1_RGB2Y ), WorkingColor, 0.96 );
  
  const half ToeScale      = 1 + FilmBlackClip - FilmToe;
  const half ShoulderScale  = 1 + FilmWhiteClip - FilmShoulder;
  
  const float InMatch = 0.18;
  const float OutMatch = 0.18;

  float ToeMatch;
  if( FilmToe > (1.0 - 0.18) )
  {
    // 0.18 will be on straight segment
    ToeMatch = ( 1 - FilmToe  - OutMatch ) / FilmSlope + log10( InMatch );
  }
  else
  {
    // 0.18 will be on toe segment

    // Solve for ToeMatch such that input of InMatch gives output of OutMatch.
    const float bt = ( OutMatch + FilmBlackClip ) / ToeScale - 1;
    ToeMatch = log10( InMatch ) - 0.5 * log( (1+bt)/(1-bt) ) * (ToeScale / FilmSlope);
  }

  float StraightMatch = ( 1 - FilmToe ) / FilmSlope - ToeMatch;
  float ShoulderMatch = FilmShoulder / FilmSlope - StraightMatch;
  
  half3 LogColor = log10(max(WorkingColor, 1e-30));
  half3 StraightColor = FilmSlope * ( LogColor + StraightMatch );
  
  half3 ToeColor    = (    -FilmBlackClip ) + (2 *      ToeScale) / ( 1 + exp( (-2 * FilmSlope /      ToeScale) * ( LogColor -      ToeMatch ) ) );
  half3 ShoulderColor  = ( 1 + FilmWhiteClip ) - (2 * ShoulderScale) / ( 1 + exp( ( 2 * FilmSlope / ShoulderScale) * ( LogColor - ShoulderMatch ) ) );

  ToeColor    = Select3(LogColor < ToeMatch, ToeColor, StraightColor);
  ShoulderColor  = Select3(LogColor > ShoulderMatch, ShoulderColor, StraightColor);

  half3 t = saturate( ( LogColor - ToeMatch ) / ( ShoulderMatch - ToeMatch ) );
  t = ShoulderMatch < ToeMatch ? 1 - t : t;
  t = (3-2*t)*t*t;
  half3 ToneColor = lerp( ToeColor, ShoulderColor, t );

  // Post desaturate
  ToneColor = lerp( dot( float3(ToneColor), AP1_RGB2Y ), ToneColor, 0.93 );

  // Returning positive AP1 values
#if LUMA_UE_VERSION < 413
  return max(0, mul(AP1ToSRGB(), ToneColor));
#else
  return max(0, ToneColor);
#endif
}
#endif

#if LUMA_UE_VERSION < 500
static const float LegacyFilmicBlackBias = LUMA_UE_VERSION >= 409 ? -0.002 : 0.0;

#if ENABLE_LUMA && LUMA_UE_VERSION >= 409
float3 LegacyFilmicBlackOffset(float3 color)
{
   // The contrast remap's falloff assumes positive colors; preserve negative channels.
   return RemapColorOffsetAsContrast(max(color, 0.0), LegacyFilmicBlackBias, saturate(LumaSettings.GameSettings.RaisedBlacksReduction * 2.0)) + min(color, 0.0);
}
#endif
half3 LegacyFilmicColorCorrect(half3 LinearColor) 
{
  // Color and exposure control.
  half3 MatrixColor;
#if USE_COLOR_MATRIX == 1 // All these defines are always true from UE4.8+
    // Apply color matrix (channel mixer, exposure, saturation).
    MatrixColor.r = dot(LinearColor, ColorMatrixR_ColorCurveCd1.rgb);
    MatrixColor.g = dot(LinearColor, ColorMatrixG_ColorCurveCd3Cm3.rgb);
    MatrixColor.b = dot(LinearColor, ColorMatrixB_ColorCurveCm2.rgb);
#if USE_SHADOW_TINT == 1
      MatrixColor *= ColorShadow_Tint1.rgb + ColorShadow_Tint2.rgb * rcp(dot(LinearColor, ColorShadow_Luma.rgb) + 1.0);
#endif
    // Required to insure saturation doesn't create negative colors!
    MatrixColor = max(half3(0.0, 0.0, 0.0), MatrixColor);
#else
    // Less expensive route when not using saturation and channel mixer.
#if USE_SHADOW_TINT == 1
      MatrixColor = LinearColor * (ColorShadow_Tint1.rgb + ColorShadow_Tint2.rgb * rcp(dot(LinearColor, ColorShadow_Luma.rgb) + 1.0));
#else
      MatrixColor = LinearColor * ColorMatrixB_ColorCurveCm2.rgb;
#endif
#endif
  return MatrixColor;
}

half3 LegacyFilmicToneMapCurve(half3 MatrixColor)
{
  // Apply color curve (includes tonemapping).
  #if USE_CONTRAST == 1
    // Full path.
    half3 MatrixColorD = max(0, ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.xxx - MatrixColor);
    half3 MatrixColorH = max(MatrixColor, ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.zzz);
    half3 MatrixColorM = clamp(MatrixColor, ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.xxx, ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.zzz);
    half3 CurveColor = 
      // Highlights
      (MatrixColorH*ColorCurve_Ch1_Ch2.xxx + ColorCurve_Ch1_Ch2.yyy) * rcp(MatrixColorH + ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.www) + 
        // Midtones
        ((MatrixColorM*ColorMatrixB_ColorCurveCm2.aaa + 
          // Darks
          ((MatrixColorD*ColorMatrixR_ColorCurveCd1.aaa) * rcp(MatrixColorD + ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.yyy) + ColorMatrixG_ColorCurveCd3Cm3.aaa)));
  #else
    // This is for mobile, it assumes color is not negative.
    // Fast path when contrast=1, can remove the dark part of the curve.
    half3 MatrixColorH = max(MatrixColor, ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.zzz);
    half3 MatrixColorM = min(MatrixColor, ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.zzz);
    half3 CurveColor = (MatrixColorH*ColorCurve_Ch1_Ch2.xxx + ColorCurve_Ch1_Ch2.yyy) * rcp(MatrixColorH + ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.www) + MatrixColorM;
  #endif

#if LUMA_UE_VERSION >= 409
#if ENABLE_LUMA
  // Preserve the stock black offset, softening its near-zero clipping as contrast.
  return LegacyFilmicBlackOffset(CurveColor);
#else
  // Stock UE 4.9-4.27: must hit black by log10(-2.474).
  return CurveColor + LegacyFilmicBlackBias;
#endif
#else // Stock UE 4.8 and earlier didn't have the black offset
  return CurveColor;
#endif
}

half3 LegacyFilmicToneMap(half3 LinearColor)
{
  return LegacyFilmicToneMapCurve(LegacyFilmicColorCorrect(LinearColor));
}
#endif

#if LUMA_UE_VERSION >= 408
half3 FilmicToneMapCurve(half3 WorkingColor, bool ForceNoShadowClipping, float3 LuminanceVec, float Pivot = MidGray, float MidBrightnessScale = 1.0, float PeakBrightness = 1.0, bool PreserveOutOfGamutColors = true)
{
	// If forced (especially good for HDR output), the whole HDR range is mapped into a 0-1 input, without clipping shadow.
	float LocalFilmBlackClip = ForceNoShadowClipping ? 0.0 : FilmBlackClip;
	// Skip white clipping (e.g. mapping a specific finite value to the peak) if the peak brightness is > 1.
	// E.g. by default if "FilmWhiteClip" is 0.04, the curve will remap infinite to 1.04, meaing that a lower than infinite value will map to the peak (1).
	// Do note that if the peak high, the source value might need to be extremely high for it to reach peak, so this often undershoots in HDR, making highlights quite soft.
	float LocalFilmWhiteClip = max(PeakBrightness - 1.0, FilmWhiteClip);
	
	const half ToeScale = 1 + LocalFilmBlackClip - FilmToe;
	const half ShoulderScale = 1 + LocalFilmWhiteClip - FilmShoulder;
	
	const float InMatch = Pivot;
	const float OutMatch = Pivot * MidBrightnessScale;

	float ToeMatch;
	if (FilmToe > (1.0 - OutMatch))
	{
		// 0.18 will be on straight segment
		ToeMatch = (1 - FilmToe - OutMatch) / FilmSlope + log10(InMatch);
	}
	else
	{
		// 0.18 will be on toe segment

		// Solve for ToeMatch such that input of InMatch gives output of OutMatch.
		const float bt = (OutMatch + LocalFilmBlackClip) / ToeScale - 1;
		ToeMatch = log10(InMatch) - 0.5 * log((1 + bt) / (1 - bt)) * (ToeScale / FilmSlope);
	}

	float StraightMatch = (1 - FilmToe) / FilmSlope - ToeMatch;
	float ShoulderMatch = FilmShoulder / FilmSlope - StraightMatch;
	
	half3 PositiveWorkingColor = max(WorkingColor, FLT_MIN); // Avoids log going nan
	half3 LogColor = log10(PositiveWorkingColor);
	half3 StraightColor = FilmSlope * (LogColor + StraightMatch);
	
	half3 ToeColor = (-LocalFilmBlackClip) + (2 * ToeScale) / (1 + exp((-2 * FilmSlope / ToeScale) * (LogColor - ToeMatch)));
	half3 ShoulderColor = (1 + LocalFilmWhiteClip) - (2 * ShoulderScale) / (1 + exp((2 * FilmSlope / ShoulderScale) * (LogColor - ShoulderMatch)));

	ToeColor = Select3(LogColor < ToeMatch, ToeColor, StraightColor);
	ShoulderColor = Select3(LogColor > ShoulderMatch, ShoulderColor, StraightColor);

	half3 t = saturate((LogColor - ToeMatch) / (ShoulderMatch - ToeMatch));
	t = ShoulderMatch < ToeMatch ? 1 - t : t;
	t = (3 - 2 * t) * t * t;
	half3 ToneColor = lerp(ToeColor, ShoulderColor, t);
	
	// Restore negative values. Do so safely, by re-projecting the positive channels luminance change, which should guarantee the final luminance is still >= 0 (as long as it already was).
	// If FilmBlackClip is > 0, it would have flipped the sign around 0, and clipped values so we can't do this, there's nothing to restore.
	if (PreserveOutOfGamutColors && LocalFilmBlackClip == 0.0)
	{
		half PreLuminance = dot(PositiveWorkingColor, LuminanceVec); // Can't be <=0 due to max with "FLT_MIN" above
		half PostLuminance = dot(ToneColor, LuminanceVec);
		half LuminanceChange = (PreLuminance > FLT_EPSILON) ? max(PostLuminance / PreLuminance, 0.0) : 1.0;
		half3 NegativeWorkingColor = WorkingColor - PositiveWorkingColor;
		ToneColor += NegativeWorkingColor * LuminanceChange;
	}
	
	return ToneColor;
}

// Type 1 specialization: AP1, pre-desaturation, shadow protection, no Spectre.
float3 FilmicToneMapLumaCore(float3 color, out float3 sdr, float peak, float3 luminance, bool isHdr)
{
   float3 working = color;
   // Match the game's own FilmicToneMap(): 4.16-4.18 compiled the RRT red modifier out,
   // and the glow module only exists from 4.19.
#if LUMA_UE_VERSION < 416 || LUMA_UE_VERSION >= 419
   float3 ap0 = mul(AP1_2_AP0_MAT, working);
   float saturation = rgb_2_saturation(ap0);
#if LUMA_UE_VERSION >= 419
   float glow = glow_fwd(rgb_2_yc(ap0), 0.05 * sigmoid_shaper((saturation - 0.4) / 0.2), 0.08);
   ap0 *= 1.0 + glow;
#endif
   float hue = center_hue(rgb_2_hue(ap0), 0.0);
   float weight = Square(smoothstep(0, 1, 1 - abs(2 * hue / 135.0)));
   ap0.r += weight * saturation * (0.03 - ap0.r) * (1 - 0.82);
   working = mul(AP0_2_AP1_MAT, ap0);
#endif
   working = lerp(dot(working, luminance), working, 0.96);

   sdr = FilmicToneMapCurve(working, false, AP1_RGB2Y);
   float3 shadow = FilmBlackClip == 0.0 ? sdr : FilmicToneMapCurve(working, true, AP1_RGB2Y);
   float3 q = FilmicToneMapCurve(float3(0.179, 0.181, 0.18), true, AP1_RGB2Y);
   // Committed type 1 defaults: highlights softening 1.5, mid brightness 1.
   float3 hdr = LumaHDR::F0(working, shadow, q, MidGray, 0.001, peak, LumaSettings.GameSettings.HDRHighlightsSoftening);
   // HDR post-desaturation defaults to half the vanilla amount.
   float postDesaturation = lerp(0.93, 1.0, isHdr ? (LumaSettings.GameSettings.HDRChrominance * 0.5) : 0.0);
   sdr = lerp(dot(sdr, luminance), sdr, postDesaturation);
   return lerp(dot(hdr, luminance), hdr, postDesaturation);
}

float3 FilmicToneMapLuma(float3 color, float peak, float blue, float curveAmount, bool isHdr)
{
   float3 original = color;
   // Fade in blue correction from black to full strength when the brightest channel reaches mid gray.
   // TODO: "max3" has a corner where two channels cross, causing a tiny C1 discontinuity (slope kink) in dark hue gradients. A smooth max (e.g. an 8-norm) would fix it.
   const float smoothedBlue = blue * smoothstep(0.0, MidGray, max3(color));
   float2 correction = lerp(1.0, float2(0.9386393778, 0.8307941329), smoothedBlue);
   float2 inverse = 1.0 / correction;
   float3 luminance = float3(AP1_RGB2Y.rg * inverse, 1.0 - dot(AP1_RGB2Y.rg, inverse));
   color.rg = lerp(color.bb, color.rg, correction);
   float3 sdr;
   float3 hdr = FilmicToneMapLumaCore(color, sdr, peak, luminance, isHdr);
   hdr.rg = lerp(hdr.bb, hdr.rg, inverse);
   sdr.rg = lerp(sdr.bb, sdr.rg, inverse);
   // Avoid introducing negative luminance in dark saturated blues.
   sdr = CorrectNegativeLuminance(max(min(original, 0.0), sdr), AP1_RGB2Y);
   if (!isHdr)
      return sdr;
#if LUMA_UE_FORCE_CLIPPING
   sdr = mul(BT709_TO_AP1_MAT, saturate(mul(AP1_TO_BT709_MAT, sdr)));
#endif
   hdr = CorrectNegativeLuminance(max(min(original, 0.0), hdr), AP1_RGB2Y);
   hdr = LumaHDR::F1(sdr, hdr, peak, LumaSettings.GameSettings.HDRHighlightsHuePreservation, LumaSettings.GameSettings.HDRHighlightsChrominancePreservation);
   hdr = lerp(original, hdr, curveAmount);
#if 1
   return hdr;
#else // TODO: expose "LumaSettings.GameSettings.HDRChrominance" as a different user setting here or delete this
   return LumaHDR::ApplyHDRSaturation(hdr, LumaSettings.GameSettings.HDRChrominance, AP1_RGB2Y);
#endif
}

#if LUMA_UE_VERSION < 500
float3 LegacyFilmicColorCorrectLuma(float3 color)
{
   const float3 luminance = WorkingToXYZ()[1];
   float3 graded = mul(float3x3(ColorMatrixR_ColorCurveCd1.rgb, ColorMatrixG_ColorCurveCd3Cm3.rgb, ColorMatrixB_ColorCurveCm2.rgb), color);
   const float3 tint = ColorShadow_Tint1.rgb + ColorShadow_Tint2.rgb * rcp(dot(color, ColorShadow_Luma.rgb) + 1.0);
   graded = MultiplyExtendedGamutColor(graded, tint, true, true, luminance);
   // Saturation can produce valid negative channels. Check luminance after the shadow tint.
   return CorrectNegativeLuminance(graded, luminance);
}

float3 LegacyFilmicToneMapLuma(float3 color, float peak, bool isHdr)
{
   float3 working = LegacyFilmicColorCorrectLuma(color);
   float3 sdr = LegacyFilmicToneMapCurve(abs(working)) * Sign_Fast(working);
   if (!isHdr) return sdr;

   // Extend the linear section from the start of the shoulder, as in UE 4.7.
   // The black offset already applies in full here.
   const float inputPivot = ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3.z;
   const float slope = ColorMatrixB_ColorCurveCm2.w;
   const float offset = ColorMatrixG_ColorCurveCd3Cm3.w + LegacyFilmicBlackBias;
   float3 hdr = LumaHDR::ExtendLinearShoulderHDR(working, sdr, slope, offset, inputPivot, peak, LumaSettings.GameSettings.HDRHighlightsSoftening);

   float3x3 toAP1 = WorkingToAP1();
   float3x3 fromAP1 = WorkingFromAP1();
   float3 hdrAP1 = mul(toAP1, hdr);
#if LUMA_UE_FORCE_CLIPPING
   sdr = saturate(sdr);
#endif
   // Same SDR hue/chroma restoration as the filmic curve, in AP1.
   // The legacy curve clips each channel towards white in highlights, so restoring its chroma desaturates the HDR highlights.
   hdrAP1 = LumaHDR::F1(mul(toAP1, sdr), hdrAP1, peak, LumaSettings.GameSettings.HDRHighlightsHuePreservation, LumaSettings.GameSettings.HDRHighlightsChrominancePreservation);
   return mul(fromAP1, LumaHDR::ApplyHDRSaturation(hdrAP1, LumaSettings.GameSettings.HDRChrominance, AP1_RGB2Y));
}
#endif

float RelativeHDRPeak()
{
   return max(PeakWhiteNits / max(GamePaperWhiteNits, 1.0), 1.0);
}
#endif
#endif
