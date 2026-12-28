// Per-object and camera motion blur compute shader (MB_PASS: 0 velocity, 1 TileMax, 2 NeighborMax, 3 reconstruction).
// Port of Kino/Motion (McGuire 2012) with Jimenez 2014 (CoD:AW) reconstruction option (MB_RECONSTRUCTION: 0 Kino, 1 Jimenez).
//
// Kino/Motion - Motion blur effect
//
// Copyright (C) 2016 Keijiro Takahashi
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#define SS2MV_NO_OBJECT_CBUFFER
#include "Includes/SS2MotionVectors.hlsl"

#ifndef MB_PASS
#define MB_PASS 3
#endif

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
	float EnemyStrength;
	uint DebugView;
	float Time;
	float4 DepthProjection;
	float ObjectStrength;
	float CameraStrength;
	float2 JitterNDC;
}

Texture2D<float2> MotionVectors : register(t0);
Texture2D<float> SceneDepth : register(t1);
Texture2D<float> ViewModelMask : register(t2);
Texture2D<float4> VelocityTex : register(t3);
Texture2D<float2> TileTex : register(t4);
Texture2D<float4> SceneColor : register(t5);
Texture2D<float> CharacterMask : register(t6);
SamplerState LinearClamp : register(s0);

#if MB_PASS == 0 || MB_PASS == 3
RWTexture2D<float4> Output : register(u0);
#else
RWTexture2D<float2> Output : register(u0);
#endif

float2 VMax(float2 v1, float2 v2)
{
	return dot(v1, v1) < dot(v2, v2) ? v2 : v1;
}

#if MB_PASS == 0

float2 CameraMotion(uint2 pixel, float depth)
{
	const float2 uv = (float2(pixel) + 0.5) / float2(Size);
	const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - JitterNDC;

	return SS2MV_CameraMotion(ndc, depth, Reprojection, InvCurViewProjNoTranslation, CurViewProjNoTranslation, PrevViewProjNoTranslation);
}

float ViewDistance(float depth)
{
	const float denominator = DepthProjection.x - DepthProjection.z * depth;
	const float z = abs(denominator) > 1e-12 ? (DepthProjection.w * depth - DepthProjection.y) / denominator : 1.0;
	return max(abs(z), 1e-4);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= Size))
		return;

	const float2 written = MotionVectors.Load(int3(dtid.xy, 0));
	const bool hasVector = written.x < 16384.0;
	const float depth = SceneDepth.Load(int3(dtid.xy, 0));
	const bool viewModel = ViewModelMask.Load(int3(dtid.xy, 0)) > 0.5;

	const float2 cameraPart = viewModel ? 0.0 : CameraMotion(dtid.xy, depth);
	const float2 objectPart = hasVector ? written - cameraPart : 0.0;
	const bool enemy = CharacterMask.Load(int3(dtid.xy, 0)) > 0.5 && !viewModel;
	const float2 motion = cameraPart * CameraStrength + objectPart * (enemy ? EnemyStrength : ObjectStrength);

	float2 v = -motion * (VelocityScale * 0.5) * float2(Size);
	v /= max(1.0, length(v) * RcpMaxBlurRadius);

	Output[dtid.xy] = float4(v, ViewDistance(depth), 0.0);
}

#elif MB_PASS == 1

groupshared float2 tileMaxShared[256];

[numthreads(16, 16, 1)]
void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
	const uint2 origin = groupID.xy * TileSize;

	float2 vo = 0.0;
	for (uint y = groupThreadID.y; y < TileSize; y += 16)
	{
		for (uint x = groupThreadID.x; x < TileSize; x += 16)
		{
			const uint2 pixel = origin + uint2(x, y);
			if (all(pixel < Size))
				vo = VMax(vo, VelocityTex.Load(int3(pixel, 0)).xy);
		}
	}

	tileMaxShared[groupIndex] = vo;
	GroupMemoryBarrierWithGroupSync();
	[unroll]
	for (uint stride = 128; stride > 0; stride >>= 1)
	{
		if (groupIndex < stride)
			tileMaxShared[groupIndex] = VMax(tileMaxShared[groupIndex], tileMaxShared[groupIndex + stride]);
		GroupMemoryBarrierWithGroupSync();
	}

	if (groupIndex == 0)
		Output[groupID.xy] = tileMaxShared[0];
}

#elif MB_PASS == 2

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= TileCount))
		return;

	const float cw = 1.01; // center weight tweak
	const int2 maxTile = int2(TileCount) - 1;

	float2 vo = 0.0;
	[unroll]
	for (int dy = -1; dy <= 1; dy++)
	{
		[unroll]
		for (int dx = -1; dx <= 1; dx++)
		{
			const int2 tile = clamp(int2(dtid.xy) + int2(dx, dy), int2(0, 0), maxTile);
			float2 v = TileTex.Load(int3(tile, 0));
			if (dx == 0 && dy == 0)
				v *= cw;
			vo = VMax(vo, v);
		}
	}

	Output[dtid.xy] = vo / cw;
}

#else // MB_PASS == 3

bool Interval(float phase, float interval)
{
	return frac(phase / interval) > 0.499;
}

float GradientNoise(float2 uv)
{
	uv = floor((uv + Time) * float2(Size));
	const float f = dot(float2(0.06711056, 0.00583715), uv);
	return frac(52.9829189 * frac(f));
}

float2 JitterTile(float2 uv)
{
	float rx, ry;
	sincos(GradientNoise(uv + float2(2.0, 0.0)) * 3.14159265 * 2.0, ry, rx);
	return float2(rx, ry) * (float(TileSize) / float2(Size)) / 4.0;
}

float3 SampleVelocity(float2 uv)
{
	const int2 pixel = clamp(int2(floor(uv * float2(Size))), int2(0, 0), int2(Size) - 1);
	return VelocityTex.Load(int3(pixel, 0)).xyz;
}

float2 SampleNeighborMax(float2 uv)
{
	const int2 tile = clamp(int2(floor(uv * float2(Size) / float(TileSize))), int2(0, 0), int2(TileCount) - 1);
	return TileTex.Load(int3(tile, 0));
}

float3 DebugColor(float2 v)
{
	return float3(0.5 + 0.5 * v * RcpMaxBlurRadius, 0.25 * saturate(length(v) * RcpMaxBlurRadius));
}

#if MB_RECONSTRUCTION != 0

float2 DepthCmp(float centerDepth, float sampleDepth, float depthScale)
{
	return saturate(0.5 + float2(depthScale, -depthScale) * (sampleDepth - centerDepth));
}

float2 SpreadCmp(float offsetLen, float2 spreadLen, float pixelToSampleUnitsScale)
{
	return saturate(pixelToSampleUnitsScale * spreadLen - offsetLen + 1.0);
}

float SampleWeight(float centerDepth, float sampleDepth, float offsetLen, float centerSpreadLen, float sampleSpreadLen, float pixelToSampleUnitsScale, float depthScale)
{
	return dot(DepthCmp(centerDepth, sampleDepth, depthScale), SpreadCmp(offsetLen, float2(centerSpreadLen, sampleSpreadLen), pixelToSampleUnitsScale));
}

#endif

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= Size))
		return;

	const float2 texel = 1.0 / float2(Size);
	const float2 uv = (float2(dtid.xy) + 0.5) * texel;

	const float4 c_p = SceneColor.Load(int3(dtid.xy, 0));

	const float3 vd_p = SampleVelocity(uv);
	const float l_v_p = max(length(vd_p.xy), 0.5);
	const float rcp_d_p = 1.0 / vd_p.z;

	const float2 v_max = SampleNeighborMax(uv + JitterTile(uv));
	const float l_v_max = length(v_max);

	if (DebugView != 0)
	{
		Output[dtid.xy] = float4(DebugColor(dtid.x < Size.x / 2 ? vd_p.xy : SampleNeighborMax(uv)), c_p.a);
		return;
	}

#if MB_RECONSTRUCTION == 0

	if (l_v_max < 2.0)
	{
		Output[dtid.xy] = c_p;
		return;
	}

	const float2 v_alt = (l_v_p * 2.0 > l_v_max) ? vd_p.xy * (l_v_max / l_v_p) : v_max;
	const float sc = floor(min(LoopCount, l_v_max / 2.0));

	const float dt = 1.0 / sc;
	const float t_offs = (GradientNoise(uv) - 0.5) * dt;
	float t = 1.0 - dt / 2.0;
	float count = 0.0;
	float l_v_bg = max(l_v_p, 1.0);
	float4 acc = 0.0;

	[loop]
	while (t > dt / 4.0)
	{
		const float2 v_s = Interval(count, 4.0) ? v_alt : v_max;
		const float t_s = (Interval(count, 2.0) ? -t : t) + t_offs;
		const float l_t = l_v_max * abs(t_s);
		const float2 uv_s = uv + v_s * t_s * texel;

		const float3 c = SceneColor.SampleLevel(LinearClamp, uv_s, 0).rgb;
		const float3 vd = SampleVelocity(uv_s);
		const float fg = saturate((vd_p.z - vd.z) * 20.0 * rcp_d_p);
		const float l_v = lerp(l_v_bg, length(vd.xy), fg);

		// Guard max(l_v, 1e-4) against 0 / 0 NaN on stationary foreground pixels.
		const float w = saturate(l_v - l_t) / max(l_v, 1e-4) * (1.2 - t);

		acc += float4(c, 1.0) * w;
		l_v_bg = max(l_v_bg, l_v);

		t = Interval(count, 2.0) ? t - dt : t;
		count += 1.0;
	}

	acc += float4(c_p.rgb, 1.0) * (1.2 / (l_v_bg * sc * 2.0));

	Output[dtid.xy] = float4(acc.rgb / acc.a, c_p.a);

#else // MB_RECONSTRUCTION == 1

	if (l_v_max < 0.5)
	{
		Output[dtid.xy] = c_p;
		return;
	}

	const float pairs = clamp(ceil(l_v_max * 0.5), 1.0, LoopCount);
	const float pixelToSampleUnitsScale = pairs / l_v_max;

	static const float kDepthScale = 10.0;
	const float depthScale = kDepthScale / vd_p.z;
	const float noise = GradientNoise(uv);
	const float centerSpreadLen = length(vd_p.xy);

	float4 sum = 0.0;

	[loop]
	for (float i = 0; i < pairs; i += 1.0)
	{
		const float offsetLen = i + noise;
		const float2 offsetPx = v_max * (offsetLen / pairs);

		const float2 uv1 = uv + offsetPx * texel;
		const float2 uv2 = uv - offsetPx * texel;

		const float3 c1 = SceneColor.SampleLevel(LinearClamp, uv1, 0).rgb;
		const float3 c2 = SceneColor.SampleLevel(LinearClamp, uv2, 0).rgb;

		const float3 vd1 = SampleVelocity(uv1);
		const float3 vd2 = SampleVelocity(uv2);
		const float len1 = length(vd1.xy);
		const float len2 = length(vd2.xy);

		float w1 = SampleWeight(vd_p.z, vd1.z, offsetLen, centerSpreadLen, len1, pixelToSampleUnitsScale, depthScale);
		float w2 = SampleWeight(vd_p.z, vd2.z, offsetLen, centerSpreadLen, len2, pixelToSampleUnitsScale, depthScale);

		// Mirror filter: when one side is background covered by the opposite foreground blur, copy that weight.
		const bool2 mirror = bool2(vd1.z > vd2.z, len2 > len1);
		w1 = all(mirror) ? w2 : w1;
		w2 = any(mirror) ? w2 : w1;

		sum += w1 * float4(c1, 1.0) + w2 * float4(c2, 1.0);
	}

	sum /= pairs * 2.0;

	Output[dtid.xy] = float4(sum.rgb + (1.0 - sum.a) * c_p.rgb, c_p.a);

#endif // MB_RECONSTRUCTION
}

#endif
