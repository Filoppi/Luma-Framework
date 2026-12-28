#ifndef SS2_HDR_HLSL
#define SS2_HDR_HLSL

// Shared HDR helpers for the final composite variants and the videos.
#include "Common.hlsl"
#include "../../Includes/ColorGradingLUT.hlsl"
#include "../../Includes/CInfinityRolloff.hlsl"
#include "Prism.hlsl"
#include "PrismPrimaries.hlsl"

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
static const float PrismShoulderStrength = 1.5;

float3 FinalSceneToHDRLinear(float3 linearColor, float boostedShare)
{
	static const float3x3 insetSets[4] = { SS2_PRISM_INSET, PRISM_DEFAULT_INSET, PRISM_HIGH_INTEGRATION_INSET, PRISM_LOW_INTEGRATION_INSET };
	static const float3x3 outsetSets[4] = { SS2_PRISM_OUTSET, PRISM_DEFAULT_OUTSET, PRISM_HIGH_INTEGRATION_OUTSET, PRISM_LOW_INTEGRATION_OUTSET };
	static const float3x3 insetToXYZSets[4] = { SS2_PRISM_INSET_TO_XYZ, PRISM_DEFAULT_INSET_TO_XYZ, PRISM_HIGH_INTEGRATION_INSET_TO_XYZ, PRISM_LOW_INTEGRATION_INSET_TO_XYZ };
	const int primaries = (int)round(LumaSettings.GameSettings.PrismPrimaries);
	const int primariesIndex = (primaries >= 1 && primaries <= 3) ? primaries : 0;
	const float3x3 insetMatrix = insetSets[primariesIndex];
	const float3x3 outsetMatrix = outsetSets[primariesIndex];
	const float3x3 insetToXYZ = insetToXYZSets[primariesIndex];
	const Prism::Config prismConfig = Prism::config::CreateResolved(
		LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits, PrismAnchorIn, PrismAnchorOut, insetMatrix, outsetMatrix, insetToXYZ, PrismShoulderStrength,
		Prism::CONTRAST_FUNCTION_POW,
		LumaSettings.GameSettings.PrismHighlights, LumaSettings.GameSettings.PrismShadows, LumaSettings.GameSettings.PrismContrast,
		LumaSettings.GameSettings.PrismSaturation, LumaSettings.GameSettings.PrismHighlightSaturation, LumaSettings.GameSettings.PrismBlowout,
		LumaSettings.GameSettings.PrismFlare * PrismFlareScale, LumaSettings.GameSettings.PrismHighlightDefinition, LumaSettings.GameSettings.PrismShadowSoftness, LumaSettings.GameSettings.PrismWhiteClip,
		Prism::SHOULDER_CINFINITY_REINHARD, Prism::GAMUT_CLIP_P3, LumaSettings.GameSettings.PrismGamutGuard > 0.5);
	if (!IsBypassed(SS2_DEBUG_PRISM_INPUT))
		linearColor = Prism::BT709(linearColor, prismConfig);

#if UI_DRAW_TYPE == 2 // The display composition multiplies everything by the UI paper white, the UI then blends at its own brightness on top of the scene
	linearColor *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
#endif

	if (IsBypassed(SS2_DEBUG_SHOW_BOOSTS)) // Magenta by how much of the pixel is boosted
		linearColor = lerp(linearColor, float3(1.0, 0.0, 1.0), saturate(boostedShare));

	return EncodeLikeDisplayComposition(linearColor);
}

float3 FinalSceneToHDR(float3 gammaColor, float3 linearScene, bool hasLinear, float boostedShare)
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
		result = FinalSceneToHDRLinear(hasLinear ? linearScene : DecodeForHDR(gammaColor), boostedShare);
	}
	return result;
}

float LoadBoostMask(Texture2D<float> mask, float2 uv)
{
	uint width, height;
	mask.GetDimensions(width, height);
	return mask.Load(int3(uv * float2(width, height), 0));
}

// Limited-range 8-bit Y'CbCr to R'G'B': BT.709 for HD (>576p) and BT.601 for SD (untagged Theora videos).
float3 VideoYCbCrToRGB(float3 ycbcr, bool hd)
{
	const float kr = hd ? 0.2126 : 0.299;
	const float kb = hd ? 0.0722 : 0.114;
	const float kg = 1.0 - kr - kb;
	const float y = (ycbcr.x * 255.0 - 16.0) / 219.0;
	const float cb = (ycbcr.y * 255.0 - 128.0) / 224.0;
	const float cr = (ycbcr.z * 255.0 - 128.0) / 224.0;
	const float r = y + 2.0 * (1.0 - kr) * cr;
	const float b = y + 2.0 * (1.0 - kb) * cb;
	const float g = (y - kr * r - kb * b) / kg;
	return float3(r, g, b);
}

// 1: 4 bilinear fetches via linear clamp sampler at s2 (bound by main.cpp); 0: 16 texel loads.
#ifndef SS2_BLOOM_LINEAR_SAMPLER
#define SS2_BLOOM_LINEAR_SAMPLER 1
#endif
#if SS2_BLOOM_LINEAR_SAMPLER
SamplerState uLumaLinearClampSampler : register(s2);
#endif

// Cubic B-spline upscale (the game's bloom sampler is POINT).
float3 SampleBSplineBicubic(Texture2D<float4> tex, float2 uv)
{
	uint width, height;
	tex.GetDimensions(width, height);
#if SS2_BLOOM_LINEAR_SAMPLER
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
	// Texel centers sit at +0.5: base - 1 + w1 / g0 and base + 1 + w3 / g1 are the two blend positions, in texels
	const float2 uv0 = (base + 0.5 - 1.0 + w1 / g0) / size;
	const float2 uv1 = (base + 0.5 + 1.0 + w3 / g1) / size;
	const float3 t00 = tex.SampleLevel(uLumaLinearClampSampler, float2(uv0.x, uv0.y), 0).rgb;
	const float3 t10 = tex.SampleLevel(uLumaLinearClampSampler, float2(uv1.x, uv0.y), 0).rgb;
	const float3 t01 = tex.SampleLevel(uLumaLinearClampSampler, float2(uv0.x, uv1.y), 0).rgb;
	const float3 t11 = tex.SampleLevel(uLumaLinearClampSampler, float2(uv1.x, uv1.y), 0).rgb;
	return g0.y * (g0.x * t00 + g1.x * t10) + g1.y * (g0.x * t01 + g1.x * t11);
#else
	const int2 maxTexel = int2(width, height) - 1;

	const float2 samplePos = uv * float2(width, height) - 0.5;
	const int2 base = int2(floor(samplePos));
	const float2 f = samplePos - base;
	const float2 invF = 1.0 - f;
	const float2 w0 = invF * invF * invF / 6.0;
	const float2 w1 = (4.0 + 3.0 * f * f * f - 6.0 * f * f) / 6.0;
	const float2 w2 = (4.0 + 3.0 * invF * invF * invF - 6.0 * invF * invF) / 6.0;
	const float2 w3 = f * f * f / 6.0;
	const float4 wx = float4(w0.x, w1.x, w2.x, w3.x);
	const float4 wy = float4(w0.y, w1.y, w2.y, w3.y);

	float3 result = 0.0;
	[unroll]
	for (int y = 0; y < 4; y++)
	{
		[unroll]
		for (int x = 0; x < 4; x++)
		{
			const int2 texel = clamp(base + int2(x - 1, y - 1), 0, maxTexel);
			result += tex.Load(int3(texel, 0)).rgb * (wx[x] * wy[y]);
		}
	}
	return result;
#endif
}

float3 AddLumaBloomLinear(float3 gammaScene, float3 lumaBloom)
{
	return DecodeForHDR(gammaScene) + max(lumaBloom, 0.0) * LumaSettings.GameSettings.LumaBloomIntensity;
}

#if TONEMAP_TYPE >= 1
float3 ComposeFinalBloom(float3 scene, Texture2D<float4> bloomTex, Texture2D<float4> lumaBloomTex, float2 uv, float bloomScale, bool wantLinear, out float3 linearScene)
{
	float3 result;
	linearScene = 0.0;
	if (LumaSettings.GameSettings.LumaBloom > 0.0)
	{
		const float3 linearComposite = AddLumaBloomLinear(scene, SampleBSplineBicubic(lumaBloomTex, uv));
		if (wantLinear)
		{
			linearScene = linearComposite;
			result = 0.0;
		}
		else
		{
			result = EncodeLikeDisplayComposition(linearComposite);
		}
	}
	else
	{
		result = SampleBSplineBicubic(bloomTex, uv) * bloomScale + scene;
	}
	return result;
}
#else
float3 ComposeFinalBloom(float3 scene, Texture2D<float4> bloomTex, SamplerState bloomSamp, float2 uv, float bloomScale)
{
	return bloomTex.Sample(bloomSamp, uv).rgb * bloomScale + scene;
}
#endif

#endif // SS2_HDR_HLSL
