#include "Includes/Common.hlsl"
#if TONEMAP_TYPE >= 1
#include "Includes/HDR.hlsl"
#endif

cbuffer RenderView : register(b0)
{
	float4x4 uProjectionMatrix;
	float4x4 uModelViewMatrix;
	float4x4 uInverseProjectionMatrix;
	float4x4 uPrevProjection;
	float4x4 uInverseModelViewMatrix;
	float4x4 uPrevModelView;
	float4x4 uRotationMatrix;
	float4x4 uInverseRotationMatrix;
	float4x4 uTransposedRotationMatrix;
	float4x4 uClipMatrix;
	float4x4 uInverseClipMatrix;
	float4x4 uPrevClipMatrix;
	float4x4 uNormalMatrix;
	float3 uViewOrigin;
	float uViewWidth;
	float uViewHeight;
	float uZNear;
	float uZFar;
	float2 uInvFocalCoords;
	float4 uResolutionScale;
	float4 uScreenBounds;
	float4 uFrustumCorners[4];
};

cbuffer QuakeCRTParams : register(b1)
{
	float4 uParams1; // x=hardScan, y=hardPix, z=maskDark, w=maskLight
	float4 uParams2; // x=scaleInLinearGamma, y=shadowMask, z=brightboost
};

Texture2D<float4> uTex_tImage : register(t0);
SamplerState uSampletImage : register(s0);

#if TONEMAP_TYPE >= 1
Texture2D<float4> uLumaBloom : register(t2);
#endif

#define hardScan uParams1.x
#define hardPix uParams1.y
#define warpX 0.0
#define warpY 0.0
#define maskDark uParams1.z
#define maskLight uParams1.w
#define scaleInLinearGamma uParams2.x
#define shadowMask uParams2.y
#define brightboost uParams2.z
#define warp float2(warpX, warpY)

float ToLinear1(float c)
{
	if (scaleInLinearGamma == 0.0)
		return c;
#if TONEMAP_TYPE >= 1
	return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);
#else
	return (c <= 0.04045) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4);
#endif
}

float3 ToLinear(float3 c)
{
	if (scaleInLinearGamma == 0.0)
		return c;
	return float3(ToLinear1(c.r), ToLinear1(c.g), ToLinear1(c.b));
}

float ToSrgb1(float c)
{
	if (scaleInLinearGamma == 0.0)
		return c;
#if TONEMAP_TYPE >= 1
	return (c < 0.0031308) ? (c * 12.92) : (1.055 * pow(max(c, 0.0), 0.41666) - 0.055);
#else
	return (c < 0.0031308) ? (c * 12.92) : (1.055 * pow(c, 0.41666) - 0.055);
#endif
}

float3 ToSrgb(float3 c)
{
	if (scaleInLinearGamma == 0.0)
		return c;
	return float3(ToSrgb1(c.r), ToSrgb1(c.g), ToSrgb1(c.b));
}

float3 Fetch(float2 pos, float2 off, float2 texture_size)
{
	pos = (floor(pos * texture_size + off) + float2(0.5, 0.5)) / texture_size;
	return ToLinear(brightboost * uTex_tImage.SampleLevel(uSampletImage, pos, 0).rgb);
}

float2 Dist(float2 pos, float2 texture_size)
{
	pos = pos * texture_size;
	return -((pos - floor(pos)) - float2(0.5, 0.5));
}

float Gaus(float pos, float scale)
{
	return exp2(scale * abs(pos) * abs(pos));
}

float3 Horz3(float2 pos, float off, float2 texture_size)
{
	float3 b = Fetch(pos, float2(-1.0, off), texture_size);
	float3 c = Fetch(pos, float2( 0.0, off), texture_size);
	float3 d = Fetch(pos, float2( 1.0, off), texture_size);
	float dst = Dist(pos, texture_size).x;
	float scale = hardPix;
	float wb = Gaus(dst - 1.0, scale);
	float wc = Gaus(dst + 0.0, scale);
	float wd = Gaus(dst + 1.0, scale);
	return (b * wb + c * wc + d * wd) / (wb + wc + wd);
}

float3 Horz5(float2 pos, float off, float2 texture_size)
{
	float3 a = Fetch(pos, float2(-2.0, off), texture_size);
	float3 b = Fetch(pos, float2(-1.0, off), texture_size);
	float3 c = Fetch(pos, float2( 0.0, off), texture_size);
	float3 d = Fetch(pos, float2( 1.0, off), texture_size);
	float3 e = Fetch(pos, float2( 2.0, off), texture_size);
	float dst = Dist(pos, texture_size).x;
	float scale = hardPix;
	float wa = Gaus(dst - 2.0, scale);
	float wb = Gaus(dst - 1.0, scale);
	float wc = Gaus(dst + 0.0, scale);
	float wd = Gaus(dst + 1.0, scale);
	float we = Gaus(dst + 2.0, scale);
	return (a * wa + b * wb + c * wc + d * wd + e * we) / (wa + wb + wc + wd + we);
}

float Scan(float2 pos, float off, float2 texture_size)
{
	float dst = Dist(pos, texture_size).y;
	return Gaus(dst + off, hardScan);
}

float3 Tri(float2 pos, float2 texture_size)
{
	float3 a = Horz3(pos, -1.0, texture_size);
	float3 b = Horz5(pos,  0.0, texture_size);
	float3 c = Horz3(pos,  1.0, texture_size);
	float wa = Scan(pos, -1.0, texture_size);
	float wb = Scan(pos,  0.0, texture_size);
	float wc = Scan(pos,  1.0, texture_size);
	return a * wa + b * wb + c * wc;
}

float2 Warp(float2 pos)
{
	pos = pos * 2.0 - 1.0;
	pos *= float2(1.0 + (pos.y * pos.y) * warp.x, 1.0 + (pos.x * pos.x) * warp.y);
	return pos * 0.5 + 0.5;
}

float3 Mask(float2 pos)
{
	float3 mask = float3(maskDark, maskDark, maskDark);

	if (shadowMask == 1.0)
	{
		float mask_line = maskLight;
		float odd = 0.0;
		if (frac(pos.x / 6.0) < 0.5)
			odd = 1.0;
		if (frac((pos.y + odd) / 2.0) < 0.5)
			mask_line = maskDark;
		pos.x = frac(pos.x / 3.0);

		if (pos.x < 0.333)
			mask.r = maskLight;
		else if (pos.x < 0.666)
			mask.g = maskLight;
		else
			mask.b = maskLight;
		mask *= mask_line;
	}
	else if (shadowMask == 2.0)
	{
		pos.x = frac(pos.x / 3.0);

		if (pos.x < 0.333)
			mask.r = maskLight;
		else if (pos.x < 0.666)
			mask.g = maskLight;
		else
			mask.b = maskLight;
	}
	else if (shadowMask == 3.0)
	{
		pos.x += pos.y * 3.0;
		pos.x = frac(pos.x / 6.0);

		if (pos.x < 0.333)
			mask.r = maskLight;
		else if (pos.x < 0.666)
			mask.g = maskLight;
		else
			mask.b = maskLight;
	}
	else if (shadowMask == 4.0)
	{
		pos.xy = floor(pos.xy * float2(1.0, 0.5));
		pos.x += pos.y * 3.0;
		pos.x = frac(pos.x / 6.0);

		if (pos.x < 0.333)
			mask.r = maskLight;
		else if (pos.x < 0.666)
			mask.g = maskLight;
		else
			mask.b = maskLight;
	}

	return mask;
}

float4 crt_lottes(float2 texture_size, float2 video_size, float2 output_size, float2 tex)
{
	float2 pos = Warp(tex.xy * (texture_size.xy / video_size.xy)) * (video_size.xy / texture_size.xy);
	float3 outColor = Tri(pos, texture_size);

	if (shadowMask != 0.0)
		outColor.rgb *= Mask(floor(tex.xy * (texture_size.xy / video_size.xy) * output_size.xy) + float2(0.5, 0.5));

	return float4(ToSrgb(outColor.rgb), 1.0);
}

void main(float4 v0 : SV_POSITION, float2 v1 : TEXCOORD0, float4 v2 : COLOR0, out float4 o0 : SV_TARGET)
{
	const float2 screenSize = float2(uViewWidth, uViewHeight);
	const float fAspect = screenSize.x / screenSize.y;
	const float2 texSize = float2(240.0 * fAspect, 240.0);

#if TONEMAP_TYPE >= 1
	float2 sampleUV = v1;
	if (LumaData.GameData.PassType == 1u)
	{
		const float2 srScale = (LumaData.GameData.SRInputScale.x > 0.0 && LumaData.GameData.SRInputScale.y > 0.0) ? LumaData.GameData.SRInputScale : float2(1.0, 1.0);
		sampleUV = v1 / srScale;
	}
	float4 color = crt_lottes(texSize, texSize, screenSize, sampleUV);
	if (LumaData.GameData.PassType == 1u)
	{
		float3 linearScene = 0.0;
		bool hasLinear = false;
		if (LumaData.GameData.ApplyLumaBloom > 0.5)
		{
			linearScene = AddLumaBloomLinear(color.rgb, SampleBSplineBicubic(uLumaBloom, sampleUV));
			if (LumaSettings.DisplayMode == 1)
				hasLinear = true;
			else
				color.rgb = EncodeLikeDisplayComposition(linearScene);
		}
		color.rgb = FinalSceneToHDR(color.rgb, linearScene, hasLinear);
	}
#else
	float4 color = crt_lottes(texSize, texSize, screenSize, v1);
#endif

	o0 = color;
}
