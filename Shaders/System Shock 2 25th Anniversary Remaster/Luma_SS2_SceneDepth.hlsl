// System Shock 2: 25th Anniversary Remaster - full scene depth (see "scene_depth.h").
// The depth buffer at the end of the scene only holds the first person view model (the game clears the depth before drawing it). Pixels it wrote (depth < 1)
// are converted from the view model's projection to the world's along the same view space z and patched into the world depth saved before the clear, in place:
// every other pixel keeps the saved value. Without a saved world depth this frame the host copied the current depth over it, so only the mask is left to write.

Texture2D<float> currentDepth : register(t0);
RWTexture2D<float> sceneDepth : register(u0);          // The saved world depth (patched in place)
RWTexture2D<unorm float> viewModelMask : register(u1); // 1 where the view model drew (its depth was converted), for the motion blur (see "motion_blur.h"). Written if WriteMask

cbuffer SceneDepthConstants : register(b0)
{
	float4 ViewModelProjection; // x, y, z, w: A, B, C, D of z_clip = A * z + B, w_clip = C * z + D (view space z)
	float4 WorldProjection;
	uint2 Size;
	uint HasWorld;
	uint Convert;
	uint WriteMask;
	uint3 Padding;
};

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	if (any(dispatchThreadID.xy >= Size))
		return;

	const float current = currentDepth.Load(int3(dispatchThreadID.xy, 0));
	const bool viewModel = HasWorld != 0 && current < 1.0;
	if (viewModel)
	{
		float result = current;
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
		sceneDepth[dispatchThreadID.xy] = result;
	}
	if (WriteMask != 0)
		viewModelMask[dispatchThreadID.xy] = viewModel ? 1.0 : 0.0;
}
