#ifndef Q2_HDR_HLSL
#define Q2_HDR_HLSL

#include "Common.hlsl"
#include "../../Includes/ColorGradingLUT.hlsl"
#include "Prism.hlsl"
#include "DevFlags.hlsl"
#include "SDRTonemap.hlsl"

float3 DecodeLikeDisplayComposition(float3 color)
{
#if GAMMA_CORRECTION_RANGE_TYPE == 1
	return ColorGradingLUTTransferFunctionOutCorrected(color, VANILLA_ENCODING_TYPE, GAMMA_CORRECTION_TYPE);
#else
	return ColorGradingLUTTransferFunctionOut(color, GAMMA_CORRECTION_TYPE);
#endif
}

float3 EncodeLikeDisplayComposition(float3 color)
{
#if GAMMA_CORRECTION_TYPE >= 2
	return linear_to_gamma(color, GCT_MIRROR);
#elif GAMMA_CORRECTION_RANGE_TYPE == 1
	return ColorGradingLUTTransferFunctionInCorrected(color, GAMMA_CORRECTION_TYPE, VANILLA_ENCODING_TYPE);
#else
	return ColorGradingLUTTransferFunctionIn(color, GAMMA_CORRECTION_TYPE, true);
#endif
}

float3 DecodeForHDR(float3 color)
{
	return DecodeLikeDisplayComposition(color);
}

static const float PrismAnchorIn = 0.18;
static const float PrismAnchorOut = 0.175;
static const float PrismFlareScale = 0.1;

float3 FinalSceneToHDRLinear(float3 linearColor)
{
	const Prism::Config prismConfig = Prism::config::CreateResolved(
		LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits, PrismAnchorIn, PrismAnchorOut,
		PRISM_DEFAULT_INSET, PRISM_DEFAULT_OUTSET, PRISM_DEFAULT_INSET_TO_XYZ,
		LumaSettings.GameSettings.PrismHighlights, LumaSettings.GameSettings.PrismShadows, LumaSettings.GameSettings.PrismContrast,
		LumaSettings.GameSettings.PrismSaturation, LumaSettings.GameSettings.PrismHighlightSaturation, LumaSettings.GameSettings.PrismBlowout,
		LumaSettings.GameSettings.PrismFlare * PrismFlareScale, LumaSettings.GameSettings.PrismHighlightDefinition,
		LumaSettings.GameSettings.PrismShadowSoftness, LumaSettings.GameSettings.PrismWhiteClip,
		Prism::GAMUT_CLIP_P3, LumaSettings.GameSettings.PrismGamutGuard > 0.5);
	if (!IsBypassed(Q2_DEBUG_PRISM_INPUT))
		linearColor = Prism::BT709(linearColor, prismConfig);

#if UI_DRAW_TYPE == 2
	linearColor *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
#endif

	return EncodeLikeDisplayComposition(linearColor);
}

float3 FinalSceneToHDR(float3 gammaColor, float3 linearScene, bool hasLinear)
{
	float3 result;
	if (LumaSettings.DisplayMode != 1)
	{
		result = saturate(gammaColor);
		if (SDRTonemapActive())
			result = EncodeLikeDisplayComposition(SDRTonemap(DecodeForHDR(max(gammaColor, 0.0))));
	}
	else
	{
		result = FinalSceneToHDRLinear(hasLinear ? linearScene : DecodeForHDR(max(gammaColor, 0.0)));
	}
	return result;
}

SamplerState uLumaLinearClampSampler : register(s2);

// 4-tap bilinear cubic B-spline upscale.
float3 SampleBSplineBicubic(Texture2D<float4> tex, float2 uv)
{
	uint width, height;
	tex.GetDimensions(width, height);
	const float2 size = float2(width, height);
	const float2 samplePos = uv * size - 0.5;
	const float2 base = floor(samplePos);
	const float2 f = samplePos - base;
	const float2 invF = 1.0 - f;
	const float2 w0 = invF * invF * invF / 6.0;
	const float2 w1 = (4.0 + 3.0 * f * f * f - 6.0 * f * f) / 6.0;
	const float2 w2 = (4.0 + 3.0 * invF * invF * invF - 6.0 * invF * invF) / 6.0;
	const float2 w3 = f * f * f / 6.0;
	const float2 g0 = w0 + w1;
	const float2 g1 = w2 + w3;
	const float2 uv0 = (base + 0.5 - 1.0 + w1 / g0) / size;
	const float2 uv1 = (base + 0.5 + 1.0 + w3 / g1) / size;
	const float3 t00 = tex.SampleLevel(uLumaLinearClampSampler, float2(uv0.x, uv0.y), 0).rgb;
	const float3 t10 = tex.SampleLevel(uLumaLinearClampSampler, float2(uv1.x, uv0.y), 0).rgb;
	const float3 t01 = tex.SampleLevel(uLumaLinearClampSampler, float2(uv0.x, uv1.y), 0).rgb;
	const float3 t11 = tex.SampleLevel(uLumaLinearClampSampler, float2(uv1.x, uv1.y), 0).rgb;
	return g0.y * (g0.x * t00 + g1.x * t10) + g1.y * (g0.x * t01 + g1.x * t11);
}

float3 AddLumaBloomLinear(float3 gammaScene, float3 lumaBloom)
{
	return DecodeForHDR(max(gammaScene, 0.0)) + max(lumaBloom, 0.0) * LumaSettings.GameSettings.LumaBloomIntensity;
}

#endif
