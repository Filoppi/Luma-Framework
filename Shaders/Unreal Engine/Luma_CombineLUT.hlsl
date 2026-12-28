
// Modified from Unreal Engine source code. Copyright Epic Games, Inc. All Rights Reserved. HDR changes Copyright Gamma Studios.
// Licensed under the Unreal Engine EULA, not under the Luma license: see "Shaders/Unreal Engine/Unreal Engine EULA.md".
// The HDR code it calls is in "Includes/LumaHDR.hlsl", which isn't covered by the Unreal Engine EULA (see that file's license).

#include "includes/CombineLUTVersion.hlsl"

// Enable only together with the paired early-log consumer patch.
#ifndef LUMA_UE_FIX_EARLY_LOG
#define LUMA_UE_FIX_EARLY_LOG 0
#endif
#include "includes/CombineLUTBindings.hlsl"
#include "includes/CombineLUTACES.hlsl"

// Whether we actually emulate the vanilla code AP1->Rec.709 clipping from the filmic tonemapper etc
#ifndef LUMA_UE_FORCE_CLIPPING
#define LUMA_UE_FORCE_CLIPPING 0
#endif

#include "includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"

float Square(float x) { return x * x; }
float3 Select3(bool3 condition, float3 yes, float3 no)
{
   return float3(condition.x ? yes.x : no.x, condition.y ? yes.y : no.y, condition.z ? yes.z : no.z);
}
#if LUMA_UE_VERSION < 500
#define LUTWeight(i) LUTWeights[i]
#else
#define LUTWeight(i) LUTWeights[(i) >> 2][(i) & 3]
#endif
#if LUMA_UE_VERSION < 424
#define SDRLUT1 Texture1
#define SDRLUT2 Texture2
#define SDRLUT3 Texture3
#define SDRLUT4 Texture4
#define SDRSampler1 Texture1Sampler
#define SDRSampler2 Texture2Sampler
#define SDRSampler3 Texture3Sampler
#define SDRSampler4 Texture4Sampler
#else
#define SDRLUT1 Textures_1
#define SDRLUT2 Textures_2
#define SDRLUT3 Textures_3
#define SDRLUT4 Textures_4
#define SDRSampler1 Samplers_1
#define SDRSampler2 Samplers_2
#define SDRSampler3 Samplers_3
#define SDRSampler4 Samplers_4
#endif
#if LUMA_UE_VERSION < 500
#define ColorCorrectionHighlightsMax 1.0
#endif

bool UseLegacyTonemapper()
{
#if LUMA_UE_VERSION < 424
   return ColorShadow_Tint2.a == 0;
#elif LUMA_UE_VERSION < 500
   return bUseMobileTonemapper != 0;
#else
   return false;
#endif
}

// TODO: add CA in the name
float3x3 SRGBToAP1() { return mul(XYZ_2_AP1_MAT, mul(D65_2_D60_CAT, sRGB_2_XYZ_MAT)); }
float3x3 AP1ToSRGB() { return mul(XYZ_2_sRGB_MAT, mul(D60_2_D65_CAT, AP1_2_XYZ_MAT)); }

#if GAME_STATE_OF_DECAY_2
// State of Decay 2 backported a selectable working color space (like UE 5.1):
// 0 sRGB (stock), 1 P3 D65, 2 Rec.2020, 3 ACES AP0, 4 ACEScg (AP1). These are the game's exact matrices.
// TODO: test if they are actually used? It seems unlikely, unless they did textures in AP1.
// TODO: merge this with UE5 branches?
uint WorkingColorSpaceIndex() { return asuint(StateOfDecay2Parameters[0].z); }
float3x3 StateOfDecay2WorkingToXYZ(uint index)
{
   if (index == 0) return float3x3(0.412456393, 0.357576102, 0.180437505, 0.212672904, 0.715152204, 0.0721750036, 0.0193339009, 0.119191997, 0.950304091);
   if (index == 1) return float3x3(0.486590594, 0.265668303, 0.198190495, 0.228983805, 0.691740215, 0.0792761967, 0.0, 0.0451135002, 1.0438031);
   if (index == 2) return float3x3(0.636973619, 0.1446172, 0.168858498, 0.262706608, 0.677999616, 0.0592937991, 0.0, 0.0280728005, 1.06084371);
   if (index == 3) return float3x3(0.952552378, 0.0, 9.36786018e-05, 0.343966454, 0.728166103, -0.0721325427, 0.0, 0.0, 1.00882518);
   if (index == 4) return float3x3(0.662454188, 0.134004205, 0.156187683, 0.272228718, 0.674081743, 0.0536895171, -0.00557464967, 0.0040607336, 1.01033914);
   return float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
}
float3x3 StateOfDecay2WorkingFromXYZ(uint index)
{
   if (index == 0) return float3x3(3.2409699, -1.5373832, -0.498610765, -0.969243646, 1.8759675, 0.0415550582, 0.0556300804, -0.203976959, 1.05697155);
   if (index == 1) return float3x3(2.49339628, -0.93134588, -0.402694494, -0.829486787, 1.76265967, 0.0236246008, 0.0358507, -0.0761827007, 0.957014024);
   if (index == 2) return float3x3(1.71660841, -0.355662107, -0.253360093, -0.666682899, 1.61647761, 0.0157685, 0.0176422, -0.0427763015, 0.942228675);
   if (index == 3) return float3x3(1.04981101, 0.0, -9.74845025e-05, -0.495903015, 1.37331307, 0.0982400328, 0.0, 0.0, 0.991252005);
   if (index == 4) return float3x3(1.6410234, -0.324803293, -0.236424699, -0.663662851, 1.61533165, 0.0167563483, 0.0117218941, -0.00828444213, 0.988394856);
   return float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
}
float3x3 StateOfDecay2WorkingToAP1(uint index)
{
   if (index == 0) return float3x3(0.613191485, 0.33951208, 0.0473663323, 0.0702069029, 0.916335821, 0.0134500116, 0.0206188709, 0.109567292, 0.869606733);
   if (index == 1) return float3x3(0.735823631, 0.212164462, 0.0520266704, 0.0471839607, 0.938050687, 0.0147733372, 0.00356378197, 0.0411420129, 0.955166042);
   if (index == 2) return float3x3(0.974913538, 0.0195976123, 0.00550352037, 0.00218234211, 0.995539963, 0.00228539831, 0.00479732221, 0.0245321207, 0.970542312);
   if (index == 3) return float3x3(1.45143926, -0.236510754, -0.214928567, -0.0765537769, 1.17622972, -0.0996759236, 0.00831614807, -0.00603244966, 0.997716308);
   return float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
}
float3x3 StateOfDecay2WorkingFromAP1(uint index)
{
   if (index == 0) return float3x3(1.70505154, -0.621790707, -0.0832583979, -0.130257145, 1.14080286, -0.0105485283, -0.0240032747, -0.128968775, 1.15297174);
   if (index == 1) return float3x3(1.37915885, -0.308850735, -0.0703467429, -0.0693352968, 1.08229232, -0.0129620517, -0.00215925858, -0.0454653986, 1.04775953);
   if (index == 2) return float3x3(1.02579927, -0.0200525094, -0.00577136781, -0.00223502493, 1.00458264, -0.00235231337, -0.00501400325, -0.0252933875, 1.03044021);
   if (index == 3) return float3x3(0.695452213, 0.140678704, 0.163869068, 0.0447945632, 0.859671116, 0.0955343172, -0.00552588282, 0.00402521016, 1.00150073);
   return float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
}
#endif

float3x3 WorkingToAP1()
{
#if LUMA_UE_VERSION >= 501
   return (float3x3)WorkingColorSpace.ToAP1;
#elif GAME_STATE_OF_DECAY_2
   return StateOfDecay2WorkingToAP1(WorkingColorSpaceIndex());
#else
   return SRGBToAP1();
#endif
}
float3x3 WorkingFromAP1()
{
#if LUMA_UE_VERSION >= 501
   return (float3x3)WorkingColorSpace.FromAP1;
#elif GAME_STATE_OF_DECAY_2
   return StateOfDecay2WorkingFromAP1(WorkingColorSpaceIndex());
#else
   return AP1ToSRGB();
#endif
}
float3x3 WorkingToXYZ()
{
#if LUMA_UE_VERSION >= 501
   return (float3x3)WorkingColorSpace.ToXYZ;
#elif GAME_STATE_OF_DECAY_2
   return StateOfDecay2WorkingToXYZ(WorkingColorSpaceIndex());
#else
   return sRGB_2_XYZ_MAT;
#endif
}
float3x3 WorkingFromXYZ()
{
#if LUMA_UE_VERSION >= 501
   return (float3x3)WorkingColorSpace.FromXYZ;
#elif GAME_STATE_OF_DECAY_2
   return StateOfDecay2WorkingFromXYZ(WorkingColorSpaceIndex());
#else
   return XYZ_2_sRGB_MAT;
#endif
}

float GetLUTSize()
{
   return LUTSize;
}
float GetInvLUTSizeMinusOne()
{
#if LUMA_UE_COMPUTE && !LUMA_UE_COMPUTE_FROM_PIXEL && LUMA_UE_VERSION >= 508
   return InvLUTSizeMinusOne;
#else
   return 1.0 / (GetLUTSize() - 1.0);
#endif
}

uint GetOutputDevice()
{
#if LUMA_UE_VERSION <= 407 || OUTPUT_DEVICE_SRGB || GAME_STATE_OF_DECAY_2 // State of Decay 2 always encodes sRGB (no "OutputDevice")
   return 0;
#else
   return (uint)OutputDevice;
#endif
}
float LUTOutputScale()
{
#if LUMA_UE_VERSION <= 407 || LUMA_UE_FIX_LUT_OUTPUT_SCALE
   return 1.0;
#elif LUMA_UE_VERSION >= 508
   return LUTInvMax; // TODO: how do we patch this in the tonemapper in 5.8? Should we modify the cbuffers or just hardcode it to 1 in the op?
#else
   return 1.0 / 1.05;
#endif
}
float3x3 OutputGamutMatrix()
{
#if LUMA_UE_VERSION >= 413
   if (OutputGamut == 1) return mul(XYZ_2_P3D65_MAT, mul(D60_2_D65_CAT, AP1_2_XYZ_MAT));
   if (OutputGamut == 2) return mul(XYZ_2_Rec2020_MAT, mul(D60_2_D65_CAT, AP1_2_XYZ_MAT));
   if (OutputGamut == 3) return AP1_2_AP0_MAT;
   if (OutputGamut == 4) return float3x3(1,0,0, 0,1,0, 0,0,1);
#endif
   return AP1ToSRGB();
}
float3 DecodeRasterCoordinates(float2 uv, uint layer)
{
#if LUMA_UE_LUT_2D
   // Decode the raster texel directly; frac() at slice boundaries required an epsilon.
   const float size = GetLUTSize();
   const float2 texel = floor(uv * float2(size * size, size));
   const float slice = floor(texel.x / size);
   return float3(texel.x - slice * size, texel.y, slice) / (size - 1.0);
#else
   return float3((uv - 0.5 / GetLUTSize()) * GetLUTSize(), layer) / (GetLUTSize() - 1);
#endif
}

#if LUMA_UE_VERSION >= 408
#include "includes/CombineLUTWhiteBalance.hlsl"
#endif
#include "includes/FilmicToneMapper.hlsl"

#if LUMA_UE_VERSION >= 408
float3 ColorCorrect(float3 color, float4 saturation, float4 contrast, float4 gamma, float4 gain, float4 offset)
{
   float luminance = dot(color, AP1_RGB2Y);
#if ENABLE_LUMA
   // Keep colors beyond AP1 (negative channels), instead of clipping them before the contrast and gamma
   color = lerp(max(luminance, 0.0), color, saturation.xyz * saturation.w);
   const float3 signs = Select3(color < 0.0, -1.0, 1.0);
   color = pow(abs(color) / MidGray, contrast.xyz * contrast.w) * MidGray;
   color = pow(color, 1.0 / (gamma.xyz * gamma.w)) * signs;
   // Tints that would push negative channels further out bring them closer to zero instead
   color = MultiplyExtendedGamutColor(color, max(gain.xyz * gain.w, 0.0), true, true, AP1_RGB2Y);
   // Turn part of the offset into contrast near black, so it raises the black floor less but keeps the shadows visibility boost
   const float3 summedOffset = offset.xyz + offset.w;
   const float raisedBlacksReduction = LumaSettings.GameSettings.RaisedBlacksReduction;
   const float3 offsetColor = raisedBlacksReduction != 0.0 ? RemapColorOffsetAsContrast(color, summedOffset, raisedBlacksReduction, MidGray) : (color + summedOffset);
   // Negative offsets stop at zero instead of expanding the gamut, and never produce a negative luminance
   color = CorrectNegativeLuminance(max(offsetColor, min(color, 0.0)), AP1_RGB2Y);
#else
   color = max(0, lerp(luminance, color, saturation.xyz * saturation.w));
   color = pow(color / 0.18, contrast.xyz * contrast.w) * 0.18;
   color = pow(color, 1.0 / (gamma.xyz * gamma.w));
   color = color * (gain.xyz * gain.w) + offset.xyz + offset.w;
#endif
   return color;
}
#endif

#if LUMA_UE_VERSION >= 408
float3 Grade(float3 color)
{
#if LUMA_UE_VERSION < 414
   return ColorCorrect(color, float4(ColorSaturation, 1), float4(ColorContrast, 1), float4(ColorGamma, 1), float4(ColorGain, 1), float4(ColorOffset, 0));
#else
   float luma = dot(color, AP1_RGB2Y);
   
   float shadows = 1.0 - smoothstep(0, ColorCorrectionShadowsMax, luma);
   float highlights = smoothstep(ColorCorrectionHighlightsMin, ColorCorrectionHighlightsMax, luma);
   float midtones = (1.0 - shadows - highlights);

   float3 s = ColorCorrect(color, ColorSaturationShadows * ColorSaturation,
      ColorContrastShadows * ColorContrast, ColorGammaShadows * ColorGamma,
      ColorGainShadows * ColorGain, ColorOffsetShadows + ColorOffset);
   float3 h = ColorCorrect(color, ColorSaturationHighlights * ColorSaturation,
      ColorContrastHighlights * ColorContrast, ColorGammaHighlights * ColorGamma,
      ColorGainHighlights * ColorGain, ColorOffsetHighlights + ColorOffset);
   float3 m = ColorCorrect(color, ColorSaturationMidtones * ColorSaturation,
      ColorContrastMidtones * ColorContrast, ColorGammaMidtones * ColorGamma,
      ColorGainMidtones * ColorGain, ColorOffsetMidtones + ColorOffset);

   return (s * shadows) + (m * midtones) + (h * highlights);
#endif
}
#endif

// Exact piecewise SDR transfers, extended above one. Do not saturate the output.
float3 LinearToSRGB(float3 x)
{
   x = max(x, 0);
   return Select3(x <= 0.0031308, 12.92 * x, 1.055 * pow(x, 1.0 / 2.4) - 0.055);
}
float3 SRGBToLinear(float3 x)
{
   x = max(x, 0);
   return Select3(x <= 0.04045, x / 12.92, pow((x + 0.055) / 1.055, 2.4));
}
float3 LinearTo709(float3 x)
{
   x = max(x, 0);
   return Select3(x < 0.018, 4.5 * x, 1.099 * pow(x, 0.45) - 0.099);
}

#if LUMA_UE_VERSION >= 419
// The engine also stores its linear EXR LUT in PQ until the consumer decodes it.
float3 PQToLinearNits(float3 x)
{
   float3 p = pow(max(x, 0), 1.0 / 78.84375);
   return 10000.0 * pow(max(p - 0.8359375, 0) / max(18.8515625 - 18.6875 * p, 1e-10), 1.0 / 0.1593017578125);
}
float3 LinearNitsToPQ(float3 x)
{
   float3 p = pow(max(x, 0) / 10000.0, 0.1593017578125);
   return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375);
}
#endif

static const float SDRLUTSize = 16.0;

// SDR grading inputs are 16^3 LUTs unwrapped into 256x16 textures.
float4 SampleSDRLUT(Texture2D lut, SamplerState samplerState, float3 encodedColor, float lutSize = SDRLUTSize)
{
   const float3 texel = saturate(encodedColor) * (lutSize - 1.0);
   const float lowerSlice = min(floor(texel.b), lutSize - 2.0);
   const float2 lowerUV = (texel.rg + 0.5 + float2(lowerSlice * lutSize, 0.0)) / float2(lutSize * lutSize, lutSize);
   // Sampler is always bilinear
   const float4 lowerSample = lut.SampleLevel(samplerState, lowerUV, 0);
   const float4 upperSample = lut.SampleLevel(samplerState, lowerUV + float2(1.0 / lutSize, 0.0), 0);
   return lerp(lowerSample, upperSample, texel.b - lowerSlice);
}
float3 SampleGradingLUT(Texture2D lut, SamplerState samplerState, float3 EncodedLUTInColor, bool HighQuality = true, bool AllowNormalization = true)
{
   float3 EncodedLUTOutColor;
   // Luma high quality path
   if (HighQuality)
   {
      // Some games actually used LUTs that are bigger that are bigger or smaller than what they are meant to be,
      // as they could be freely selected by artists, so read back the correct size to not clip the edges.
      // NOTE: this might affect shadow crush. For now we don't correct for it. Check out the BioShock 2 mod for the correction code.
      uint2 LUTSize2D;
      lut.GetDimensions(LUTSize2D.x, LUTSize2D.y);
      uint3 LUTSize3D = uint3(LUTSize2D.y, LUTSize2D.y, LUTSize2D.x / LUTSize2D.y); // Fake the 3D LUT size, we assume Red and Green have the same size and Blue is potentially smaller (e.g. What Remains of Edith Finch)

      // Use tetrahedral interpolation due to the low size, we can't do anything about it as they are from assets
      static bool tetrahedralInterpolation = true; // Note: this can slightly raise blacks just due to the nature of its math (especially with 16x LUTs)
      EncodedLUTOutColor = SampleLUT(lut, samplerState, EncodedLUTInColor, LUTSize3D, tetrahedralInterpolation);
   }
   else
   {
      EncodedLUTOutColor = SampleSDRLUT(lut, samplerState, EncodedLUTInColor).rgb;
   }

#if 0  // TODO: this causes noticeable problems e.g. in the Halloween level of Path to Thalamus so it's disabled. // TODO: do the same in SDR.
   // Restore luminance on highlights, to prevent clipping on flattened LUTs etc
   if (AllowNormalization)
   {
      // SDR grading LUTs in UE were always temporarily encoding with sRGB for sampling and blending, even if that wasn't fully correct,
      // it cannot be changed as the tint around black would change too much.
      // So here we sould decode and re-encode with:
      // - If LUT output was sRGB and display is sRGB -> sRGB (no mismatch anywhere)
      // - If LUT output was sRGB and display is 2.2 -> 2.2 (mirror how we'd end up seeing them on screen, which is what matters for interpolation)
      // - If LUT output was 2.2 and display is 2.2 -> sRGB (no intermediary LUT mismatch to be corrected)
      // TODO: do this once after all LUTs interpolated?
      const bool useDisplayGamma = GAMMA_CORRECTION_TYPE == 1 && GetOutputDevice() == 0;
      [branch] if (useDisplayGamma)
      {
         EncodedLUTInColor = gamma_to_linear(EncodedLUTInColor, GCT_NONE);
         EncodedLUTOutColor = gamma_to_linear(EncodedLUTOutColor, GCT_NONE);
      }
      else
      {
         EncodedLUTInColor = SRGBToLinear(EncodedLUTInColor);
         EncodedLUTOutColor = SRGBToLinear(EncodedLUTOutColor);
      }

      float OldLum = GetLuminance(EncodedLUTInColor);
      float NewLum = GetLuminance(EncodedLUTOutColor);
#if 1
      EncodedLUTOutColor = lerp(EncodedLUTOutColor, RestoreLuminance(EncodedLUTOutColor, OldLum), sqr(max3(EncodedLUTInColor)));
      // Restore the clipped ratio in HDR, it'd be overly dim otherwise
      //if (hdr) // TODO: pass in "hdR" param is used
         EncodedLUTOutColor *= lerp(1.0, max(NewLum / OldLum, 1.0), sqr(max3(EncodedLUTInColor)));
#else
      EncodedLUTOutColor = lerp(EncodedLUTOutColor, RestoreLuminance(EncodedLUTOutColor, max(OldLum, NewLum)), sqr(max3(EncodedLUTInColor))); // This only works when the LUT dimmed down or pre-clipped, but some LUTs boost highlights so it wouldn't help with them
#endif

      [branch] if (useDisplayGamma)
         EncodedLUTOutColor = linear_to_gamma(EncodedLUTOutColor, GCT_NONE);
      else
         EncodedLUTOutColor = LinearToSRGB(EncodedLUTOutColor);
   }
#endif

   return EncodedLUTOutColor;
}

float3 BlendSDRLUTs(float3 color, bool HighQuality = true, bool AllowNormalization = true)
{
#if LUMA_UE_LUT_COUNT == 0
   return color;
#else
   float3 result = color * LUTWeight(0);
#if LUMA_UE_LUT_COUNT >= 1
   result += SampleGradingLUT(SDRLUT1, SDRSampler1, color, HighQuality, AllowNormalization).rgb * LUTWeight(1);
#endif
#if LUMA_UE_LUT_COUNT >= 2
   result += SampleGradingLUT(SDRLUT2, SDRSampler2, color, HighQuality, AllowNormalization).rgb * LUTWeight(2);
#endif
#if LUMA_UE_LUT_COUNT >= 3
   result += SampleGradingLUT(SDRLUT3, SDRSampler3, color, HighQuality, AllowNormalization).rgb * LUTWeight(3);
#endif
#if LUMA_UE_LUT_COUNT >= 4
   result += SampleGradingLUT(SDRLUT4, SDRSampler4, color, HighQuality, AllowNormalization).rgb * LUTWeight(4);
#endif
   return result;
#endif
}

#if LUMA_UE_VERSION >= 408
bool WorkingIsSRGB()
{
#if LUMA_UE_VERSION >= 501
   return WorkingColorSpace.bIsSRGB != 0;
#elif GAME_STATE_OF_DECAY_2
   return WorkingColorSpaceIndex() == 0;
#else
   return true;
#endif
}

void GetWorkingAP1D65Matrices(out float3x3 toAP1, out float3x3 fromAP1)
{
   [branch] if (WorkingIsSRGB())
   {
      toAP1 = BT709_TO_AP1_D65_MAT;
      fromAP1 = AP1_D65_TO_BT709_MAT;
      return;
   }

   // The engine's ToAP1 and FromAP1 usually target D60. Adapt the working white directly to D65 instead.
   const float3x3 toXYZ = WorkingToXYZ();
   const float3 white = mul(toXYZ, float3(1.0, 1.0, 1.0));
   const float2 xy = white.xy / (white.x + white.y + white.z);
   toAP1 = mul(XYZ_2_AP1_D65, mul(ChromaticAdaptation(xy, D65xy), toXYZ));
   fromAP1 = mul(WorkingFromXYZ(), mul(ChromaticAdaptation(D65xy, xy), AP1_D65_2_XYZ));
}

// Applies the SDR LUTs (after the filmic curve), carrying their look over to HDR.
float3 ApplySDRLUTsLuma(float3 color, bool hdr)
{
   float3 target = color;
   float3 source = saturate(color);
   const float3 luminanceVec = WorkingToXYZ()[1];
   if (hdr)
   {
      source = LumaHDR::F2(color, MidGray, RelativeHDRPeak(), luminanceVec);
   }
   else
   {
      // Vanilla clipped the color before the LUTs (we could tonemap by max channel back to 1 in case the filmic tonemapper output exceeded 1)
      target = max(color, 0.0);
   }

   float3 graded = SRGBToLinear(BlendSDRLUTs(LinearToSRGB(source), true, true));
   
#if LUMA_UE_FORCE_CLIPPING // Skip reprojecting the LUT in SDR if we aren't doing a full gamut mapping
   if (!hdr && LumaSettings.GameSettings.RaisedBlacksReduction == 0.0)
      return graded;
#endif

   float3 black = BlendSDRLUTs(0.0, false, true); // We need to normalize these samples too for consistency
   float3 grey = BlendSDRLUTs(0.5, false, true);
   float3 white = BlendSDRLUTs(1.0, false, true);
   // Inverted or flattened channel curves can't be extrapolated, so they keep the LUTs result
   if (any(white <= grey) || any(grey <= black))
      return graded;

   float3x3 toAP1, fromAP1;
   GetWorkingAP1D65Matrices(toAP1, fromAP1);
   return LumaHDR::F3(target, source, graded, SRGBToLinear(black), LumaSettings.GameSettings.RaisedBlacksReduction, toAP1, fromAP1);
}
#endif

float3 ExpandColor(float3 color)
{
#if LUMA_UE_VERSION >= 419
   float luma = dot(color, AP1_RGB2Y);
   // The original division by zero poisoned the black texel in float LUTs.
   if (ExpandGamut != 0 && luma > 1e-10)
   {
      float3 chroma = color / luma - 1;
      float amount = (1 - exp2(-4 * dot(chroma, chroma))) * (1 - exp2(-4 * ExpandGamut * luma * luma));
      const float3x3 wideToXYZ = {
         0.5441691, 0.2395926, 0.1666943,
         0.2394656, 0.7021530, 0.0583814,
         -0.0023439, 0.0361834, 1.0552183 };
      float3x3 expand = mul(mul(XYZ_2_AP1_MAT, wideToXYZ), AP1ToSRGB());
      color = lerp(color, mul(expand, color), amount);
   }
#endif
   return color;
}

float3 ApplyOutputLevels(float3 color)
{
	const float3 OutputLevels = MappingPolynomial.xyz;
#if ENABLE_LUMA
	// Extend the curve linearly past +/-1 so the quadratic term can't reverse HDR highlights.
	return OutputLevels.x * (color * min(abs(color), 1.0)) + OutputLevels.y * color + OutputLevels.z;
#else
   return OutputLevels.x * (color * color) + OutputLevels.y * color + OutputLevels.z;
#endif
}

// Up to 4.7, this shader simply combined 4 SDR encoded LUTs with a fade/overlay value
float4 CombineLUTLegacy(float3 encoded)
{
   float4 color = float4(encoded, 0) * LUTWeight(0);
#if LUMA_UE_LUT_COUNT >= 1
   color += SampleSDRLUT(SDRLUT1, SDRSampler1, encoded) * LUTWeight(1);
#endif
#if LUMA_UE_LUT_COUNT >= 2
   color += SampleSDRLUT(SDRLUT2, SDRSampler2, encoded) * LUTWeight(2);
#endif
#if LUMA_UE_LUT_COUNT >= 3
   color += SampleSDRLUT(SDRLUT3, SDRSampler3, encoded) * LUTWeight(3);
#endif
#if LUMA_UE_LUT_COUNT >= 4
   color += SampleSDRLUT(SDRLUT4, SDRSampler4, encoded) * LUTWeight(4);
#endif

   color.rgb = lerp(color.rgb * ColorScale.rgb, OverlayColor.rgb, OverlayColor.a);
   
   color.rgb = ApplyOutputLevels(color.rgb);

   return color;
}

float4 CombineLUT(float3 encoded)
{
#if LUMA_UE_VERSION <= 407
   return CombineLUTLegacy(encoded);
#else
   const uint outputDevice = GetOutputDevice();

   // Print purple of the original HDR permutations as they are not supported and we want to make it clear
   if (outputDevice >= 3 && outputDevice <= 6)
      return float4(1, 0, 1, 0) * LUTOutputScale();

   const bool linearEXR = LUMA_UE_VERSION >= 419 && outputDevice == 7;
   const bool linearNoToneCurve = LUMA_UE_VERSION >= 423 && outputDevice == 8;
   const bool linearWithToneCurve = LUMA_UE_VERSION >= 425 && outputDevice == 9;
   const bool ignoreGamma = linearWithToneCurve;

   float3 sceneColor = exp2((encoded - 444.0 / 1023.0) * LUMA_UE_LOG_RANGE) * 0.18;
// From 4.07 to 4.15 the log encoding cut away some near black detail, this can help fix it (the same change needs to be mirrored in the shader that samples the LUT)
#if LUMA_UE_VERSION >= 416 || LUMA_UE_FIX_EARLY_LOG // Not tied to "ENABLE_LUMA", the consumers are patched to match
   // The linear value the log encoding maps 0 to (~0.00267 with the vanilla 14 stops range)
   static const float LogZero = exp2((-444.0 / 1023.0) * LUMA_UE_LOG_RANGE) * 0.18;
   sceneColor -= LogZero;
#if LUMA_UE_FIX_EARLY_LOG && ENABLE_LUMA // If Luma is not enabled, we fix the log encoding anyway, as it'd be mirrored in the tonemapper and rarely bring up issues
   // Vanilla clamped the input at "EarlyLogZero", flattening near black detail and raising black to the curve's value there.
   // Restore that floor gradually, unless the user asked to reduce raised blacks.
   static const float EarlyLogZero = exp2((-444.0 / 1023.0) * 14.0) * 0.18;
   sceneColor = max(sceneColor, EarlyLogZero * (1.0 - saturate(LumaSettings.GameSettings.RaisedBlacksReduction * 2.0)));
#endif
#endif
#if LUMA_UE_VERSION >= 508
   if (LUTShaper != 0) sceneColor = PQToLinearNits(encoded) / 100.0;
#elif LUMA_UE_VERSION >= 419
   // Before LUTShaper was explicit, these consumers selected PQ by output device.
   if (linearEXR || linearNoToneCurve || linearWithToneCurve)
      sceneColor = PQToLinearNits(encoded) / (LUMA_UE_VERSION >= 423 ? 100.0 : 1.0);
#endif

   float3 colorAP1 = mul(WorkingToAP1(), WhiteBalance(sceneColor));

   if (!UseLegacyTonemapper())
      colorAP1 = ExpandColor(colorAP1);

   colorAP1 = Grade(colorAP1);

#if LUMA_UE_VERSION >= 419
   if (linearEXR || linearNoToneCurve)
   {
      float3 graded = mul(WorkingFromAP1(), colorAP1);
#if LUMA_UE_VERSION >= 425
      graded = lerp(graded * ColorScale.rgb, OverlayColor.rgb, OverlayColor.a);
#endif
      if (linearEXR)
         graded = LinearNitsToPQ(mul(OutputGamutMatrix(), mul(WorkingToAP1(), graded)));
      return float4(graded * LUTOutputScale(), 0);
   }
#endif

   // Always use Filmic, including when the game's outer pass samples an ACES inner LUT.
   float3 film;
   bool lumaEnabled = false;
   bool lumaHDR = false;
#if ENABLE_LUMA
   lumaEnabled = true;
   lumaHDR = LumaSettings.DisplayMode == 1; // TODO: do the non luma (vanilla) path if HDR is off? Or we can just turn off "ENABLE_LUMA" in defines (which also affects branches we don't control live)... Highlights will look a bit softer in luma SDR as they aren't as clipped
#endif
#if LUMA_UE_VERSION < 500
   if (UseLegacyTonemapper())
   {
      float3 working = mul(WorkingFromAP1(), colorAP1);
      film = lumaEnabled ? LegacyFilmicToneMapLuma(working, RelativeHDRPeak(), lumaHDR) : LegacyFilmicToneMap(working);
   }
   else
#endif
   {
      if (lumaEnabled)
      {
         // Same (vanilla) AP1 as the SDR filmic curve
         float3 hdrAP1 = colorAP1;
#if LUMA_UE_VERSION >= 419
         float blueAmount = BlueCorrection;
#elif ENABLE_LUMA
         float blueAmount = 0.6; // Force blue correction with luma in older UE versions
#else
         float blueAmount = 0.0;
#endif
#if LUMA_UE_VERSION >= 426
         float curveAmount = ToneCurveAmount;
#else
         float curveAmount = 1.0;
#endif
         hdrAP1 = FilmicToneMapLuma(hdrAP1, RelativeHDRPeak(), blueAmount, curveAmount, lumaHDR); // TODO: is StateOfDecay2 supported here?
         film = mul(WorkingFromAP1(), hdrAP1);
      }
      else
      {
#if LUMA_UE_VERSION >= 419
         const float3x3 blue = {
            0.9404372683, -0.0183068787, 0.0778696104,
            0.0083786969, 0.8286599939, 0.1629613092,
            0.0005471261, -0.0008833746, 1.0003362486 };
         const float3x3 blueInverse = {
            1.06318, 0.0233956, -0.0865726,
            -0.0106337, 1.20632, -0.19569,
            -0.000590887, 0.00105248, 0.999538 };
         float3x3 ap0ToAP1 = mul(XYZ_2_AP1_MAT, AP0_2_XYZ_MAT);
         float3x3 ap1ToAP0 = mul(XYZ_2_AP0_MAT, AP1_2_XYZ_MAT);
         float3x3 blueAP1 = mul(ap0ToAP1, mul(blue, ap1ToAP0));
         float3x3 blueInverseAP1 = mul(ap0ToAP1, mul(blueInverse, ap1ToAP0));
         colorAP1 = lerp(colorAP1, mul(blueAP1, colorAP1), BlueCorrection);
#endif
#if LUMA_UE_VERSION < 419
         float3 mapped = FilmicToneMap(mul(WorkingFromAP1(), colorAP1));
#else
         float3 mapped = FilmicToneMap(colorAP1);
#endif
#if LUMA_UE_VERSION >= 426
         mapped = lerp(colorAP1, mapped, ToneCurveAmount);
#endif
#if LUMA_UE_VERSION >= 419
         mapped = lerp(mapped, mul(blueInverseAP1, mapped), BlueCorrection);
#endif
#if LUMA_UE_VERSION < 413
         // 4.8-4.12 FilmicToneMap returns in sRGB before its nonnegative clamp.
         film = mapped;
#else
         film = max(0, mul(WorkingFromAP1(), mapped));
#endif
      }
   }

#if LUMA_UE_LUT_COUNT > 0 && 1 // SDR LUTs
   if (lumaEnabled)
      film = ApplySDRLUTsLuma(film, lumaHDR);
   else
      film = SRGBToLinear(BlendSDRLUTs(LinearToSRGB(saturate(film)), false, false));
#endif

   film = ApplyOutputLevels(film);
#if !LUMA_UE_GEARBOX_OAK
   film = lerp(film * ColorScale.rgb, OverlayColor.rgb, OverlayColor.a);
#endif
   if (lumaEnabled)
   {
      if (!ignoreGamma)
         film = (pow(abs(film), InverseGamma.y) * Sign_Fast(film));

      Spectre::AdvancedGamutMapSettings settings = Spectre::GetAdvancedGamutMapDefaultSettings();
      settings.colorSpace = lumaHDR ? 1 : 0; // BT.2020 or BT.709
      settings.tonemapColorSpace = 1; // AP1
      settings.amount = lumaHDR ? 1.0 : 0.667;
      settings.highQualityDechromaAmount = lumaHDR ? 1.0 : 0.667;
      settings.liveHighQualityDechroma = true;
      settings.approximateHighQualityDechroma = true;

      if (!WorkingIsSRGB())
         film = mul(AP1_TO_BT709_MAT, mul(WorkingToAP1(), film));
      if (lumaHDR)
         film = mul(BT709_2_BT2020, film);

      film = Spectre::AdvancedGamutMap(film, RelativeHDRPeak(), settings);

      if (lumaHDR)
         film = mul(BT2020_2_BT709, film);
      if (!WorkingIsSRGB())
         film = mul(WorkingFromAP1(), mul(BT709_TO_AP1_MAT, film));
   }
   else
   {
      if (!ignoreGamma)
         film = pow(max(0, film), InverseGamma.y);
   }

   // sRGB output historically bypasses output gamut conversion when the
   // working gamut is sRGB; keep that cancellation exact for the common path.
   float3 output = film;

#if LUMA_UE_VERSION >= 501
   // Before 5.8 it'd only skip a useless sRGB->sRGB round trip if we were encoding with the sRGB transfer function, however the more inclusive is about the output gamut (done from 5.8)
   bool needsOutputGamutConversion = !WorkingColorSpace.bIsSRGB || outputDevice != 0;
#if LUMA_UE_VERSION >= 508 // Theoretically we should force this path as it fixed a bug but there's a non zero chance some games relied on that broken conversion
   needsOutputGamutConversion = !WorkingColorSpace.bIsSRGB || OutputGamut != 0;
#endif
#elif LUMA_UE_VERSION >= 413
   bool needsOutputGamutConversion = outputDevice != 0;
#else
   bool needsOutputGamutConversion = false;
#endif
   if (needsOutputGamutConversion)
   {
      float3x3 ap1ToOutput = OutputGamutMatrix();
      output = mul(ap1ToOutput, mul(WorkingToAP1(), film));
      
      // Prevent NaNs with negative pow below
      if (!lumaEnabled)
         output = max(0, output);
   }

   // Preserve extended gamut through gamma-space post effects; final display
   // composition owns output gamut mapping and paper-white scaling.
   if (!ignoreGamma)
   {
      float3 outputSign = 1.0;
      // Mirror whatever gamma we apply
      if (lumaHDR)
      {
         outputSign = Sign_Fast(output);
         output = abs(output);
      }

      // The vanilla HDR paths are handled at the top of the function
      if (outputDevice == 0)
         output = LinearToSRGB(output);
      else if (outputDevice == 1)
         output = LinearTo709(output);
      else if (outputDevice == 2)
         output = pow(output, InverseGamma.z);

      output *= outputSign;
   }

   return float4(output * LUTOutputScale(), 0);
#endif
}

// Original raster interfaces and compute coordinate parameters are retained.
// The output target must be upgraded to float before replacing this shader.
#if LUMA_UE_COMPUTE

#if LUMA_UE_LUT_2D

RWTexture2D<float4> OutputLUT : register(u0);
[numthreads(THREADGROUP_SIZE, THREADGROUP_SIZE, 1)]
void mainCS(uint3 id : SV_DispatchThreadID)
{
   if (id.x >= (uint)(GetLUTSize() * GetLUTSize()) || id.y >= (uint)GetLUTSize()) return;

   const float size = GetLUTSize();
   const float slice = floor(float(id.x) / size);
   const float3 encoded = float3(float(id.x) - slice * size, id.y, slice) / (size - 1.0);
   OutputLUT[id.xy] = PrepareOutputForStorage(CombineLUT(encoded));
}

#else // !LUMA_UE_LUT_2D

RWTexture3D<float4> OutputLUT : register(u0);
[numthreads(THREADGROUP_SIZE, THREADGROUP_SIZE, THREADGROUP_SIZE)]
void mainCS(uint3 id : SV_DispatchThreadID)
{
   if (any(id >= (uint)GetLUTSize())) return;

#if LUMA_UE_VERSION >= 508
   float3 encoded = float3(id) * GetInvLUTSizeMinusOne();
#else
   float3 encoded = float3(id) / (GetLUTSize() - 1.0);
#endif
   OutputLUT[id] = PrepareOutputForStorage(CombineLUT(encoded));
}

#endif // LUMA_UE_LUT_2D

#else // !LUMA_UE_COMPUTE

#if LUMA_UE_LUT_2D

float4 mainPS(noperspective float4 uv : TEXCOORD0) : SV_Target0
{
   return PrepareOutputForStorage(CombineLUT(DecodeRasterCoordinates(uv.xy, 0)));
}

#else // !LUMA_UE_LUT_2D

// Keep the unused position between UV and layer: it reserves the original
// input register for the slice index in the engine's raster interface.
float4 mainPS(noperspective float2 uv : TEXCOORD0, float4 position : SV_POSITION, uint layer : SV_RenderTargetArrayIndex) : SV_Target0
{
   return PrepareOutputForStorage(CombineLUT(DecodeRasterCoordinates(uv, layer)));
}

#endif // LUMA_UE_LUT_2D

#endif // LUMA_UE_COMPUTE
