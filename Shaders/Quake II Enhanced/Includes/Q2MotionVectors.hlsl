#ifndef Q2_MOTION_VECTORS_HLSL
#define Q2_MOTION_VECTORS_HLSL

#define Q2MV_MIN_CLIP_W 1e-4

float2 Q2MV_ClipToUV(float4 clip)
{
	return clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
}

// Camera motion in UV space (previous - current).
float2 Q2MV_CameraMotion(float2 ndc, float depth, float4x4 reprojection, float4x4 invCurViewProjNoTranslation, float4x4 curViewProjNoTranslation, float4x4 prevViewProjNoTranslation)
{
	float4 currentClip;
	float4 previousClip;
	if (depth < 1.0)
	{
		currentClip = float4(ndc, depth, 1.0);
		previousClip = mul(reprojection, currentClip);
	}
	else
	{
		const float4 far4 = mul(invCurViewProjNoTranslation, float4(ndc, 1.0, 1.0));
		const float4 direction = float4(normalize(far4.xyz / far4.w), 1.0);
		currentClip = mul(curViewProjNoTranslation, direction);
		previousClip = mul(prevViewProjNoTranslation, direction);
	}
	if (currentClip.w <= Q2MV_MIN_CLIP_W || previousClip.w <= Q2MV_MIN_CLIP_W)
		return 0.0;
	const float2 mv = Q2MV_ClipToUV(previousClip) - Q2MV_ClipToUV(currentClip);
	return all(isfinite(mv)) ? mv : 0.0;
}

// Unpacks native RT1 (REVERSE_NDC=1, cubic-packed) to UV space (previous - current).
float2 Q2MV_UnpackNativeRT1(float2 packed)
{
	const float2 p = sign(packed) * pow(abs(packed), 1.0 / 3.0);
	const float2 v = p * 2.0 - 1.0;
	const float2 mv = -0.5 * v;
	return all(isfinite(mv)) ? mv : 0.0;
}

#endif
