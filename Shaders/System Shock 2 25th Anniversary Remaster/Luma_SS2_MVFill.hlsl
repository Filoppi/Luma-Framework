// Camera-reprojection motion vector fill for pixels not written by models (sentinel x >= 16384).

#define SS2MV_NO_OBJECT_CBUFFER
#include "Includes/SS2MotionVectors.hlsl"

Texture2D<float> sceneDepth : register(t0);
RWTexture2D<float2> motionVectors : register(u0);
RWTexture2D<float> objectMotion : register(u1);

cbuffer FillConstants : register(b0)
{
	row_major float4x4 Reprojection;
	row_major float4x4 InvCurViewProjNoTranslation;
	row_major float4x4 CurViewProjNoTranslation;
	row_major float4x4 PrevViewProjNoTranslation;
	uint2 Size;
	float2 JitterNDC;
	uint ObjectMotion;
	uint3 Padding;
};

float2 CameraMotion(uint2 pixel, float depth)
{
	const float2 uv = (float2(pixel) + 0.5) / float2(Size);
	const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - JitterNDC;
	return SS2MV_CameraMotion(ndc, depth, Reprojection, InvCurViewProjNoTranslation, CurViewProjNoTranslation, PrevViewProjNoTranslation);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (dtid.x >= Size.x || dtid.y >= Size.y)
		return;

	const float2 written = motionVectors[dtid.xy];
	if (written.x < 16384.0)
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
