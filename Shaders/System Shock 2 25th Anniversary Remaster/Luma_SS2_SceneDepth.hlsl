// System Shock 2: 25th Anniversary Remaster - full scene depth (see "scene_depth.h").
// The depth buffer at the end of the scene only holds the first person view model (the game clears the depth before drawing it). Pixels it wrote (depth < 1)
// are converted from the view model's projection to the world's along the same view space z; every other pixel takes the world depth saved before the clear.

Texture2D<float> currentDepth : register(t0);
Texture2D<float> worldDepth : register(t1);
RWTexture2D<float> sceneDepth : register(u0);

cbuffer SceneDepthConstants : register(b0)
{
	float4 ViewModelProjection; // x, y, z, w: A, B, C, D of z_clip = A * z + B, w_clip = C * z + D (view space z)
	float4 WorldProjection;
	uint2 Size;
	uint HasWorld;
	uint Convert;
};

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	if (any(dispatchThreadID.xy >= Size))
		return;

	const int3 coord = int3(dispatchThreadID.xy, 0);
	const float current = currentDepth.Load(coord);
	float result = current;
	if (HasWorld != 0)
	{
		if (current < 1.0)
		{
			result = current;
			if (Convert != 0)
			{
				// depth = (A * z + B) / (C * z + D), inverted: z = (D * depth - B) / (A - C * depth)
				const float denominator = ViewModelProjection.x - ViewModelProjection.z * current;
				if (abs(denominator) > 1e-12)
				{
					const float viewZ = (ViewModelProjection.w * current - ViewModelProjection.y) / denominator;
					const float clipW = WorldProjection.z * viewZ + WorldProjection.w;
					if (abs(clipW) > 1e-12)
						result = saturate((WorldProjection.x * viewZ + WorldProjection.y) / clipW);
				}
			}
		}
		else
		{
			result = worldDepth.Load(coord);
		}
	}
	sceneDepth[dispatchThreadID.xy] = result;
}
