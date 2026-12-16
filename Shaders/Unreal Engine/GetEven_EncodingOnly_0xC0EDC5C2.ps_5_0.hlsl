#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4x4 ScreenToWorldMatrix : packoffset(c0);
  bool bDecompressSceneColor : packoffset(c4);
  float3 ColorScale : packoffset(c4.y);
  float4 OverlayColor : packoffset(c5);
  float InverseGamma : packoffset(c6);
}

SamplerState SceneColorTextureSampler_s : register(s0);
Texture2D<float4> SceneColorTexture : register(t0);

// Applies encoding and userg gamma. Low quality only, skips most of the tonemap/grading.
void main(
  float2 v0 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  r0.xyzw = SceneColorTexture.Sample(SceneColorTextureSampler_s, v0.xy).xyzw;
  r1.xyz = ColorScale * r0.xyz;
  r0.xyz = -r0.xyz * ColorScale + OverlayColor.xyz;
  o0.w = r0.w;
  r0.xyz = OverlayColor.w * r0.xyz + r1.xyz;
#if 0 // Luma: disable clamping
  r0.xyz = saturate(r0.xyz);
#endif
  // User brightness
  o0.xyz = pow(abs(r0.xyz), InverseGamma) * Sign_Fast(r0.xyz); // Luma: fix wide gamut
}