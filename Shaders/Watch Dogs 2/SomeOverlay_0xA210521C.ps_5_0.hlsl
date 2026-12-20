cbuffer PostFxGeneric : register(b0)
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

SamplerState PostFxGeneric__TextureSampler1__SampObj__ : register(s0);
Texture2D<float4> PostFxGeneric__TextureSampler1__TexObj__ : register(t0);

// Happens at the same time as the blood overlay
void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 overlayColor = PostFxGeneric__TextureSampler1__TexObj__.Sample(PostFxGeneric__TextureSampler1__SampObj__, v0.xy);
  float4 tinted = Color * overlayColor;
  float mask = Color.w * overlayColor.w;
  o0 = lerp(1.0, tinted, mask);
#if 1 // Luma: FLOAT RT upgrade safety
  o0.w = saturate(o0.w);
#endif
}