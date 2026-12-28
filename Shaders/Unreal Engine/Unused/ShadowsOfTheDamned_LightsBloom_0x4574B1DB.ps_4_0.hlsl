cbuffer _Globals : register(b0)
{
  float4x4 InvViewProjectionMatrix : packoffset(c0);
  float3 CameraWorldPos : packoffset(c4);
  float4 ObjectWorldPositionAndRadius : packoffset(c5);
  float3 ObjectOrientation : packoffset(c6);
  float3 ObjectPostProjectionPosition : packoffset(c7);
  float3 ObjectNDCPosition : packoffset(c8);
  float4 ObjectMacroUVScales : packoffset(c9);
  float3 FoliageImpulseDirection : packoffset(c10);
  float4 FoliageNormalizedRotationAxisAndAngle : packoffset(c11);
  float4 WindDirectionAndSpeed : packoffset(c12);
  bool bEnableDistanceShadowFading : packoffset(c13);
  float2 DistanceFadeParameters : packoffset(c13.y);
  float4 UniformPixelVector_0 : packoffset(c14);
  float4 UniformPixelVector_1 : packoffset(c15);
  float4 UniformPixelVector_2 : packoffset(c16);
  float4 UniformPixelVector_3 : packoffset(c17);
  float4 UniformPixelVector_4 : packoffset(c18);
  float UniformPixelScalar_0 : packoffset(c19);
  float UniformPixelScalar_1 : packoffset(c19.y);
  float UniformPixelScalar_2 : packoffset(c19.z);
  float UniformPixelScalar_3 : packoffset(c19.w);
  float UniformPixelScalar_4 : packoffset(c20);
  float UniformPixelScalar_5 : packoffset(c20.y);
  float UniformPixelScalar_6 : packoffset(c20.z);
  float UniformPixelScalar_7 : packoffset(c20.w);
  float UniformPixelScalar_8 : packoffset(c21);
  float UniformPixelScalar_9 : packoffset(c21.y);
  float4x4 LocalToWorld : packoffset(c22);
  float4x4 PreviousLocalToWorld : packoffset(c26);
  float LocalToWorldRotDeterminantFlip : packoffset(c30);
  float3x3 WorldToLocal : packoffset(c31);
  float4 LightmapCoordinateScaleBias : packoffset(c34);
  float4 ShadowmapCoordinateScaleBias : packoffset(c35);
  float4 LightColorAndFalloffExponent : packoffset(c36);
  float3 DistanceFieldParameters : packoffset(c37);
  float4x4 ScreenToShadowMatrix : packoffset(c38);
  float3 ShadowBufferAndTexelSize : packoffset(c42);
  bool bReceiveDynamicShadows : packoffset(c42.w);
  float4 AlphaTestSetup : packoffset(c43);
  float MotionBlurMask : packoffset(c44) = {0};
  float3 SpotDirection : packoffset(c44.y);
  float2 SpotAngles : packoffset(c45);
  float3 UpperSkyColor : packoffset(c46);
  float3 LowerSkyColor : packoffset(c47);
  float4 AmbientColorAndSkyFactor : packoffset(c48);
}

cbuffer PSOffsetConstants : register(b2)
{
  float4 ScreenPositionScaleBias : packoffset(c0);
  float4 MinZ_MaxZRatio : packoffset(c1);
}

SamplerState SceneColorTexture_s : register(s0);
SamplerState Texture2D_0_s : register(s1);
Texture2D<float4> SceneColorTexture : register(t0);
Texture2D<float4> Texture2D_0 : register(t1);

// Some fog like screen space effect, not always applied fullscreen. In fact, maybe it never is. It applies some fake bloom around lights?
void main(
  float4 v0 : COLOR0,
  float4 v1 : TEXCOORD0,
  float4 v2 : TEXCOORD4,
  float4 v3 : TEXCOORD5,
  float4 v4 : TEXCOORD6,
  uint v5 : SV_IsFrontFace0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2;
  r0.x = dot(v4.xyz, v4.xyz);
  r0.x = rsqrt(r0.x);
  r0.x = v4.z * r0.x;
  r0.x = max(9.99999997e-007, abs(r0.x));
  r0.x = log2(r0.x);
  r0.yz = v1.xy * float2(0.05,0.05) + UniformPixelVector_2.xy;
  r1.xyzw = Texture2D_0.Sample(Texture2D_0_s, r0.yz).xyzw;
  r0.y = 16 * r1.x;
  r0.x = r0.y * r0.x;
  r0.x = exp2(r0.x);
  r0.x = UniformPixelScalar_5 * r0.x;
  r0.y = 0.001 * v3.z;
  r0.y = min(0.6, r0.y);
  r0.x = r0.x * r0.y;
  r0.yz = UniformPixelVector_3.xy + v1.xy;
  r1.xyzw = Texture2D_0.Sample(Texture2D_0_s, r0.yz).xyzw;
  r0.yz = v1.xy * float2(2,2) + UniformPixelVector_4.xy;
  r2.xyzw = Texture2D_0.Sample(Texture2D_0_s, r0.yz).xyzw;
  r0.y = r2.x + r1.x;
  r0.x = dot(r0.xx, r0.yy);
  r0.yz = v3.xy / v3.ww;
  r0.yz = r0.yz * ScreenPositionScaleBias.xy + ScreenPositionScaleBias.wz;
  r1.xyzw = SceneColorTexture.Sample(SceneColorTexture_s, r0.yz).xyzw;
  r0.y = min(65503, r1.w);
  r0.y = r0.y * MinZ_MaxZRatio.z - MinZ_MaxZRatio.w;
  r0.y = 1 / r0.y;
  r0.y = -v3.w + r0.y;
  r0.y = saturate(0.004 * r0.y);
  r2.xyz = UniformPixelVector_1.xyz * float3(1.00000095,1.00000095,1.00000095) - r1.xyz;
  r0.yzw = r0.yyy * r2.xyz + r1.xyz;
  r0.yzw = UniformPixelVector_0.xyz + r0.yzw;
  r0.yzw = v2.www * r0.yzw;
  o0.xyz = r0.yzw * r0.xxx;
  o0.w = 0;
}