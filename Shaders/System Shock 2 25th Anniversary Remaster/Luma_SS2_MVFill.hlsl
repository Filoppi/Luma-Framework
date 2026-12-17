// System Shock 2: 25th Anniversary Remaster - motion vector fill (see "motion_fill.h").
// Every pixel no model wrote its motion to (still the sentinel, x >= 16384) gets the camera's motion, reprojected from the scene depth:
// world geometry from its depth (one matrix: unprojected with this frame's camera and projected with last frame's), the sky (depth exactly 1) by its direction
// only (the game draws the sky with the view's translation zeroed). Same cameras as the models' pixel shaders (view projections composed in double on the CPU).
// Output: previous minus current, UV space. About 0 (float rounding of VP * inverse(VP), ~1e-7 of a UV) when the previous camera is the current one.

#define SS2MV_NO_OBJECT_CBUFFER // The fill has its own constants
#include "Includes/SS2MotionVectors.hlsl"

Texture2D<float> sceneDepth : register(t0);
RWTexture2D<float2> motionVectors : register(u0);
RWTexture2D<float> objectMotion : register(u1); // DEVELOPMENT only (unbound otherwise, writes dropped): pixels a model moved beyond the camera's own motion

cbuffer FillConstants : register(b0)
{
	row_major float4x4 Reprojection;                  // Last frame's view projection * inverse of this frame's (computed in double on the CPU)
	row_major float4x4 InvCurViewProjNoTranslation;   // Clip to the sky's direction, this frame (the view's translation zeroed, as the game draws the sky)
	row_major float4x4 CurViewProjNoTranslation;      // The sky's direction to clip, this frame
	row_major float4x4 PrevViewProjNoTranslation;     // Last frame's
	uint2 Size;
	float2 JitterNDC;       // The NDC offset (y up) the depth was rasterised with: the sample of a pixel sits at its centre + this
	uint ObjectMotion;      // 1: also write the object motion texture (DEVELOPMENT only), 0: pixels a model wrote are skipped
	uint3 Padding;
};

// The camera's own motion at a pixel, from its depth: previous minus current, UV space
float2 CameraMotion(uint2 pixel, float depth)
{
	const float2 uv = (float2(pixel) + 0.5) / float2(Size);
	const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - JitterNDC; // The depth belongs to the jittered sample position
	return SS2MV_CameraMotion(ndc, depth, Reprojection, InvCurViewProjNoTranslation, CurViewProjNoTranslation, PrevViewProjNoTranslation);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (dtid.x >= Size.x || dtid.y >= Size.y)
		return;

	const float2 written = motionVectors[dtid.xy];
	if (written.x < 16384.0) // Written by a model
	{
		if (ObjectMotion != 0)
		{
			const float depth = sceneDepth.Load(int3(dtid.xy, 0));
			float objectPixels = 0.0;
			if (depth < 1.0)
				objectPixels = length((written - CameraMotion(dtid.xy, depth)) * float2(Size));
			objectMotion[dtid.xy] = objectPixels;
		}
		return;
	}

	if (ObjectMotion != 0)
		objectMotion[dtid.xy] = 0.0;
	motionVectors[dtid.xy] = CameraMotion(dtid.xy, sceneDepth.Load(int3(dtid.xy, 0)));
}
