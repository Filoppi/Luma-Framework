// System Shock 2: 25th Anniversary Remaster - per object motion blur (see "motion_blur.h").
// Compute shader port of Kino/Motion (https://github.com/keijiro/KinoMotion, "Prefilter.cginc" and "Reconstruction.cginc"), which is
// McGuire's "A Reconstruction Filter for Plausible Motion Blur" (2012): velocity setup, TileMax, NeighborMax, then the reconstruction filter.
// The pass is picked by MB_PASS: 0 velocity setup, 1 TileMax, 2 NeighborMax, 3 reconstruction.
// The reconstruction (pass 3) has two implementations, picked by MB_RECONSTRUCTION: 0 the Kino/McGuire filter, 1 Jorge Jimenez's gather (Jorge Jimenez,
// Next Generation Post Processing in Call of Duty: Advanced Warfare, SIGGRAPH 2014; Wicked Engine's motionblurCS.hlsl (MIT) as a reference).
// Differences from Kino: float16 textures hold the intermediates (velocity in pixels, no 8 bit packing and no normalization by the maximum blur radius), the
// TileMax is one pass over the tile instead of the 2 pixel hierarchy (same result), velocity comes from the game's motion vectors and the depth is the
// scene depth composite. Modes: 1 objects only (the camera's own motion, reprojected from the depth, is taken out of the vectors; the first person view
// model keeps its vectors), 2 objects and camera.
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

#define SS2MV_NO_OBJECT_CBUFFER // The blur has its own constants
#include "Includes/SS2MotionVectors.hlsl"

#ifndef MB_PASS
#define MB_PASS 3
#endif

// Pass 3's reconstruction: 0 Kino/McGuire, 1 Jimenez (Call of Duty: Advanced Warfare)
#ifndef MB_RECONSTRUCTION
#define MB_RECONSTRUCTION 1
#endif

cbuffer MotionBlurConstants : register(b0)
{
	row_major float4x4 Reprojection;                // Last frame's view projection * inverse of this frame's (see "Luma_SS2_MVFill.hlsl")
	row_major float4x4 InvCurViewProjNoTranslation; // Clip to the sky's direction, this frame
	row_major float4x4 CurViewProjNoTranslation;    // The sky's direction to clip, this frame
	row_major float4x4 PrevViewProjNoTranslation;   // Last frame's
	uint2 Size;
	uint2 TileCount;
	float VelocityScale;    // Shutter angle / 360
	float MaxBlurRadius;    // Pixels
	float RcpMaxBlurRadius;
	float LoopCount;        // Kino's _LoopCount (sample count / 2)
	uint TileSize;          // Pixels, a multiple of 8, >= the maximum blur radius
	float EnemyStrength;    // Replaces ObjectStrength on creature pixels (the character mask)
	uint DebugView;         // 1: velocity (left) and NeighborMax (right) as colors
	float Time;             // Moves the noise from frame to frame, kept small
	float4 DepthProjection; // A, B, C, D of the scene depth: depth = (A * z + B) / (C * z + D), z the view space z
	float ObjectStrength;   // Multiplies the motion of objects (the vector minus the camera's), rigid ones and everything but the creatures
	float CameraStrength;   // Multiplies the camera's own motion (0 in mode 1)
	float2 JitterNDC;       // The NDC offset (y up) the scene depth was rasterised with: the sample of a pixel sits at its centre + this
}

Texture2D<float2> MotionVectors : register(t0); // UV space, previous minus current; >= 16384 where nothing wrote
Texture2D<float> SceneDepth : register(t1);     // Standard depth, near 0, far 1
Texture2D<float> ViewModelMask : register(t2);  // 1 where the first person view model is (null: none)
Texture2D<float4> VelocityTex : register(t3);   // xy: velocity in pixels (half the blur length), z: view space distance
Texture2D<float2> TileTex : register(t4);       // Pass 2: TileMax. Pass 3: NeighborMax.
Texture2D<float4> SceneColor : register(t5);
Texture2D<float> CharacterMask : register(t6);  // Pass 0: 1 where a creature (skinned character) was drawn last (null: none)
SamplerState LinearClamp : register(s0);

#if MB_PASS == 0 || MB_PASS == 3
RWTexture2D<float4> Output : register(u0);
#else
RWTexture2D<float2> Output : register(u0);
#endif

// Returns the largest vector of v1 and v2.
float2 VMax(float2 v1, float2 v2)
{
	return dot(v1, v1) < dot(v2, v2) ? v2 : v1;
}

#if MB_PASS == 0

// The camera's own motion at a pixel, from its depth: previous minus current, UV space (same as "Luma_SS2_MVFill.hlsl")
float2 CameraMotion(uint2 pixel, float depth)
{
	const float2 uv = (float2(pixel) + 0.5) / float2(Size);
	const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - JitterNDC; // The depth belongs to the jittered sample position

	return SS2MV_CameraMotion(ndc, depth, Reprojection, InvCurViewProjNoTranslation, CurViewProjNoTranslation, PrevViewProjNoTranslation);
}

// Distance in front of the camera (positive) of a depth value
float ViewDistance(float depth)
{
	const float denominator = DepthProjection.x - DepthProjection.z * depth;
	const float z = abs(denominator) > 1e-12 ? (DepthProjection.w * depth - DepthProjection.y) / denominator : 1.0;
	return max(abs(z), 1e-4);
}

// Velocity texture setup (Kino's frag_VelocitySetup)
[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= Size))
		return;

	const float2 written = MotionVectors.Load(int3(dtid.xy, 0));
	const bool hasVector = written.x < 16384.0;
	const float depth = SceneDepth.Load(int3(dtid.xy, 0));
	const bool viewModel = ViewModelMask.Load(int3(dtid.xy, 0)) > 0.5;

	// The camera's part (from the depth) and the objects' part (the vector minus it), previous minus current, UV space. The view model has no camera part.
	const float2 cameraPart = viewModel ? 0.0 : CameraMotion(dtid.xy, depth);
	const float2 objectPart = hasVector ? written - cameraPart : 0.0;
	const bool enemy = CharacterMask.Load(int3(dtid.xy, 0)) > 0.5 && !viewModel;
	const float2 motion = cameraPart * CameraStrength + objectPart * (enemy ? EnemyStrength : ObjectStrength);

	// Kino's convention is the opposite sign (the filter is symmetric, so it makes no difference). Apply the exposure time (the blur spans both ways, so half of it)
	// and convert to the pixel space.
	float2 v = -motion * (VelocityScale * 0.5) * float2(Size);

	// Clamp the vector with the maximum blur radius.
	v /= max(1.0, length(v) * RcpMaxBlurRadius);

	Output[dtid.xy] = float4(v, ViewDistance(depth), 0.0);
}

#elif MB_PASS == 1

groupshared float2 tileMaxShared[256];

// TileMax filter: the largest velocity of each TileSize x TileSize tile (Kino's frag_TileMax1/2/V in one pass), 16 x 16 threads per tile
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

// NeighborMax filter (Kino's frag_NeighborMax): the largest velocity of the 3x3 tiles around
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

// Returns true or false with a given interval.
bool Interval(float phase, float interval)
{
	return frac(phase / interval) > 0.499;
}

// Interleaved gradient function from Jimenez 2014 http://goo.gl/eomGso
float GradientNoise(float2 uv)
{
	uv = floor((uv + Time) * float2(Size));
	const float f = dot(float2(0.06711056, 0.00583715), uv);
	return frac(52.9829189 * frac(f));
}

// Jitter function for tile lookup (a quarter of a tile)
float2 JitterTile(float2 uv)
{
	float rx, ry;
	sincos(GradientNoise(uv + float2(2.0, 0.0)) * 3.14159265 * 2.0, ry, rx);
	return float2(rx, ry) * (float(TileSize) / float2(Size)) / 4.0;
}

// Velocity (pixels) and distance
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

// Depth test of a sample against the center (Jimenez 2014): x is how much the sample is in the background, y in the foreground
float2 DepthCmp(float centerDepth, float sampleDepth, float depthScale)
{
	return saturate(0.5 + float2(depthScale, -depthScale) * (sampleDepth - centerDepth));
}

// Spreading test (Jimenez 2014): how much a blur of length spreadLen (x: the center's, y: the sample's) reaches the sample's offset
float2 SpreadCmp(float offsetLen, float2 spreadLen, float pixelToSampleUnitsScale)
{
	return saturate(pixelToSampleUnitsScale * spreadLen - offsetLen + 1.0);
}

float SampleWeight(float centerDepth, float sampleDepth, float offsetLen, float centerSpreadLen, float sampleSpreadLen, float pixelToSampleUnitsScale, float depthScale)
{
	return dot(DepthCmp(centerDepth, sampleDepth, depthScale), SpreadCmp(offsetLen, float2(centerSpreadLen, sampleSpreadLen), pixelToSampleUnitsScale));
}

#endif

// Reconstruction filter (Kino's frag_Reconstruction, or Jimenez's gather)
[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	if (any(dtid.xy >= Size))
		return;

	const float2 texel = 1.0 / float2(Size);
	const float2 uv = (float2(dtid.xy) + 0.5) * texel;

	// Color sample at the center point
	const float4 c_p = SceneColor.Load(int3(dtid.xy, 0));

	// Velocity/Depth sample at the center point
	const float3 vd_p = SampleVelocity(uv);
	const float l_v_p = max(length(vd_p.xy), 0.5);
	const float rcp_d_p = 1.0 / vd_p.z;

	// NeighborMax vector sample at the center point
	const float2 v_max = SampleNeighborMax(uv + JitterTile(uv));
	const float l_v_max = length(v_max);

	if (DebugView != 0)
	{
		Output[dtid.xy] = float4(DebugColor(dtid.x < Size.x / 2 ? vd_p.xy : SampleNeighborMax(uv)), c_p.a);
		return;
	}

#if MB_RECONSTRUCTION == 0

	// Escape early if the NeighborMax vector is small enough.
	if (l_v_max < 2.0)
	{
		Output[dtid.xy] = c_p;
		return;
	}

	// Use V_p as a secondary sampling direction except when it's too small
	// compared to V_max. This vector is rescaled to be the length of V_max.
	const float2 v_alt = (l_v_p * 2.0 > l_v_max) ? vd_p.xy * (l_v_max / l_v_p) : v_max;

	// Determine the sample count.
	const float sc = floor(min(LoopCount, l_v_max / 2.0));

	// Loop variables (starts from the outermost sample)
	const float dt = 1.0 / sc;
	const float t_offs = (GradientNoise(uv) - 0.5) * dt;
	float t = 1.0 - dt / 2.0;
	float count = 0.0;

	// Background velocity
	// This is used for tracking the maximum velocity in the background layer.
	float l_v_bg = max(l_v_p, 1.0);

	// Color accumlation
	float4 acc = 0.0;

	[loop]
	while (t > dt / 4.0)
	{
		// Sampling direction (switched per every two samples)
		const float2 v_s = Interval(count, 4.0) ? v_alt : v_max;

		// Sample position (inverted per every sample)
		const float t_s = (Interval(count, 2.0) ? -t : t) + t_offs;

		// Distance to the sample position
		const float l_t = l_v_max * abs(t_s);

		// UVs for the sample position
		const float2 uv_s = uv + v_s * t_s * texel;

		// Color sample
		const float3 c = SceneColor.SampleLevel(LinearClamp, uv_s, 0).rgb;

		// Velocity/Depth sample
		const float3 vd = SampleVelocity(uv_s);

		// Background/Foreground separation
		const float fg = saturate((vd_p.z - vd.z) * 20.0 * rcp_d_p);

		// Length of the velocity vector
		const float l_v = lerp(l_v_bg, length(vd.xy), fg);

		// Sample weight
		// (Distance test) * (Spreading out by motion) * (Triangular window)
		// A foreground sample at rest has a velocity of exactly 0 here (Kino's packed velocity never decodes to 0): the division would be 0 / 0, a NaN pixel (black)
		const float w = saturate(l_v - l_t) / max(l_v, 1e-4) * (1.2 - t);

		// Color accumulation
		acc += float4(c, 1.0) * w;

		// Update the background velocity.
		l_v_bg = max(l_v_bg, l_v);

		// Advance to the next sample.
		t = Interval(count, 2.0) ? t - dt : t;
		count += 1.0;
	}

	// Add the center sample.
	acc += float4(c_p.rgb, 1.0) * (1.2 / (l_v_bg * sc * 2.0));

	Output[dtid.xy] = float4(acc.rgb / acc.a, c_p.a);

#else // MB_RECONSTRUCTION == 1

	// Escape early if the NeighborMax vector is too small to blur
	if (l_v_max < 0.5)
	{
		Output[dtid.xy] = c_p;
		return;
	}

	// Pairs of samples along NeighborMax (one on each side of the pixel), one pair per 2 pixels of blur
	const float pairs = clamp(ceil(l_v_max * 0.5), 1.0, LoopCount);
	const float pixelToSampleUnitsScale = pairs / l_v_max;

	// Full foreground/background at +-5% of the center's distance (the view distance is linear, larger = farther)
	static const float kDepthScale = 10.0;
	const float depthScale = kDepthScale / vd_p.z;

	// Moves the samples by a fraction of the sample spacing, from pixel to pixel
	const float noise = GradientNoise(uv);

	// The center's real blur length (not the 0.5 clamped l_v_p)
	const float centerSpreadLen = length(vd_p.xy);

	float4 sum = 0.0;

	[loop]
	for (float i = 0; i < pairs; i += 1.0)
	{
		// Distance to the center in sample units, and in pixels along NeighborMax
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

		// Mirror filter: when one side is a background sample that the other side's foreground blur covers, use that side's weight for both
		const bool2 mirror = bool2(vd1.z > vd2.z, len2 > len1);
		w1 = all(mirror) ? w2 : w1;
		w2 = any(mirror) ? w2 : w1;

		sum += w1 * float4(c1, 1.0) + w2 * float4(c2, 1.0);
	}

	// Not divided by the sum of the weights: the center color fills the part that the samples don't cover (sum.a is the covered fraction)
	sum /= pairs * 2.0;

	Output[dtid.xy] = float4(sum.rgb + (1.0 - sum.a) * c_p.rgb, c_p.a);

#endif // MB_RECONSTRUCTION
}

#endif
