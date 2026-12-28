cbuffer _Globals : register(b0)
{
  float Base_hlsl_PSMain02547345959697417_52bits : packoffset(c0) = {0.0};
  float4 fogColor : packoffset(c1);
  float3 fogTransform : packoffset(c2);
  float4x3 screenDataToCamera : packoffset(c3);
  float globalScale : packoffset(c6);
  float sceneDepthAlphaMask : packoffset(c6.y);
  float globalOpacity : packoffset(c6.z);
  float distortionBufferScale : packoffset(c6.w);
  float2 wToZScaleAndBias : packoffset(c7);
  float4 screenTransform[2] : packoffset(c8);
  float4x4 worldViewProj : packoffset(c10);
  float3 localEyePos : packoffset(c14);
  float4 vertexClipPlane : packoffset(c15);
  float specularPower : packoffset(c16);
  float distortionStrength : packoffset(c16.y);
  float3 specularColor : packoffset(c17);
  float environmentMapLevel : packoffset(c17.w);
  float3 selfIlluminationColor : packoffset(c18);
  float3 subsurfaceColor : packoffset(c19);
  float3 diffuseColor : packoffset(c20);
  float specularCubeMapBrightness : packoffset(c20.w);
  float minAlphaClipValue : packoffset(c21);
  float maxAlphaClipValue : packoffset(c21.y);
  float2 heightMapScaleAndBias : packoffset(c21.z);
  float4x2 diffuseTexTransform : packoffset(c22);
  float4x2 opacityTexTransform : packoffset(c24);
  float4x2 selfIllumTexTransform : packoffset(c26);

  struct
  {
    float4 ambientVector;
    float4 ambientColorLow;
    float4 ambientControls;
  } Ambient : packoffset(c28);

  row_major float4x3 localToWorld : packoffset(c31);
}

SamplerState s_distortion_s : register(s0);
SamplerState mtbSampleSlot1_s : register(s1);
SamplerState mtbSampleSlot2_s : register(s2);
SamplerState mtbSampleSlot3_s : register(s3);
Texture2D<float4> mtbSampleSlot1 : register(t0);
Texture2D<float4> mtbSampleSlot3 : register(t1);
Texture2D<float4> mtbSampleSlot2 : register(t2);
Texture2D<float4> s_distortion : register(t3);

void main(
  float4 v0 : TEXCOORD6,
  float4 v1 : TEXCOORD7,
  float4 v2 : TEXCOORD0,
  float2 v3 : TEXCOORD1,
  float3 v4 : TEXCOORD3,
  float3 v5 : TEXCOORD4,
  float3 v6 : TEXCOORD5,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2;
  r0.xyzw = mtbSampleSlot3.Sample(mtbSampleSlot3_s, v2.xy).xyzw;
  r0.xyz = r0.xyz * float3(2.0,2.0,2.0) + float3(-1.0,-1.0,-1.0);
  r0.z = dot(v6.xyz, r0.xyz);
  r0.xy = -distortionStrength.xx * r0.xy;

  // Luma: Keep horizontal distortion at its 16:9 strength across aspect ratios.
  // We don't need this custom shader, luma live shader patching already fixes this pattern for UW in all shaders including this one.
  float2 distortionSize;
  s_distortion.GetDimensions(distortionSize.x, distortionSize.y);
  r0.x *= (16.0 / 9.0) * distortionSize.y / distortionSize.x;

  r1.xy = float2(10.0,10.0) * r0.xy;
  r0.x = saturate(r0.z * 0.5 + 0.5);
  r0.x = r0.x * r0.x;
  r0.y = 1.0 + -Ambient.ambientControls.w;
  r0.x = r0.x * r0.y + Ambient.ambientControls.w;
  r0.yzw = Ambient.ambientControls.yyy * Ambient.ambientColorLow.xyz;
  r2.xyz = Ambient.ambientVector.xyz * Ambient.ambientControls.xxx + -r0.yzw;
  r0.yzw = r0.xxx * r2.xyz + r0.yzw;
  r2.xyzw = mtbSampleSlot1.Sample(mtbSampleSlot1_s, v2.xy).xyzw;
  r2.xyz = diffuseColor.xyz * r2.xyz;
  r2.xyz = r2.xyz * r0.xxx;
  r0.xyz = r2.xyz * r0.yzw + float3(0.00100000005,0.00100000005,0.00100000005);
  r2.xyz = Ambient.ambientVector.xyz * r2.xyz;
  r0.xyz = log2(r0.xyz);
  r0.w = 1.00000001e-07 + Ambient.ambientControls.z;
  r0.xyz = r0.www * r0.xyz;
  r0.xyz = exp2(r0.xyz);
  r0.xyz = min(r0.xyz, r2.xyz);
  r2.xyz = fogColor.xyz + -r0.xyz;
  r0.xyz = v0.zzz * r2.xyz + r0.xyz;
  r1.z = 0.0;
  r1.xyz = v0.xyw + r1.xyz;
  r0.w = distortionBufferScale * r1.z;
  r1.xy = min(r1.xy, r0.ww);
  r1.xy = r1.xy / r1.zz;
  r1.xyzw = s_distortion.Sample(s_distortion_s, r1.xy).xyzw;
  r0.w = 1.0 / globalScale;
  r0.xyz = -r1.xyz * r0.www + r0.xyz;
  r1.xyz = r1.xyz * r0.www;
  r2.xyzw = mtbSampleSlot2.Sample(mtbSampleSlot2_s, v3.xy).xyzw;
  r0.w = globalOpacity * v1.w;
  r0.w = r2.x * r0.w;
  r0.xyz = r0.www * r0.xyz + r1.xyz;
  o0.w = r0.w;
  o0.xyz = globalScale.xxx * r0.xyz;
}