#ifndef SS2_MOTION_VECTORS_HLSL
#define SS2_MOTION_VECTORS_HLSL

// Shared motion vector projection helpers and b10 constant buffer (UV space, prev - cur).

#ifndef ENABLE_SS2_MOTION_VECTORS
#define ENABLE_SS2_MOTION_VECTORS 1
#endif
#if !ENABLE_SS2_MOTION_VECTORS && !defined(SS2_MV_VANILLA_DIFF_ONLY)
#error "ENABLE_SS2_MOTION_VECTORS 0 doesn't match the bindings of motion_vectors.h: only for the vanilla diff (define SS2_MV_VANILLA_DIFF_ONLY)"
#endif

#if ENABLE_SS2_MOTION_VECTORS

#define SS2MV_MIN_CLIP_W 1e-4

float2 SS2MV_ClipToUV(float4 clip)
{
	return clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
}

float2 SS2MV_CameraMotion(float2 ndc, float depth, float4x4 reprojection, float4x4 invCurViewProjNoTranslation, float4x4 curViewProjNoTranslation, float4x4 prevViewProjNoTranslation)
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
	if (currentClip.w <= SS2MV_MIN_CLIP_W || previousClip.w <= SS2MV_MIN_CLIP_W)
		return 0.0;
	return SS2MV_ClipToUV(previousClip) - SS2MV_ClipToUV(currentClip);
}

#ifndef SS2MV_NO_OBJECT_CBUFFER

cbuffer SS2MotionVectors : register(b10)
{
	row_major float4x4 SS2MV_CurViewProj;
	row_major float4x4 SS2MV_PrevViewProj;
	uint SS2MV_ObjectHistoryValid;
	uint SS2MV_Enabled;
	uint SS2MV_Character;
	uint SS2MV_Padding;
}

float2 SS2MV_Motion(float3 worldPos, float3 prevWorldPos)
{
	const float4 currentClip = mul(SS2MV_CurViewProj, float4(worldPos, 1.0));
	const float4 previousClip = mul(SS2MV_PrevViewProj, float4(prevWorldPos, 1.0));
	if (currentClip.w <= SS2MV_MIN_CLIP_W || previousClip.w <= SS2MV_MIN_CLIP_W)
		return 0.0;
	return SS2MV_ClipToUV(previousClip) - SS2MV_ClipToUV(currentClip);
}

#endif // SS2MV_NO_OBJECT_CBUFFER

#endif // ENABLE_SS2_MOTION_VECTORS

#endif
