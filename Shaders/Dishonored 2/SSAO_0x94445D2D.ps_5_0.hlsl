cbuffer PerInstanceCB : register(b2)
{
  float4 cb_dwao_params0 : packoffset(c0);
  float3 cb_dwao_params1 : packoffset(c1);
}

cbuffer PerViewCB : register(b1)
{
  float4 cb_alwaystweak : packoffset(c0);
  float4 cb_viewrandom : packoffset(c1);
  float4x4 cb_viewprojectionmatrix : packoffset(c2);
  float4x4 cb_viewmatrix : packoffset(c6);
  float4 cb_subpixeloffset : packoffset(c10);
  float4x4 cb_projectionmatrix : packoffset(c11);
  float4x4 cb_previousviewprojectionmatrix : packoffset(c15);
  float4x4 cb_previousviewmatrix : packoffset(c19);
  float4x4 cb_previousprojectionmatrix : packoffset(c23);
  float4 cb_mousecursorposition : packoffset(c27);
  float4 cb_mousebuttonsdown : packoffset(c28);
  float4 cb_jittervectors : packoffset(c29);
  float4x4 cb_inverseviewprojectionmatrix : packoffset(c30);
  float4x4 cb_inverseviewmatrix : packoffset(c34);
  float4x4 cb_inverseprojectionmatrix : packoffset(c38);
  float4 cb_globalviewinfos : packoffset(c42);
  float3 cb_wscamforwarddir : packoffset(c43);
  uint cb_alwaysone : packoffset(c43.w);
  float3 cb_wscamupdir : packoffset(c44);
  uint cb_usecompressedhdrbuffers : packoffset(c44.w);
  float3 cb_wscampos : packoffset(c45);
  float cb_time : packoffset(c45.w);
  float3 cb_wscamleftdir : packoffset(c46);
  float cb_systime : packoffset(c46.w);
  float2 cb_jitterrelativetopreviousframe : packoffset(c47);
  float2 cb_worldtime : packoffset(c47.z);
  float2 cb_shadowmapatlasslicedimensions : packoffset(c48);
  float2 cb_resolutionscale : packoffset(c48.z);
  float2 cb_parallelshadowmapslicedimensions : packoffset(c49);
  float cb_framenumber : packoffset(c49.z);
  uint cb_alwayszero : packoffset(c49.w);
}

// Usefull when developing.
#ifndef ENABLE_SSAO
#define ENABLE_SSAO 1
#endif

Texture2D<float> ro_ssao_zbuffer : register(t0);
Texture2D<float4> ro_downsampling_downsampleddepthbuffer : register(t1);

void main(
  linear noperspective float4 position : SV_POSITION0,
  out float4 o0 : SV_TARGET0)
{
#if ENABLE_SSAO
  // The 4x4 pattern selects a pair of opposite half-resolution depth samples.
  const float2 directions[] = {
    float2(-0.388235301, 0.921568632),
    float2(-0.929411769, 0.380392164),
    float2(0.921568632, 0.380392164),
    float2(0.380392164, -0.929411769),
    float2(-0.00392156886, -1.0),
    float2(-0.709803939, -0.709803939),
    float2(0.701960802, -0.709803939),
    float2(0.380392164, 0.921568632),
    float2(-0.929411769, -0.388235301),
    float2(-0.709803939, 0.701960802),
    float2(1.0, -0.00392156886),
    float2(-0.00392156886, 1.0),
    float2(0.921568632, -0.388235301),
    float2(-0.388235301, -0.929411769),
    float2(-1.0, -0.00392156886),
    float2(0.701960802, 0.701960802)
  };
  const float2 tile = (uint2)((int2)position.yx & 3);
  const float2 direction = directions[uint(tile.x * 4.0 + tile.y)];
  float2 offset;
  offset.x = direction.x * -0.15 - direction.y * 0.35;
  offset.y = dot(direction.yx, float2(-0.15, 0.35));
  offset *= cb_dwao_params0.x;
#endif

  const uint2 pixel = (uint2)position.xy;
  const float z = ro_ssao_zbuffer.Load(int3(pixel, 0));
  const float depth = -cb_inverseprojectionmatrix._m23 / (cb_inverseprojectionmatrix._m32 * z + cb_inverseprojectionmatrix._m33);

#if ENABLE_SSAO
  const int2 positive = int2((offset * cb_resolutionscale + float2(pixel)) * 0.5);
  const int2 negative = int2((-offset * cb_resolutionscale + float2(pixel)) * 0.5);
  float2 delta;
  delta.x = depth - ro_downsampling_downsampleddepthbuffer.Load(int3(positive, 0)).z;
  delta.y = depth - ro_downsampling_downsampleddepthbuffer.Load(int3(negative, 0)).z;
  const float range = cb_dwao_params0.z * depth;
  const float2 falloff = saturate((range - delta) / range);
  const float2 weights = saturate(delta / (cb_dwao_params0.y * depth) * 0.5 + 0.5);
  const float2 ao = weights * falloff;
  o0.x = 1.0 - saturate(cb_dwao_params0.w * (ao.x + ao.y + cb_dwao_params1.x - 1.0));
#else
  o0.x = 1.0;
#endif
  o0.y = 1.0;

  // Preserve packed depth even when SSAO is disabled.
  const float high = trunc(depth * 1.00390625);
  const float low = depth * 257.0 - high * 256.0;
  o0.z = high * (1.0 / 255.0);
  o0.w = low * (1.0 / 255.0);
}