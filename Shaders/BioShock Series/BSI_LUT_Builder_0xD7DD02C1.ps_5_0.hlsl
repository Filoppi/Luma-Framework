#define LUT_SIZE 16.0

#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4 SceneShadowsAndDesaturation : packoffset(c0);
  float4 SceneInverseHighLights : packoffset(c1);
  float4 SceneMidTones : packoffset(c2);
  float4 SceneScaledLuminanceWeights : packoffset(c3);
  float4 GammaColorScaleAndInverse : packoffset(c4);
  float4 GammaOverlayColor : packoffset(c5);
  float4 RenderTargetExtent : packoffset(c6);
  float2 DownsampledDepthScale : packoffset(c7);
  float Weights[5] : packoffset(c8);
}

void main(
  float2 v0 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
#if ENABLE_LUMA && TONEMAP_TYPE == 1
  // Infinite's permutation builds the neutral atlas with no input textures.
  const float2 grid = floor(v0 * float2(LUT_SIZE * LUT_SIZE, LUT_SIZE));
  const float slice = floor(grid.x / LUT_SIZE);
  const float3 neutral = float3(grid.x - slice * LUT_SIZE, grid.y, slice) / (LUT_SIZE - 1.0);
  float3 color = saturate(neutral * Weights[0] - SceneShadowsAndDesaturation.xyz) * SceneInverseHighLights.xyz;
  color = pow(abs(color), SceneMidTones.xyz) * Sign_Fast(color);
  color = color * SceneShadowsAndDesaturation.w + dot(color, SceneScaledLuminanceWeights.xyz);
  color *= GammaColorScaleAndInverse.xyz;
  color = max(color + GammaOverlayColor.xyz, min(color, 0.0));
  // Keep the user gamma adjustment and the grading range on the float target.
  color = pow(abs(color), 2.2 * GammaColorScaleAndInverse.w) * Sign_Fast(color);
  o0 = float4(color, GetLuminance(color));
#else
  float4 r0,r1;
  r0.xz = float2(-0.001953125,-0.03125) + v0.xy;
  r1.x = LUT_SIZE * r0.x;
  r0.y = frac(r1.x);
  r0.w = -r0.y / LUT_SIZE + r0.x;
  r0.xyz = Weights[0] * r0.yzw;
  r0.xyz = saturate(r0.xyz * float3(1.06666672,1.06666672,1.06666672) + -SceneShadowsAndDesaturation.xyz);
  r0.xyz = SceneInverseHighLights.xyz * r0.xyz;
  r0.xyz = max(float3(9.99999994e-009,9.99999994e-009,9.99999994e-009), r0.xyz);
  r0.xyz = log2(r0.xyz);
  r0.xyz = SceneMidTones.xyz * r0.xyz;
  r0.xyz = exp2(r0.xyz);
  r0.w = dot(r0.xyz, SceneScaledLuminanceWeights.xyz);
  r0.xyz = r0.xyz * SceneShadowsAndDesaturation.www + r0.www;
  r0.xyz = saturate(r0.xyz * GammaColorScaleAndInverse.xyz + GammaOverlayColor.xyz);
  r0.xyz = max(float3(9.99999994e-009,9.99999994e-009,9.99999994e-009), r0.xyz);
  r0.xyz = log2(r0.xyz);
  r0.w = 2.2 * GammaColorScaleAndInverse.w; // User gamma (1/2.2 by default)
  r0.xyz = r0.www * r0.xyz;
  r0.xyz = exp2(r0.xyz);
#if !ENABLE_LUMA || TONEMAP_TYPE == 0
  o0.w = dot(r0.xyz, float3(0.299, 0.587, 0.114)); // Vanilla FXAA luma
#else
  o0.w = GetLuminance(r0.xyz);
#endif
  o0.xyz = r0.xyz;
#endif
}
