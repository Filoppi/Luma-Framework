// System Shock 2: 25th Anniversary Remaster - HDR lighting: for each texel of the (8 bit, clipped) lightmap atlas, the distance in texels from the
// nearest real falloff edge into the clipped disc it's in (0 outside the clipped discs). Read by the world shader (see "GetLightmapHDRScale()").
// - clipped: max channel >= 0.999 (the atlas is 8 bit, 255 = 1);
// - edge ("seed"): a not clipped texel next to a clipped one, at 0.6 or more: lower ones are atlas gaps, patch borders or hard shadows (a light's
//   falloff doesn't drop that much in one texel), they don't end a disc;
// - distance: exact Euclidean distance to the nearest seed within 12 texels (the deepest measured disc is 11), minus half a texel (the edge is
//   between the two texels). Being a true distance, it changes by at most 1 per texel, so the dome built on it is smooth. Discs with no seed in range
//   (e.g. a whole small patch at 255, bounded by gaps) get 12.
// 16x16 texels per group, with the 13 texel apron cached in groupshared memory.

#define RADIUS 12 // Tied to the 0.06 edge slope of "GetLightmapHDRScale()" in DarkMaterial.hlsl (1 + 0.06 * 12 = 1.72x cap): change them together
#define TILE 16
#define APRON (RADIUS + 1)
#define CACHE (TILE + 2 * APRON)

static const float ClippedThreshold = 0.999;
static const float MinEdgeValue = 0.6;

Texture2D<float4> lightmapAtlas : register(t0);
RWTexture2D<float> clippedDistance : register(u0);

groupshared float cachedMax[CACHE * CACHE];
groupshared float cachedSeed[CACHE * CACHE]; // 1 when the cache texel is an edge seed (see the header), 0 otherwise
groupshared uint groupHasClipped; // 1 when one of the group's own texels is clipped (the others have distance 0 without any walk)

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

	if (groupIndex == 0)
		groupHasClipped = 0;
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

	// The seed test only depends on the cache texel (never on the thread that asks), so it's done once per texel here instead of once per visit: the
	// apron's outer ring has no neighbors in the cache (it can't be reached from the group's texels, which look RADIUS texels out of APRON = RADIUS + 1)
	for (uint j = groupIndex; j < CACHE * CACHE; j += TILE * TILE)
	{
		const int2 p = int2(j % CACHE, j / CACHE);
		float seed = 0.0;
		if (all(p >= 1) && all(p < CACHE - 1))
		{
			const float value = cachedMax[j];
			const bool nextToClipped = cachedMax[CacheIndex(p + int2(1, 0))] >= ClippedThreshold || cachedMax[CacheIndex(p - int2(1, 0))] >= ClippedThreshold
				|| cachedMax[CacheIndex(p + int2(0, 1))] >= ClippedThreshold || cachedMax[CacheIndex(p - int2(0, 1))] >= ClippedThreshold;
			if (value >= MinEdgeValue && value < ClippedThreshold && nextToClipped)
				seed = 1.0;
		}
		cachedSeed[j] = seed;
		if (all(p >= APRON) && all(p < APRON + TILE) && cachedMax[j] >= ClippedThreshold)
			InterlockedOr(groupHasClipped, 1);
	}
	GroupMemoryBarrierWithGroupSync();

	const int2 texel = int2(groupId.xy * TILE + groupThreadId.xy);
	if (any(texel >= size))
		return;

	if (groupHasClipped == 0)
	{
		clippedDistance[texel] = 0.0; // Nothing clipped in the group: the walk below would leave 0 everywhere
		return;
	}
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
				if (cachedSeed[CacheIndex(local + int2(x, y))] > 0.0)
					distance = min(distance, sqrt((float)distanceSquared) - 0.5);
			}
		}
	}
	clippedDistance[texel] = distance;
}
