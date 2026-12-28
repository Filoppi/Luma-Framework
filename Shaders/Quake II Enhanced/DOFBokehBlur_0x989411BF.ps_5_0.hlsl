#include "Includes/Common.hlsl"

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

cbuffer BokehParams : register(b1)
{
	float uBlurRange;
	float uFocusDistance;
	float uFocusRange;
	float uLumaStrength;
	float uScreenWidth;
	float uScreenHeight;
};

Texture2D<float4> uTex_tDOFDisplay : register(t0);
SamplerState uSampletDOFDisplay : register(s0);

#define kernelSampleCount 22
static const float2 kernel[kernelSampleCount] =
{
	float2(0, 0),
	float2(0.53333336, 0),
	float2(0.3325279, 0.4169768),
	float2(-0.11867785, 0.5199616),
	float2(-0.48051673, 0.2314047),
	float2(-0.48051673, -0.23140468),
	float2(-0.11867763, -0.51996166),
	float2(0.33252785, -0.4169769),
	float2(1, 0),
	float2(0.90096885, 0.43388376),
	float2(0.6234898, 0.7818315),
	float2(0.22252098, 0.9749279),
	float2(-0.22252095, 0.9749279),
	float2(-0.62349, 0.7818314),
	float2(-0.90096885, 0.43388382),
	float2(-1, 0),
	float2(-0.90096885, -0.43388376),
	float2(-0.6234896, -0.7818316),
	float2(-0.22252055, -0.974928),
	float2(0.2225215, -0.9749278),
	float2(0.6234897, -0.7818316),
	float2(0.90096885, -0.43388376)
};

float GetBokehSampleWeight(float coc, float radius)
{
	return saturate((coc - radius + 2.0) / 2.0);
}

float3 LumaBoost(const in float3 color)
{
#if TONEMAP_TYPE >= 1
	// Clamp boost input to SDR so HDR highlights don't blow up the degree-8 term.
	const float3 safeColor = saturate(color);
	const float lum = dot(safeColor, float3(0.2126, 0.7152, 0.0722)) * uLumaStrength;
	const float3 vOut = safeColor * (1.0 + 0.2 * lum * lum * lum);
	return vOut * vOut;
#else
	const float lum = dot(color.rgb, float3(0.2126, 0.7152, 0.0722)) * uLumaStrength;
	const float3 vOut = color * (1.0 + 0.2 * lum * lum * lum);
	return vOut * vOut;
#endif
}

void main(float4 v0 : SV_POSITION, float2 v1 : TEXCOORD0, out float4 o0 : SV_Target0)
{
	const float2 vCoord = v1;
	const float2 rcpScreenSize = rcp(float2(uScreenWidth, uScreenHeight));
	const float coc = uTex_tDOFDisplay.SampleLevel(uSampletDOFDisplay, vCoord, 0).a;
	float3 bgColor = float3(0.0, 0.0, 0.0);
	float3 fgColor = float3(0.0, 0.0, 0.0);
	float bgWeight = 0.0;
	float fgWeight = 0.0;

	[unroll]
	for (int k = 0; k < kernelSampleCount; ++k)
	{
		float2 o = kernel[k] * uBlurRange;
		const float r = length(o);
		o *= rcpScreenSize;
		const float4 vTmp = uTex_tDOFDisplay.SampleLevel(uSampletDOFDisplay, vCoord + o * uResolutionScale.xy, 0);
		const float3 vLum = vTmp.rgb + LumaBoost(vTmp.rgb);

		const float bgw = GetBokehSampleWeight(max(0.0, min(vTmp.a, coc)), r);
		bgColor += vLum * bgw;
		bgWeight += bgw;

		const float fgw = GetBokehSampleWeight(-vTmp.a, r);
		fgColor += vLum * fgw;
		fgWeight += fgw;
	}

	bgColor *= (1.0 / max(bgWeight, 1.0));
	fgColor *= (1.0 / max(fgWeight, 1.0));

	const float total = min(1.0, fgWeight * 3.14159265359 / kernelSampleCount);
	const float3 color = lerp(bgColor, fgColor, total);

	o0 = float4(color, total);
}
