#ifndef SS2_HDR_HLSL
#define SS2_HDR_HLSL

// Shared HDR helpers for the final composite variants and the videos.
#include "Common.hlsl"
#include "../../Includes/ColorGradingLUT.hlsl"
#include "../../Includes/CInfinityRolloff.hlsl"
#include "Prism.hlsl"
#include "PrismPrimaries.hlsl"

#include "DevFlags.hlsl" // "IsBypassed()" and the development bypass bits
#include "SDRTonemap.hlsl" // "SDRTonemapActive()" and "SDRTonemap()"

// Decodes a gamma space color exactly like the display composition will ("POST_PROCESS_SPACE_TYPE" 0), for every "GAMMA_CORRECTION_TYPE"
float3 DecodeLikeDisplayComposition(float3 color)
{
#if GAMMA_CORRECTION_RANGE_TYPE == 1
	return ColorGradingLUTTransferFunctionOutCorrected(color, VANILLA_ENCODING_TYPE, GAMMA_CORRECTION_TYPE);
#else
	return ColorGradingLUTTransferFunctionOut(color, GAMMA_CORRECTION_TYPE);
#endif
}
// The exact inverse of "DecodeLikeDisplayComposition()" (only for "GAMMA_CORRECTION_TYPE" 0 and 1, the others aren't invertible:
// for those it's the plain gamma 2.2 encode, an approximation, so what the display composition decodes then is only close to "color")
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
// Decodes the way the display composition does (see above), also the base of the HDR conversions below
float3 DecodeForHDR(float3 color)
{
	return DecodeLikeDisplayComposition(color);
}

// Prism's anchors (scene referred, see "Prism.hlsl"). Both are shipped decisions: the input anchor is mid grey (0.18, linear), the output anchor sits
// a hair below it (0.175, so mid grey lands slightly darker than the scene had it; Prism's own default is out = in). "PrismFlareScale" maps the
// 0-1 "PrismFlare" slider to Prism's "deep_shadow"; "PrismShoulderStrength" is the compression strength Prism's (removed) anchored shoulder used, still a CreateResolved() argument.
static const float PrismAnchorIn = 0.18;
static const float PrismAnchorOut = 0.175;
static const float PrismFlareScale = 0.1;
static const float PrismShoulderStrength = 1.5;

// The HDR display mode's scene (linear, the final composite's scene plus bloom) to HDR: the Prism tone mapper (scene referred, maps the scene to the display's
// peak white), then the "UI_DRAW_TYPE" 2 scene scale, re-encoded so the display composition decodes back exactly these values.
// "boostedShare" (0-1, the boost mask, see "WriteBoostMask()") is how much of the pixel the deliberate boosts above SDR white make up (only used by the debug view).
float3 FinalSceneToHDRLinear(float3 linearColor, float boostedShare)
{

	// Uniform pick of the primaries set (0 = SS2, 1 = Prism default, 2 = high integration, 3 = low integration, anything else = SS2)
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

// The game's scene, from the final composite (gamma space, vanilla SDR range plus what the upgraded buffers kept above it), to the output: SDR keeps the
// original's clip (or the SDR Tonemap rolloff), HDR goes through "FinalSceneToHDRLinear()".
// "linearScene" is the HDR scene when the caller already has it in linear ("hasLinear", then "gammaColor" isn't read in HDR): that skips an encode and a decode.
float3 FinalSceneToHDR(float3 gammaColor, float3 linearScene, bool hasLinear, float boostedShare)
{
	float3 result;
	if (LumaSettings.DisplayMode != 1) // SDR: none of the HDR processing
	{
		result = saturate(gammaColor); // The original's output: its 8 bit buffers clipped at SDR white
		if (SDRTonemapActive())
			result = EncodeLikeDisplayComposition(SDRTonemap(DecodeForHDR(max(gammaColor, 0.0))));
	}
	else
	{
		result = FinalSceneToHDRLinear(hasLinear ? linearScene : DecodeForHDR(gammaColor), boostedShare);
	}
	return result;
}

// The boost mask (bound by the mod at t3 of the final composites, null when the boosts are off: then 0), read by UV as the scene may differ in size
float LoadBoostMask(Texture2D<float> mask, float2 uv)
{
	uint width, height;
	mask.GetDimensions(width, height);
	return mask.Load(int3(uv * float2(width, height), 0));
}

// Videos: 8 bit limited range Y'CbCr (sampled as UNORM, so code / 255) to gamma space R'G'B'.
// The game's videos are Theora with an "undefined" color space in the header (Theora defines BT.601), but the HD ones were transcoded by ffmpeg
// from BT.709 masters without a matrix conversion: decoded with BT.601, the Atari logo's red (Y'CbCr 63/108/240) comes out as 233/-28/14 (clipped
// to a darker crimson), with BT.709 as 255/-1/12. Like video players do with untagged video, pick BT.709 above 576 lines and BT.601 below
// (the 320x240 original intro measures closer to BT.601). The vanilla decode also used rounded coefficients and 16/256 and 128/256 offsets.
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

// HOST SIDE OPTION (on: main.cpp binds the linear clamp sampler at s2 for every bloom final composite draw with the Luma tonemap type, Luma Bloom or the game's bloom):
// "SS2_BLOOM_LINEAR_SAMPLER" 1 makes "SampleBSplineBicubic()" use 4 bilinear fetches (the standard B-spline trick, the same result as the 16 loads up to the 8 bit
// fractional weights of hardware bilinear filtering, with the same edge clamp) instead of 16 loads. The mod must then bind one linear clamp sampler at s2
// of those draws (D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, CLAMP u/v/w, no LOD bias or anisotropy, MaxLOD = D3D11_FLOAT32_MAX).
// If the host can't create the sampler, s2 keeps what the game left (or D3D11's default, linear clamp, when null): there is no 16 load fallback at run time.
#ifndef SS2_BLOOM_LINEAR_SAMPLER
#define SS2_BLOOM_LINEAR_SAMPLER 1
#endif
#if SS2_BLOOM_LINEAR_SAMPLER
SamplerState uLumaLinearClampSampler : register(s2);
#endif

// Cubic B-spline upscale: smooth, no ringing. With the sampler path (the default, SS2_BLOOM_LINEAR_SAMPLER 1) it needs the linear clamp sampler at s2; with texel loads (0) it doesn't depend on the bound sampler.
// The final composites' bloom sampler is POINT (measured), so sampling the half resolution Luma Bloom through it showed 2x2 pixel blocks.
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

// Luma Bloom: replaces the game's bloom (added in gamma space) with the Luma pyramid bloom, added in linear.
// "gammaScene" is the composite's scene texture, "lumaBloom" the sampled Luma Bloom (linear, built from the same scene). Returns the linear composite.
float3 AddLumaBloomLinear(float3 gammaScene, float3 lumaBloom)
{
	return DecodeForHDR(gammaScene) + max(lumaBloom, 0.0) * LumaSettings.GameSettings.LumaBloomIntensity;
}

// The final composites' bloom, shared by all four variants: the game's bloom added to the scene (gamma space, scaled by "bloomScale"), or the Luma Bloom
// (see "AddLumaBloomLinear()") when it's on, which replaces the game's bloom (its passes are skipped then, so the game's texture is never sampled).
// Returns the gamma space composite. With "wantLinear" (the HDR display mode with Luma Bloom, which skips the gamma space round trip) and the Luma Bloom on,
// the composite comes out in "linearScene" instead (and the return value is 0); otherwise "linearScene" is 0.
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
		// The game's bloom sampler is POINT, which showed the half resolution bloom as 2x2 blocks, so it's upscaled with "SampleBSplineBicubic()" instead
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
