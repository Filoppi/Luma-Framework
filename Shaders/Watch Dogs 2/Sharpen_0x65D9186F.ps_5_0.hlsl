#define cmp
#define asfloatbits(value) asfloat((asuint(value) * 3u) * 0xaaaaaaabu)

cbuffer PostFxSharpness : register(b0)
{
  float4 QuadParams : packoffset(c0);
  float2 SharpStep : packoffset(c1);
}

SamplerState PostFxSharpness__DepthTexture__SampObj__ : register(s0);
SamplerState PostFxSharpness__SrcTexture__SampObj__ : register(s1);
Texture2D<float4> PostFxSharpness__DepthTexture__TexObj__ : register(t0);
Texture2D<float4> PostFxSharpness__SrcTexture__TexObj__ : register(t1);

// Runs immediately after Tonemap, before SMAA. Only active if user set sharpening in the menu.
void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3,r4,r5;

  r0.x = PostFxSharpness__DepthTexture__TexObj__.Sample(PostFxSharpness__DepthTexture__SampObj__, v0.xy).x;
  r1.xyzw = PostFxSharpness__SrcTexture__TexObj__.Sample(PostFxSharpness__SrcTexture__SampObj__, v0.xy).xyzw;
  r2.xw = float2(0.0,0.0);
  // TODO: After super resolution, rescale SharpStep from render to output texels for both color and depth taps. See "LUMA_SUPER_RESOLUTION_PLACEMENT".
  r2.yz = -SharpStep.yx;
  r2.xyzw = v0.xyxy + r2.xyzw;
  r0.y = PostFxSharpness__DepthTexture__TexObj__.Sample(PostFxSharpness__DepthTexture__SampObj__, r2.xy).x;
  r0.z = PostFxSharpness__DepthTexture__TexObj__.Sample(PostFxSharpness__DepthTexture__SampObj__, r2.zw).x;
  r0.y = r0.y + r0.z;
  r3.xw = SharpStep.xy;
  r3.yz = float2(0.0,0.0);
  r3.xyzw = v0.xyxy + r3.xyzw;
  r0.z = PostFxSharpness__DepthTexture__TexObj__.Sample(PostFxSharpness__DepthTexture__SampObj__, r3.xy).x;
  r0.y = r0.y + r0.z;
  r0.z = PostFxSharpness__DepthTexture__TexObj__.Sample(PostFxSharpness__DepthTexture__SampObj__, r3.zw).x;
  r0.y = r0.y + r0.z;
  r0.z = asfloat(cmp(0.0 < r0.x) ? ~0u : 0u);
  r0.x = r0.y * 0.25 - r0.x;
  r0.x = asfloat(cmp(0.000500000024 >= abs(r0.x)) ? ~0u : 0u);
  r0.x = asfloatbits(asint(r0.x) & asint(r0.z));
  r4.xyzw = PostFxSharpness__SrcTexture__TexObj__.Sample(PostFxSharpness__SrcTexture__SampObj__, r2.xy).xyzw;
  r2.xyzw = PostFxSharpness__SrcTexture__TexObj__.Sample(PostFxSharpness__SrcTexture__SampObj__, r2.zw).xyzw;
  r5.xyzw = PostFxSharpness__SrcTexture__TexObj__.Sample(PostFxSharpness__SrcTexture__SampObj__, r3.xy).xyzw;
  r3.xyzw = PostFxSharpness__SrcTexture__TexObj__.Sample(PostFxSharpness__SrcTexture__SampObj__, r3.zw).xyzw;
  if (asuint(r0.x) != 0) {
    r0.xyzw = r1.xyzw * float4(5.0,5.0,5.0,5.0) - r4.xyzw;
    r0.xyzw = r0.xyzw - r2.xyzw;
    r0.xyzw = r0.xyzw - r5.xyzw;
    o0.xyzw = r0.xyzw - r3.xyzw;
    o0.rgb = max(o0.rgb, min(r1.rgb, 0.0)); // Luma: keep negative scRGB channels without sharpening them further below zero
  } else {
    o0.xyzw = r1.xyzw;
  }
}