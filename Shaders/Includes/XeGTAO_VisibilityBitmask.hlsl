// Luma: Finite angular intervals for XeGTAO. See https://cdrinmatane.github.io/posts/ssaovb-code/
#ifndef LUMA_XEGTAO_VISIBILITY_BITMASK_HLSL
#define LUMA_XEGTAO_VISIBILITY_BITMASK_HLSL

// VB-GTAO only.
#define SECTOR_COUNT 32u

#ifndef XE_GTAO_VBAO_THICKNESS
#define XE_GTAO_VBAO_THICKNESS(radius) THICKNESS
#endif

// Luma: A sector boundary can be 0 or 32. Never shift a 32-bit value by 32.
uint XeGTAO_SectorPrefix(uint boundary)
{
   return boundary == 0u ? 0u : (0xFFFFFFFFu >> (SECTOR_COUNT - max(boundary, 1u)));
}

// Luma: Divide GTAO's arc integral by the open slice once per direction. A bit represents 1/32 of its lighting.
float3 XeGTAO_SliceWeights(float N)
{
#if XE_GTAO_NORMALIZE_VISIBILITY
   float sinN, cosN;
   sincos(N, sinN, cosN);
   return float3(sinN, float2(sinN, cosN) / (2.0 * (cosN + N * sinN)));
#else
   return float3(N, 0.0, 0.0);
#endif
}

uint XeGTAO_SampleMask(float3 deltaPos, float3 samplePos, float3 V, float3 weights, float samplingDirection, float radius)
{
   // Reject samples outside of the radius.
   float distanceSq = dot(deltaPos, deltaPos);
   if (distanceSq >= radius * radius || distanceSq <= 0.0)
      return 0u;

   // Luma: The back face is "thickness" further along the sample's own view ray (as in GT-VBAO), not the center pixel's.
   // The camera is the view space origin. Off center at wide FOVs, the two rays diverge.
   // Unlike GT-VBAO, the offset is a distance along the ray rather than a view Z delta, so thickness doesn't grow towards the screen edges.
   float3 deltaPosBackface = deltaPos + samplePos * (XE_GTAO_VBAO_THICKNESS(radius) * rsqrt(max(dot(samplePos, samplePos), 1e-12)));

   // Project sample onto the unit circle and compute the angle relative to V
   float2 lengthsSq = float2(distanceSq, dot(deltaPosBackface, deltaPosBackface));
   float2 cosines = float2(dot(deltaPos, V), dot(deltaPosBackface, V)) * rsqrt(max(lengthsSq, 1e-12));
   cosines = clamp(cosines, -1.0, 1.0);
#if XE_GTAO_NORMALIZE_VISIBILITY
   // Luma: Clip at the tangent on this side. Expand cos(2h - N) to reuse the front and back cosines.
   cosines = max(cosines, samplingDirection * weights.x);
   float2 sinSq = saturate(1.0 - cosines * cosines);
   float2 angles = float2(XeGTAO_FastACos(cosines.x), XeGTAO_FastACos(cosines.y));
   float2 arc = weights.y * (angles - XE_GTAO_PI_HALF - cosines * sqrt(sinSq)) - samplingDirection * weights.z * sinSq;
   float2 frontBackHorizon = saturate(0.5 + arc);
#else
   float N = weights.x;
   float2 frontBackHorizon = float2(XeGTAO_FastACos(cosines.x), XeGTAO_FastACos(cosines.y));
   // Shift sample from V to normal, map to [0..1] with smoothstep
   frontBackHorizon = smoothstep(0.0, 1.0, (samplingDirection * -frontBackHorizon - N + XE_GTAO_PI_HALF) / XE_GTAO_PI);
#endif

   // Sampling direction inverts min/max angles
   // Luma: Round both boundaries consistently. XOR gives the interval in either order.
   uint2 boundaries = (uint2)round(frontBackHorizon * float(SECTOR_COUNT));
   return XeGTAO_SectorPrefix(boundaries.x) ^ XeGTAO_SectorPrefix(boundaries.y);
}

#endif
