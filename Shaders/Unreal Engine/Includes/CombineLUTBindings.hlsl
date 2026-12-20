#ifndef LUMA_COMBINELUTBINDINGS_HLSL
#define LUMA_COMBINELUTBINDINGS_HLSL
// Modified from Unreal Engine source code. Copyright Epic Games, Inc. All Rights Reserved.
// Licensed under the Unreal Engine EULA, not under the Luma license: see "Shaders/Unreal Engine/Unreal Engine EULA.md".

// UE 5 cbuffers are layed out differently
#if LUMA_UE_VERSION >= 500

// Stock D3D stable b0 offsets follow the C++ shader parameter structs.
// The offset columns are 5.0, 5.1, 5.2-5.5, 5.6-5.7, and 5.8-5.9.
#if LUMA_UE_VERSION == 500
#define UE_LUT_OFFSET(v500, v501, v502, v506, v508) v500
#elif LUMA_UE_VERSION == 501
#define UE_LUT_OFFSET(v500, v501, v502, v506, v508) v501
#elif LUMA_UE_VERSION <= 505
#define UE_LUT_OFFSET(v500, v501, v502, v506, v508) v502
#elif LUMA_UE_VERSION <= 507
#define UE_LUT_OFFSET(v500, v501, v502, v506, v508) v506
#else // 5.8 and potentially 5.9
#define UE_LUT_OFFSET(v500, v501, v502, v506, v508) v508
#endif

Texture2D Textures_1 : register(t0);
SamplerState Samplers_1 : register(s0);
Texture2D Textures_2 : register(t1);
SamplerState Samplers_2 : register(s1);
Texture2D Textures_3 : register(t2);
SamplerState Samplers_3 : register(s2);
Texture2D Textures_4 : register(t3);
SamplerState Samplers_4 : register(s3);

cbuffer CombineLUTParameters : register(b0)
{
   float4 LUTWeights[2] : packoffset(c5);
   float4 OverlayColor : packoffset(UE_LUT_OFFSET(c7, c13, c13, c15, c14));
   float3 ColorScale : packoffset(UE_LUT_OFFSET(c8, c14, c14, c16, c15));
   float4 ColorSaturation : packoffset(UE_LUT_OFFSET(c9, c15, c15, c17, c16));
   float4 ColorContrast : packoffset(UE_LUT_OFFSET(c10, c16, c16, c18, c17));
   float4 ColorGamma : packoffset(UE_LUT_OFFSET(c11, c17, c17, c19, c18));
   float4 ColorGain : packoffset(UE_LUT_OFFSET(c12, c18, c18, c20, c19));
   float4 ColorOffset : packoffset(UE_LUT_OFFSET(c13, c19, c19, c21, c20));
   float4 ColorSaturationShadows : packoffset(UE_LUT_OFFSET(c14, c20, c20, c22, c21));
   float4 ColorContrastShadows : packoffset(UE_LUT_OFFSET(c15, c21, c21, c23, c22));
   float4 ColorGammaShadows : packoffset(UE_LUT_OFFSET(c16, c22, c22, c24, c23));
   float4 ColorGainShadows : packoffset(UE_LUT_OFFSET(c17, c23, c23, c25, c24));
   float4 ColorOffsetShadows : packoffset(UE_LUT_OFFSET(c18, c24, c24, c26, c25));
   float4 ColorSaturationMidtones : packoffset(UE_LUT_OFFSET(c19, c25, c25, c27, c26));
   float4 ColorContrastMidtones : packoffset(UE_LUT_OFFSET(c20, c26, c26, c28, c27));
   float4 ColorGammaMidtones : packoffset(UE_LUT_OFFSET(c21, c27, c27, c29, c28));
   float4 ColorGainMidtones : packoffset(UE_LUT_OFFSET(c22, c28, c28, c30, c29));
   float4 ColorOffsetMidtones : packoffset(UE_LUT_OFFSET(c23, c29, c29, c31, c30));
   float4 ColorSaturationHighlights : packoffset(UE_LUT_OFFSET(c24, c30, c30, c32, c31));
   float4 ColorContrastHighlights : packoffset(UE_LUT_OFFSET(c25, c31, c31, c33, c32));
   float4 ColorGammaHighlights : packoffset(UE_LUT_OFFSET(c26, c32, c32, c34, c33));
   float4 ColorGainHighlights : packoffset(UE_LUT_OFFSET(c27, c33, c33, c35, c34));
   float4 ColorOffsetHighlights : packoffset(UE_LUT_OFFSET(c28, c34, c34, c36, c35));
#if LUMA_UE_VERSION >= 508
   float LUTInvMax : packoffset(c36.x);
#endif
#if LUMA_UE_VERSION >= 502
   float LUTSize : packoffset(UE_LUT_OFFSET(c35.x, c35.x, c35.x, c37.x, c36.y));
#endif
   // UE 5.8+: c36.z is reserved for an unused engine parameter.
   float WhiteTemp : packoffset(UE_LUT_OFFSET(c29.x, c35.x, c35.y, c37.y, c36.w));
   float WhiteTint : packoffset(UE_LUT_OFFSET(c29.y, c35.y, c35.z, c37.z, c37.x));
   float ColorCorrectionShadowsMax : packoffset(UE_LUT_OFFSET(c29.z, c35.z, c35.w, c37.w, c37.y));
   float ColorCorrectionHighlightsMin : packoffset(UE_LUT_OFFSET(c29.w, c35.w, c36.x, c38.x, c37.z));
   float ColorCorrectionHighlightsMax : packoffset(UE_LUT_OFFSET(c30.x, c36.x, c36.y, c38.y, c37.w));
   float BlueCorrection : packoffset(UE_LUT_OFFSET(c30.y, c36.y, c36.z, c38.z, c38.x));
   float ExpandGamut : packoffset(UE_LUT_OFFSET(c30.z, c36.z, c36.w, c38.w, c38.y));
   float ToneCurveAmount : packoffset(UE_LUT_OFFSET(c30.w, c36.w, c37.x, c39.x, c38.z));
   float FilmSlope : packoffset(UE_LUT_OFFSET(c31.x, c37.x, c37.y, c39.y, c39.x));
   float FilmToe : packoffset(UE_LUT_OFFSET(c31.y, c37.y, c37.z, c39.z, c39.y));
   float FilmShoulder : packoffset(UE_LUT_OFFSET(c31.z, c37.z, c37.w, c39.w, c39.z));
   float FilmBlackClip : packoffset(UE_LUT_OFFSET(c31.w, c37.w, c38.x, c40.x, c39.w));
   float FilmWhiteClip : packoffset(UE_LUT_OFFSET(c32.x, c38.x, c38.y, c40.y, c40.x));
   uint bIsTemperatureWhiteBalance : packoffset(UE_LUT_OFFSET(c32.z, c38.z, c38.w, c40.w, c40.y));
   float3 MappingPolynomial : packoffset(UE_LUT_OFFSET(c33, c39, c39, c41, c41));
   float3 InverseGamma : packoffset(UE_LUT_OFFSET(c34, c40, c40, c42, c42));
   uint OutputDevice : packoffset(UE_LUT_OFFSET(c34.w, c40.w, c40.w, c42.w, c42.w));
   uint OutputGamut : packoffset(UE_LUT_OFFSET(c35.x, c41.x, c41.x, c43.x, c43.x));
#if LUMA_UE_COMPUTE && !LUMA_UE_COMPUTE_FROM_PIXEL
#if LUMA_UE_VERSION >= 508
   float InvLUTSizeMinusOne : packoffset(c44.x);
#else
   float2 OutputExtentInverse : packoffset(UE_LUT_OFFSET(c36.x, c42.x, c42.x, c44.x, c44.x));
#endif
#endif
#if LUMA_UE_VERSION >= 508
   uint LUTShaper : packoffset(c43.z);
#endif
};
#undef UE_LUT_OFFSET
#if LUMA_UE_VERSION <= 501
static const float LUTSize = LUMA_UE_LUT_SIZE;
#endif

#else

// Source-order declarations, including otherwise unused slots.
// Keep ABI branches even when the corresponding math can be shared.
// These use the global bindings, which go into cb0 unless it was already taken.
#if LUMA_UE_VERSION < 500
#define DECLARE_SCALAR_ARRAY(T, N, C) T N[C]
#else
#define DECLARE_SCALAR_ARRAY(T, N, C) T##4 N[((C) + 3) / 4]
#endif
Texture2D PostprocessInput0;
SamplerState PostprocessInput0Sampler;
Texture2D PostprocessInput1;
SamplerState PostprocessInput1Sampler;
Texture2D PostprocessInput2;
SamplerState PostprocessInput2Sampler;
Texture2D PostprocessInput3;
SamplerState PostprocessInput3Sampler;
Texture2D PostprocessInput4;
SamplerState PostprocessInput4Sampler;
Texture2D PostprocessInput5;
SamplerState PostprocessInput5Sampler;
Texture2D PostprocessInput6;
SamplerState PostprocessInput6Sampler;
#if LUMA_UE_VERSION >= 420
Texture2D PostprocessInput7;
SamplerState PostprocessInput7Sampler;
Texture2D PostprocessInput8;
SamplerState PostprocessInput8Sampler;
Texture2D PostprocessInput9;
SamplerState PostprocessInput9Sampler;
Texture2D PostprocessInput10;
SamplerState PostprocessInput10Sampler;
#endif
#if LUMA_UE_LEADING_REGISTERS > 0
// Unused globals some games declare before the stock parameters, shifting every following one.
// UE 4.11-4.21 "InstancedStereo.usf" declares "bool bIsInstancedStereo" when the project enables "vr.InstancedStereo" (one register),
// other engines added more globals to common includes.
// Padding for the globals the game declared before the stock parameters (in common headers, not meant for tonemapping). We assume the LUT never reads them.
float4 LeadingRegisters[LUMA_UE_LEADING_REGISTERS];
#endif
float4 PostprocessInput0Size;
float4 PostprocessInput1Size;
float4 PostprocessInput2Size;
float4 PostprocessInput3Size;
float4 PostprocessInput4Size;
float4 PostprocessInput5Size;
float4 PostprocessInput6Size;
#if LUMA_UE_VERSION >= 420
float4 PostprocessInput7Size;
float4 PostprocessInput8Size;
float4 PostprocessInput9Size;
float4 PostprocessInput10Size;
#endif
float4 PostprocessInput0MinMax;
float4 PostprocessInput1MinMax;
float4 PostprocessInput2MinMax;
float4 PostprocessInput3MinMax;
float4 PostprocessInput4MinMax;
float4 PostprocessInput5MinMax;
float4 PostprocessInput6MinMax;
#if LUMA_UE_VERSION <= 407
Texture2D EyeAdaptation;
#endif
#if LUMA_UE_VERSION >= 420
float4 PostprocessInput7MinMax;
float4 PostprocessInput8MinMax;
float4 PostprocessInput9MinMax;
float4 PostprocessInput10MinMax;
#endif
float4 ViewportSize;
#if LUMA_UE_VERSION <= 408
float4 ViewportRect;
#endif
#if LUMA_UE_VERSION >= 409
uint4 ViewportRect;
#endif
#if LUMA_UE_VERSION <= 422
SamplerState BilinearTextureSampler0;
SamplerState BilinearTextureSampler1;
#endif
#if (LUMA_UE_VERSION >= 423 && LUMA_UE_VERSION <= 425)
SamplerState BilinearTextureSampler;
#endif
float4 ScreenPosToPixel;
#if LUMA_UE_VERSION >= 419
float4 SceneColorBufferUVViewport;
#endif
#if LUMA_UE_VERSION <= 423
float4 MappingPolynomial;
#endif
#if GAME_STATE_OF_DECAY_2
// State of Decay 2 inserted 3 registers before "InverseGamma". The z of the first selects the working color space (see "WorkingColorSpaceIndex()").
float4 StateOfDecay2Parameters[3];
#endif
#if LUMA_UE_VERSION <= 407
half2 InverseGamma;
#endif
#if LUMA_UE_VERSION >= 424
float3 MappingPolynomial;
#endif
#if LUMA_UE_VERSION >= 408
half3 InverseGamma;
#endif
#if LUMA_UE_VERSION <= 427
half4 ColorMatrixR_ColorCurveCd1;
half4 ColorMatrixG_ColorCurveCd3Cm3;
half4 ColorMatrixB_ColorCurveCm2;
half4 ColorCurve_Cm0Cd0_Cd2_Ch0Cm1_Ch3;
half4 ColorCurve_Ch1_Ch2;
half4 ColorShadow_Luma;
half4 ColorShadow_Tint1;
half4 ColorShadow_Tint2;
#endif
#if (LUMA_UE_VERSION >= 408 && LUMA_UE_VERSION <= 415) || LUMA_UE_VERSION >= 426
float FilmSlope;
float FilmToe;
float FilmShoulder;
float FilmBlackClip;
float FilmWhiteClip;
#endif
#if (LUMA_UE_VERSION >= 416 && LUMA_UE_VERSION <= 425)
float FilmSlope;
float FilmToe;
float FilmShoulder;
float FilmBlackClip;
float FilmWhiteClip;
#endif
#if LUMA_UE_VERSION <= 423
Texture2D Texture1;
SamplerState Texture1Sampler;
Texture2D Texture2;
SamplerState Texture2Sampler;
Texture2D Texture3;
SamplerState Texture3Sampler;
Texture2D Texture4;
SamplerState Texture4Sampler;
#endif
#if LUMA_UE_VERSION >= 424
Texture2D Textures_1;
SamplerState Samplers_1;
Texture2D Textures_2;
SamplerState Samplers_2;
Texture2D Textures_3;
SamplerState Samplers_3;
Texture2D Textures_4;
SamplerState Samplers_4;
#endif
#if LUMA_UE_VERSION <= 427
float LUTWeights[5];
#endif
#if LUMA_UE_VERSION >= 500
DECLARE_SCALAR_ARRAY(float, LUTWeights, 5);
#endif
half3 ColorScale;
half4 OverlayColor;
#if (LUMA_UE_VERSION >= 500 && LUMA_UE_VERSION <= 507)
uint bUseMobileTonemapper;
#endif
#if LUMA_UE_VERSION >= 427
uint bIsTemperatureWhiteBalance;
#endif
#if (LUMA_UE_VERSION >= 424 && LUMA_UE_VERSION <= 427)
uint bUseMobileTonemapper;
#endif
#if LUMA_UE_VERSION >= 502
float LUTSize;
#endif
#if LUMA_UE_VERSION >= 408
float WhiteTemp;
float WhiteTint;
#endif
#if (LUMA_UE_VERSION >= 408 && LUMA_UE_VERSION <= 413)
float3 ColorSaturation;
float3 ColorContrast;
float3 ColorGamma;
float3 ColorGain;
float3 ColorOffset;
#endif
#if LUMA_UE_VERSION >= 414
float4 ColorSaturation;
float4 ColorContrast;
float4 ColorGamma;
float4 ColorGain;
float4 ColorOffset;
float4 ColorSaturationShadows;
float4 ColorContrastShadows;
float4 ColorGammaShadows;
float4 ColorGainShadows;
float4 ColorOffsetShadows;
float4 ColorSaturationMidtones;
float4 ColorContrastMidtones;
float4 ColorGammaMidtones;
float4 ColorGainMidtones;
float4 ColorOffsetMidtones;
float4 ColorSaturationHighlights;
float4 ColorContrastHighlights;
float4 ColorGammaHighlights;
float4 ColorGainHighlights;
float4 ColorOffsetHighlights;
float ColorCorrectionShadowsMax;
float ColorCorrectionHighlightsMin;
#endif
#if GAME_GROUNDED && LUMA_UE_VERSION == 427 && (!LUMA_UE_COMPUTE || LUMA_UE_COMPUTE_FROM_PIXEL)
// Grounded's native HDR inputs occupy c65.zw and c66.xy. Luma only needs the fields that follow.
float2 ReservedHDROutputParameters0;
float2 ReservedHDROutputParameters1;
#endif
#if LUMA_UE_VERSION >= 500
float ColorCorrectionHighlightsMax;
#endif
#if (LUMA_UE_VERSION >= 501 && LUMA_UE_VERSION <= 507)
float4 ACESMinMaxData;
float4 ACESMidData;
float4 ACESCoefsLow_0;
float4 ACESCoefsHigh_0;
float ACESCoefsLow_4;
float ACESCoefsHigh_4;
float ACESSceneColorMultiplier;
#endif
#if (LUMA_UE_VERSION >= 504 && LUMA_UE_VERSION <= 507)
float ACESGamutCompression;
#endif
#if (LUMA_UE_VERSION >= 506 && LUMA_UE_VERSION <= 507)
Texture2D<float> ACESReachTable;
#endif
#if LUMA_UE_VERSION == 506
Texture2D<float3> ACESGamutTable;
#endif
#if LUMA_UE_VERSION == 507
Texture2D<float> ACESGamutTable;
#endif
#if (LUMA_UE_VERSION >= 506 && LUMA_UE_VERSION <= 507)
Texture2D<float> ACESGammaTable;
#endif
#if (LUMA_UE_VERSION >= 408 && LUMA_UE_VERSION <= 411) || LUMA_UE_VERSION >= 413
uint OutputDevice;
#endif
#if LUMA_UE_VERSION == 412
int OutputDevice;
#endif
#if LUMA_UE_VERSION >= 413
uint OutputGamut;
#endif
#if (LUMA_UE_VERSION >= 413 && LUMA_UE_VERSION <= 414)
uint ACESInversion;
#endif
#if LUMA_UE_VERSION >= 501
float OutputMaxLuminance;
#endif
#if LUMA_UE_VERSION >= 419
#if LUMA_UE_GEARBOX_OAK
uint4 GearboxHDRParameters; // c66 is unused by Luma. Blue Correction and Expand Gamut start at c67.
#elif GAME_GTA_TRILOGY && LUMA_UE_VERSION == 426
float2 ReservedHDROutputParameters; // GTA uses c66.xy for native HDR peak and white roll-off.
#endif
float BlueCorrection;
float ExpandGamut;
#endif
#if (LUMA_UE_VERSION >= 416 && LUMA_UE_VERSION <= 423)
#if LUMA_UE_COMPUTE && !LUMA_UE_COMPUTE_FROM_PIXEL
float4 CombineLUTsComputeParams;
#endif
#endif
#if LUMA_UE_VERSION >= 426
float ToneCurveAmount;
#endif
#if (LUMA_UE_VERSION >= 424 && LUMA_UE_VERSION <= 507)
#if LUMA_UE_COMPUTE && !LUMA_UE_COMPUTE_FROM_PIXEL
float2 OutputExtentInverse;
#endif
#endif
#if LUMA_UE_VERSION <= 407
static const float LUTSize = 16;
#elif LUMA_UE_VERSION < 502
static const float LUTSize = LUMA_UE_LUT_SIZE;
#endif

#endif // LUMA_UE_VERSION >= 500

#if LUMA_UE_VERSION >= 501
// Generated FWorkingColorSpaceShaderParameters. Override the slot for forks.
#ifndef LUMA_UE_WORKING_CB
#define LUMA_UE_WORKING_CB b1
#endif
struct FWorkingColorSpace
{
   row_major float4x4 ToXYZ;
   row_major float4x4 FromXYZ;
   row_major float4x4 ToAP1;
   row_major float4x4 FromAP1;
   row_major float4x4 ToAP0;
#if LUMA_UE_VERSION >= 506
   row_major float4x4 FromAP0;
#endif
   uint bIsSRGB;
};
cbuffer WorkingColorSpaceBuffer : register(LUMA_UE_WORKING_CB)
{
   FWorkingColorSpace WorkingColorSpace;
};
#endif

#endif