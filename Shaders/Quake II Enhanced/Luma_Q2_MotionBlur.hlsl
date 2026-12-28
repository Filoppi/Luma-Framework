#include "Includes/Q2MotionVectors.hlsl"

#ifndef MB_PASS
#define MB_PASS 4
#endif

// 0 = Kino/McGuire, 1 = Jimenez/Guertin
#ifndef MB_RECONSTRUCTION
#define MB_RECONSTRUCTION 1
#endif

cbuffer MotionBlurConstants : register(b0)
{
	row_major float4x4 Reprojection;
	row_major float4x4 InvCurViewProjNoTranslation;
	row_major float4x4 CurViewProjNoTranslation;
	row_major float4x4 PrevViewProjNoTranslation;
	uint2 Size;
	uint2 TileCount;
	float VelocityScale;
	float MaxBlurRadius;
	float RcpMaxBlurRadius;
	float LoopCount;
	uint TileSize;
	uint DebugView;
	uint Padding0;
	float SoftDepthExtent;
	float4 DepthProjection;
	float ObjectStrength;
	float CameraStrength;
	float2 JitterNDC;
	uint2 RenderSize;
	uint2 Padding1;
};

#if MB_PASS == 0
Texture2D<float2> MotionVectors : register(t0);
#elif MB_PASS == 4
Texture2D<float4> OriginalScene : register(t0);
#endif
Texture2D<float> SceneDepth : register(t1);
#if MB_PASS == 0
Texture2D<float> ViewModelMask : register(t2);
#else
Texture2D<float2> LenDepthTex : register(t2);
#endif
Texture2D<float2> VelocityTex : register(t3);
Texture2D<float4> TileTex : register(t4);
Texture2D<float4> SceneColor : register(t5);
SamplerState LinearClamp : register(s0);
SamplerState PointClamp : register(s1);

#if MB_PASS == 0
RWTexture2D<float2> OutVelocity : register(u0);
RWTexture2D<float3> OutSceneLinear : register(u1);
RWTexture2D<float2> OutLenDepth : register(u2);
#else
RWTexture2D<float4> Output : register(u0);
#endif

float LengthSquared(float2 v)
{
	return dot(v, v);
}

float3 EncodeColor(float3 c) { return sqrt(max(c, 0.0)); }

#if MB_PASS == 0

float2 CameraMotion(uint2 srcPixel, float depth)
{
	const float2 uv = (float2(srcPixel) + 0.5) / float2(RenderSize);
	const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - JitterNDC;
	return Q2MV_CameraMotion(ndc, depth, Reprojection, InvCurViewProjNoTranslation, CurViewProjNoTranslation, PrevViewProjNoTranslation);
}

float ViewDistance(float depth)
{
	const float denominator = DepthProjection.x - DepthProjection.z * depth;
	const float z = abs(denominator) > 1e-12 ? (DepthProjection.w * depth - DepthProjection.y) / denominator : 1.0;
	return clamp(abs(z), 1e-4, 65000.0);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= Size))
		return;

	const float3 rawColor = SceneColor.Load(int3(dtid.xy, 0)).rgb;
	const float3 safeColor = all(isfinite(rawColor)) ? max(rawColor, 0.0) : 0.0;
	OutSceneLinear[dtid.xy] = min(safeColor * safeColor, 65000.0);

	const uint2 srcPixel = all(RenderSize == Size)
		? dtid.xy
		: uint2(clamp(int2((float2(dtid.xy) + 0.5) / float2(Size) * float2(RenderSize)), int2(0, 0), int2(RenderSize) - 1));

	const float depthRaw = SceneDepth.Load(int3(srcPixel, 0));
	const float depth = isfinite(depthRaw) ? depthRaw : 1.0;
	const float viewDist = ViewDistance(depth);

	float2 cameraPart = 0.0;
	if (Padding1.x != 0u)
	{
		const bool viewModel = ViewModelMask.Load(int3(srcPixel, 0)) > 0.5;
		cameraPart = viewModel ? 0.0 : CameraMotion(srcPixel, depth);
	}

	float2 objectPart = 0.0;
	if (ObjectStrength > 0.0)
	{
		const float2 writtenRaw = MotionVectors.Load(int3(srcPixel, 0)) / float2(RenderSize);
		if (all(isfinite(writtenRaw)))
		{
			objectPart = writtenRaw - cameraPart;
			// Suppress sub-pixel quantization noise on static walls.
			const float objectPx = length(objectPart * float2(Size));
			objectPart *= smoothstep(0.35, 0.85, objectPx);
		}
	}

	float2 v = -(cameraPart * CameraStrength + objectPart * ObjectStrength) * VelocityScale * float2(Size);
	float lenPx = length(v);
	if (!all(isfinite(v)) || lenPx < 0.5)
	{
		OutVelocity[dtid.xy] = 0.0;
		OutLenDepth[dtid.xy] = float2(0.0, viewDist);
		return;
	}
	if (lenPx > MaxBlurRadius)
	{
		v *= MaxBlurRadius / lenPx;
		lenPx = MaxBlurRadius;
	}

	OutVelocity[dtid.xy] = v;
	OutLenDepth[dtid.xy] = float2(lenPx, viewDist);
}

#elif MB_PASS == 1

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (dtid.x >= TileCount.x || dtid.y >= Size.y)
		return;

	const uint startX = dtid.x * TileSize;
	const uint endX = min(startX + TileSize, Size.x);

	float2 bestMax = 0.0;
	float bestMaxLen2 = -1.0;
	float2 bestMin = 0.0;
	float bestMinLen2 = 1e20;

	[loop]
	for (uint x = startX; x < endX; ++x)
	{
		const float2 v = VelocityTex.Load(int3(x, dtid.y, 0));
		const float l2 = LengthSquared(v);
		if (l2 > bestMaxLen2)
		{
			bestMaxLen2 = l2;
			bestMax = v;
		}
		if (l2 < bestMinLen2)
		{
			bestMinLen2 = l2;
			bestMin = v;
		}
	}

	Output[dtid.xy] = float4(bestMax, bestMin);
}

#elif MB_PASS == 2

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= TileCount))
		return;

	const uint startY = dtid.y * TileSize;
	const uint endY = min(startY + TileSize, Size.y);

	float2 bestMax = 0.0;
	float bestMaxLen2 = -1.0;
	float2 bestMin = 0.0;
	float bestMinLen2 = 1e20;

	[loop]
	for (uint y = startY; y < endY; ++y)
	{
		const float4 t = TileTex.Load(int3(dtid.x, y, 0));
		const float lMax2 = LengthSquared(t.xy);
		if (lMax2 > bestMaxLen2)
		{
			bestMaxLen2 = lMax2;
			bestMax = t.xy;
		}
		const float lMin2 = LengthSquared(t.zw);
		if (lMin2 < bestMinLen2)
		{
			bestMinLen2 = lMin2;
			bestMin = t.zw;
		}
	}

	Output[dtid.xy] = float4(bestMax, bestMin);
}

#elif MB_PASS == 3

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= TileCount))
		return;

	const int2 maxTile = int2(TileCount) - 1;
	float2 bestMax = 0.0;
	float bestMaxLen2 = 0.0;
	float2 bestMin = 0.0;
	float bestMinLen2 = 1e20;

	[unroll]
	for (int dy = -1; dy <= 1; ++dy)
	{
		[unroll]
		for (int dx = -1; dx <= 1; ++dx)
		{
			const int2 tile = clamp(int2(dtid.xy) + int2(dx, dy), int2(0, 0), maxTile);
			const float4 t = TileTex.Load(int3(tile, 0));
			const float lMin2 = LengthSquared(t.zw);
			if (lMin2 < bestMinLen2)
			{
				bestMinLen2 = lMin2;
				bestMin = t.zw;
			}
			const float2 v = t.xy;
			const float l2 = LengthSquared(v);
			if (l2 <= bestMaxLen2)
				continue;
			// Skip diagonal tiles pointing more than 60 deg away from the center tile.
			if (dx != 0 && dy != 0 && abs(dot(v, float2(dx, dy))) <= 0.5 * sqrt(l2) * 1.41421356)
				continue;
			bestMaxLen2 = l2;
			bestMax = v;
		}
	}

	Output[dtid.xy] = float4(bestMax, bestMin);
}

#else

float InterleavedGradientNoise(float2 position)
{
	return frac(52.9829189 * frac(dot(position, float2(0.06711056, 0.00583715))));
}

float3 DebugColor(float2 v)
{
	return float3(0.5 + 0.5 * v * RcpMaxBlurRadius, 0.25 * saturate(length(v) * RcpMaxBlurRadius));
}

#if MB_RECONSTRUCTION != 0

float ConeRcp(float dist, float rcpRadius)
{
	return saturate(1.0 - dist * rcpRadius);
}

float CylinderRcp(float dist, float rcpRadius)
{
	return saturate(10.5 - dist * (10.0 * rcpRadius));
}

#else

bool Interval(float phase, float interval)
{
	return frac(phase / interval) > 0.499;
}

#endif

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= Size))
		return;

	const float2 invSize = 1.0 / float2(Size);
	const float2 pos = float2(dtid.xy) + 0.5;
	const float3 centerLin = SceneColor.Load(int3(dtid.xy, 0)).rgb;

	const int2 centerTile = clamp(int2(dtid.xy / TileSize), int2(0, 0), int2(TileCount) - 1);
	const float4 centerNeighbor = TileTex.Load(int3(centerTile, 0));

	if (DebugView != 0)
	{
		const float2 centerV = VelocityTex.Load(int3(dtid.xy, 0));
		Output[dtid.xy] = float4(DebugColor(dtid.x < Size.x / 2 ? centerV : centerNeighbor.xy), 1.0);
		return;
	}

	const float centerMaxLen2 = LengthSquared(centerNeighbor.xy);
	if (centerMaxLen2 < 0.25)
	{
		Output[dtid.xy] = OriginalScene.Load(int3(dtid.xy, 0));
		return;
	}

	const float noise = InterleavedGradientNoise(pos);
	const float2 velocityCenter = VelocityTex.Load(int3(dtid.xy, 0));
	const float2 centerLD = LenDepthTex.Load(int3(dtid.xy, 0));
	const float lengthCenter = centerLD.x;
	const float depthCenter = centerLD.y;

#if MB_RECONSTRUCTION != 0

	const int maxPairs = clamp(int(LoopCount), 2, 24);
	const float diffLen2 = LengthSquared(centerNeighbor.xy - centerNeighbor.zw);
	const float minLen2 = LengthSquared(centerNeighbor.zw);
	const bool smoothGradient = (minLen2 >= 0.4225 * centerMaxLen2) &&
	                            (dot(centerNeighbor.xy, centerNeighbor.zw) >= 0.92 * sqrt(centerMaxLen2 * minLen2));
	if (diffLen2 <= max(4.0, 0.09 * centerMaxLen2) || smoothGradient)
	{
		if (lengthCenter < 0.5)
		{
			Output[dtid.xy] = OriginalScene.Load(int3(dtid.xy, 0));
			return;
		}
		const float centerMaxLen = sqrt(centerMaxLen2);
		const uint maxGroups = max(uint(maxPairs) >> 2, 1u);
		const int groups = clamp(int(ceil(centerMaxLen * 0.05)), 1, int(maxGroups));
		const int count = groups * 4;
		const float invCount = 0.5 / float(count);
		const float2 stepUV = velocityCenter * (invCount * invSize);
		const float2 stepUV2 = stepUV * 2.0;
		const float2 stepUV3 = stepUV * 3.0;
		const float2 stepUV4 = stepUV * 4.0;
		const float2 baseUV = pos * invSize;
		float2 uvFwd = baseUV + stepUV * noise;
		float2 uvBwd = baseUV - stepUV * noise;
		float3 sum = centerLin;
		[loop]
		for (int g = 0; g < groups; ++g)
		{
			const float3 f0 = SceneColor.SampleLevel(LinearClamp, uvFwd, 0).rgb;
			const float3 b0 = SceneColor.SampleLevel(LinearClamp, uvBwd, 0).rgb;
			const float3 f1 = SceneColor.SampleLevel(LinearClamp, uvFwd + stepUV, 0).rgb;
			const float3 b1 = SceneColor.SampleLevel(LinearClamp, uvBwd - stepUV, 0).rgb;
			const float3 f2 = SceneColor.SampleLevel(LinearClamp, uvFwd + stepUV2, 0).rgb;
			const float3 b2 = SceneColor.SampleLevel(LinearClamp, uvBwd - stepUV2, 0).rgb;
			const float3 f3 = SceneColor.SampleLevel(LinearClamp, uvFwd + stepUV3, 0).rgb;
			const float3 b3 = SceneColor.SampleLevel(LinearClamp, uvBwd - stepUV3, 0).rgb;
			sum += (f0 + b0) + (f1 + b1) + (f2 + b2) + (f3 + b3);
			uvFwd += stepUV4;
			uvBwd -= stepUV4;
		}
		Output[dtid.xy] = float4(EncodeColor(sum / (1.0 + 2.0 * float(count))), OriginalScene.Load(int3(dtid.xy, 0)).a);
		return;
	}

	const float2 tileJitter = float2(noise, InterleavedGradientNoise(pos + 5.588238)) - 0.5;
	const int2 tile = clamp(int2(floor((pos + tileJitter * float(TileSize)) / float(TileSize))), int2(0, 0), int2(TileCount) - 1);
	float2 velocityMax = TileTex.Load(int3(tile, 0)).xy;
	float maxLen = length(velocityMax);
	if (maxLen < lengthCenter)
	{
		velocityMax = velocityCenter;
		maxLen = lengthCenter;
	}
	if (maxLen < 0.5)
	{
		Output[dtid.xy] = OriginalScene.Load(int3(dtid.xy, 0));
		return;
	}

	const uint maxGroups = max(uint(maxPairs) >> 1, 1u);
	const int groups = clamp(int(ceil(maxLen * 0.0833333)), 1, int(maxGroups));
	const int count = groups * 2;
	const float invCount = 0.5 / float(count);
	const float rcpHalfLenCenter = rcp(max(0.5 * lengthCenter, 1e-3));
	const float centerWeight = float(count) / max(lengthCenter, 1.0);
	float3 sum = centerLin * centerWeight;
	float weightSum = centerWeight;

	const bool hasCenterVel = (lengthCenter >= 0.5);
	const float2 dirOdd = hasCenterVel ? velocityCenter : velocityMax;
	const float lenOdd = hasCenterVel ? lengthCenter : maxLen;

	[loop]
	for (int g = 0; g < groups; ++g)
	{
		const float fEven = float(g * 2) + noise;
		const float tA = fEven * invCount;
		const float tB = (fEven + 1.0) * invCount;

		const float2 offA = velocityMax * tA;
		const float2 offB = dirOdd * tB;
		const float distA = maxLen * tA;
		const float distB = lenOdd * tB;

		const float2 uv1A = (pos + offA) * invSize;
		const float2 uv2A = (pos - offA) * invSize;
		const float2 uv1B = (pos + offB) * invSize;
		const float2 uv2B = (pos - offB) * invSize;

		const float2 ld1A = LenDepthTex.SampleLevel(PointClamp, uv1A, 0);
		const float2 ld2A = LenDepthTex.SampleLevel(PointClamp, uv2A, 0);
		const float2 ld1B = LenDepthTex.SampleLevel(PointClamp, uv1B, 0);
		const float2 ld2B = LenDepthTex.SampleLevel(PointClamp, uv2B, 0);

		float2 wA;
		{
			const float coneC = ConeRcp(distA, rcpHalfLenCenter);
			const float cylC = 2.0 * CylinderRcp(distA, rcpHalfLenCenter);
			const float d1 = (ld1A.y - depthCenter) * rcp(SoftDepthExtent * min(ld1A.y, depthCenter) + 1e-6);
			const float r1 = rcp(max(0.5 * ld1A.x, 1e-3));
			const float d2 = (ld2A.y - depthCenter) * rcp(SoftDepthExtent * min(ld2A.y, depthCenter) + 1e-6);
			const float r2 = rcp(max(0.5 * ld2A.x, 1e-3));
			wA.x = saturate(1.0 - d1) * ConeRcp(distA, r1) + saturate(1.0 + d1) * coneC + CylinderRcp(distA, r1) * cylC;
			wA.y = saturate(1.0 - d2) * ConeRcp(distA, r2) + saturate(1.0 + d2) * coneC + CylinderRcp(distA, r2) * cylC;
			if (ld1A.y > ld2A.y && ld2A.x > ld1A.x) wA.x = max(wA.x, wA.y);
			if (ld2A.y > ld1A.y && ld1A.x > ld2A.x) wA.y = max(wA.y, wA.x);
		}
		float2 wB;
		{
			const float coneC = ConeRcp(distB, rcpHalfLenCenter);
			const float cylC = 2.0 * CylinderRcp(distB, rcpHalfLenCenter);
			const float d1 = (ld1B.y - depthCenter) * rcp(SoftDepthExtent * min(ld1B.y, depthCenter) + 1e-6);
			const float r1 = rcp(max(0.5 * ld1B.x, 1e-3));
			const float d2 = (ld2B.y - depthCenter) * rcp(SoftDepthExtent * min(ld2B.y, depthCenter) + 1e-6);
			const float r2 = rcp(max(0.5 * ld2B.x, 1e-3));
			wB.x = saturate(1.0 - d1) * ConeRcp(distB, r1) + saturate(1.0 + d1) * coneC + CylinderRcp(distB, r1) * cylC;
			wB.y = saturate(1.0 - d2) * ConeRcp(distB, r2) + saturate(1.0 + d2) * coneC + CylinderRcp(distB, r2) * cylC;
			if (ld1B.y > ld2B.y && ld2B.x > ld1B.x) wB.x = max(wB.x, wB.y);
			if (ld2B.y > ld1B.y && ld1B.x > ld2B.x) wB.y = max(wB.y, wB.x);
		}

		if (wA.x > 0.0) { sum += SceneColor.SampleLevel(LinearClamp, uv1A, 0).rgb * wA.x; weightSum += wA.x; }
		if (wA.y > 0.0) { sum += SceneColor.SampleLevel(LinearClamp, uv2A, 0).rgb * wA.y; weightSum += wA.y; }
		if (wB.x > 0.0) { sum += SceneColor.SampleLevel(LinearClamp, uv1B, 0).rgb * wB.x; weightSum += wB.x; }
		if (wB.y > 0.0) { sum += SceneColor.SampleLevel(LinearClamp, uv2B, 0).rgb * wB.y; weightSum += wB.y; }
	}

	Output[dtid.xy] = float4(EncodeColor(sum / max(weightSum, 1e-4)), OriginalScene.Load(int3(dtid.xy, 0)).a);

#else

	const float2 tileJitter = float2(noise, InterleavedGradientNoise(pos + 5.588238)) - 0.5;
	const int2 tile = clamp(int2(floor((pos + tileJitter * float(TileSize)) / float(TileSize))), int2(0, 0), int2(TileCount) - 1);
	const float2 velocityMax = TileTex.Load(int3(tile, 0)).xy;
	const float maxLen = length(velocityMax);
	const float2 halfVMax = velocityMax * 0.5;
	const float lVMax = maxLen * 0.5;
	if (lVMax < 1.0)
	{
		Output[dtid.xy] = OriginalScene.Load(int3(dtid.xy, 0));
		return;
	}
	const float lVP = max(lengthCenter * 0.5, 0.5);
	const float rcpDP = 1.0 / max(depthCenter, 1e-4);
	const float2 vAlt = (lVP * 2.0 > lVMax) ? (velocityCenter * 0.5) * (lVMax / lVP) : halfVMax;
	const float sc = floor(min(LoopCount, max(lVMax * 0.5, 1.0)));
	const float dt = 1.0 / sc;
	const float tOffs = (noise - 0.5) * dt;
	float t = 1.0 - dt * 0.5;
	float count = 0.0;
	float lVBg = max(lVP, 1.0);
	float4 acc = 0.0;
	const float2 uv = pos * invSize;

	[loop]
	while (t > dt * 0.25)
	{
		const float2 vS = Interval(count, 4.0) ? vAlt : halfVMax;
		const float tS = (Interval(count, 2.0) ? -t : t) + tOffs;
		const float lT = lVMax * abs(tS);
		const float2 uvS = uv + vS * tS * invSize;

		const float3 c = SceneColor.SampleLevel(LinearClamp, uvS, 0).rgb;
		const float2 ld = LenDepthTex.SampleLevel(PointClamp, uvS, 0);
		const float fg = saturate((depthCenter - ld.y) * 20.0 * rcpDP);
		const float lV = lerp(lVBg, ld.x * 0.5, fg);
		const float w = saturate(lV - lT) / max(lV, 1e-4) * (1.2 - t);

		acc += float4(c, 1.0) * w;
		lVBg = max(lVBg, lV);
		t = Interval(count, 2.0) ? t - dt : t;
		count += 1.0;
	}

	acc += float4(centerLin, 1.0) * (1.2 / (lVBg * sc * 2.0));
	Output[dtid.xy] = float4(EncodeColor(acc.rgb / max(acc.a, 1e-4)), OriginalScene.Load(int3(dtid.xy, 0)).a);

#endif
}

#endif
