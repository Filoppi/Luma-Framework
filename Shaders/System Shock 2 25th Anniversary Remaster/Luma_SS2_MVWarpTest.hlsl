// System Shock 2: 25th Anniversary Remaster - motion vector acceptance test (DEVELOPMENT only, see "mv_warp_test.h").
// Warps last frame's scene by this frame's motion vectors and compares it with this frame's scene, in log luminance (exposure independent).
// Output: x = error with the vectors, y = error without them, z = 1 valid (2 valid and an object moving independently of the camera, > 0.25 px) / 0.5 off screen (disocclusion) / 0 no vector written, w = vector length in pixels.

Texture2D<float4> currentScene : register(t0);
Texture2D<float4> previousScene : register(t1);
Texture2D<float2> motionVectors : register(t2); // UV space, previous minus current; >= 16384 where nothing wrote
Texture2D<float> objectMotion : register(t3);   // Pixels a model moved beyond the camera's own motion (from the fill; stale where the view model drew after it)
SamplerState linearClampSampler : register(s0);
RWTexture2D<float4> outputTexture : register(u0);

cbuffer TestConstants : register(b0)
{
	uint2 size;
	uint2 pad;
};

float Luminance(float3 color)
{
	return dot(color, float3(0.2126, 0.7152, 0.0722));
}

float LogError(float a, float b)
{
	return abs(log2(max(a, 1e-4)) - log2(max(b, 1e-4)));
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (dtid.x >= size.x || dtid.y >= size.y)
		return;

	const float2 mv = motionVectors.Load(int3(dtid.xy, 0));
	if (mv.x >= 16384.0)
	{
		outputTexture[dtid.xy] = 0.0;
		return;
	}

	const float2 uv = (float2(dtid.xy) + 0.5) / float2(size);
	const float2 warpedUV = uv + mv;
	const float mvPixels = length(mv * float2(size));
	if (any(warpedUV < 0.0) || any(warpedUV > 1.0))
	{
		outputTexture[dtid.xy] = float4(0.0, 0.0, 0.5, mvPixels);
		return;
	}

	const float cur = Luminance(currentScene.Load(int3(dtid.xy, 0)).rgb);
	const float warped = Luminance(previousScene.SampleLevel(linearClampSampler, warpedUV, 0).rgb);
	const float still = Luminance(previousScene.SampleLevel(linearClampSampler, uv, 0).rgb);
	const float valid = objectMotion.Load(int3(dtid.xy, 0)) > 0.25 ? 2.0 : 1.0;
	outputTexture[dtid.xy] = float4(LogError(cur, warped), LogError(cur, still), valid, mvPixels);
}
