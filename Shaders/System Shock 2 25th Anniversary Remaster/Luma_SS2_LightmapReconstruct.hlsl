// System Shock 2: 25th Anniversary Remaster - HDR lighting: for each texel of the (8 bit, clipped) lightmap atlas, the distance in texels from the
// nearest real falloff edge into the clipped disc it's in (0 outside the clipped discs). Read by the world shader (see "GetLightmapHDRScale()").
// - clipped: max channel >= 0.999 (the atlas is 8 bit, 255 = 1);
// - edge ("seed"): a not clipped texel next to a clipped one, at 0.6 or more: lower ones are atlas gaps, patch borders or hard shadows (a light's
//   falloff doesn't drop that much in one texel), they don't end a disc;
// - distance: exact Euclidean distance to the nearest seed within 12 texels (the deepest measured disc is 11), minus half a texel (the edge is
//   between the two texels). Being a true distance, it changes by at most 1 per texel, so the dome built on it is smooth. Discs with no seed in range
//   (e.g. a whole small patch at 255, bounded by gaps) get 12.
// 16x16 texels per group, with the 13 texel apron cached in groupshared memory.

#define RADIUS 12
#define TILE 16
#define APRON (RADIUS + 1)
#define CACHE (TILE + 2 * APRON)

static const float ClippedThreshold = 0.999;
static const float MinEdgeValue = 0.6;

Texture2D<float4> lightmapAtlas : register(t0);
RWTexture2D<float> clippedDistance : register(u0);

groupshared float cachedMax[CACHE * CACHE];

uint CacheIndex(int2 p)
{
	return p.y * CACHE + p.x;
}

[numthreads(TILE, TILE, 1)]
void main(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
	uint width, height;
	lightmapAtlas.GetDimensions(width, height);
	const int2 size = int2(width, height);
	const int2 origin = int2(groupId.xy * TILE) - APRON;

	for (uint i = groupIndex; i < CACHE * CACHE; i += TILE * TILE)
	{
		const int2 texel = origin + int2(i % CACHE, i / CACHE);
		float maxChannel = -1.0; // Outside of the atlas: neither clipped nor an edge
		if (all(texel >= 0) && all(texel < size))
		{
			const float3 color = lightmapAtlas.Load(int3(texel, 0)).rgb;
			maxChannel = max(color.r, max(color.g, color.b));
		}
		cachedMax[i] = maxChannel;
	}
	GroupMemoryBarrierWithGroupSync();

	const int2 texel = int2(groupId.xy * TILE + groupThreadId.xy);
	if (any(texel >= size))
		return;

	const int2 local = int2(groupThreadId.xy) + APRON;
	float distance = 0.0;
	if (cachedMax[CacheIndex(local)] >= ClippedThreshold)
	{
		distance = RADIUS;
		for (int y = -RADIUS; y <= RADIUS; y++)
		{
			for (int x = -RADIUS; x <= RADIUS; x++)
			{
				const int distanceSquared = x * x + y * y;
				if (distanceSquared > RADIUS * RADIUS)
					continue;
				const int2 q = local + int2(x, y);
				const float value = cachedMax[CacheIndex(q)];
				if (value < MinEdgeValue || value >= ClippedThreshold)
					continue;
				const bool nextToClipped = cachedMax[CacheIndex(q + int2(1, 0))] >= ClippedThreshold || cachedMax[CacheIndex(q - int2(1, 0))] >= ClippedThreshold
					|| cachedMax[CacheIndex(q + int2(0, 1))] >= ClippedThreshold || cachedMax[CacheIndex(q - int2(0, 1))] >= ClippedThreshold;
				if (nextToClipped)
					distance = min(distance, sqrt((float)distanceSquared) - 0.5);
			}
		}
	}
	clippedDistance[texel] = distance;
}
