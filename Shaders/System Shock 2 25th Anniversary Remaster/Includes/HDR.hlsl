#ifndef SS2_HDR_HLSL
#define SS2_HDR_HLSL

// Shared HDR helpers for the final composite variants and the videos.
#include "Common.hlsl"
#include "../../Includes/ColorGradingLUT.hlsl"
#include "../../Includes/CInfinityRolloff.hlsl"
#include "../../Includes/Reinhard.hlsl"
#include "../../Includes/MacLeodBoynton.hlsl"

#include "DevFlags.hlsl" // "IsBypassed()" and the development bypass bits

// Decodes a gamma space color exactly like the display composition will ("POST_PROCESS_SPACE_TYPE" 0)
float3 DecodeLikeDisplayComposition(float3 color)
{
#if GAMMA_CORRECTION_RANGE_TYPE == 1
	return ColorGradingLUTTransferFunctionOutCorrected(color, VANILLA_ENCODING_TYPE, GAMMA_CORRECTION_TYPE);
#else
	return ColorGradingLUTTransferFunctionOut(color, GAMMA_CORRECTION_TYPE);
#endif
}
// The exact inverse of "DecodeLikeDisplayComposition()" (only for "GAMMA_CORRECTION_TYPE" 0 and 1, the others aren't invertible)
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
#if GAMMA_CORRECTION_TYPE >= 2
	return gamma_to_linear(color, GCT_MIRROR);
#else
	return DecodeLikeDisplayComposition(color);
#endif
}

// The ceiling of the hue correction's soft clip reference (linear, 1 = SDR white), Thief: The Dark Project Remastered's value
static const float HueReferenceCeiling = 5.0;

// SDR Tonemap (SDR only, an option): the original clipped every channel at SDR white; this rolls each channel off smoothly towards it instead,
// identity up to 0.8 (white lands at ~0.93), so anything brighter keeps some detail. Per channel like the original clip, so bright colors turn
// and whiten the same way. As in the Thief: The Dark Project Remastered Luma mod. With it on, the material shaders don't clip in SDR (see
// "ClipLikeVanillaInSDR()") and the ambient occlusion leaves the light above white alone, as in HDR.
bool SDRTonemapActive()
{
	return LumaSettings.DisplayMode != 1 && LumaSettings.GameSettings.SDRTonemap > 0.0;
}
float3 SDRTonemap(float3 linearColor)
{
	return Tonemap::CInfinityRollOff::Apply(linearColor, (float3)1.0, (float3)0.8, 1.0);
}

// The game's scene, from the final composite (gamma space, vanilla SDR range plus what the upgraded buffers kept above it), to HDR:
// hue and saturation correction, then a highlight rolloff to the display peak (Luma C-infinity rolloff by max channel in BT.2020, anchored at paper white so the SDR range is untouched),
// then the "UI_DRAW_TYPE" 2 scene scale, re-encoded so the display composition decodes back exactly these values.
// "boostedShare" (0-1, the boost mask, see "WriteBoostMask()") is how much of the pixel the deliberate boosts above SDR white make up (HDR lighting,
// HDR reflections, emissives): without them the pixel is "gammaColor * (1 - boostedShare)", what vanilla drew and then clipped.
float3 FinalSceneToHDR(float3 gammaColor, float boostedShare)
{
	if (LumaSettings.DisplayMode != 1) // SDR: none of the HDR processing
	{
		float3 sdrColor = saturate(gammaColor); // The original's output: its 8 bit buffers clipped at SDR white
		if (SDRTonemapActive())
			sdrColor = EncodeLikeDisplayComposition(SDRTonemap(DecodeForHDR(max(gammaColor, 0.0))));
		return sdrColor;
	}

	float3 linearColor = DecodeForHDR(gammaColor);

	// Hue correction: the game's buffers were 8 bit, so anything above 1 was clipped per channel (often after every draw), which changed its color
	// (e.g. an object lit at (1.5, 4.9, 1.2) showed as white, not neon green). Pull hue and saturation towards what vanilla showed, keeping the HDR
	// brightness. Colors within the SDR range are their own reference, so there's no seam.
	// The boosts scale what vanilla drew, so the reference is vanilla's clipped color scaled back up by them: a boosted light keeps its own hue and
	// saturation (they never clipped in vanilla), and the correction only acts on what vanilla itself clipped. The scaled reference matters, as the
	// saturation is restored as an absolute amount, which a darker reference has less of.
	const float unboostedScale = max(1.0 - saturate(boostedShare), 1e-3);
	const float3 vanillaGamma = saturate(gammaColor * unboostedScale);
	if (any(gammaColor > 1.0) && (LumaSettings.GameSettings.HueCorrection > 0.0 || LumaSettings.GameSettings.ChrominanceCorrection > 0.0))
	{
		float3 vanillaLinear;
		if (IsBypassed(SS2_BYPASS_MB_HUE_CORRECTION)) // Oklab towards the hard clipped color
		{
			if (any(gammaColor * unboostedScale > 1.0))
				linearColor = RestoreHueAndChrominance(linearColor, DecodeForHDR(vanillaGamma / unboostedScale), LumaSettings.GameSettings.HueCorrection, LumaSettings.GameSettings.ChrominanceCorrection, 0.0, FLT_MAX, 0.0);
		}
		else
		{
			// The reference is a soft version of the clip (per channel Reinhard, identity up to SDR white, then towards a ceiling), as in the
			// Thief: The Dark Project Remastered Luma mod: a hard clip turns everything far above white into white, which has no hue to restore
			// (a 5x green robot was only pulled towards white), the soft clip keeps turning it towards the primaries the way vanilla did around 1.
			// Hue and purity are then taken from it in MacLeod-Boynton (cone space): its hue lines follow the dominant wavelength, so very bright
			// blues don't drift towards purple as they can in Oklab. Same sliders: hue strength and purity (saturation) strength.
			vanillaLinear = Reinhard::ReinhardPiecewise(DecodeForHDR(max(gammaColor * unboostedScale, 0.0)), HueReferenceCeiling, 1.0);
			if (any(gammaColor * unboostedScale > 1.0))
			{
				const float3 referenceLinear = DecodeForHDR(EncodeLikeDisplayComposition(vanillaLinear) / unboostedScale);
				linearColor = BT2020_To_BT709(MacLeodBoynton::HueAndPurityEmulationBT2020(BT709_To_BT2020(linearColor), BT709_To_BT2020(referenceLinear),
					LumaSettings.GameSettings.HueCorrection, LumaSettings.GameSettings.ChrominanceCorrection));
			}
		}
	}

	float3 colorBT2020 = BT709_To_BT2020(linearColor);

	if (!IsBypassed(SS2_BYPASS_HIGHLIGHT_ROLLOFF))
	{
		const float peak = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
		colorBT2020 = Tonemap::CInfinityRollOff::MaxChannel(colorBT2020, max(peak, 1.001), 1.0, max(LumaSettings.GameSettings.ShoulderStrength, 0.01)); // Anchored at paper white (needs peak > anchor: a peak below paper white is a user misconfiguration)
	}
	colorBT2020 = max(colorBT2020, 0.0); // Hard BT.2020 cap (scaling by a positive factor can't leave the gamut, this only guards against float error)
	linearColor = BT2020_To_BT709(colorBT2020);

#if UI_DRAW_TYPE == 2 // The display composition multiplies everything by the UI paper white, the UI then blends at its own brightness on top of the scene
	linearColor *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
#endif

#if DEVELOPMENT
	if (IsBypassed(SS2_DEBUG_SHOW_BOOSTS)) // Magenta by how much of the pixel is boosted
		linearColor = lerp(linearColor, float3(1.0, 0.0, 1.0), saturate(boostedShare));
#endif

	return EncodeLikeDisplayComposition(linearColor);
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

// Cubic B-spline upscale with texel loads: smooth, no ringing, and it doesn't depend on the bound sampler.
// The final composites' bloom sampler is POINT (measured), so sampling the half resolution Luma Bloom through it showed 2x2 pixel blocks.
float3 SampleBSplineBicubic(Texture2D<float4> tex, float2 uv)
{
	uint width, height;
	tex.GetDimensions(width, height);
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
}

// Luma Bloom: replaces the game's bloom (added in gamma space) with the Luma pyramid bloom, added in linear.
// "gammaScene" is the composite's scene texture, "lumaBloom" the sampled Luma Bloom (linear, built from the same scene). Returns the gamma space composite.
float3 AddLumaBloom(float3 gammaScene, float3 lumaBloom)
{
	return EncodeLikeDisplayComposition(DecodeForHDR(gammaScene) + max(lumaBloom, 0.0) * LumaSettings.GameSettings.LumaBloomIntensity);
}

// The final composites' bloom, shared by all four variants: the game's bloom added to the scene (gamma space, scaled by "bloomScale"), or the Luma Bloom
// (see "AddLumaBloom()") when it's on, which replaces the game's bloom (its passes are skipped then, so the game's texture is never sampled).
float3 ComposeFinalBloom(float3 scene, Texture2D<float4> bloomTex, SamplerState bloomSamp, Texture2D<float4> lumaBloomTex, float2 uv, float bloomScale)
{
#if TONEMAP_TYPE >= 1
	float3 composed;
	if (LumaSettings.GameSettings.LumaBloom > 0.0)
	{
		composed = AddLumaBloom(scene, SampleBSplineBicubic(lumaBloomTex, uv));
	}
	else
	{
		// The game's bloom sampler is POINT, which showed the half resolution bloom as 2x2 blocks, so it's upscaled with "SampleBSplineBicubic()" instead
		composed = SampleBSplineBicubic(bloomTex, uv) * bloomScale + scene;
	}
	return composed;
#else
	return bloomTex.Sample(bloomSamp, uv).rgb * bloomScale + scene;
#endif
}

#endif // SS2_HDR_HLSL
