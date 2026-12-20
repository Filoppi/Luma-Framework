#include "Includes/Common.hlsl"

cbuffer Viewport : register(b0)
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

cbuffer PostFxGeneric : register(b1)
{
  float4 Color : packoffset(c0);
  float4 QuadParams : packoffset(c1);
  float4 Random : packoffset(c2);
  float4 UVScaleOffset : packoffset(c3);
  float2 Tiling : packoffset(c4);
  float Intensity : packoffset(c4.z);
  float Parameter1 : packoffset(c4.w);
  float Parameter2 : packoffset(c5);
  float Parameter3 : packoffset(c5.y);
  float Parameter4 : packoffset(c5.z);
}

SamplerState PostFxGeneric__PostFxMaskTexturePoint__SampObj__ : register(s0);
SamplerState PostFxGeneric__SrcSampler__SampObj__ : register(s1);
SamplerState PostFxGeneric__TextureSampler1Point__SampObj__ : register(s2);
Texture2D<float4> PostFxGeneric__PostFxMaskTexturePoint__TexObj__ : register(t0);
Texture2D<float4> PostFxGeneric__SrcSampler__TexObj__ : register(t1);
Texture2D<float4> PostFxGeneric__TextureSampler1Point__TexObj__ : register(t2);

float2 SampleMask(float2 uv)
{
  return PostFxGeneric__PostFxMaskTexturePoint__TexObj__.Sample(PostFxGeneric__PostFxMaskTexturePoint__SampObj__, uv).zy;
}

float3 GetOutline(float2 uv, float2 center, float radius)
{
  float2 offsetsX = float2(radius, -radius);
  if (TemporalFilteringParams.y < 0.9) // Vanilla Temporal Filtering (checkerboard)
  {
    // Luma: fixed the checkerboard offsets. Only odd radii land on rows staggered by half a texel.
    float rowShift = ((uint)(ViewportSize.y * uv.y) & 1) ? 1.0 : -1.0;
    offsetsX = (offsetsX + rowShift * ((uint)radius & 1)) * 0.5;
  }

  offsetsX *= ViewportSize.z;
  float offsetY = radius * ViewportSize.w;
  float2 a = SampleMask(uv + float2(offsetsX.x, offsetY));
  float2 b = SampleMask(uv + float2(offsetsX.x, -offsetY));
  float2 c = SampleMask(uv + float2(offsetsX.y, -offsetY));
  float2 d = SampleMask(uv + float2(offsetsX.y, offsetY));

  float2 mask = max(center, max(max(a, b), max(c, d)));
  float3 tint = PostFxGeneric__TextureSampler1Point__TexObj__.Sample(PostFxGeneric__TextureSampler1Point__SampObj__, float2(mask.x, 0.5)).rgb;
  float edge = ceil(center.x) - dot(ceil(float4(a.x, b.x, c.x, d.x)), 0.25);
  return Color.rgb * (edge * edge) * tint * mask.y;
}

#if ENABLE_LUMA && LUMA_SUPER_RESOLUTION_PLACEMENT != 0
float4 GatherIDs(float2 uv)
{
  return PostFxGeneric__PostFxMaskTexturePoint__TexObj__.GatherBlue(PostFxGeneric__PostFxMaskTexturePoint__SampObj__, uv);
}

float4 GatherStrengths(float2 uv)
{
  return PostFxGeneric__PostFxMaskTexturePoint__TexObj__.GatherGreen(PostFxGeneric__PostFxMaskTexturePoint__SampObj__, uv);
}

// Luma: fixed subpixel jitter after TAA. Filter the four outlines, as filtering the mask would mix up the color IDs.
float3 GetFilteredOutline(float2 uv, float2 offset, float4 center, float4 weights)
{
  float2 otherOffset = float2(offset.x, -offset.y);
  float4 a = GatherIDs(uv + offset);
  float4 b = GatherIDs(uv + otherOffset);
  float4 c = GatherIDs(uv - offset);
  float4 d = GatherIDs(uv - otherOffset);
  float4 edge = ceil(center) - (ceil(a) + ceil(b) + ceil(c) + ceil(d)) * 0.25;
  float3 outline = 0.0;
  [branch] if (any(edge))
  {
    float4 ids = max(center, max(max(a, b), max(c, d)));
    float4 strengths = max(GatherStrengths(uv + offset), GatherStrengths(uv - offset));
    strengths = max(strengths, max(GatherStrengths(uv + otherOffset), GatherStrengths(uv - otherOffset)));
    strengths = max(strengths, GatherStrengths(uv));
    float4 contribution = weights * edge * edge * strengths;
    [unroll] for (int i = 0; i < 4; ++i)
    {
      float3 tint = PostFxGeneric__TextureSampler1Point__TexObj__.SampleLevel(PostFxGeneric__TextureSampler1Point__SampObj__, float2(ids[i], 0.5), 0).rgb;
      outline += tint * contribution[i];
    }
  }
  return Color.rgb * outline;
}
#endif

// Draws edges around objects, after tonemapping
void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float3 scene = PostFxGeneric__SrcSampler__TexObj__.Sample(PostFxGeneric__SrcSampler__SampObj__, v0).rgb;
#if ENABLE_LUMA && LUMA_SUPER_RESOLUTION_PLACEMENT != 0
  // The scene has already been resolved, but the mask was drawn with the jittered camera.
  float2 renderSize = LumaData.GameData.RenderResolution;
  [branch] if (LumaSettings.SRType != 0 && all(renderSize > 0.0) && TemporalFilteringParams.y >= 0.9)
  {
    float2 maskSize;
    PostFxGeneric__PostFxMaskTexturePoint__TexObj__.GetDimensions(maskSize.x, maskSize.y);
    float2 maskPos = (v0 + GetSceneJitterPixels() / renderSize) * maskSize - 0.5;
    float2 uv = (floor(maskPos) + 1.0) / maskSize;
    float2 f = frac(maskPos);
    // Gather returns bottom left, bottom right, top right, top left.
    float4 weights = float4(1.0 - f.x, f.x, f.x, 1.0 - f.x) * float4(f.yy, 1.0 - f.yy);
    float4 ids = GatherIDs(uv);
    float radius = max(maskSize.y / 1080.0, 1.0);
    float3 outline = GetFilteredOutline(uv, floor(radius) / maskSize, ids, weights);
    [branch] if (frac(radius) > 0.0)
      outline = lerp(outline, GetFilteredOutline(uv, ceil(radius) / maskSize, ids, weights), frac(radius));

    o0.rgb = outline * 5.0 + scene;
    o0.w = Color.w;
    return;
  }
#endif
  float2 center = SampleMask(v0);
#if ENABLE_LUMA
  // Luma: fixed thin outlines above 1080p. Scale both axes by height so ultrawide doesn't stretch them.
  float radius = max(ViewportSize.y / 1080.0, 1.0);
  float3 outline = GetOutline(v0, center, floor(radius));
  // The mask is point sampled. Blend the outlines at adjacent radii to keep fractional widths (e.g. 1440p).
  [branch] if (frac(radius) > 0.0)
    outline = lerp(outline, GetOutline(v0, center, ceil(radius)), frac(radius));

  if (LumaSettings.DisplayMode == 1 || ImproveSDRTonemapping) // If we have HDR enabled, make this slightly brighter given we haven't tonemapped yet.
  {
    outline *= 1.25; // Note: random value. We could likely find the right value to achieve good visibility with inverse tonemap but whatever
  }
#else
  float3 outline = GetOutline(v0, center, 1.0);
#endif
  o0.rgb = outline * 5.0 + scene;
  o0.w = Color.w;
}