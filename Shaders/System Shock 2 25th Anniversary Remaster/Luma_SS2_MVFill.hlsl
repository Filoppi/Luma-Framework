// System Shock 2: 25th Anniversary Remaster - motion vector fill (see "motion_fill.h").
// Every pixel no model wrote its motion to (still the sentinel, x >= 16384) gets the camera's motion, reprojected from the scene depth:
// world geometry from its depth (unprojected with this frame's camera, projected with last frame's), the sky (depth exactly 1) by its direction
// only (the game draws the sky with the view's translation zeroed). Same projection as the models' pixel shaders ("SS2MV_ProjectWorld").
// Output: previous minus current, UV space. Exactly 0 when the previous camera is the current one.

#include "Includes/SS2MotionVectors.hlsl"

Texture2D<float> sceneDepth : register(t0);
RWTexture2D<float2> motionVectors : register(u0);
RWTexture2D<float> objectMotion : register(u1); // DEVELOPMENT only (unbound otherwise, writes dropped): pixels a model moved beyond the camera's own motion

cbuffer FillConstants : register(b0)
{
	float4 CurViewRows[8];  // This frame's pass 0 "RenderView" rows 0-7
	float4 PrevViewRows[8]; // Last frame's
	row_major float4x4 InvCurViewProj;                // Clip to world, this frame (computed in double on the CPU)
	row_major float4x4 InvCurViewProjNoTranslation;   // Same with the view's translation zeroed (the sky's camera)
	uint2 Size;
	uint2 Padding;
};

// The camera's own motion at a pixel, from its depth: previous minus current, UV space
float2 CameraMotion(uint2 pixel, float depth)
{
	const float2 uv = (float2(pixel) + 0.5) / float2(Size);
	const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);

	float2 currentUV;
	float2 previousUV;
	if (depth < 1.0)
	{
		const float4 world4 = mul(InvCurViewProj, float4(ndc, depth, 1.0));
		const float3 worldPos = world4.xyz / world4.w;
		currentUV = SS2MV_ClipToUV(SS2MV_ProjectWorld(CurViewRows, worldPos));
		previousUV = SS2MV_ClipToUV(SS2MV_ProjectWorld(PrevViewRows, worldPos));
	}
	else
	{
		const float4 far4 = mul(InvCurViewProjNoTranslation, float4(ndc, 1.0, 1.0));
		const float3 direction = normalize(far4.xyz / far4.w);
		float4 currentRows[8] = CurViewRows;
		float4 previousRows[8] = PrevViewRows;
		currentRows[7].xyz = 0.0;
		previousRows[7].xyz = 0.0;
		currentUV = SS2MV_ClipToUV(SS2MV_ProjectWorld(currentRows, direction));
		previousUV = SS2MV_ClipToUV(SS2MV_ProjectWorld(previousRows, direction));
	}
	return previousUV - currentUV;
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (dtid.x >= Size.x || dtid.y >= Size.y)
		return;

	const float2 written = motionVectors[dtid.xy];
	const float depth = sceneDepth.Load(int3(dtid.xy, 0));
	if (written.x < 16384.0) // Written by a model
	{
		float objectPixels = 0.0;
		if (depth < 1.0)
			objectPixels = length((written - CameraMotion(dtid.xy, depth)) * float2(Size));
		objectMotion[dtid.xy] = objectPixels;
		return;
	}

	objectMotion[dtid.xy] = 0.0;
	motionVectors[dtid.xy] = CameraMotion(dtid.xy, depth);
}
