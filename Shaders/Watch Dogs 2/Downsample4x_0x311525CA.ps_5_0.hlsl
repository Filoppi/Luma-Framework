#include "../Includes/Common.hlsl"

SamplerState PostFxGeneric__SrcSamplerLinear__SampObj__ : register(s0);
Texture2D<float4> PostFxGeneric__SrcSamplerLinear__TexObj__ : register(t0);

// Downsamples by 4x on each axis (e.g. 2160 to 540)
void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
#if 1 // Luma: a single bilinear tap only reads the 2x2 source texels in the middle of each 4x4 block, skipping 75% of them (aliasing and flickering).
  float2 sourceSize;
  PostFxGeneric__SrcSamplerLinear__TexObj__.GetDimensions(sourceSize.x, sourceSize.y);
  float2 sourceTexelSize = 1.0 / sourceSize;
  // The UV step between output pixels gives the output resolution (UVs are linear across the full screen draw), so we can find the actual scale
  float2 scale = abs(float2(ddx(v0.x), ddy(v0.y))) * sourceSize;
  bool isScale4x = all(abs(scale - 4.0) < 0.05); // Some tolerance for resolutions that aren't a multiple of 4 (the output size got rounded)
  [branch]
  if (isScale4x)
  {
    // Four bilinear taps, one texel off the center diagonally, each land between 4 texels and average them, together covering the whole 4x4 block.
    o0 = PostFxGeneric__SrcSamplerLinear__TexObj__.Sample(PostFxGeneric__SrcSamplerLinear__SampObj__, v0.xy + sourceTexelSize * float2(-1.0, -1.0));
    o0 += PostFxGeneric__SrcSamplerLinear__TexObj__.Sample(PostFxGeneric__SrcSamplerLinear__SampObj__, v0.xy + sourceTexelSize * float2(1.0, -1.0));
    o0 += PostFxGeneric__SrcSamplerLinear__TexObj__.Sample(PostFxGeneric__SrcSamplerLinear__SampObj__, v0.xy + sourceTexelSize * float2(-1.0, 1.0));
    o0 += PostFxGeneric__SrcSamplerLinear__TexObj__.Sample(PostFxGeneric__SrcSamplerLinear__SampObj__, v0.xy + sourceTexelSize * float2(1.0, 1.0));
    o0 *= 0.25;
    return;
  }
#endif
  o0.xyzw = PostFxGeneric__SrcSamplerLinear__TexObj__.Sample(PostFxGeneric__SrcSamplerLinear__SampObj__, v0.xy).xyzw;
}
