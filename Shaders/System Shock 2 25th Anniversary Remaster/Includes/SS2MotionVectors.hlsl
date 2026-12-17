#ifndef SS2_MOTION_VECTORS_HLSL
#define SS2_MOTION_VECTORS_HLSL

// Motion vectors of the models (VS 0x6FEB3DA7, 0x7C33A70C, 0x7FCE6D95 and the object PS): the VS also outputs where each vertex was last frame
// (PREVWORLDPOS0), the PS projects both world positions with this frame's and last frame's camera and writes the difference to SV_Target1.
#ifndef ENABLE_SS2_MOTION_VECTORS
#define ENABLE_SS2_MOTION_VECTORS 1
#endif

#if ENABLE_SS2_MOTION_VECTORS

cbuffer SS2MotionVectors : register(b10)
{
	float4 SS2MV_CurViewRows[8];  // This frame's "RenderView" rows 0-7 (projection rows 0-3, view rows 4-7), raw, as the game's VS reads cb0[0..7]
	float4 SS2MV_PrevViewRows[8]; // Last frame's (the current ones when there is no camera history)
	uint SS2MV_ObjectHistoryValid; // 1: t8-t11 hold valid previous data
	uint3 SS2MV_Padding;
}

// Same math as the models' VS: mul(mul(projection, view), float4(worldPos, 1)), with the matrices stored as the game does (rows are matrix columns)
float4 SS2MV_ProjectWorld(float4 rows[8], float3 worldPos)
{
	float4 c0 = rows[1] * rows[4].y + rows[0] * rows[4].x + rows[2] * rows[4].z + rows[3] * rows[4].w;
	float4 c1 = rows[1] * rows[5].y + rows[0] * rows[5].x + rows[2] * rows[5].z + rows[3] * rows[5].w;
	float4 c2 = rows[1] * rows[6].y + rows[0] * rows[6].x + rows[2] * rows[6].z + rows[3] * rows[6].w;
	float4 c3 = rows[1] * rows[7].y + rows[0] * rows[7].x + rows[2] * rows[7].z + rows[3] * rows[7].w;
	return c1 * worldPos.y + c0 * worldPos.x + c2 * worldPos.z + c3;
}

// Screen UV (y down) of a world position
float2 SS2MV_ClipToUV(float4 clip)
{
	return clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
}

// Previous minus current, in UV space
float2 SS2MV_Motion(float3 worldPos, float3 prevWorldPos)
{
	return SS2MV_ClipToUV(SS2MV_ProjectWorld(SS2MV_PrevViewRows, prevWorldPos)) - SS2MV_ClipToUV(SS2MV_ProjectWorld(SS2MV_CurViewRows, worldPos));
}

#endif // ENABLE_SS2_MOTION_VECTORS

#endif
