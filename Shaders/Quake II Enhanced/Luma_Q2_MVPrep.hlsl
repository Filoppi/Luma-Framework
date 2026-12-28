#include "Includes/Q2MotionVectors.hlsl"

cbuffer MVPrepConstants : register(b0)
{
	row_major float4x4 Reprojection;
	row_major float4x4 InvCurViewProjNoTranslation;
	row_major float4x4 CurViewProjNoTranslation;
	row_major float4x4 PrevViewProjNoTranslation;
	uint2 RenderSize;
	float2 JitterNDC;
	float2 ClearColor;
	float ViewModelMaxDepth;
	uint Flags; // 0: HasZeroClear, 1: HasWorldDepthSnapshot, 2: WriteViewModelMask, 3: WriteObjectMotion, 4: IsCameraCut, 5: UseCameraFallbackOnly
	uint2 FullSize;
	uint2 Padding;
};

Texture2D<float2> RawRT1 : register(t0);
Texture2D<float> RawDepth : register(t1);
Texture2D<float> WorldDepthSnapshot : register(t2);

RWTexture2D<float2> OutMV : register(u0);
RWTexture2D<float> OutDepth : register(u1);
RWTexture2D<float> OutViewModelMask : register(u2);
RWTexture2D<float> OutObjectMotion : register(u3);

float2 ComputeCameraMV(uint2 pixel, float depth)
{
	const float2 uv = (float2(pixel) + 0.5) / float2(RenderSize);
	const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - JitterNDC;
	return Q2MV_CameraMotion(ndc, depth, Reprojection, InvCurViewProjNoTranslation, CurViewProjNoTranslation, PrevViewProjNoTranslation);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= RenderSize))
		return;

	const bool hasZeroClear = (Flags & 1u) != 0u;
	const bool hasWorldSnapshot = (Flags & 2u) != 0u;
	const bool writeVMMask = (Flags & 4u) != 0u;
	const bool writeObjectMotion = (Flags & 8u) != 0u;
	const bool isCameraCut = (Flags & 16u) != 0u;
	const bool useCameraFallbackOnly = (Flags & 32u) != 0u;

	const float curDepth = RawDepth.Load(int3(dtid.xy, 0));
	bool isVM = false;
	float outDepth = curDepth;

	if (hasWorldSnapshot)
	{
		const float worldDepth = WorldDepthSnapshot.Load(int3(dtid.xy, 0));
		if (ViewModelMaxDepth < 0.999)
		{
			isVM = (curDepth < worldDepth - 1e-6) && (curDepth <= ViewModelMaxDepth + 1e-4);
			outDepth = curDepth;
		}
		else
		{
			isVM = (curDepth < 1.0);
			outDepth = isVM ? curDepth : worldDepth;
		}
	}

	float2 camMV = 0.0;
	bool camMVValid = false;
	float2 mv = 0.0;

	if (isCameraCut)
	{
		mv = 0.0;
	}
	else if (useCameraFallbackOnly)
	{
		if (!isVM)
		{
			camMV = ComputeCameraMV(dtid.xy, outDepth);
			camMVValid = true;
			mv = camMV;
		}
	}
	else
	{
		const float2 packed = RawRT1.Load(int3(dtid.xy, 0));
		const bool untouched = hasZeroClear && all(abs(packed - ClearColor) < 1e-6);
		if (untouched)
		{
			if (!isVM)
			{
				camMV = ComputeCameraMV(dtid.xy, outDepth);
				camMVValid = true;
				mv = camMV;
			}
		}
		else
		{
			mv = Q2MV_UnpackNativeRT1(packed);
		}
	}

	if (!all(isfinite(mv)))
		mv = 0.0;

	// Store in render-pixel space so SR keeps constant mvs_x/y_scale across DRS.
	const float2 mvRenderPx = mv * float2(RenderSize);
	OutMV[dtid.xy] = all(isfinite(mvRenderPx)) ? mvRenderPx : 0.0;
	OutDepth[dtid.xy] = isfinite(outDepth) ? outDepth : 1.0;

	if (writeVMMask)
		OutViewModelMask[dtid.xy] = isVM ? 1.0 : 0.0;

	if (writeObjectMotion)
	{
		if (outDepth < 1.0 && !isVM && !isCameraCut)
		{
			if (!camMVValid)
				camMV = ComputeCameraMV(dtid.xy, outDepth);
			OutObjectMotion[dtid.xy] = length((mv - camMV) * float2(RenderSize));
		}
		else
		{
			OutObjectMotion[dtid.xy] = 0.0;
		}
	}
}
