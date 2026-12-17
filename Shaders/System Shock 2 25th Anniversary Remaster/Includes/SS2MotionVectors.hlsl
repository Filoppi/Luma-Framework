#ifndef SS2_MOTION_VECTORS_HLSL
#define SS2_MOTION_VECTORS_HLSL

// Motion vectors of the models (VS 0x6FEB3DA7, 0x7C33A70C, 0x7FCE6D95 and the object PS): the VS also outputs where each vertex was last frame
// (PREVWORLDPOS0), the PS projects both world positions with this frame's and last frame's camera and writes the difference to SV_Target1.
// The cameras' view projections are composed in double on the CPU ("SS2MotionVectors::ComposeViewProjection()" in motion_vectors.h): one mul per position.

// The motion vector layout (RT1 and UAV slots, t8-t11 and b10) is the one "motion_vectors.h" binds: it isn't switchable. The macro stays only to compile
// the model shaders without it for the vanilla instruction diff (define SS2_MV_VANILLA_DIFF_ONLY with it); a build with it at 0 would mismatch the C++ side.
#ifndef ENABLE_SS2_MOTION_VECTORS
#define ENABLE_SS2_MOTION_VECTORS 1
#endif
#if !ENABLE_SS2_MOTION_VECTORS && !defined(SS2_MV_VANILLA_DIFF_ONLY)
#error "ENABLE_SS2_MOTION_VECTORS 0 doesn't match the bindings of motion_vectors.h: only for the vanilla diff (define SS2_MV_VANILLA_DIFF_ONLY)"
#endif

#if ENABLE_SS2_MOTION_VECTORS

// A clip position with a w below this (at or behind the near plane) has no screen position: the motion is then 0
#define SS2MV_MIN_CLIP_W 1e-4

// Screen UV (y down) of a clip position
float2 SS2MV_ClipToUV(float4 clip)
{
	return clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
}

// The camera's own motion at a pixel, from its depth: previous minus current, UV space, 0 if a position is behind the near plane. Shared by the fill and the blur.
// "ndc": the pixel's NDC xy (jitter corrected), "depth": its depth (1 = sky). "reprojection": previous view projection * inverse of this frame's.
// The sky (depth 1) is projected by its direction only (the game draws it with the view's translation zeroed): the "no translation" matrices.
float2 SS2MV_CameraMotion(float2 ndc, float depth, float4x4 reprojection, float4x4 invCurViewProjNoTranslation, float4x4 curViewProjNoTranslation, float4x4 prevViewProjNoTranslation)
{
	float4 currentClip;
	float4 previousClip;
	if (depth < 1.0)
	{
		// The current clip position is the pixel's own (homogeneous, w = 1)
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

// The models' and sprites' b10 (the fill and the blur have their own constants and don't declare it: define SS2MV_NO_OBJECT_CBUFFER before including)
#ifndef SS2MV_NO_OBJECT_CBUFFER

cbuffer SS2MotionVectors : register(b10)
{
	row_major float4x4 SS2MV_CurViewProj;  // This frame's view projection: clip = mul(M, float4(world, 1))
	row_major float4x4 SS2MV_PrevViewProj; // Last frame's (the current one when there is no camera history)
	uint SS2MV_ObjectHistoryValid; // 1: t8-t11 hold valid previous data
	uint SS2MV_Enabled;            // 1: the draw writes the motion vector target (b10 is only bound by the mod's draws), 0: skip the math
	uint SS2MV_Character;          // 1: the character mask (SV_Target2) gets 1 from this draw's pixels (creatures), 0: it gets 0
	uint SS2MV_Padding;
}

// Previous minus current, in UV space, 0 if either position is behind the near plane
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
