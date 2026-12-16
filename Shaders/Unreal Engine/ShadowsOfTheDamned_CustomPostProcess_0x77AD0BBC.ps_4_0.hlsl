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
  float4 UniformPixelVector_5 : packoffset(c19);
  float UniformPixelScalar_0 : packoffset(c20);
  float UniformPixelScalar_1 : packoffset(c20.y);
  float UniformPixelScalar_2 : packoffset(c20.z);
  float UniformPixelScalar_3 : packoffset(c20.w);
  float UniformPixelScalar_4 : packoffset(c21);
  float UniformPixelScalar_5 : packoffset(c21.y);
  float UniformPixelScalar_6 : packoffset(c21.z);
  float UniformPixelScalar_7 : packoffset(c21.w);
  float UniformPixelScalar_8 : packoffset(c22);
  float UniformPixelScalar_9 : packoffset(c22.y);
  float UniformPixelScalar_10 : packoffset(c22.z);
  float UniformPixelScalar_11 : packoffset(c22.w);
  float UniformPixelScalar_12 : packoffset(c23);
  float UniformPixelScalar_13 : packoffset(c23.y);
  float UniformPixelScalar_14 : packoffset(c23.z);
  float UniformPixelScalar_15 : packoffset(c23.w);
  float UniformPixelScalar_16 : packoffset(c24);
  float UniformPixelScalar_17 : packoffset(c24.y);
  float UniformPixelScalar_18 : packoffset(c24.z);
  float UniformPixelScalar_19 : packoffset(c24.w);
  float UniformPixelScalar_20 : packoffset(c25);
  float UniformPixelScalar_21 : packoffset(c25.y);
  float UniformPixelScalar_22 : packoffset(c25.z);
  float4x4 LocalToWorld : packoffset(c26);
  float4x4 PreviousLocalToWorld : packoffset(c30);
  float LocalToWorldRotDeterminantFlip : packoffset(c34);
  float3x3 WorldToLocal : packoffset(c35);
  float4 LightmapCoordinateScaleBias : packoffset(c38);
  float4 ShadowmapCoordinateScaleBias : packoffset(c39);
  float4 LightColorAndFalloffExponent : packoffset(c40);
  float3 DistanceFieldParameters : packoffset(c41);
  float4x4 ScreenToShadowMatrix : packoffset(c42);
  float3 ShadowBufferAndTexelSize : packoffset(c46);
  bool bReceiveDynamicShadows : packoffset(c46.w);
  float4 AlphaTestSetup : packoffset(c47);
  float MotionBlurMask : packoffset(c48) = {0};
  float3 SpotDirection : packoffset(c48.y);
  float2 SpotAngles : packoffset(c49);
  float3 UpperSkyColor : packoffset(c50);
  float3 LowerSkyColor : packoffset(c51);
  float4 AmbientColorAndSkyFactor : packoffset(c52);
}

cbuffer PSOffsetConstants : register(b2)
{
  float4 ScreenPositionScaleBias : packoffset(c0);
  float4 MinZ_MaxZRatio : packoffset(c1);
}

SamplerState SceneColorTexture_s : register(s0);
SamplerState Texture2D_0_s : register(s1);
SamplerState Texture2D_1_s : register(s2);
SamplerState Texture2D_2_s : register(s3);
Texture2D<float4> SceneColorTexture : register(t0);
Texture2D<float4> Texture2D_0 : register(t1);
Texture2D<float4> Texture2D_1 : register(t2);
Texture2D<float4> Texture2D_2 : register(t3);

// Vignette, film grain, distortion etc
void main(
  float4 v0 : COLOR0,
  float4 uv : TEXCOORD0,
  float4 effectUV : TEXCOORD1,
  float4 screen : TEXCOORD5,
  float4 v4 : TEXCOORD6,
  uint v5 : SV_IsFrontFace0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3;
  r0.xy = uv.xy * float2(5.2,2.6) + UniformPixelVector_4.xy;
  r0.xyzw = Texture2D_1.Sample(Texture2D_1_s, r0.xy).xyzw;
  r0.yz = uv.xy * float2(3.6,1.8) + UniformPixelVector_5.xy;
  r1.xyzw = Texture2D_1.Sample(Texture2D_1_s, r0.yz).xyzw;
  r0.xy = r0.x * r1.x + uv.xy;
  r0.xyzw = Texture2D_2.Sample(Texture2D_2_s, r0.xy).xyzw;
  r1.xyzw = float4(-0.7,-0.7,-0.5,-0.5) + uv.xyxy;
  r0.yz = r1.zw * r1.zw;
  r0.y = r0.z + r0.y;
  r0.x = r0.y * 4 + r0.x;
  r0.y = UniformPixelScalar_9 * r0.x;
  r0.x = UniformPixelScalar_22 * r0.x;
  r0.x = saturate(UniformPixelScalar_9 * r0.x);
  r0.z = abs(r0.y) * abs(r0.y);
  r0.y = (abs(r0.y) < 9.99999997e-007);
  r0.w = r0.z * r0.z;
  r0.z = r0.z * r0.w;
  r0.y = r0.y ? 0 : r0.z;
  r0.x = r0.x + r0.y;
  r0.yz = effectUV.xy * float2(-5,4) + float2(-0.5,-0.5);
  r2.x = dot(UniformPixelVector_1.xy, r0.yz);
  r2.y = dot(UniformPixelVector_2.xy, r0.yz);
  r0.yz = float2(0.5,0.5) + r2.xy;
  r2.xyzw = Texture2D_0.Sample(Texture2D_0_s, r0.yz).xyzw;
  r0.yz = effectUV.xy * float2(-5,4) + UniformPixelVector_3.xy;
  r3.xyzw = Texture2D_0.Sample(Texture2D_0_s, r0.yz).xyzw;
  r0.yzw = r3.xyz * r2.xyz;
  r1.zw = screen.xy / screen.w;
  r1.zw = r1.zw * ScreenPositionScaleBias.xy + ScreenPositionScaleBias.wz;
  r2.xyzw = SceneColorTexture.Sample(SceneColorTexture_s, r1.zw).xyzw;
  r0.yzw = r2.xyz * r0.yzw;
  r3.z = r0.w * 0.5 + r2.z;
  r0.yz = float2(0.5,0.5) * r0.yz;
  r3.x = r2.x * 2 + r0.y;
  r3.y = r2.y * 2.5 + r0.z;
  r0.yzw = float3(-0.02,-0.006,0.01) + r3.xyz; // TODO: fix raised/blue blacks
  r1.zw = float2(0.3,0.3) + -uv.xy;
  r1.xyzw = saturate(3.3 * r1.xyzw);
  r1.xy = r1.xy + r1.zw;
  r1.z = r1.x + r1.y;
  r1.x = -r1.x * r1.y + r1.z;
  r1.x = 1 + -r1.x;
  r1.yzw = r1.x * r0.yzw;
  // TODO: the original scene highlights will go black on blood, this looks quite weird
  r0.yzw = -r1.x * r0.yzw + float3(0.1,0,0);
#if 1 // Enable mask (e.g. blood overlay)
#if 1 // Luma: preserve the blood-mask gradient by blending in SDR range, then restore HDR brightness.
  const float hdrScale = max(1.0, max(r2.x, max(r2.y, r2.z)));
  const float3 vignetteOffset = r1.x * float3(-0.02, -0.006, 0.01);
  const float3 sdrBackground = (r1.yzw - vignetteOffset) / hdrScale + vignetteOffset;
  r0.xyz = max(r0.x * (float3(0.1, 0, 0) - sdrBackground) + sdrBackground, 0.0) * hdrScale;
#else
  r0.xyz = r0.x * r0.yzw;
  r0.xyz += r1.yzw;
#endif
#else
  r0.xyz = r1.yzw;
#endif

#if 1 // Luma: disable clamping (prevents raised blacks, to be improved)
  r0.xyz = max(float3(0,0,0), r0.xyz);
  r0.xyz = min(float3(100,100,100), r0.xyz);
#endif

  o0.xyz = UniformPixelVector_0.xyz + r0.xyz;

  o0.w = MinZ_MaxZRatio.y + (MinZ_MaxZRatio.x / screen.w);
}