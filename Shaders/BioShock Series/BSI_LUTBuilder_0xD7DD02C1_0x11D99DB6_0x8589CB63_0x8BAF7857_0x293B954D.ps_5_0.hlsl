#define LUT_SIZE 16.0

#include "Includes/Common.hlsl"

// Permutations blending a different amount of LUT textures (from post process volumes) on top of the neutral LUT
#if _293B954D
#define LUT_TEXTURES 4
#elif _8BAF7857
#define LUT_TEXTURES 3
#elif _8589CB63
#define LUT_TEXTURES 2
#elif _11D99DB6
#define LUT_TEXTURES 1
#else // _D7DD02C1
#define LUT_TEXTURES 0
#endif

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

SamplerState Texture1_s : register(s0);
Texture2D<float4> Texture1 : register(t0);
SamplerState Texture2_s : register(s1);
Texture2D<float4> Texture2 : register(t1);
SamplerState Texture3_s : register(s2);
Texture2D<float4> Texture3 : register(t2);
SamplerState Texture4_s : register(s3);
Texture2D<float4> Texture4 : register(t3);

// Adds the LUT textures, weighted, to the (weighted) neutral LUT. They share the neutral LUT layout, so each pixel reads its own texel.
float3 BlendLUTTextures(float3 color, float2 uv)
{
#if LUT_TEXTURES >= 1
  color += Weights[1] * Texture1.Sample(Texture1_s, uv).xyz; // TODO: normalize these LUTs!!! Maybe from c++ draw calls that overwrite them directly.
#endif
#if LUT_TEXTURES >= 2
  color += Weights[2] * Texture2.Sample(Texture2_s, uv).xyz;
#endif
#if LUT_TEXTURES >= 3
  color += Weights[3] * Texture3.Sample(Texture3_s, uv).xyz;
#endif
#if LUT_TEXTURES >= 4
  color += Weights[4] * Texture4.Sample(Texture4_s, uv).xyz;
#endif
  return color;
}

void main(
  float2 v0 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
#if ENABLE_LUMA
  // Luma: Rebuild the neutral atlas coordinates exactly. Note: this makes no difference at all, it was already correct.
  const float2 grid = floor(v0 * float2(LUT_SIZE * LUT_SIZE, LUT_SIZE));
  const float slice = floor(grid.x / LUT_SIZE);
  float3 color = float3(grid.x - slice * LUT_SIZE, grid.y, slice) / (LUT_SIZE - 1.0);
#else
  float3 color;
  const float2 offsetUV = v0 - float2(0.5 / (LUT_SIZE * LUT_SIZE), 0.5 / LUT_SIZE);
  color.x = frac(offsetUV.x * LUT_SIZE);
  color.y = offsetUV.y;
  color.z = offsetUV.x - (color.x / LUT_SIZE);
  color *= LUT_SIZE / (LUT_SIZE - 1.0);
#endif

#if ENABLE_COLOR_GRADING
  color = BlendLUTTextures(color * Weights[0], v0);

  color = saturate(color - SceneShadowsAndDesaturation.xyz) * SceneInverseHighLights.xyz;
#if ENABLE_LUMA
  color = pow(abs(color), SceneMidTones.xyz) * Sign_Fast(color);
#else
  color = pow(max(color, 9.99999994e-009), SceneMidTones.xyz);
#endif // ENABLE_LUMA
  color = color * SceneShadowsAndDesaturation.w + dot(color, SceneScaledLuminanceWeights.xyz); // Note: "SceneScaledLuminanceWeights.xyz" is likely BT.601 but whatever
  
#if ENABLE_LUMA
  // Note: theoretically we are in gamma space here and as such we should linearize before, however it doesn't really matter (it might even look better)
  color = CorrectOutOfRangeColor(color, true, false);
#endif // ENABLE_LUMA

  color *= GammaColorScaleAndInverse.xyz;
#endif // ENABLE_COLOR_GRADING

  const float userGamma = 2.2 * GammaColorScaleAndInverse.w; // User gamma (1/2.2 by default)
#if ENABLE_LUMA && TONEMAP_TYPE != 0 // The vanilla SDR tonemapper keeps the vanilla clamped LUT
  // Luma: Keep the grading range beyond 0-1 on the float target, without letting the overlay expand the gamut
#if ENABLE_COLOR_GRADING
  color = max(color + GammaOverlayColor.xyz, min(color, 0.0));
#endif // ENABLE_COLOR_GRADING
  color = pow(abs(color), userGamma) * Sign_Fast(color);
#else
#if ENABLE_COLOR_GRADING
  color = saturate(color + GammaOverlayColor.xyz);
#endif // ENABLE_COLOR_GRADING
  color = pow(max(color, 9.99999994e-009), userGamma);
#endif

  o0 = float4(color, GetLuminance(color)); // Luma: fixed BT.601 luminance coeffs (though it's still calculated in gamma space)
}
