// Luma-Framework - Filippo Tarpini (Pumbo) - Gamma Studios - 2026
// Standalone Spectre LMS color helpers: color space matrices, MacLeod-Boynton gamut mapping and hue/chroma restoration. No Unreal or Luma runtime/shader dependencies.
// Input/output: linear BT.709 (colorSpace 0) or BT.2020 (colorSpace 1), D65.
// Helpers are isolated in this namespace; including this file does not enable it in any game.

#ifndef SRC_SPECTRE_HLSL
#define SRC_SPECTRE_HLSL

namespace Spectre
{
static const float3x3 XYZ_2_sRGB_MAT =
{
	 3.2409699419, -1.5373831776, -0.4986107603,
	-0.9692436363,  1.8759675015,  0.0415550574,
	 0.0556300797, -0.2039769589,  1.0569715142,
};

static const float3x3 sRGB_2_XYZ_MAT =
{
	0.4123907993, 0.3575843394, 0.1804807884,
	0.2126390059, 0.7151686788, 0.0721923154,
	0.0193308187, 0.1191947798, 0.9505321522,
};

// REC 2020 primaries
static const float3x3 XYZ_2_Rec2020_MAT =
{
	 1.7166511880, -0.3556707838, -0.2533662814,
	-0.6666843518,  1.6164812366,  0.0157685458,
	 0.0176398574, -0.0427706133,  0.9421031212,
};

static const float3x3 Rec2020_2_XYZ_MAT =
{
	0.6369580483, 0.1446169036, 0.1688809752,
	0.2627002120, 0.6779980715, 0.0593017165,
	0.0000000000, 0.0280726930, 1.0609850577,
};

static const float MidGrey = 0.18;
static const float Pi = 3.14159265358979323846;
static const float FLT_EPSILON_VALUE = 1.192092896e-7;
static const float FLT_MAX_VALUE = 3.402823466e+38;
float min3(float3 x) { return min(x.x, min(x.y, x.z)); }
float max3(float3 x) { return max(x.x, max(x.y, x.z)); }
float Square(float x) { return x * x; }
float3 Select(bool3 condition, float3 a, float3 b)
{
    return float3(condition.x ? a.x : b.x, condition.y ? a.y : b.y, condition.z ? a.z : b.z);
}
float3 SignFast(float3 x) { return Spectre::Select(x >= 0.0, 1.0, -1.0); }
float GetLuminance(float3 color, float3 weights) { return dot(color, weights); }
static const float3 sRGB_RGB2Y = sRGB_2_XYZ_MAT[1];
float SafeDivision(float quotient, float dividend, int fallbackMode = 0)
{
	float result = 0; // We get warning 4000 if just directly return values
	if (dividend == 0)
	{
		if (fallbackMode == 0)
			result = 0;
		else if (fallbackMode == 1)
			result = 1;
		else if (fallbackMode == 2)
			result = sign(quotient); // This will return 0 for 0
		else
			result = FLT_MAX_VALUE * sign(quotient);
	}
	else
	{
		result = quotient / dividend;
	}
	return result;
}

float3 RestoreLuminance(float3 targetColor, float sourceColorLuminance, bool safe = false, float3 LuminanceVec = sRGB_RGB2Y)
{
	float targetColorLuminance = Spectre::GetLuminance(targetColor, LuminanceVec);
	// Handles negative values and gives more tolerance for divisions by small numbers
	if (safe)
	{
		targetColorLuminance = max(targetColorLuminance, 0.0);
		sourceColorLuminance = max(sourceColorLuminance, 0.0);
		return targetColor * (targetColorLuminance <= (FLT_EPSILON_VALUE * 10.0) ? 0.0 : (sourceColorLuminance / targetColorLuminance)); // Empyrically found threshold. Note that this will zero the target color, flattining its RGB ratio (it might have had dithering)
	}
	return targetColor * Spectre::SafeDivision(sourceColorLuminance, targetColorLuminance, 1);
}
float3 RestoreLuminance(float3 targetColor, float3 sourceColor, bool safe = false, float3 LuminanceVec = sRGB_RGB2Y)
{
	return Spectre::RestoreLuminance(targetColor, Spectre::GetLuminance(sourceColor, LuminanceVec), safe, LuminanceVec);
}

float3 CorrectNegativeLuminance(float3 Color, float3 LuminanceVec)
{
	float colorLuminance = dot(Color, LuminanceVec);
	if (colorLuminance < 0)
	{
		float3 positiveColor = max(Color, 0.0);
		float3 negativeColor = min(Color, 0.0);
		float positiveLuminance = dot(positiveColor, LuminanceVec);
		float negativeLuminance = dot(negativeColor, LuminanceVec);
		float negativePositiveLuminanceRatio = positiveLuminance / -negativeLuminance;
		negativeColor *= negativePositiveLuminanceRatio;
		Color = positiveColor + negativeColor;
	}
	return Color;
}

float3 CorrectOutOfRangeColor(float3 Color, float3 LuminanceVec, bool FixNegatives = true, bool RecoverInvalidNegatives = true, bool FixPositives = true, float TargetRange = 1.0)
{
	float minChannel = min(Color.r, min(Color.g, Color.b));
	if (FixNegatives && minChannel < 0.0) // Optional "optimization" branch ("desaturateAlpha" will then need saturating)
	{
		float colorLuminance = dot(Color, LuminanceVec);
		// Desaturate (move towards luminance/grayscale) until we are not out of gamut anymore (until no channel is below 0)
		if (colorLuminance >= 0.0)
		{
			float desaturateAlpha = (minChannel - colorLuminance) != 0.0 ? (minChannel / (minChannel - colorLuminance)) : 0.0; // Both division elements are meant to be negative so the ratio resolves to a positive value
			Color = lerp(Color, colorLuminance, desaturateAlpha); // Note: can produce slightly below 0 results, clamp if needed
		}
		else if (RecoverInvalidNegatives)
		{
			Color = Spectre::CorrectNegativeLuminance(Color, LuminanceVec);
		}
		else
		{
			// Snap to 0 if the overall luminance was zero (or possibly less), there's nothing to salvage, no valid information on rgb ratio
			// (though we need to be careful with this as sometimes colors got subtracted and then expected the final result to clip away negative values, due to storing the result in UNORM render targets)
			Color = 0.0;
		}
	}
	
	float maxChannel = max(Color.r, max(Color.g, Color.b)); // This is guaranteed to be >= "colorLuminance"
	if (FixPositives && maxChannel > TargetRange) // Optional "optimization" branch
	{
		float colorLuminance = dot(Color, LuminanceVec); // Expected to be > 0 if we got here, otherwise run "FixNegatives".
		
		// Find out the required desaturation amounts to contain the color within the max range value.
		float colorLuminanceInExcess = colorLuminance - TargetRange;
		float maxColorInExcess = maxChannel - TargetRange; // This is guaranteed to be >= "colorLuminanceInExcess"
		float excessDiff = maxColorInExcess - colorLuminanceInExcess; // Equals "maxChannel - colorLuminance"
		float desaturateAlpha = saturate((excessDiff != 0.f) ? (maxColorInExcess / excessDiff) : 0.0); // Fall back to zero in case of division by zero
		// Desaturate to contain rgb within the peak, on each channel
		Color = lerp(Color, colorLuminance, desaturateAlpha);
	}
	
	return Color;
}

float3 RemapClamped(float3 input, float3 oldMin, float3 oldMax, float3 newMin, float3 newMax)
{
	float3 range = newMax - newMin;
	float3 t = (input - oldMin) / (oldMax - oldMin);
	t = min(max(t, 0.0), 1.0); // Avoids NaN if oldMin matches oldMax, and also clamps to 0-1 range
	return (t * range) + newMin;
}
// Same as "Inverse" in "Matrices.ush"
float3x3 Invert3x3Matrix(float3x3 m)
{
	float a = m[0][0], b = m[0][1], c = m[0][2];
	float d = m[1][0], e = m[1][1], f = m[1][2];
	float g = m[2][0], h = m[2][1], i = m[2][2];

	float A = (e * i - f * h);
	float B = -(d * i - f * g);
	float C = (d * h - e * g);
	float D = -(b * i - c * h);
	float E = (a * i - c * g);
	float F = -(a * h - b * g);
	float G = (b * f - c * e);
	float H = -(a * f - c * d);
	float I = (a * e - b * d);

	float determinant = a * A + b * B + c * C;
	float determinantInv = determinant != 0.0 ? (1.0 / determinant) : 0.0;

	return float3x3(
		A, D, G,
		B, E, H,
		C, F, I) * determinantInv;
}

// Matrix inverses are computed from the constant forward matrices.

static const float3x3 XYZ_TO_STOCKMAN_SHARP_LMS_MAT = float3x3(
	0.2670502842655792f, 0.8471990148492798f, -0.03470416612462053f,
	-0.38706882411220156f, 1.165429935890458f, 0.10302286696614202f,
	0.026727793989083093f, -0.02729131667566509f, 0.5333267257603284f);
static const float3x3 STOCKMAN_SHARP_LMS_TO_XYZ_MAT = Spectre::Invert3x3Matrix(XYZ_TO_STOCKMAN_SHARP_LMS_MAT);

// Stockman-Sharpe LMS with the D65 cone response baked into the basis (von Kries normalization).
// D65 (as defined by the Rec.709 white, so RGB 1,1,1) maps to LMS (1,1,1).
static const float3x3 XYZ_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT = float3x3(
	0.251170364669537f, 0.796821040998207f, -0.032640512198087f,
	-0.425473823241958f, 1.281063985665263f, 0.113244803918194f,
	0.046167105907037f, -0.047140482593608f, 0.921218991783887f);
static const float3x3 STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_XYZ_MAT = Spectre::Invert3x3Matrix(XYZ_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT);

// Precomposed D65 RGB <-> LMS matrices. Every RGB -> LMS row sums to 1, so RGB (1,1,1)
// maps exactly to LMS (1,1,1) without a separate XYZ conversion or white normalization.
static const float3x3 BT709_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT = float3x3(
	0.272384613661028f, 0.655785461393932f, 0.071829924945040f,
	0.099131797131435f, 0.777532251537043f, 0.123335951331522f,
	0.026822901663191f, 0.092599732286571f, 0.880577366050238f);
static const float3x3 STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_BT709_MAT = Spectre::Invert3x3Matrix(BT709_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT);

static const float3x3 BT2020_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT = float3x3(
	0.369310041666997f, 0.575650302463699f, 0.055039655869304f,
	0.065526804564893f, 0.810207291483287f, 0.124265903951820f,
	0.017022694903083f, 0.000576485558522f, 0.982400819538395f);
static const float3x3 STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_BT2020_MAT = Spectre::Invert3x3Matrix(BT2020_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT);

// D65 AP1 calibration basis.
static const float3x3 AP1_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT = float3x3(
	0.374835722054423f, 0.572244504912924f, 0.052919773032653f,
	0.064759295485921f, 0.809244335522444f, 0.125996368991635f,
	0.012330490629006f, -0.021910260717447f, 1.009579770088441f);
static const float3x3 STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_AP1_MAT = Spectre::Invert3x3Matrix(AP1_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT);

// Vanilla UE AP1 has a D60 white point
// AP1 uses its native D65 matrix when available. Otherwise the D60 -> D65 CAT is baked in.
static const float3x3 AP1_D60_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT = float3x3(
	0.377285231693600f, 0.569492722062977f, 0.053222046243424f,
	0.064785726670009f, 0.809466593571917f, 0.125747679758074f,
	0.012535893047625f, -0.024607216979607f, 1.012071323931982f);
static const float3x3 STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_AP1_D60_MAT = float3x3(
	3.010152356006568f, -2.114589970240810f, 0.104437614234238f,
	-0.234240988377839f, 1.395283917530780f, -0.161042929152940f,
	-0.042980139630366f, 0.060116640373702f, 0.982863499256664f);

// Note: this might be slightly more accurate than the xy definitions of D65 color spaces.
static const float2 WHITE_POINT_D65 = float2(0.31272f, 0.32903f);

// CIE 170-2 weights re-expressed in the D65-normalized LMS basis. Baking the original
// D65 cone response into the weights preserves the existing MacLeod-Boynton coordinates.
// These deliberately do NOT sum to 1 (they sum to ~1.07): MacLeod-Boynton's achromatic axis is L+M
// only, so the S weight is a scale for the "s" axis and not a luminance contribution.
// The two useful normalizations are separate, don't merge them:
//  - "CIE1702_MB_NORMALIZED_WEIGHTS" sums to 1, so it's a luminance vector that returns 1 for LMS (1,1,1).
//  - "STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_XYZ_MAT[1]" is the true CIE Y in this basis, and also sums to 1 (this it has negative luminance on blue).
// The MB "y" for white is L+M = ~1.0504. Scaling all three weights only rescales "y" (hue and chroma are
// ratios, so they are invariant), so there is nothing to gain from forcing it to 1.
static const float3 CIE1702_MB_WEIGHTS = float3(0.733520922080110f, 0.316880938403037f, 0.021513083542556f);
static const float3 CIE1702_MB_NORMALIZED_WEIGHTS = CIE1702_MB_WEIGHTS / dot(1.0, CIE1702_MB_WEIGHTS);

// Turns MB more perceptual, usually without any issues alongside it (e.g. no blue->purple shifts)
// 3 matches Oklab and it might be the most accurate we can get. However values like 2.4 might actually work better for some (all?) cases (unrelated to display gamma!).
// A cube root also allows us to do some tricks to find gamut mapping intersections, like Oklab.
static const float MB_GAMMA = 3.0;

// Hue and Chroma remain unchanged if the LMS input is scaled linearly. Even if "MACLEOD_BOYNTON_PERCEPTUAL_SPACE" is enabled.
float3 LMSToMacLeodBoynton(float3 lms, bool safe = true)
{
	float3 lmsWeighted = CIE1702_MB_WEIGHTS * lms;
	// We do this after the luminance weighting, otherwise we get some glitches. Results look more accurate too.
	if (safe)
		lmsWeighted = pow(abs(lmsWeighted), 1.0 / MB_GAMMA) * Spectre::SignFast(lmsWeighted); // pow*abs is rarely useful, we could also do max, but hue/purity adjustments could occasionally generate negative LMS values so this is just simpler
	else
		lmsWeighted = pow(lmsWeighted, 1.0 / MB_GAMMA);
	const float y = lmsWeighted.x + lmsWeighted.y; // L+M luminance (achromatic axis)
	float yNormalize = y;
	if (safe && y <= 1e-12) // Risky to skip this, but we can if we know all inputs have a valid luminance
	{
		// Snap to white D65 chromaticity when approaching division by 0. D65 is (1,1,1) in this LMS basis.
		lmsWeighted = CIE1702_MB_WEIGHTS;
		lmsWeighted = pow(lmsWeighted, 1.0 / MB_GAMMA);
		yNormalize = lmsWeighted.x + lmsWeighted.y;
	}

	float l = lmsWeighted.x / yNormalize; // L/(L+M) chromaticity ("red–green" axis)
	float s = lmsWeighted.z / yNormalize; // S/(L+M) chromaticity ("yellow–blue" axis)
	float3 lsy = float3(l, s, y);

	return lsy;
}
float3 MacLeodBoyntonToLMS(float3 lsy, bool safe = true)
{
	float l = lsy.x;			// L/(L+M) chromaticity ("red–green" axis)
	float s = lsy.y;			// S/(L+M) chromaticity ("yellow–blue" axis)
	// Clamp to avoid everything going negative (usually not necessary!)
	float y = lsy.z;			// L+M luminance (achromatic axis)
	if (safe)
		y = max(y, 0.0);

	float L = l * y;
	float M = (1.0 - l) * y;
	float S = s * y;
	float3 lmsWeighted = float3(L, M, S);
	if (MB_GAMMA == 3.0)
		lmsWeighted = lmsWeighted * lmsWeighted * lmsWeighted;
	else if (safe)
		lmsWeighted = pow(abs(lmsWeighted), MB_GAMMA) * Spectre::SignFast(lmsWeighted);
	else
		lmsWeighted = pow(lmsWeighted, MB_GAMMA);
	float3 lms = lmsWeighted / CIE1702_MB_WEIGHTS;

	return lms;
}

float3 MacLeodBoyntonToRGB(float3 lsy, float3x3 xyzToTargetRGB = XYZ_2_sRGB_MAT, bool safe = true)
{
	float3 lms = Spectre::MacLeodBoyntonToLMS(lsy, safe);
	return mul(xyzToTargetRGB, mul(STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_XYZ_MAT, lms));
}

// The default normalized weights return luminance 1 for D65 LMS (1,1,1)
// We could use "STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_XYZ_MAT[1]" for the actual CIE Y but the blue channel would be negative, this is safer.
float LMSToLuminance(float3 lms, bool normalized = true)
{
	return dot(lms, normalized ? CIE1702_MB_NORMALIZED_WEIGHTS : CIE1702_MB_WEIGHTS);
}

float3 BT709ToLMS(float3 rgb)
{
	return mul(BT709_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT, rgb);
}
float3 LMSToBT709(float3 lms)
{
	return mul(STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_BT709_MAT, lms);
}
float3 BT2020ToLMS(float3 rgb)
{
	return mul(BT2020_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT, rgb);
}
float3 LMSToBT2020(float3 lms)
{
	return mul(STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_BT2020_MAT, lms);
}
float3 AP1ToLMS(float3 rgb)
{
	return mul(AP1_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT, rgb);
}
float3 LMSToAP1(float3 lms)
{
	return mul(STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_AP1_MAT, lms);
}
float3 AP1D60ToLMS(float3 rgb)
{
	return mul(AP1_D60_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT, rgb);
}
float3 LMSToAP1D60(float3 lms)
{
	return mul(STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_AP1_D60_MAT, lms);
}

// 0 sRGB/BT.709
// 1 BT.2020
float3 RGBToLMS(float3 rgb, uint colorSpace)
{
	return (colorSpace == 0) ? Spectre::BT709ToLMS(rgb) : Spectre::BT2020ToLMS(rgb);
}
float3 LMSToRGB(float3 lms, uint colorSpace)
{
	return (colorSpace == 0) ? Spectre::LMSToBT709(lms) : Spectre::LMSToBT2020(lms);
}
// targetRGBToXYZ must express the source RGB space relative to D65.
float3 RGBToLMS(float3 rgb, float3x3 targetRGBToXYZ)
{
	float3 xyz = mul(targetRGBToXYZ, rgb);
	return mul(XYZ_TO_STOCKMAN_SHARP_LMS_D65_NORMALIZED_MAT, xyz);
}
float3 LMSToRGB(float3 lms, float3x3 xyzToTargetRGB)
{
	float3 xyz = mul(STOCKMAN_SHARP_LMS_D65_NORMALIZED_TO_XYZ_MAT, lms);
	return mul(xyzToTargetRGB, xyz);
}

float3 WhiteD65MacLeodBoynton()
{
	float3 lms = Spectre::BT709ToLMS(1.0);
	return Spectre::LMSToMacLeodBoynton(lms);
}

static const uint MBChromaLimitLivePerSampleIterations = 10;

// Reduces chroma until in range. Perceived luminance and hue are unchanged.
// Note: if there's no smoothing factor, this might flatten some gradients where the only increasing factor is chrominance.
// 
// Uses live perceptual chroma search; no pre-baked LUT is required.
float3 GamutMapPurityMB(float3 rgb, uint colorSpace = 0, bool limitCeiling = false, uint tonemapColorSpace = 0, float peakWhite = 1.0, float smoothing = 0.0, bool highQuality = true, bool live = false, float3x3 xyzToCustomRGB = XYZ_2_sRGB_MAT, float3x3 customRGBToXYZ = sRGB_2_XYZ_MAT, uint iterations = MBChromaLimitLivePerSampleIterations)
{
	live = true;
	if (live)
		smoothing = 0.0;

	// 0 Rec.709, 1 Rec.2020, 2+ Custom
	float3x3 xyzToTargetRGB = (colorSpace == 0) ? XYZ_2_sRGB_MAT : XYZ_2_Rec2020_MAT;
	float3x3 targetRGBToXYZ = (colorSpace == 0) ? sRGB_2_XYZ_MAT : Rec2020_2_XYZ_MAT;
	// Only the live mode supports custom color spaces
	if (live && colorSpace >= 2)
	{
		xyzToTargetRGB = xyzToCustomRGB;
		targetRGBToXYZ = customRGBToXYZ;
	}
	float3 rgbLuminanceVec = targetRGBToXYZ[1];
	
	// Safety and speed, for an invisible accuracy cost
	const float peakWhiteThreshold = peakWhite * 1.00001;

	if (limitCeiling)
	{
		if (live)
		{
			float luminance = dot(rgb, rgbLuminanceVec);
			// Fallback to 1 if it's too small
			if (luminance <= 1e-6)
				luminance = 1.0;

			// Force the luminance to be contained within the peak, otherwise desaturating isn't guaranteed to bring back the color in range.
			// Usually it'd be if we tonemapper either by luminance or per channel, however there might be small floating point errors.
			float normalization = max(luminance, peakWhite) / peakWhite;
			rgb /= normalization;
		}
		
		if (smoothing <= 0.0 && Spectre::min3(rgb) >= 0.0 && Spectre::max3(rgb) <= peakWhiteThreshold)
			return rgb;
	}
	else
	{
		// If already inside the target gamut, leave value untouched
		if (smoothing <= 0.0 && Spectre::min3(rgb) >= 0.0)
			return rgb;
	}
	
	float3 mb		= Spectre::LMSToMacLeodBoynton(Spectre::RGBToLMS(rgb, targetRGBToXYZ));
	float3 mbWhite  = Spectre::WhiteD65MacLeodBoynton();
	float2 mbOffset	= mb.xy - mbWhite.xy; // This represents the hue (angle) and chroma/purity (length)

	// Fast path. Find the desaturation amount from rgb linear, and then apply it on the perceptual MB chroma.
	// This isn't very accurate and often undershoots or overshoots (~10% for 1 iteration), but it's very fast.
	// "smoothing" is ignored.
	if (!highQuality && live)
	{
		uint lowQualityIterations = max(iterations / 4u, 1u); // Arbitrary divisor
		// MB chroma converges to the neutral one at this MB luminance. Unlike the display luminance, it can't collapse to 0 on deep blue, which breaks gradients.
		const float neutralLuminance = dot(Spectre::MacLeodBoyntonToRGB(float3(mbWhite.xy, mb.z), xyzToTargetRGB), rgbLuminanceVec);
		[unroll]
		for (uint i = 0; i < lowQualityIterations; ++i)
		{
			// Code from "CorrectOutOfRangeColor()"
			float minChannel = Spectre::min3(rgb);
			float maxChannel = Spectre::max3(rgb);
			float colorLuminance = dot(rgb, rgbLuminanceVec);
			float chromaScale = 1.0;

			float floorLuminance = max(colorLuminance, neutralLuminance);
			float denominator = floorLuminance - minChannel;
			if (denominator > 0.0)
				chromaScale = min(chromaScale, saturate(floorLuminance / denominator));
			denominator = maxChannel - colorLuminance;
			if (denominator > 0.0)
				chromaScale = min(chromaScale, saturate((peakWhite - colorLuminance) / denominator));

			// Apply the full compression more and more as we gets towards the last iteration, given each iteration gets more accurate and with a smaller error window.
			uint remainingIterations = lowQualityIterations - i;
			chromaScale = pow(chromaScale, rcp((float)remainingIterations));

			mb.xy = mbWhite.xy + (mbOffset * chromaScale);
			mbOffset = mb.xy - mbWhite.xy;
			rgb = Spectre::MacLeodBoyntonToRGB(mb, xyzToTargetRGB);
		}
		return rgb;
	}
	
	// This should already have been covered by the early out above, but it's still extra safety.
	// We can set a slightly higher threshold here given that low chroma values are likely to be in gamut.
	float mbChroma = length(mbOffset);
	if (mbChroma <= 1e-7)
		return rgb;

	// "smoothing" is ignored as this doesn't find the absolute edge.
	if (live)
	{
		// Travel back and forth chroma, getting closer to the true edge as we increase the amount of iterations.
		// As long as the iterations count is high enough (~10+), this should be accurate to ~99%+. It shouldn't "break" gradients.
		float lowThreshold = 0.0, highThreshold = 1.0;
		[unroll]
		for (uint i = 0; i < iterations; ++i)
		{
			float chromaScale = 0.5 * (lowThreshold + highThreshold);
			float3 mbTest = float3(mbWhite.xy + (mbOffset * chromaScale), mb.z);
			float3 rgbTest = Spectre::MacLeodBoyntonToRGB(mbTest, xyzToTargetRGB);
			// If out of gamut, reduce chroma, if in gamut, re-increase it
			if (Spectre::min3(rgbTest) < 0.0 || (limitCeiling && Spectre::max3(rgbTest) > peakWhiteThreshold))
				highThreshold = chromaScale;
			else
				lowThreshold = chromaScale;
		}
		float thresholdMidPoint = (lowThreshold + highThreshold) * 0.5; // Statistically more accurate
		mb.xy = mbWhite.xy + (mbOffset * thresholdMidPoint);
	}

	return Spectre::MacLeodBoyntonToRGB(mb, xyzToTargetRGB);
}

// Reproject the xy direction ("hue") around D65 white,
// the xy length ("chroma"/"purity"/"saturation"),
// and the z/Y ("luminance").
// Keep the amounts between 0 and 1.
// "staticParameters" can make optimizations depending on whether we know the input params are fixed or change.
// "chromaScale" allows scaling of the output chroma, independently from anything else (it's just an optimization to fold chroma changes in this function, given it already converts to a chroma scaling friendly representation).
// "chromaExpansion" allows to widen the gamut by remapping saturated colors into even more saturated ones, leaving most of the range untouched.
// "highlightsChromaExpansion" is similar, but it's also weighted by the (MB) luminance, so it only widens the gamut of bright saturated colors, leaving shadow and midtones untouched.
// It's a hue preserving and perceptual replacement for the UE "Wide_2_XYZ_MAT" gamut expansion (bright saturated colors look as if they were rendered in a wider gamut).
// Note that this isn't guaranteed to be "perceptually" linear like UCS do, it's main usage is separating Chroma and Hue, however, it also doesn't mess up blue/purple shadow.
float3 RestoreHueChromaLuminanceLMS(float3 reference, float3 reprojectionTarget, bool staticParameters = true, float hueAmount = 1.0, float chromaAmount = 0.0, float luminanceAmount = 0.0, bool allowChromaIncrease = true, bool allowChromaDecrease = true, float chromaScale = 1.0, float chromaExpansion = 0.0, float highlightsChromaExpansion = 0.0)
{
	float3 mbSource = Spectre::LMSToMacLeodBoynton(reference);
	float3 mbTarget = Spectre::LMSToMacLeodBoynton(reprojectionTarget);
	float3 mbWhite = Spectre::WhiteD65MacLeodBoynton();

	// "white" is the center of the hue "circle". These represent the hue (angle) and chroma/purity (length)
	float2 sourceOffset = mbSource.xy - mbWhite.xy;
	float2 targetOffset = mbTarget.xy - mbWhite.xy;
	float sourceSquaredLength = dot(sourceOffset, sourceOffset);
	float targetSquaredLength = dot(targetOffset, targetOffset);

	// The higher chroma was, the more we increase it. Basically allowing the remapping of a smaller gamut to a wider one, without shifting most chroma levels if not the edges.
	if (chromaExpansion > 0.0 || highlightsChromaExpansion > 0.0)
	{
		// Note: ideally we'd use the current chroma edge for the source color space.
		float3 rgb = Spectre::LMSToBT709(reprojectionTarget);
		float3 rgbGamutMapped = rgb - min(Spectre::min3(rgb), 0.0);
		float rgbFloor = Spectre::min3(rgbGamutMapped);
		float rgbPeak = Spectre::max3(rgbGamutMapped);
		float rgbRange = rgbPeak - rgbFloor;
		if (rgbRange > 1e-6)
		{
			// Remove the neutral component, then normalize to the saturation boundary.
			float3 rgbEdge = saturate((rgbGamutMapped - rgbFloor) / rgbRange);
			float3 mbEdge = Spectre::LMSToMacLeodBoynton(Spectre::BT709ToLMS(rgbEdge));
			// Hue isn't linear in our MB so this is actually an approximation
			float mbBT709ChromaEdge = length(mbEdge.xy - mbWhite.xy);

			float targetLength = sqrt(targetSquaredLength);
			// Questionable, but saturate this, to avoid expanding the gamut indefinitely.
			float normalizedChroma = saturate(targetLength / mbBT709ChromaEdge);
			if (chromaExpansion > 0.0)
			{
				// Cubic+ weighting: mostly leaves low and medium chroma alone
				float expansionWeight = normalizedChroma * normalizedChroma * normalizedChroma * normalizedChroma;
				chromaScale *= 1.0 + chromaExpansion * expansionWeight;
			}

			// The brighter and more saturated a color was, the more we increase its chroma.
			if (highlightsChromaExpansion > 0.0)
			{
				// Anything below mid grey is untouched, and anything above white is fully expanded.
				float luminance = mbTarget.z / mbWhite.z;
				const float midGrayLuminance = pow(MidGrey, 1.0 / MB_GAMMA);
				const float whiteLuminance = 1.0;
				// Smoothstep shaping, so the onset from mid grey is C1 continuous and doesn't create a visible kink in gradients (a sqrt would kick in too abruptly here).
				// The input color isn't meant to be compressed (tonemapped) yet, so there's no need to accelerate the progress beyond white.
				float luminanceWeight = smoothstep(midGrayLuminance, whiteLuminance, luminance);
				// Low chroma highlights barely get affected, while medium chroma goes almost fully expanded.
				float chromaWeight = 1.0 - exp2(-32.0 * normalizedChroma * normalizedChroma);
				chromaScale *= 1.0 + highlightsChromaExpansion * luminanceWeight * chromaWeight;
			}
		}
	}

	float blendedLuminance = lerp(mbTarget.z, mbSource.z, luminanceAmount); // Luminance lerp
	// Just skip reprojecting if either lengths are next to zero, the difference wouldn't be perceptible and we risk going ~INF.
	// We don't check for "hueAmount" or "chromaAmount" being 0 as we assume at least one is > 0.
	if (sourceSquaredLength > 1e-9 && targetSquaredLength > 1e-9)
	{
		// Use *rsqrt instead of /sqrt as a potential optimization (compiler would likely do the same anyway) (also we might re-do both sqrts below, so maybe we should just cache it once)
		float2 sourceDir = sourceOffset * rsqrt(sourceSquaredLength);
		float2 targetDir = targetOffset * rsqrt(targetSquaredLength);
		
		float2 blendedDenormDir = lerp(targetDir, sourceDir, hueAmount); // Hue lerp
		float blendedDenormSquaredLength = dot(blendedDenormDir, blendedDenormDir);
		// Re-normalize blendedDenormDir given that lerping two directions doesn't produce a normalized output
		float2 blendedDir;
		if (blendedDenormSquaredLength > 1e-9 && (!staticParameters || hueAmount > 0.0)) // Force "targetDir" if we aren't restoring any hue and we have static params, so we skip the operations above
			blendedDir = blendedDenormDir * rsqrt(blendedDenormSquaredLength); // Potential optimization: lerp the rsqrt to 1 based on 1-chromaAmount?
		else
			blendedDir = targetDir;

		float targetLength = sqrt(targetSquaredLength);
		float sourceLength = sqrt(sourceSquaredLength);
		float blendedLength = lerp(targetLength, sourceLength, chromaAmount); // Chroma lerp
		if (!allowChromaIncrease)
			blendedLength = min(blendedLength, targetLength);
		if (!allowChromaDecrease)
			blendedLength = max(blendedLength, targetLength);
		float2 blendedOffset = blendedDir * blendedLength * chromaScale;
		float3 mbReprojected = float3(blendedOffset + mbWhite.xy, blendedLuminance);
		return Spectre::MacLeodBoyntonToLMS(mbReprojected);
	}
	// Restore luminance only on colors with no hue
	else if (luminanceAmount > 0.0 || chromaScale != 1.0)
	{
		float3 mbReprojected = float3((targetOffset * chromaScale) + mbWhite.xy, blendedLuminance);
		return Spectre::MacLeodBoyntonToLMS(mbReprojected);
	}
	// Nothing to restore
	return reprojectionTarget;
}

float3 RestoreHueChromaLuminanceRGB(uint colorSpace, float3 reference, float3 reprojectionTarget, bool staticParameters = true, float hueAmount = 1.0, float chromaAmount = 0.0, float luminanceAmount = 0.0, bool allowChromaIncrease = true, bool allowChromaDecrease = true, float chromaScale = 1.0)
{
	float3 reprojected = Spectre::RestoreHueChromaLuminanceLMS(Spectre::RGBToLMS(reference, colorSpace), Spectre::RGBToLMS(reprojectionTarget, colorSpace), staticParameters, hueAmount, chromaAmount, luminanceAmount, allowChromaIncrease, allowChromaDecrease, chromaScale);
	return Spectre::LMSToRGB(reprojected, colorSpace);
}

struct AdvancedGamutMapSettings
{
	uint colorSpace;
	float3x3 customColorSpaceToXYZ;
	float3x3 customColorSpaceFromXYZ;
	uint tonemapColorSpace;
	float amount;
	float highQualityDechromaAmount;
	bool approximateHighQualityDechroma;
	bool liveHighQualityDechroma;
	float smoothing;
	bool remapPositives;
	bool postLUTCleanup;
	float negativesDechromaVsDarkening;
	float positivesDechromaVsDarkening;
};

AdvancedGamutMapSettings GetAdvancedGamutMapDefaultSettings()
{
	AdvancedGamutMapSettings settings;
	
	// Determines the input, output and gamut mapping color space.
	// 0 sRGB/BT.709
	// 1 BT.2020
	// 2 Custom color space
	settings.colorSpace = 0;
	
	settings.customColorSpaceToXYZ = sRGB_2_XYZ_MAT;
	settings.customColorSpaceFromXYZ = XYZ_2_sRGB_MAT;
	
	// This is the color space we tonemapped and graded in, before we converted to the gamut mapping color space.
	// 0 BT.2020
	// 1 AP1 D60
	// 2 LMS (Stockman-Sharpe)
	// The peak white is treated as being in this color space.
	settings.tonemapColorSpace = 0;
	
	// Overall amount.
	// Allows a percentage of clipping to pass through, which might look good (or closer to simpler tonemappers that didn't do gamut map) in SDR,
	// especially if combined with some dechroma and flattening.
	settings.amount = 1.0;

	// High quality dechroma amount, using perceptual chroma search.
	// Highly suggested. We fall back on a simpler implementation for the rest.
	// This can be applied to a smaller amount in case you preferred to flatten highlights beyond peak instead.
	settings.highQualityDechromaAmount = 1.0;

	// Retained for source API compatibility. This standalone port always uses live search,
	// which ignores smoothing.
	settings.liveHighQualityDechroma = false;
	
	// Take some shortcuts in the high quality dechroma path, to make it a lot faster, but miss the target by a wider margin.
	// Might only take effect with "liveHighQualityDechroma".
	settings.approximateHighQualityDechroma = false;

	// Retained for source API compatibility; live chroma search ignores smoothing.
	settings.smoothing = 0.05;

	// Whether to only gamut map negative values, or positive too.
	// For example if we tonemapped in AP1 and output in BT.709,
	// each individual channel could go beyond the BT.709 gamut.
	// This trades highlights clipping for flattening (max channel compression) or desaturation.
	settings.remapPositives = true;
	
	// Clean up residual out-of-range channels after the finite-precision chroma search.
	settings.postLUTCleanup = true;

	// Negatives are generally hard to notice, even clipping can look fine in them,
	// for this reason, we prefer desaturating them by default, given that if we tonemapped
	// in a wider color space, they could get very colorful.
	// Mainly affects low quality gamut mapping.
	settings.negativesDechromaVsDarkening = 1.0;

	// Desaturating in xy/rgb doesn't keep the perceived hue fixed, meaning we'd get pink from red,
	// as such, it's generally better to flatten highlights by max channel, which is hue preserving.
	// Mainly affects low quality gamut mapping.
	settings.positivesDechromaVsDarkening = 0.0;

	return settings;
}

float3 AdvancedGamutMap(float3 rgb, float peakWhite, AdvancedGamutMapSettings settings)
{
	const float3 rgbLuminanceVec = settings.colorSpace == 2 ? settings.customColorSpaceToXYZ[1] : (settings.colorSpace == 0 ? sRGB_2_XYZ_MAT[1] : Rec2020_2_XYZ_MAT[1]);

	const float3 prevRGB = rgb;
	const bool fullHighQuality = settings.highQualityDechromaAmount >= 1.0;

	if (settings.highQualityDechromaAmount > 0.0)
	{
		rgb = Spectre::GamutMapPurityMB(rgb, settings.colorSpace, settings.remapPositives, settings.tonemapColorSpace, peakWhite, settings.smoothing, !settings.approximateHighQualityDechroma, settings.liveHighQualityDechroma, settings.customColorSpaceFromXYZ, settings.customColorSpaceToXYZ);

		rgb = lerp(prevRGB, rgb, settings.highQualityDechromaAmount);
	}

	// Correct negatives:
	if (!fullHighQuality || settings.postLUTCleanup)
	{
		// Gamut clip with luminance restoration (hue shifting)
		rgb = lerp(Spectre::RestoreLuminance(max(rgb, 0.0), rgb, false, rgbLuminanceVec), rgb, settings.negativesDechromaVsDarkening);

		// Correct whatever is left that had no already been gamut mapped above.
		rgb = Spectre::CorrectOutOfRangeColor(rgb, rgbLuminanceVec, true, true, false);
	}

	// Correct positives:
	if (settings.remapPositives && (!fullHighQuality || settings.postLUTCleanup))
	{
		// Partially compress by max channel. This is hue preserving but flattens gradients, so it might not be a good idea to do it at full intensity.
		float rgbPeak = Spectre::max3(rgb);
		rgb *= lerp(min(peakWhite / rgbPeak, 1.0), 1.0, settings.positivesDechromaVsDarkening);

		// Correct whatever is left that had no already been gamut mapped above.
		// This can overly desaturate and skew the perceived hue (e.g. red->pink).
		rgb = Spectre::CorrectOutOfRangeColor(rgb, rgbLuminanceVec, false, false, true, peakWhite);
	}
	
	rgb = lerp(prevRGB, rgb, settings.amount);

	return rgb;
}

} // namespace Spectre

#endif // SRC_SPECTRE_HLSL
