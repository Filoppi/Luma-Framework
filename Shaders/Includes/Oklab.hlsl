#ifndef SRC_OKLAB_HLSL
#define SRC_OKLAB_HLSL

#include "Color.hlsl"

namespace Oklab
{
	//RGB linear BT.709/sRGB -> OKLab's LMS
	static const float3x3 srgb_to_oklms = {
		0.4122214708f, 0.5363325363f, 0.0514459929f,
		0.2119034982f, 0.6806995451f, 0.1073969566f,
		0.0883024619f, 0.2817188376f, 0.6299787005f};

	//RGB linear BT.2020 -> OKLab's LMS
	static const float3x3 bt2020_to_oklms = {
		0.616688430309295654296875f,  0.3601590692996978759765625f, 0.0230432935059070587158203125f,
		0.2651402056217193603515625f, 0.63585650920867919921875f,   0.099030233919620513916015625f,
		0.100150644779205322265625f,  0.2040043175220489501953125f, 0.69632470607757568359375f };

	//OKLab's (_) L'M'S' -> OKLab
	static const float3x3 oklms_to_oklab = {
		0.2104542553f,  0.7936177850f, -0.0040720468f,
		1.9779984951f, -2.4285922050f,  0.4505937099f,
		0.0259040371f,  0.7827717662f, -0.8086757660f};

	//OKLab -> OKLab's L'M'S' (_)
	//the 1s get optimized away by the compiler
	static const float3x3 oklab_to_oklms_ = {
		1.f,  0.3963377774f,  0.2158037573f,
		1.f, -0.1055613458f, -0.0638541728f,
		1.f, -0.0894841775f, -1.2914855480f};

	//OKLab's LMS -> RGB linear BT.709/sRGB
	static const float3x3 oklms_to_srgb = {
		4.0767416621f, -3.3077115913f,  0.2309699292f,
		-1.2684380046f,  2.6097574011f, -0.3413193965f,
		-0.0041960863f, -0.7034186147f,  1.7076147010f};

	//OKLab's LMS -> RGB linear BT.2020
	static const float3x3 oklms_to_bt2020 = {
		2.1401402950286865234375f,      -1.24635589122772216796875f, 0.1064317226409912109375f,
		-0.884832441806793212890625f,     2.16317272186279296875f,   -0.2783615887165069580078125f,
		-0.048579059541225433349609375f, -0.4544909000396728515625f,  1.5023562908172607421875f };

	// (in) linear sRGB/BT.709
	// (out) OKLab
	// L - perceived lightness
	// a - how green/red the color is
	// b - how blue/yellow the color is
	float3 linear_srgb_to_oklab(float3 rgb, bool mirrored = true) {
		//LMS
		float3 lms = mul(srgb_to_oklms, rgb);

		//L'M'S'
		// If we pass in scRGB negative colors (or better, colors outside the Oklab gamut), this avoids them breaking
		float3 lms_ = mirrored ? (pow(abs(lms), 1.f/3.f) * Sign_Fast(lms)) : pow(lms, 1.f/3.f);

		return mul(oklms_to_oklab, lms_);
	}

	// (in) linear BT.2020
	// (out) OKLab
	float3 linear_bt2020_to_oklab(float3 rgb, bool mirrored = true) {
		//LMS
		float3 lms = mul(bt2020_to_oklms, rgb);

		//L'M'S'
		float3 lms_ = mirrored ? (pow(abs(lms), 1.f/3.f) * Sign_Fast(lms)) : pow(lms, 1.f/3.f);

		return mul(oklms_to_oklab, lms_);
	}

	// (in) OKLab
	// (out) linear sRGB/BT.709
	float3 oklab_to_linear_srgb(float3 lab) {
		//L'M'S'
		float3 lms_ = mul(oklab_to_oklms_, lab);

		//LMS
		float3 lms = lms_ * lms_ * lms_;

		return mul(oklms_to_srgb, lms);
	}

	// (in) OKLab
	// (out) linear BT.2020
	float3 oklab_to_linear_bt2020(float3 lab) {
		//L'M'S'
		float3 lms_ = mul(oklab_to_oklms_, lab);

		//LMS
		float3 lms = lms_ * lms_ * lms_;

		return mul(oklms_to_bt2020, lms);
	}

	float3 oklab_to_oklch(float3 lab) {
		float L = lab[0];
		float a = lab[1];
		float b = lab[2];
		return float3(
			L,
			sqrt((a*a) + (b*b)), // The length of the color ab (or xy) offset, which represents saturation. Range 0+.
			atan2(b, a) // Hue. Range is -π/+π, and it can loop around.
		);
	}

	float3 oklch_to_oklab(float3 lch) {
		float L = lch[0];
		float C = lch[1];
		float h = lch[2];
		return float3(
			L,
			C * cos(h),
			C * sin(h)
		);
	}

	// (in) linear sRGB/BT.709
	// (out) OKLch
	// L – perceived lightness (identical to OKLAB)
	// c – chroma (saturation)
	// h – hue
	float3 linear_srgb_to_oklch(float3 rgb) {
		return oklab_to_oklch(
			linear_srgb_to_oklab(rgb)
		);
	}

	// (in) linear BT.2020
	// (out) OKLch
	float3 linear_bt2020_to_oklch(float3 rgb) {
		return oklab_to_oklch(
			linear_bt2020_to_oklab(rgb)
		);
	}

	// (in) OKLch
	// (out) sRGB/BT.709
	float3 oklch_to_linear_srgb(float3 lch) {
		return oklab_to_linear_srgb(
				oklch_to_oklab(lch)
		);
	}

	// (in) OKLch
	// (out) BT.2020
	float3 oklch_to_linear_bt2020(float3 lch) {
		return oklab_to_linear_bt2020(
				oklch_to_oklab(lch)
		);
	}

	float3 rgb_to_oklab(float3 rgb, uint colorSpace)
	{
        if (colorSpace == CS_BT2020)
        {
			return linear_bt2020_to_oklab(rgb);
        }
        else if (colorSpace == CS_AP1)
        {
            rgb = float3(1, 0, 1); // Not done
        }
		return linear_srgb_to_oklab(rgb);
	}

	float3 oklab_to_rgb(float3 lab, uint colorSpace)
	{
        if (colorSpace == CS_BT2020)
        {
			return oklab_to_linear_bt2020(lab);
        }
		return oklab_to_linear_srgb(lab);
	}

	// Fixed lightness gamut mapping based on https://bottosson.github.io/posts/gamutclipping/
	// Generate these constants for other primaries with Scripts/generate_oklab_gamut.py.
	struct Gamut
	{
		float3x3 rgb_to_lms;
		float3x3 lms_to_rgb;
		float3x2 sectors;
		float3 k0;
		float3x4 k;
		float4 blueTangent; // Tangent normal, square root coefficient and saturation of the blue primary
	};

	static const Gamut gamut_bt709 = {
		srgb_to_oklms, oklms_to_srgb,
		{ -1.8817032793f, -0.8093649322f,
		   1.8144410398f, -1.1944527599f,
		   0.1311075765f,  1.8133394420f },
		{  0.9777349582f,  0.7554727204f,  1.4029700718f },
		{ -0.2283322598f,  0.3930595179f, -0.0497460072f,  0.2702317586f,
		  -0.4880668955f,  0.0992012663f,  0.1384137294f, -0.1664328291f,
		  -0.0141873010f, -1.1965120493f, -0.5329305167f,  0.0131728798f },
		{ -0.9948944605f,  0.1009208228f, -0.9812848853f,  0.6929311190f },
	};

	// Derive both transforms from BT.709 so D65 maps to L'M'S' = (1, 1, 1) exactly in the fit.
	static const Gamut gamut_bt2020 = {
		mul(srgb_to_oklms, BT2020_2_BT709), mul(BT709_2_BT2020, oklms_to_srgb),
		{ -1.3683490446f, -0.4666476545f,
		   2.0115082862f, -2.0379098765f,
		   0.0645409340f,  2.2970930178f },
		{  1.6559625170f,  0.9866252971f,  1.7848239403f },
		{  0.5326087699f,  0.9285097712f,  0.1785038006f,  0.5727251017f,
		  -0.6583077580f,  0.2873676099f,  0.2010294827f, -0.3611386440f,
		  -0.0691480599f, -1.5398478452f, -0.7085803444f,  0.0648256838f },
		{ -0.9083942908f,  0.4181145925f, -0.9568138883f,  0.9040315371f },
	};

	// S = C / L. The lower edge is a straight line from black through the cusp.
	float max_saturation(float2 hue, float3 d, Gamut gamut, float inputRed, float smoothing)
	{
		// Pick the RGB channel that reaches zero. Compare all three to avoid gaps at the primaries.
		float3 sector = mul(gamut.sectors, hue);

		// Just past blue there can be two R = 0 intersections. Use the inner one if we're in that gap.
		// Favor the outer one on exact blue so rounding doesn't change the result with exposure.
		float tangent = dot(gamut.blueTangent.xy, hue);
		float blueDistance = sector.x - sector.y - 2e-5;
		bool inGap = smoothing <= 0.0 && inputRed < 0.0 && tangent > 0.0;
		bool red = sector.x >= sector.z && (blueDistance > 0.0 || inGap);
		bool green = sector.y >= sector.z;
		float3 w = red ? gamut.lms_to_rgb[0] : (green ? gamut.lms_to_rgb[1] : gamut.lms_to_rgb[2]);
		float4 k = red ? gamut.k[0] : (green ? gamut.k[1] : gamut.k[2]);
		float S = (red ? gamut.k0.x : (green ? gamut.k0.y : gamut.k0.z)) + dot(k, float4(hue, hue.x * hue));

		// The red boundary turns very sharply near blue. Fit that bend with a square root.
		S += red ? gamut.blueTangent.z * sqrt(max(0.0, tangent)) : 0.0;

		// One Halley step on dot(w, (1 + S * d)^3) = 0.
		float3 p = 1.0 + S * d;
		float f = dot(w, p * p * p);
		float f1 = 3.0 * dot(w, p * p * d);
		float f2 = 6.0 * dot(w, p * d * d);
		S -= f * f1 / (f1 * f1 - 0.5 * f * f2);

		// Avoid jumping between the two intersections on blue gradients. In this narrow
		// transition we allow a small hue shift when we clamp the remaining negative red.
		if (smoothing > 0.0 && red)
			S = lerp(gamut.blueTangent.w, S, saturate(blueDistance / clamp(smoothing, 1e-6, 0.05)));
		return S;
	}

	// Only needed when we also want to limit highlights. Peak white is normalized to 1.
	float limit_highlights(float L, float S, float3 d, float3x3 lms_to_rgb)
	{
		float3 p = 1.0 + S * d;
		float peak = max3(mul(lms_to_rgb, p * p * p));
		if (L * L * L * peak <= 1.0)
			return L * S;

		// Approximate the upper edge by the line from the cusp to white.
		float cuspL = pow(abs(rcp(peak)), 1.0 / 3.0);
		float C = S * cuspL * (1.0 - L) / (1.0 - cuspL);

		// Solve the local quadratic for each rising channel and take the first intersection.
		// This is more accurate than one Halley step near bright yellows.
		p = L + C * d;
		float3 f = mul(lms_to_rgb, p * p * p) - 1.0;
		float3 f1 = 3.0 * mul(lms_to_rgb, p * p * d);
		float3 f2 = 6.0 * mul(lms_to_rgb, p * d * d);
		float3 delta = -2.0 * f / max(f1 + sqrt(max(0.0, f1 * f1 - 2.0 * f * f2)), 1e-10);
		return clamp(C + min3(select(f1 > 0.0, delta, FLT_MAX.xxx)), 0.0, L * S);
	}

	// Linear input and output in the target primaries. Set peakWhite > 0 to also limit positive channels.
	// smoothing = 0 hard clips chroma. 0.05 rounds the transition from 95% to 105% of the limit.
	// highlightDarkening blends the target lightness from fixed (0) to RGB scaled to peak (1), basically prioritizing darkening over desaturating, to compress below peak.
	float3 gamut_map(float3 rgb, Gamut gamut, float peakWhite = 0.0, float smoothing = 0.0, float highlightDarkening = 0.0)
	{
		if (smoothing <= 0.0 && min3(rgb) >= 0.0 && (peakWhite <= 0.0 || max3(rgb) <= peakWhite))
			return rgb;

		// A tiny negative channel next to pure blue can make the OKLab intersection jump.
		// Blend towards the positive RGB ratios before finding the cusp. Use the incoming
		// hue so that changing exposure alone can't switch the correction on or off.
		[branch]
		if (min3(rgb) < 0.0 && rgb.b > 2.0 * max(0.0, max(rgb.r, rgb.g)))
		{
			float blue = 1.0 - smoothstep(0.125, 0.5, max(rgb.r, rgb.g) / rgb.b);
			float3 rgbToY = mul(mul(BT709_2_XYZ[1], oklms_to_srgb), gamut.rgb_to_lms);
			float3 positive = max(rgb, 0.0);

			// Compensate for the luminance added by clipping. Roll off smoothly when the
			// negative channels would otherwise take the entire gradient down to black.
			float loss = dot(positive - rgb, rgbToY) / max(dot(positive, rgbToY), FLT_MIN);
			// This matches 1 - loss through second order and stays positive even when loss >= 1.
			float3 corrected = positive / (1.0 + loss + loss * loss);
			if (blue >= 1.0 && smoothing <= 0.0 && (peakWhite <= 0.0 || corrected.b <= peakWhite))
				return corrected;

			rgb = lerp(rgb, corrected, blue);
		}

		float3 lms = mul(gamut.rgb_to_lms, rgb / (peakWhite > 0.0 ? peakWhite : 1.0));
		float3 lab = mul(oklms_to_oklab, Sign_Fast(lms) * pow(abs(lms), 1.0 / 3.0));
		float L = lab.x;
		if (L <= 0.0)
			return 0.0;

		// Pick the lightness before finding the chroma limit, even if the original L exceeds white.
		if (highlightDarkening > 0.0 && peakWhite > 0.0 && max3(rgb) > peakWhite)
		{
			float scale = peakWhite / max3(rgb);
			if (highlightDarkening >= 1.0 && smoothing <= 0.0 && min3(rgb) >= 0.0)
				return min(rgb * scale, peakWhite);

			float darkenedL = L * pow(abs(scale), 1.0 / 3.0);
			L = lerp(min(L, 1.0), darkenedL, saturate(highlightDarkening));
		}

		if (peakWhite > 0.0 && L >= 1.0)
			return peakWhite;

		float C = length(lab.yz);
		if (C <= 1e-6 * L)
			return peakWhite > 0.0 ? clamp(rgb, 0.0, peakWhite) : max(rgb, 0.0);

		float2 hue = lab.yz / C;
		float3 d = mul(oklab_to_oklms_, float3(0.0, hue));
		float S = max_saturation(hue, d, gamut, rgb.r, smoothing);
		float limit = peakWhite > 0.0 ? limit_highlights(L, S, d, gamut.lms_to_rgb) : L * S;
		float width = saturate(smoothing) * limit;
		if (C <= limit - width)
			return peakWhite > 0.0 ? clamp(rgb, 0.0, peakWhite) : max(rgb, 0.0);

		if (width > 0.0)
		{
			float t = saturate((limit + width - C) / max(2.0 * width, FLT_MIN));
			limit -= width * t * t;
		}

		float3 p = L + limit * d;
		float3 mapped = mul(gamut.lms_to_rgb, p * p * p);
		return peakWhite > 0.0 ? saturate(mapped) * peakWhite : max(mapped, 0.0);
	}
}

#endif // SRC_OKLAB_HLSL