// Composites view-model depth (converted to world projection) into saved world depth and writes the view-model mask.

Texture2D<float> currentDepth : register(t0);
RWTexture2D<float> sceneDepth : register(u0);
RWTexture2D<unorm float> viewModelMask : register(u1);

cbuffer SceneDepthConstants : register(b0)
{
	float4 ViewModelProjection;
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
