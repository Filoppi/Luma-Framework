#define cmp

cbuffer HDREffects : register(b0)
{
  float4 AdditionalBlurParams : packoffset(c0);
  float4 BokehParams : packoffset(c1);
  float4 CoCComputation : packoffset(c2);
  float4 DirectionalBlurUVScaleBias : packoffset(c3);
  float4 SourceSize : packoffset(c4);
  float2 BokehContrast : packoffset(c5);
  float CoCTexelBlurRange : packoffset(c5.z);
  float2 CoCRange : packoffset(c6);
}

SamplerState ColorClamp : register(s0);
SamplerState ColorPointClamp2D : register(s1);
Texture2D<float4> HDREffects__BlurParamsTexture__TexObj__ : register(t0);
Texture2D<float4> HDREffects__ColorAndMaskTexture__TexObj__ : register(t1);

// DoFDownscale already aligned scene color and the depth-derived blur parameters.
// Luma: unchanged
void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3,r4,r5,r6;
  r0.xy = v0.xy * float2(0.5,-0.5) + float2(0.5,0.5);
  r1.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r0.xy, 0.0).xyzw;
  r0.z = asfloat(cmp(r1.w < 0.100000001) ? ~0u : 0u);
  if (asuint(r0.z) == 0) {
    r2.xyz = HDREffects__BlurParamsTexture__TexObj__.SampleLevel(ColorPointClamp2D, r0.xy, 0.0).xyz;
    r3.xyzw = BokehParams.xyxy * r2.zzzz;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r0.zw = r3.zw * float2(-0.215159804,-0.406481713) + r0.xy;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r2.zw = r3.zw * float2(-0.810865283,-0.47538349) + r0.xy;
    r4.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r0.zw, 0.0).xyzw;
    r5.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r2.zw, 0.0).xyzw;
    r4.xyz = r4.xyz * r4.www;
    r4.xyz = r5.xyz * r5.www + r4.xyz;
    r0.z = r5.w + r4.w;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r2.zw = r3.zw * float2(0.279803902,-0.426374704) + r0.xy;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r5.xy = r3.zw * float2(0.516058087,-0.0107676201) + r0.xy;
    r6.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r2.zw, 0.0).xyzw;
    r5.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r5.xy, 0.0).xyzw;
    r4.xyz = r6.xyz * r6.www + r4.xyz;
    r4.xyz = r5.xyz * r5.www + r4.xyz;
    r0.w = r6.w + r5.w;
    r0.z = r0.z + r0.w;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r2.zw = r3.zw * float2(0.0488650315,-0.888773084) + r0.xy;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r5.xy = r3.zw * float2(-0.0598493703,0.1287857) + r0.xy;
    r6.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r2.zw, 0.0).xyzw;
    r5.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r5.xy, 0.0).xyzw;
    r4.xyz = r6.xyz * r6.www + r4.xyz;
    r4.xyz = r5.xyz * r5.www + r4.xyz;
    r0.w = r6.w + r5.w;
    r0.z = r0.z + r0.w;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r2.zw = r3.zw * float2(-0.461027801,-0.847471774) + r0.xy;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r5.xy = r3.zw * float2(-0.539489329,0.129094496) + r0.xy;
    r6.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r2.zw, 0.0).xyzw;
    r5.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r5.xy, 0.0).xyzw;
    r4.xyz = r6.xyz * r6.www + r4.xyz;
    r4.xyz = r5.xyz * r5.www + r4.xyz;
    r0.w = r6.w + r5.w;
    r0.z = r0.z + r0.w;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r2.zw = r3.zw * float2(0.736745894,-0.64483279) + r0.xy;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r5.xy = r3.zw * float2(-0.711484313,0.649831116) + r0.xy;
    r6.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r2.zw, 0.0).xyzw;
    r5.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r5.xy, 0.0).xyzw;
    r4.xyz = r6.xyz * r6.www + r4.xyz;
    r4.xyz = r5.xyz * r5.www + r4.xyz;
    r0.w = r6.w + r5.w;
    r0.z = r0.z + r0.w;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r2.zw = r3.zw * float2(-0.168843806,0.890917718) + r0.xy;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r5.xy = r3.zw * float2(0.94565922,-0.233631298) + r0.xy;
    r6.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r2.zw, 0.0).xyzw;
    r5.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r5.xy, 0.0).xyzw;
    r4.xyz = r6.xyz * r6.www + r4.xyz;
    r4.xyz = r5.xyz * r5.www + r4.xyz;
    r0.w = r6.w + r5.w;
    r0.z = r0.z + r0.w;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r2.zw = r3.zw * float2(0.2588076,0.488360614) + r0.xy;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r5.xy = r3.zw * float2(0.87796241,0.307400197) + r0.xy;
    r6.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r2.zw, 0.0).xyzw;
    r5.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r5.xy, 0.0).xyzw;
    r4.xyz = r6.xyz * r6.www + r4.xyz;
    r4.xyz = r5.xyz * r5.www + r4.xyz;
    r0.w = r6.w + r5.w;
    r0.z = r0.z + r0.w;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r2.zw = r3.xy * float2(-0.987695098,-0.00889545958) + r0.xy;
    r0.xy = r2.xy * float2(0.0078125,0.0078125) + r0.xy;
    r0.xy = r3.zw * float2(0.597126722,0.800750613) + r0.xy;
    r2.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r2.zw, 0.0).xyzw;
    r3.xyzw = HDREffects__ColorAndMaskTexture__TexObj__.SampleLevel(ColorClamp, r0.xy, 0.0).xyzw;
    r0.xyw = r2.xyz * r2.www + r4.xyz;
    r0.xyw = r3.xyz * r3.www + r0.xyw;
    r2.x = r3.w + r2.w;
    r0.z = r2.x + r0.z;
    r0.z = 9.99999975e-06 + r0.z;
    r0.z = rcp(r0.z);
    r1.xyz = r0.xyw * r0.zzz;
  }
  r0.xyz = log2(abs(r1.xyz));
  r0.xyz = BokehContrast.yyy * r0.xyz;
  o0.xyz = exp2(r0.xyz);
  o0.w = r1.w;
}