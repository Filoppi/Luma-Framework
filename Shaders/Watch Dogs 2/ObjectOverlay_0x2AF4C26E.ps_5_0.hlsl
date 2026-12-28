#include "Includes/Common.hlsl"

cbuffer Global : register(b0)
{
  float4 EnvironmentLuminances : packoffset(c0);
  float4 FakeEarthShadowPlane : packoffset(c1);
  float4 GlobalLightsIntensity : packoffset(c2);
  float4 GlobalWeatherControl : packoffset(c3);
  float4 MaterialWetnessParams[22] : packoffset(c4);
  float4 WindGlobalTurbulence : packoffset(c26);
  float4 WindVelocityTextureCoverage : packoffset(c27);
  float4 WorldLoadingRingSizes[2] : packoffset(c28);

  struct
  {
    float debugValue0;
    float debugValue1;
    float debugValue2;
    float debugValue3;
  } DebugValues : packoffset(c30);

  float3 SunShadowDirection : packoffset(c31);
  float CrowdAnimationStartTime : packoffset(c31.w);
  float3 WindGlobalNoiseTextureChannelSel : packoffset(c32);
  float GlobalReflectionTextureBlendRatio : packoffset(c32.w);
  float3 WindGlobalNoiseTextureCoverage : packoffset(c33);
  float GlobalWaterLevel : packoffset(c33.w);

  struct
  {
    float time;
    float staticReflectionIntensity;
    float gameDeltaTime;
  } GlobalScalars : packoffset(c34);

  float RcpStaticReflectionExposureScale : packoffset(c34.w);
  float2 GlobalNoiseSampler2DSquareSize : packoffset(c35);
  float SandstormIntensity : packoffset(c35.z);
  float StaticReflectionIntensityDest : packoffset(c35.w);
  float2 WindNoiseDeltaVector : packoffset(c36);
  float TimeOfDay : packoffset(c36.z);
  float VertexAOIntensity : packoffset(c36.w);
  float2 WindVector : packoffset(c37);
}

cbuffer Viewport : register(b1)
{
  float4 CameraNearPlaneSize : packoffset(c0);
  float4x4 DepthTextureTransform : packoffset(c1);
  float4 FSMClipPlanes : packoffset(c5);
  float4 FacettedShadowCastParams : packoffset(c6);
  float4 FogValues0 : packoffset(c7);
  float4 FogValues1 : packoffset(c8);
  float4x4 InvProjectionMatrix : packoffset(c9);
  float4x4 InvProjectionMatrixDepth : packoffset(c13);
  float4x3 InvViewMatrix : packoffset(c17);
  float4x4 PreviousViewProjectionMatrix : packoffset(c20);
  float4x4 ProjectionMatrix : packoffset(c24);
  float4 RainOcclusionFadeParams : packoffset(c28);
  float4x4 RainOcclusionProjectionMatrix : packoffset(c29);
  float4 RainOcclusionShadowMapSize : packoffset(c33);
  float4 ReflectionVolumeDebugColors[15] : packoffset(c34);
  float4 VPosOffset : packoffset(c49);
  float4 VPosScale : packoffset(c50);
  float4x3 ViewMatrix : packoffset(c51);
  float4x4 ViewProjectionMatrix : packoffset(c54);
  float4x4 ViewRotProjectionMatrix : packoffset(c58);
  float4x4 ViewRotProjectionMatrixPure : packoffset(c62);
  float4 ViewportSize : packoffset(c66);

  struct
  {
    float near;
    float far;
    float view;
    float oneOverView;
  } CameraDistances : packoffset(c67);


  struct
  {
    float4x4 inverseTransform;
    float3 rcpFadeRangePositive;
    float textureArrayIndexAsFloat;
    float3 rcpFadeRangeNegative;
    float fadeFactor;
    float2 multipliers;
    uint parallaxCorrection;
    float padding0;
  } ReflectionVolumes[15] : packoffset(c68);

  float3 CameraDirection : packoffset(c173);
  float DefaultReflectionTextureArrayIndexAsFloat : packoffset(c173.w);
  float3 CameraPosition : packoffset(c174);
  float DynamicCubeMapReflectionTextureMaxMipIndex : packoffset(c174.w);
  float3 CullingCameraPosition : packoffset(c175);
  float ExposedWhitePointOverExposureScale : packoffset(c175.w);
  float3 FogColorVector : packoffset(c176);
  float ExposureScale : packoffset(c176.w);
  float3 OppositeFogColorDelta : packoffset(c177);
  float MaxParaboloidReflectionMipIndex : packoffset(c177.w);
  float3 SideFogColor : packoffset(c178);
  float MaxStaticReflectionMipIndex : packoffset(c178.w);
  float3 SunFogColorDelta : packoffset(c179);
  float MeasuredExposureScale : packoffset(c179.w);
  float3 TemporalFilteringParams : packoffset(c180);
  float RaindropRippleScale : packoffset(c180.w);
  float3 UncompressDepthWeights : packoffset(c181);
  float ReflectionScaleDistanceMul : packoffset(c181.w);
  float3 UncompressDepthWeightsWS : packoffset(c182);
  float ReflectionScaleStrength : packoffset(c182.w);
  float3 ViewPoint : packoffset(c183);
  float SkyParaboloidTextureMaxMipIndex : packoffset(c183.w);
  float2 DefaultReflectionMultipliers : packoffset(c184);
  bool UseOnlySkyReflection : packoffset(c184.z);
  float2 ReflectionGIControl : packoffset(c185);
  uint2 SelectedPixel : packoffset(c185.z);
}

SamplerState ColorClamp : register(s0);
SamplerState ColorPointClamp : register(s1);
Texture2D<float4> NethackPostFX__MaskTexture__TexObj__ : register(t0);

float4 SampleMask(float2 uv)
{
  return NethackPostFX__MaskTexture__TexObj__.Sample(ColorPointClamp, uv);
}

float GetEdge(float4 center, float4 neighbor)
{
  float alphaEdge = saturate(2.0 * abs(center.a - neighbor.a));
  float lengthEdge = saturate(abs(length(center.rgb) - length(neighbor.rgb)));
  float directionEdge = saturate(1.0 - dot(normalize(center.rgb), normalize(neighbor.rgb)));
  float colorEdge = max(lengthEdge, directionEdge) * center.a;
  return colorEdge + alphaEdge * (1.0 - colorEdge);
}

float GetOutline(float2 uv, float4 center, float radius, out float4 weightedMask)
{
  float2 stepUV = ViewportSize.zw * radius;
  float4 up = SampleMask(uv - float2(0, stepUV.y));
  float4 down = SampleMask(uv + float2(0, stepUV.y));
  float4 left = SampleMask(uv - float2(stepUV.x, 0));
  float4 right = SampleMask(uv + float2(stepUV.x, 0));

  weightedMask.rgb = center.rgb * center.a + down.rgb * down.a + up.rgb * up.a + left.rgb * left.a + right.rgb * right.a;
  weightedMask.a = center.a + down.a + up.a + left.a + right.a;
  float weight = (center.a + up.a + down.a + left.a + right.a) * 0.125;
  float4 topRight, bottomLeft, topLeft, bottomRight;
  [branch] if (radius == 1.0)
  {
    float2 offset = stepUV * weight;
    topRight = NethackPostFX__MaskTexture__TexObj__.Sample(ColorClamp, uv + float2(offset.x, -offset.y));
    bottomLeft = NethackPostFX__MaskTexture__TexObj__.Sample(ColorClamp, uv + float2(-offset.x, offset.y));
    topLeft = NethackPostFX__MaskTexture__TexObj__.Sample(ColorClamp, uv - offset);
    bottomRight = NethackPostFX__MaskTexture__TexObj__.Sample(ColorClamp, uv + offset);
  }
  else
  {
    // Luma: fixed the diagonal samples. Bilinear filtering needs to cover a whole 1080p texel even at higher resolutions.
    float4 midRight = lerp(center, right, weight);
    float4 midLeft = lerp(center, left, weight);
    topRight = lerp(midRight, lerp(up, SampleMask(uv + float2(stepUV.x, -stepUV.y)), weight), weight);
    bottomLeft = lerp(midLeft, lerp(down, SampleMask(uv + float2(-stepUV.x, stepUV.y)), weight), weight);
    topLeft = lerp(midLeft, lerp(up, SampleMask(uv - stepUV), weight), weight);
    bottomRight = lerp(midRight, lerp(down, SampleMask(uv + stepUV), weight), weight);
  }

  return (GetEdge(center, topRight) + GetEdge(center, bottomRight) + GetEdge(center, topLeft) + GetEdge(center, bottomLeft)) * 1.25;
}

// This version runs when we are in the alternative blue and grey view of the world
void main(
  float3 v0 : TEXCOORD0,
  linear centroid float2 v1 : TEXCOORD1,
  linear noperspective float4 v2 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  const float4 icb[] = {
    float4(0.0747012272, 0.0, 0.0, 0.0),
    float4(0.0271708835, 0.0, 0.0, 0.0),
    float4(0.661726475, 0.0, 0.0, 0.0),
    float4(0.995930016, 0.0, 0.0, 0.0),
    float4(0.23739782, 0.0, 0.0, 0.0),
    float4(0.269059449, 0.0, 0.0, 0.0),
    float4(0.666550815, 0.0, 0.0, 0.0),
    float4(0.0896320194, 0.0, 0.0, 0.0),
    float4(0.911433399, 0.0, 0.0, 0.0),
    float4(0.875311971, 0.0, 0.0, 0.0),
    float4(0.113883287, 0.0, 0.0, 0.0),
    float4(0.0430280454, 0.0, 0.0, 0.0),
    float4(0.290476054, 0.0, 0.0, 0.0),
    float4(0.919587076, 0.0, 0.0, 0.0),
    float4(0.926711321, 0.0, 0.0, 0.0),
    float4(0.392356426, 0.0, 0.0, 0.0),
    float4(0.449663162, 0.0, 0.0, 0.0),
    float4(0.977699101, 0.0, 0.0, 0.0),
    float4(0.458073974, 0.0, 0.0, 0.0),
    float4(0.0748890117, 0.0, 0.0, 0.0),
    float4(0.801730692, 0.0, 0.0, 0.0),
    float4(0.998791575, 0.0, 0.0, 0.0),
    float4(0.70582068, 0.0, 0.0, 0.0),
    float4(0.973135531, 0.0, 0.0, 0.0),
    float4(0.962353885, 0.0, 0.0, 0.0),
    float4(0.115701094, 0.0, 0.0, 0.0),
    float4(0.0575175136, 0.0, 0.0, 0.0),
    float4(0.807728112, 0.0, 0.0, 0.0),
    float4(0.513815761, 0.0, 0.0, 0.0),
    float4(0.940512776, 0.0, 0.0, 0.0),
    float4(0.692691565, 0.0, 0.0, 0.0),
    float4(0.513722956, 0.0, 0.0, 0.0),
    float4(0.437385023, 0.0, 0.0, 0.0),
    float4(0.563494623, 0.0, 0.0, 0.0),
    float4(0.109287798, 0.0, 0.0, 0.0),
    float4(0.796311259, 0.0, 0.0, 0.0),
    float4(0.902087212, 0.0, 0.0, 0.0),
    float4(0.260910541, 0.0, 0.0, 0.0),
    float4(0.999974966, 0.0, 0.0, 0.0),
    float4(0.995875955, 0.0, 0.0, 0.0),
    float4(0.42147994, 0.0, 0.0, 0.0),
    float4(0.0228500254, 0.0, 0.0, 0.0),
    float4(0.890108764, 0.0, 0.0, 0.0),
    float4(0.315129966, 0.0, 0.0, 0.0),
    float4(0.331979483, 0.0, 0.0, 0.0),
    float4(0.450051367, 0.0, 0.0, 0.0),
    float4(0.618978977, 0.0, 0.0, 0.0),
    float4(0.034828078, 0.0, 0.0, 0.0),
    float4(0.955897152, 0.0, 0.0, 0.0),
    float4(0.374959797, 0.0, 0.0, 0.0),
    float4(0.547438979, 0.0, 0.0, 0.0),
    float4(0.109731354, 0.0, 0.0, 0.0),
    float4(0.793015897, 0.0, 0.0, 0.0),
    float4(0.818771541, 0.0, 0.0, 0.0),
    float4(0.705857575, 0.0, 0.0, 0.0),
    float4(0.541842341, 0.0, 0.0, 0.0),
    float4(0.354961365, 0.0, 0.0, 0.0),
    float4(0.603685558, 0.0, 0.0, 0.0),
    float4(0.289715707, 0.0, 0.0, 0.0),
    float4(0.717820406, 0.0, 0.0, 0.0),
    float4(0.620669663, 0.0, 0.0, 0.0),
    float4(0.586008251, 0.0, 0.0, 0.0),
    float4(0.313340217, 0.0, 0.0, 0.0),
    float4(0.115932733, 0.0, 0.0, 0.0),
    float4(0.397027284, 0.0, 0.0, 0.0),
    float4(0.875087857, 0.0, 0.0, 0.0),
    float4(0.431792349, 0.0, 0.0, 0.0),
    float4(0.942474246, 0.0, 0.0, 0.0),
    float4(0.642043054, 0.0, 0.0, 0.0),
    float4(0.156192943, 0.0, 0.0, 0.0),
    float4(0.743064642, 0.0, 0.0, 0.0),
    float4(0.658330858, 0.0, 0.0, 0.0),
    float4(0.727058589, 0.0, 0.0, 0.0),
    float4(0.290705413, 0.0, 0.0, 0.0),
    float4(0.219684005, 0.0, 0.0, 0.0),
    float4(0.640257061, 0.0, 0.0, 0.0),
    float4(0.192074329, 0.0, 0.0, 0.0),
    float4(0.714810193, 0.0, 0.0, 0.0),
    float4(0.802680314, 0.0, 0.0, 0.0),
    float4(0.733406007, 0.0, 0.0, 0.0),
    float4(0.890271485, 0.0, 0.0, 0.0),
    float4(0.71452409, 0.0, 0.0, 0.0),
    float4(0.878643095, 0.0, 0.0, 0.0),
    float4(0.901668906, 0.0, 0.0, 0.0),
    float4(0.970928252, 0.0, 0.0, 0.0),
    float4(0.551703036, 0.0, 0.0, 0.0),
    float4(0.566553891, 0.0, 0.0, 0.0),
    float4(0.969693303, 0.0, 0.0, 0.0),
    float4(0.272696555, 0.0, 0.0, 0.0),
    float4(0.750567615, 0.0, 0.0, 0.0),
    float4(0.425773114, 0.0, 0.0, 0.0),
    float4(0.109021053, 0.0, 0.0, 0.0),
    float4(0.660028338, 0.0, 0.0, 0.0),
    float4(0.294052035, 0.0, 0.0, 0.0),
    float4(0.67345643, 0.0, 0.0, 0.0),
    float4(0.660804629, 0.0, 0.0, 0.0),
    float4(0.540197134, 0.0, 0.0, 0.0),
    float4(0.13943468, 0.0, 0.0, 0.0),
    float4(0.672020853, 0.0, 0.0, 0.0),
    float4(0.448636651, 0.0, 0.0, 0.0)
  };

  float noise = frac(sin(v2.y * 1000.0 + v2.x + frac(GlobalScalars.time)) * 43758.5469);
  float4 center = SampleMask(v1);
  float4 mask;
#if ENABLE_LUMA
  // Luma: fixed thin NetHack outlines above 1080p. Use the same scale on both axes for ultrawide.
  float radius = max(ViewportSize.y / 1080.0, 1.0);
  float edge = GetOutline(v1, center, floor(radius), mask);
  [branch] if (frac(radius) > 0.0)
  {
    float4 outerMask;
    float outerEdge = GetOutline(v1, center, ceil(radius), outerMask);
    edge = lerp(edge, outerEdge, frac(radius));
    mask = lerp(mask, outerMask, frac(radius));
  }
#else
  float edge = GetOutline(v1, center, 1.0, mask);
#endif
  o0.rgb = mask.rgb / max(0.001, mask.a);
  o0.a = icb[(int)(noise * 100.0)].x * edge;
}