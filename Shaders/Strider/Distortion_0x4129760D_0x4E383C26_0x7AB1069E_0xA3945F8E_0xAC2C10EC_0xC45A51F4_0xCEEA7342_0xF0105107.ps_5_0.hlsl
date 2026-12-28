#include "../Includes/Common.hlsl"

// Screen space distortion (refraction) for particles and surfaces: offsets the screen UV used to sample the scene ("refractionTexture") by a normal map.
// The game has 8 permutations of it, made of 3 independent features:
// - Atlas: the color and normal map textures are sprites from an atlas (e.g. a flipbook), instead of plain textures
// - Dissolve: the texture alpha is remapped by a progress value, to dissolve the effect
// - Depth fade: the effect fades in by its distance from the scene behind it (soft particles), so it doesn't cut sharply into geometry
#if _4E383C26 || _7AB1069E || _4129760D || _CEEA7342
#define DISTORTION_ATLAS 1
#else
#define DISTORTION_ATLAS 0
#endif
#if _F0105107 || _7AB1069E || _A3945F8E || _CEEA7342
#define DISTORTION_DISSOLVE 1
#else
#define DISTORTION_DISSOLVE 0
#endif
#if _C45A51F4 || _A3945F8E || _4129760D || _CEEA7342
#define DISTORTION_DEPTH_FADE 1
#else
#define DISTORTION_DEPTH_FADE 0
#endif

#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif // ENABLE_LUMA

#if DISTORTION_DEPTH_FADE
cbuffer M_Common_PSConstants_Camera : register(b0)
{
  float4 mDepthCoefficientsMtl : packoffset(c6);
}
#endif // DISTORTION_DEPTH_FADE

cbuffer M_Common_PSConstants_Framebuffer : register(b2)
{
  float2 mRenderTargetScale : packoffset(c0);
}

#if DISTORTION_ATLAS
cbuffer M_Soglo_PSConstants_Atlas : register(b8)
{
  float2 mAtlasSizePixel : packoffset(c0);
  float2 mNormalAtlasSizePixel : packoffset(c0.z);
}
#define ATLAS_INTERPOLATION nointerpolation
#else
#define ATLAS_INTERPOLATION
#endif // DISTORTION_ATLAS

SamplerState texture0_sampler : register(s0);
SamplerState refractionTexture_sampler : register(s1);
SamplerState normalMap_sampler : register(s2);
SamplerState depthMap_sampler : register(s4);
SamplerState pixelConstantsMap_sampler : register(s6);
Texture2D<float4> texture0 : register(t0);
Texture2D<float4> refractionTexture : register(t1);
Texture2D<float4> normalMap : register(t2);
Texture2D<float4> depthMap : register(t4);
Texture2D<float4> pixelConstantsMap : register(t6);

#if DISTORTION_ATLAS
// "spriteRect" is the sprite rect in the atlas (xy is its offset in UV, zw its size in pixels, including a 2 pixels border on each side), "frame" picks the frame within it.
float2 GetAtlasUV(float2 uv, float4 spriteRect, float2 frame, float2 atlasTexelSize)
{
  return spriteRect.xy + ((frac(uv) * (spriteRect.zw - 4.0)) + 2.0 + (spriteRect.zw * frame)) * atlasTexelSize;
}
#endif // DISTORTION_ATLAS

void main(
  float4 v0 : COLOR0,
  linear centroid float4 v1 : TEXCOORD0,
  float4 v2 : TEXCOORD1,
  linear centroid float4 v3 : TEXCOORD2,
  float4 v4 : TEXCOORD3,
  float4 v5 : TEXCOORD4,
  float4 v6 : TEXCOORD5,
  nointerpolation float4 v7 : TEXCOORD6,
  ATLAS_INTERPOLATION float4 v8 : TEXCOORD7,
  ATLAS_INTERPOLATION float4 v9 : TEXCOORD8,
  linear noperspective float4 v10 : SV_POSITION0,
  bool isFrontFace : SV_ISFRONTFACE0,
  out float4 o0 : SV_TARGET0)
{
  // The material constants row
  const float pixelConstantsV = v3.z * (1.0 / 2048.0) + (1.0 / 4096.0);
  const float distortionStrength = pixelConstantsMap.SampleLevel(pixelConstantsMap_sampler, float2(0.722222209, pixelConstantsV), 0.0).y;

#if DISTORTION_ATLAS
  const float2 detailUV = v3.xy + v1.xy;
  const float3 textureColor = texture0.Sample(texture0_sampler, GetAtlasUV(detailUV, v8, v7.xy, mAtlasSizePixel)).rgb;
  const float textureAlpha = texture0.Sample(texture0_sampler, GetAtlasUV(v1.xy, v8, v7.xy, mAtlasSizePixel)).a;
  const float2 normalUV = GetAtlasUV(detailUV, v9, v7.xy, mNormalAtlasSizePixel);
  const float normalStrength = pixelConstantsMap.SampleLevel(pixelConstantsMap_sampler, float2(0.055555556, pixelConstantsV), 0.0).w;
#else // !DISTORTION_ATLAS
  const float4 textureSample = texture0.Sample(texture0_sampler, v1.xy);
  const float3 textureColor = textureSample.rgb;
  const float textureAlpha = textureSample.a;
  const float2 normalUV = v3.xy;
  const float normalStrength = v7.w;
#endif // DISTORTION_ATLAS

#if DISTORTION_DISSOLVE
  // "frac(v3.w)" is the size of the alpha range that fades in, starting from the top of it
  const float dissolveRange = frac(v3.w);
  float alpha = saturate((textureAlpha - (1.0 - dissolveRange)) / dissolveRange);
#else // !DISTORTION_DISSOLVE
  float alpha = textureAlpha;
#endif // DISTORTION_DISSOLVE
  alpha *= v0.a;
  if (alpha - (1.0 / 256.0) < 0.0) discard;

  // Weaker with the distance ("v1.z" is the view depth)
  const float strength = (distortionStrength * alpha) * (1.0 / v1.z);
  if (strength - 0.0005 < 0.0) discard;

  const float2 screenUV = v10.xy * mRenderTargetScale.xy;

#if DISTORTION_DEPTH_FADE
  float sceneDepth = depthMap.SampleLevel(depthMap_sampler, screenUV, 0.0).x;
  sceneDepth = min(max(sceneDepth, mDepthCoefficientsMtl.z), mDepthCoefficientsMtl.w);
  const float sceneViewDepth = mDepthCoefficientsMtl.y / (sceneDepth - mDepthCoefficientsMtl.x);
  // Fades in over "1 / v2.z" of distance, starting "v2.w" behind the surface. Disabled if "v2.zw" are both 0.
  const float fade = (dot(v2.zw, v2.zw) != 0.0) ? saturate(v2.z * ((sceneViewDepth - v1.z) - v2.w)) : 1.0;
  if (fade - (1.0 / 256.0) < 0.0) discard;
#endif // DISTORTION_DEPTH_FADE

  // Normal map (in DXT5nm style, with x in alpha and y in green), to world (or view) space
  float2 tangentNormal = normalMap.Sample(normalMap_sampler, normalUV).wy * 2.0 - 1.0;
  tangentNormal *= normalStrength;
  float3 normal = v4.xyz + (tangentNormal.x * v5.xyz - tangentNormal.y * v6.xyz);
  normal *= rsqrt(dot(normal, normal) + 0.0001);
  // Front faces reflect the normal against the surface normal ("v4")
  const float2 refractionDirection = normal.xy - (isFrontFace ? 2.0 : 0.0) * (v4.xy * dot(normal, v4.xyz));

  float2 offset = float2(-refractionDirection.x, refractionDirection.y) * strength;
#if ENABLE_LUMA
  // Luma: the offset is in UV space, the same amount on both axes, so in pixels it was proportional to the width horizontally and to the height vertically.
  // The game was made for 16:9, and with the aspect ratio unlocked it's Hor+ (the vertical FOV stays the same), so the horizontal offset would stretch at wider aspect ratios (and shrink at narrower ones).
  // Keep the horizontal offset as it was at 16:9, relative to the height. "mRenderTargetScale" is the inverse of the render target resolution.
  const float aspectRatio = mRenderTargetScale.y / mRenderTargetScale.x;
  offset.x *= (16.0 / 9.0) / aspectRatio;
#endif // ENABLE_LUMA

  const float3 refraction = refractionTexture.Sample(refractionTexture_sampler, screenUV + offset).rgb;
  o0.rgb = v0.rgb * textureColor * refraction;
#if DISTORTION_DEPTH_FADE
  o0.rgb *= fade;
  o0.a = 1.0 - v1.w * fade;
#else // !DISTORTION_DEPTH_FADE
  o0.a = 1.0 - v1.w;
#endif // DISTORTION_DEPTH_FADE
}