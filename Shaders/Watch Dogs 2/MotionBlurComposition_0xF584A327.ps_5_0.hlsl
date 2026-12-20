SamplerState PostFxMotionBlur__BlurredTextureSampler__SampObj__ : register(s0);
SamplerState PostFxMotionBlur__SourceTextureSampler__SampObj__ : register(s1);
Texture2D<float4> PostFxMotionBlur__BlurredTextureSampler__TexObj__ : register(t0);
Texture2D<float4> PostFxMotionBlur__SourceTextureSampler__TexObj__ : register(t1);

// Luma: unmodified
void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2;
  r0.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, v0.xy).xyzw;
  r1.xyzw = PostFxMotionBlur__BlurredTextureSampler__TexObj__.Sample(PostFxMotionBlur__BlurredTextureSampler__SampObj__, v0.xy).xyzw;
  o0.xyzw = lerp(r0.xyzw, r1.xyzw, r1.w);
}