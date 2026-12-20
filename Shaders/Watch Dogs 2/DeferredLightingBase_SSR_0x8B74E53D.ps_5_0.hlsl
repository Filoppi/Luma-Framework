#include "Includes/Common.hlsl"

// Deferred base lighting, including sun shadows, probes, SSR and environment reflections.
// The file replacement bypasses the SampleLevel edits in PatchReflectionMipBias.
// b10 holds the bias to undo per sampler, with ColorClamp in s2 and ColorWrap in s3.
cbuffer ReflectionSamplers : register(b10)
{
  float4 ReflectionMipBiasCorrection[4];
}

#define cmp
#define asfloatbits(value) asfloat((asuint(value) * 3u) * 0xaaaaaaabu)

cbuffer Global : register(b0)
{
  float4 EnvironmentLuminances : packoffset(c0);
  float4 FakeEarthShadowPlane : packoffset(c1);
  float4 GlobalLightsIntensity : packoffset(c2);
  float4 GlobalWeatherControl : packoffset(c3);
  float4 MaterialWetnessParams[22] : packoffset(c4);
  float4 WindGlobalTurbulence : packoffset(c26);
  float4 WindVelocityTextureCoverage : packoffset(c27);
  float4 WorldLoadingRingSizes[2] : packoffset(c28);

  struct
  {
    float debugValue0;
    float debugValue1;
    float debugValue2;
    float debugValue3;
  } DebugValues : packoffset(c30);

  float3 SunShadowDirection : packoffset(c31);
  float CrowdAnimationStartTime : packoffset(c31.w);
  float3 WindGlobalNoiseTextureChannelSel : packoffset(c32);
  float GlobalReflectionTextureBlendRatio : packoffset(c32.w);
  float3 WindGlobalNoiseTextureCoverage : packoffset(c33);
  float GlobalWaterLevel : packoffset(c33.w);

  struct
  {
    float time;
    float staticReflectionIntensity;
    float gameDeltaTime;
  } GlobalScalars : packoffset(c34);

  float RcpStaticReflectionExposureScale : packoffset(c34.w);
  float2 GlobalNoiseSampler2DSquareSize : packoffset(c35);
  float SandstormIntensity : packoffset(c35.z);
  float StaticReflectionIntensityDest : packoffset(c35.w);
  float2 WindNoiseDeltaVector : packoffset(c36);
  float TimeOfDay : packoffset(c36.z);
  float VertexAOIntensity : packoffset(c36.w);
  float2 WindVector : packoffset(c37);
}

cbuffer Viewport : register(b1)
{
  float4 CameraNearPlaneSize : packoffset(c0);
  float4x4 DepthTextureTransform : packoffset(c1);
  float4 FSMClipPlanes : packoffset(c5);
  float4 FacettedShadowCastParams : packoffset(c6);
  float4 FogValues0 : packoffset(c7);
  float4 FogValues1 : packoffset(c8);
  float4x4 InvProjectionMatrix : packoffset(c9);
  float4x4 InvProjectionMatrixDepth : packoffset(c13);
  float4x3 InvViewMatrix : packoffset(c17);
  float4x4 PreviousViewProjectionMatrix : packoffset(c20);
  float4x4 ProjectionMatrix : packoffset(c24);
  float4 RainOcclusionFadeParams : packoffset(c28);
  float4x4 RainOcclusionProjectionMatrix : packoffset(c29);
  float4 RainOcclusionShadowMapSize : packoffset(c33);
  float4 ReflectionVolumeDebugColors[15] : packoffset(c34);
  float4 VPosOffset : packoffset(c49);
  float4 VPosScale : packoffset(c50);
  float4x3 ViewMatrix : packoffset(c51);
  float4x4 ViewProjectionMatrix : packoffset(c54);
  float4x4 ViewRotProjectionMatrix : packoffset(c58);
  float4x4 ViewRotProjectionMatrixPure : packoffset(c62);
  float4 ViewportSize : packoffset(c66);

  struct
  {
    float near;
    float far;
    float view;
    float oneOverView;
  } CameraDistances : packoffset(c67);


  struct
  {
    float4x4 inverseTransform;
    float3 rcpFadeRangePositive;
    float textureArrayIndexAsFloat;
    float3 rcpFadeRangeNegative;
    float fadeFactor;
    float2 multipliers;
    uint parallaxCorrection;
    float padding0;
  } ReflectionVolumes[15] : packoffset(c68);

  float3 CameraDirection : packoffset(c173);
  float DefaultReflectionTextureArrayIndexAsFloat : packoffset(c173.w);
  float3 CameraPosition : packoffset(c174);
  float DynamicCubeMapReflectionTextureMaxMipIndex : packoffset(c174.w);
  float3 CullingCameraPosition : packoffset(c175);
  float ExposedWhitePointOverExposureScale : packoffset(c175.w);
  float3 FogColorVector : packoffset(c176);
  float ExposureScale : packoffset(c176.w);
  float3 OppositeFogColorDelta : packoffset(c177);
  float MaxParaboloidReflectionMipIndex : packoffset(c177.w);
  float3 SideFogColor : packoffset(c178);
  float MaxStaticReflectionMipIndex : packoffset(c178.w);
  float3 SunFogColorDelta : packoffset(c179);
  float MeasuredExposureScale : packoffset(c179.w);
  float3 TemporalFilteringParams : packoffset(c180);
  float RaindropRippleScale : packoffset(c180.w);
  float3 UncompressDepthWeights : packoffset(c181);
  float ReflectionScaleDistanceMul : packoffset(c181.w);
  float3 UncompressDepthWeightsWS : packoffset(c182);
  float ReflectionScaleStrength : packoffset(c182.w);
  float3 ViewPoint : packoffset(c183);
  float SkyParaboloidTextureMaxMipIndex : packoffset(c183.w);
  float2 DefaultReflectionMultipliers : packoffset(c184);
  bool UseOnlySkyReflection : packoffset(c184.z);
  float2 ReflectionGIControl : packoffset(c185);
  uint2 SelectedPixel : packoffset(c185.z);
}

cbuffer SkyBuffer : register(b2)
{

  struct
  {
    float4 m_lightIrradiance;
    float4 m_lightIrradianceWithoutCloudsCoverage;
    float4 m_lightDirection;
    float4 m_cloudLightVector;
    float4 m_cloudIrradiance;
    float4 m_environmentIrradianceSHRed;
    float4 m_environmentIrradianceSHGreen;
    float4 m_environmentIrradianceSHBlue;
    float4 m_environmentIrradianceAverage;
    float4 m_giDefaultProbeIrradiance[3];
    float4 m_giDefaultProbeTint[3];
    float4 m_giDirectEnvironmentIrradiance[3];
    float4 m_giBouncedEnvironmentIrradiance[4];
    float4 m_cloudAndSkyIrradianceSH[9];
    float4 m_skyOnlyIrradianceSH[9];
  } SkyLightStruct : packoffset(c0);

}

cbuffer LightData : register(b3)
{

  struct
  {
    float4x4 CascadedShadowProjections[4];
    float4 CascadedShadowSliceFadeParams;
    float4 CascadedBlurKernelMinSizes;
    float4 CascadedBlurKernelMaxSizes;
    float4 LightCapsuleDivLength;
    float4 LightFadingClipPlanes[8];
    float4 LightIESParams;
    float4 LightProjectedVideoUnpack[8];
    float4 LightShadowFactor;
    float4 LightShadowMapSize;
    float4x4 LightSpotShadowProjections;
    float4x4 LightVolumeTransform;
    float3 LightCapsuleMulLength;
    float3 LightDirection;
    float3 LightColor;
    float3 LightPivotPosition;
    float3 LightPosition;
    float2 LightCapsuleParams;
    float2 LightSpotConeFactors;
    float4 LightAttenuation;
    float2 LightSpotShadowAngleFactors;
    float LightSpotNearClipFactor;
    float CascadedShadowGrazingAngleScale;
  } LightDatas : packoffset(c0);

}

cbuffer SSR : register(b4)
{
  float4x4 CameraSpaceToPreviousProjectedSpace : packoffset(c0);
  float4x4 ProjectToPixelMatrix : packoffset(c4);
  float DepthScale : packoffset(c8);
  float SSRTextureMaxMipIndex : packoffset(c8.y);
  bool GameIsPaused : packoffset(c8.z);
}

SamplerState Global__PreIntegratedSkinDiffuseTexture__SampObj__ : register(s0);
SamplerState Viewport__DepthVPSampler__SampObj__ : register(s1);
SamplerState ColorClamp : register(s2);
SamplerState ColorWrap : register(s3);
Texture2D<float4> Global__PreIntegratedSkinDiffuseTexture__TexObj__ : register(t0);
Texture2D<float2> Global__IBLBRDFTexture : register(t1);
Texture2D<float4> Viewport__DepthVPSampler__TexObj__ : register(t2);
Texture2D<float4> Viewport__SkyParaboloidTexture : register(t3);
TextureCubeArray<float4> Viewport__DynamicCubeMapReflectionTextureArray : register(t4);
Texture2D<float2> DeferredLightingBase__SunShadowMaskTexture : register(t5);
Texture2D<float4> DeferredLightingBase__ProbeLightingTexture : register(t6);
Texture2D<float4> SSR__MotionVectorTexture__TexObj__ : register(t7);
Texture2D<float4> SSR__SSRDepthTexture__TexObj__ : register(t8);
Texture2D<float4> SSR__SSRTexture__TexObj__ : register(t9);
Texture2D<float4> DeferredLightingCommon__AlbedoTexture__TexObj__ : register(t10);
Texture2D<float4> DeferredLightingCommon__NormalTexture__TexObj__ : register(t11);
Texture2D<float4> DeferredLightingCommon__OtherTexture__TexObj__ : register(t12);

void main(
  linear noperspective float4 v0 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r4,r5,r18,r19,r20,r21,r22,r23;
  uint4 r0,r1,r2,r3,r6,r7,r8,r9,r10,r11,r12,r13,r14,r15,r16,r17;

#if ENABLE_LUMA
  // Both camera projections use the current jitter, so it cancels in the motion vector.
  // SSRDownscale stores stable color. Remove the hit's jitter only when reading that history.
  float2 ssrJitterUV = ProjectionMatrix._m20_m21 * float2(-0.5, 0.5);
  float2 reflectionMipBias = ReflectionMipBiasCorrection[0].zw;
#else
  float2 ssrJitterUV = 0.0;
  float2 reflectionMipBias = 0.0;
#endif

  r0.xy = asuint((float2)(v0.xy * VPosScale.zw + VPosOffset.zw));
  r1.xy = (uint2)((int2)v0.xy);
  r1.zw = asuint((float2)(float2(0.0,0.0)));
  r0.z = asuint((float)(Viewport__DepthVPSampler__TexObj__.Load(asint(r1.xyw)).x));
  r0.w = asuint((float)(1.0));
  r2.x = asuint((float)(dot(asfloat(r0.zw), InvProjectionMatrix._m22_m32)));
  r0.z = asuint((float)(dot(asfloat(r0.zw), InvProjectionMatrix._m23_m33)));
  r0.z = asuint((float)(-asfloat(r2.x) / asfloat(r0.z)));
  r2.z = asuint((float)(-asfloat(r0.z)));
  r2.xy = asuint((float2)(asfloat(r2.zz) * asfloat(r0.xy)));
  r2.w = asuint((float)(1.0));
  r0.x = asuint((float)(dot(asfloat(r2.xyzw), InvViewMatrix._m00_m10_m20_m30)));
  r0.y = asuint((float)(dot(asfloat(r2.xyzw), InvViewMatrix._m01_m11_m21_m31)));
  r0.z = asuint((float)(dot(asfloat(r2.xyzw), InvViewMatrix._m02_m12_m22_m32)));
  r2.xyzw = asuint((float4)(DeferredLightingCommon__AlbedoTexture__TexObj__.Load(asint(r1.xyw)).wxyz));
#if !ENABLE_LUMA // Note: this was UNORM but gets upgraded to FLOAT. It seems like it can actually retain more quality, especially in the sky, so it's better to not clamp it. // TODO: is that correct? Also note that other passes can read this texture, and that there might be multiple permutations of this very same pass, maybe depending on graphics quality settings.
  r2.xyzw = saturate(r2.xyzw);
#else
  r2.xyzw = max(r2.xyzw, 0.0);
#endif
  r3.xyzw = asuint((float4)(DeferredLightingCommon__NormalTexture__TexObj__.Load(asint(r1.xyw)).xyzw));
  r4.xyzw = DeferredLightingCommon__OtherTexture__TexObj__.Load(asint(r1.xyw)).wxyz;
  r5.x = r4.x * 255.0 + 0.5;
  r5.x = floor(r5.x);
  r5.x = asfloatbits((uint)r5.x);
  r5.x = asfloatbits(asuint(r5.x) >> asuint(5));
  r5.y = dot(asfloat(r3.xyz), asfloat(r3.xyz));
  r5.y = rsqrt(r5.y);
  r5.yzw = r5.yyy * asfloat(r3.xyz);
  r6.xyz = cmp(asint(r5.xxx) == int3(1,4,0)) ? ~0u : 0u;
  r6.w = cmp(asfloat(r2.x) >= 0.75) ? ~0u : 0u;
  r7.x = asuint((float)(-0.75 + asfloat(r2.x)));
  r7.x = asuint((float)(asfloat(r7.x) * -0.599999905 + 1.0));
  r6.w = (uint)(r6.w ? r7.x : asuint(1065353216));
  r6.w = (uint)(r6.y ? r6.w : r2.x);
  r6.w = (uint)(r6.x ? asuint(1065353216) : r6.w);
  r7.x = asuint((float)(asfloat(r3.w) * 0.5 + 0.5));
  r7.x = asuint((float)(asfloat(r7.x) * 65535.0 + 0.5));
  r7.x = (uint)((uint)asfloat(r7.x));
  r7.y = (uint)(asint(r7.x) & 255);
  r8.x = asuint((float)(r7.y));
  r7.y = cmp(0.0 < asfloat(r8.x)) ? ~0u : 0u;
  r7.y = (uint)(asuint(r5.x) ? asuint(0) : r7.y);
  r9.xyz = asuint((float3)(CameraPosition.xyz + -asfloat(r0.xyz)));
  r7.z = asuint((float)(dot(asfloat(r9.xyz), asfloat(r9.xyz))));
  r7.z = asuint((float)(rsqrt(asfloat(r7.z))));
  r10.xyz = asuint((float3)(asfloat(r9.xyz) * asfloat(r7.zzz)));
  r11.yzw = asuint((float3)(asfloat(r6.www) * asfloat(r2.yzw)));
  if (r6.x != 0) {
    r12.x = asuint((float)(0.00392156886 * asfloat(r8.x)));
    r2.w = (uint)(asint(r7.x) & 65280);
    r2.w = asuint((float)(r2.w));
    r12.z = asuint((float)(1.53186284e-05 * asfloat(r2.w)));
    r2.w = asuint((float)(255.0 * asfloat(r2.x)));
    r2.w = (uint)((uint)asfloat(r2.w));
    r13.xy = (uint2)(asint(r2.ww) & int2(15,240));
    r13.xy = asuint((float2)(r13.xy));
    r12.yw = asuint((float2)(float2(0.00416666688,0.0666666701) * asfloat(r13.yx)));
    r4.x = 0.0;
    r4.xyzw = r4.zyxw;
    r11.x = asuint(r11.y);
    r13.x = asuint((float)(0.0));
  } else {
    r2.w = asuint((float)(r4.z * r4.z));
    r4.x = max(0.00100000005, asfloat(r2.w));
    r2.w = cmp(asint(r5.x) == 2) ? ~0u : 0u;
    if (r2.w != 0) {
      r2.w = (uint)(asint(r7.x) & 65280);
      r8.y = asuint((float)(r2.w));
      r8.z = asuint((float)(r4.y));
      r8.yzw = asuint((float3)(asfloat(r8.xyz) * float3(0.00784313772,3.06372567e-05,2.0) + float3(-1.0,-1.0,-1.0)));
      r2.w = asuint((float)(1.0 + -asfloat(r2.x)));
      r2.w = asuint((float)(asfloat(r11.y) * asfloat(r2.w)));
      r11.x = asuint((float)(asfloat(r2.w) * 0.5 + asfloat(r11.y)));
      r2.w = asuint((float)(dot(asfloat(r8.yzw), asfloat(r8.yzw))));
      r2.w = asuint((float)(rsqrt(asfloat(r2.w))));
      r12.xzw = asuint((float3)(asfloat(r8.yzw) * asfloat(r2.www)));
      r12.y = asuint((float)(0.0));
      r4.yz = float2(0.5,0.0);
      r13.x = asuint((float)(0.0));
    } else {
      r2.w = cmp(asint(r5.x) == 3) ? ~0u : 0u;
      if (r2.w != 0) {
        r14.xyzw = (uint4)(asint(r7.xxxx) & int4(63488,2016,31,31));
        r14.xyzw = asuint((float4)(r14.xyzw));
        r8.yzw = cmp(float3(1.25395,81.5471954,2568.0896) >= asfloat(r14.wyx)) ? ~0u : 0u;
        r2.w = asuint((float)(0.00249675405 * asfloat(r14.w)));
        r15.xyz = asuint((float3)(asfloat(r14.zyx) * float3(0.0322580636,0.000496031775,1.57510076e-05) + float3(0.0549999997,0.0549999997,0.0549999997)));
        r15.xyz = asuint((float3)(float3(0.947867334,0.947867334,0.947867334) * asfloat(r15.xyz)));
        r15.xyz = asuint((float3)(log2(asfloat(r15.xyz))));
        r15.xyz = asuint((float3)(float3(2.4000001,2.4000001,2.4000001) * asfloat(r15.xyz)));
        r15.xyz = asuint((float3)(exp2(asfloat(r15.xyz))));
        r12.x = (uint)(r8.y ? r2.w : r15.x);
        r14.xy = asuint((float2)(float2(3.83925508e-05,1.21911819e-06) * asfloat(r14.yx)));
        r12.zw = (uint2)(r8.zw ? r14.xy : r15.yz);
        r12.y = asuint((float)(0.0));
        r4.z = 0.0;
        r13.x = asuint((float)(0.0));
      } else {
        if (r6.y != 0) {
          r2.w = asuint((float)(asfloat(r3.w) * 32767.0 + 32767.0));
          r2.w = (uint)((uint)asfloat(r2.w));
          r7.w = (uint)(asint(r2.w) & 255);
          r7.w = asuint((float)(r7.w));
          r7.w = asuint((float)(0.0123199718 * asfloat(r7.w)));
          {
            uint _offset = asuint(8) & 31u, _width = min(asuint(8) & 31u, 32u - _offset);
            r2.w = (uint)((r2.w >> _offset) & ((1u << _width) - 1u));
          }
          r2.w = asuint((float)(r2.w));
          r2.w = asuint((float)(asfloat(r2.w) * 0.0246399436 + -3.14159274));
          {
            float _sin = sin(asfloat(r7.w));
            r15.x = asuint((float)(cos(asfloat(r7.w))));
            r14.x = asuint((float)(_sin));
          }
          {
            float _sin = sin(asfloat(r2.w));
            r17.x = asuint((float)(cos(asfloat(r2.w))));
            r16.x = asuint((float)(_sin));
          }
          r17.x = asuint((float)(asfloat(r17.x) * asfloat(r14.x)));
          r17.y = asuint((float)(asfloat(r16.x) * asfloat(r14.x)));
          r17.z = asuint(r15.x);
          r2.w = asuint((float)(dot(asfloat(r17.xyz), asfloat(r17.xyz))));
          r2.w = asuint((float)(rsqrt(asfloat(r2.w))));
          r12.xzw = asuint((float3)(asfloat(r17.xyz) * asfloat(r2.www)));
          r4.z = saturate(0.25 * asfloat(r2.x));
          r12.y = asuint((float)(0.0));
          r13.x = asuint((float)(0.0));
        } else {
          r2.w = cmp(asint(r5.x) == 5) ? ~0u : 0u;
          r7.w = cmp(asfloat(r3.z) < 0.899999976) ? ~0u : 0u;
          r8.yzw = (uint3)(r7.www ? uint3(0,1065353216,0) : uint3(1065353216,0,0));
          r14.xyz = asuint((float3)(asfloat(r8.yzw) * asfloat(r3.zxy)));
          r8.yzw = asuint((float3)(asfloat(r3.yzx) * asfloat(r8.zwy) + -asfloat(r14.xyz)));
          r7.w = asuint((float)(dot(asfloat(r8.yzw), asfloat(r8.yzw))));
          r7.w = asuint((float)(rsqrt(asfloat(r7.w))));
          r8.yzw = asuint((float3)(asfloat(r8.yzw) * asfloat(r7.www)));
          r14.xyz = asuint((float3)(asfloat(r8.zwy) * asfloat(r3.zxy)));
          r3.xyz = asuint((float3)(asfloat(r3.yzx) * asfloat(r8.wyz) + -asfloat(r14.xyz)));
          r7.w = asuint((float)(dot(asfloat(r3.xyz), asfloat(r3.xyz))));
          r7.w = asuint((float)(rsqrt(asfloat(r7.w))));
          r3.xyz = asuint((float3)(asfloat(r7.www) * asfloat(r3.xyz)));
          r3.w = asuint((float)(asfloat(r3.w) * 2.0 + -1.0));
          r3.w = asuint((float)(3.14159274 * asfloat(r3.w)));
          {
            float _sin = sin(asfloat(r3.w));
            r15.x = asuint((float)(cos(asfloat(r3.w))));
            r14.x = asuint((float)(_sin));
          }
          r8.yzw = asuint((float3)(asfloat(r14.xxx) * asfloat(r8.yzw)));
          r3.xyz = asuint((float3)(asfloat(r3.xyz) * asfloat(r15.xxx) + asfloat(r8.yzw)));
          r8.x = asuint((float)(0.00392156886 * asfloat(r8.x)));
          r7.x = (uint)(asint(r7.x) & 65280);
          r7.x = asuint((float)(r7.x));
          r8.y = asuint((float)(asfloat(r7.x) * 3.06372567e-05 + -1.0));
          r8.xy = (uint2)(asuint(r5.xx) ? uint2(0,0) : r8.xy);
          r3.w = asuint((float)(r4.w));
          r8.z = asuint((float)(0.0));
          r12.xyzw = (uint4)(r2.wwww ? r3.xwyz : r8.xzzz);
          r2.yz = asuint((float2)(float2(0.0,0.0)));
          r8.w = asuint(r3.w);
          r13.xyz = (uint3)(r2.www ? r2.zxy : r8.yzw);
          r4.zw = asfloat(r13.yz);
        }
      }
      r11.x = asuint(r11.y);
    }
  }
  r2.xyz = asuint((float3)(DeferredLightingBase__ProbeLightingTexture.Load(asint(r1.xyw)).xyz));
  r2.xyz = asuint((float3)(asfloat(r2.xyz) / ExposureScale.xxx));
  r1.xy = asuint((float2)(DeferredLightingBase__SunShadowMaskTexture.Load(asint(r1.xyw)).xy));
  r1.y = asuint((float)(asfloat(r1.y) * asfloat(r1.y)));
  r1.z = asuint((float)(dot(asfloat(r0.xyz), FakeEarthShadowPlane.xyz)));
  r1.z = asuint((float)(saturate(FakeEarthShadowPlane.w + asfloat(r1.z))));
  r1.x = asuint((float)(asfloat(r1.x) * asfloat(r1.z)));
  r1.x = asuint((float)(asfloat(r1.x) * LightDatas.LightShadowFactor.x + LightDatas.LightShadowFactor.y));
  r1.z = cmp(0.0 < asfloat(r1.x)) ? ~0u : 0u;
  r1.w = cmp(0.0 < asfloat(r12.x)) ? ~0u : 0u;
  r1.w = (uint)(asint(r1.w) & asint(r6.z));
  r1.z = (uint)(asint(r1.w) | asint(r1.z));
  if (r1.z != 0) {
    r3.w = asuint((float)(dot(SkyLightStruct.m_lightIrradiance.xyz, float3(0.212639004,0.715168655,0.0721923187))));
    r1.z = asuint((float)(dot(r5.yzw, SkyLightStruct.m_lightDirection.xyz)));
    r1.w = asuint((float)(saturate(asfloat(r1.z))));
    r6.z = cmp(asint(r5.x) == 2) ? ~0u : 0u;
    r7.x = asuint((float)(dot(asfloat(r12.xzw), asfloat(r12.xzw))));
    r7.x = asuint((float)(rsqrt(asfloat(r7.x))));
    r8.xyz = asuint((float3)(asfloat(r12.xzw) * asfloat(r7.xxx)));
    r7.x = asuint((float)(dot(asfloat(r8.xyz), SkyLightStruct.m_lightDirection.xyz)));
    r7.x = asuint((float)(1.0 + asfloat(r7.x)));
    r7.x = asuint((float)(saturate(0.5 * asfloat(r7.x))));
    r7.w = asuint((float)(asfloat(r7.x) * asfloat(r7.x)));
    r7.x = asuint((float)(asfloat(r7.x) * asfloat(r7.w)));
    r8.xyz = (uint3)(r6.zzz ? r12.xzw : asuint(r5.yzw));
    r7.x = (uint)(r6.z ? r7.x : r1.w);
    if (r6.x != 0) {
      r14.xyzw = asuint((float4)(saturate(asfloat(r12.xyzw))));
      r13.yz = asuint((float2)(saturate(r4.wx)));
      r15.xyz = asuint((float3)(log2(asfloat(r11.xzw))));
      r16.xyz = asuint((float3)(asfloat(r15.xyz) * asfloat(r14.yyy)));
      r16.xyz = asuint((float3)(float3(-12.7799997,-12.7799997,-12.7799997) * asfloat(r16.xyz)));
      r15.xyz = asuint((float3)(asfloat(r15.xyz) * float3(-0.0199999996,-0.0199999996,-0.0199999996) + asfloat(r16.xyz)));
      r7.w = cmp(asfloat(r14.x) == 0.0) ? ~0u : 0u;
      r8.w = asuint((float)(1.0 + -asfloat(r13.y)));
      r16.xyz = asuint((float3)(asfloat(r11.xzw) * asfloat(r8.www)));
      r16.xyz = asuint((float3)(float3(0.318309873,0.318309873,0.318309873) * asfloat(r16.xyz)));
      r17.xyz = asuint((float3)(asfloat(r15.xyz) * -asfloat(r14.xxx)));
      r17.xyz = asuint((float3)(exp2(asfloat(r17.xyz))));
      r17.xyz = asuint((float3)(asfloat(r17.xyz) * asfloat(r16.xyz)));
      r17.xyz = asuint((float3)(float3(0.444444448,0.444444448,0.444444448) * asfloat(r17.xyz)));
      r16.xyz = (uint3)(r7.www ? r16.xyz : r17.xyz);
      r16.w = asuint((float)(0.180000007));
      r8.w = asuint((float)(0.0799999982 * asfloat(r14.w)));
      r9.w = asuint((float)(asfloat(r14.x) * 48.75 + 1.25));
      r10.w = asuint((float)(asfloat(r13.z) * asfloat(r13.z)));
      r10.w = asuint((float)(max(0.00100000005, asfloat(r10.w))));
      r11.y = asuint((float)(asfloat(r14.z) * asfloat(r14.z)));
      r11.y = asuint((float)(max(0.00100000005, asfloat(r11.y))));
      r13.z = cmp(0.0 < asfloat(r1.z)) ? ~0u : 0u;
      r13.w = cmp(asfloat(r1.z) < 0.0) ? ~0u : 0u;
      r13.z = (uint)(-asint(r13.z) + asint(r13.w));
      r13.z = asuint((float)(asint(r13.z)));
      r13.w = asuint((float)(asfloat(r1.z) * asfloat(r1.z) + -1.0));
      r13.w = asuint((float)(asfloat(r13.w) * 0.666860044 + 1.0));
      r13.w = asuint((float)(sqrt(asfloat(r13.w))));
      r13.z = asuint((float)(asfloat(r13.z) * asfloat(r13.w)));
      r1.z = asuint((float)(asfloat(r1.z) * 0.666860044 + -asfloat(r13.z)));
      r14.xyz = asuint((float3)(float3(0.666860044,0.666860044,0.666860044) * SkyLightStruct.m_lightDirection.xyz));
      r14.xyz = asuint((float3)(asfloat(r1.zzz) * r5.yzw + -asfloat(r14.xyz)));
      r17.xyz = asuint((float3)(-SkyLightStruct.m_lightDirection.xyz + -asfloat(r14.xyz)));
      r14.xyz = asuint((float3)(asfloat(r10.www) * asfloat(r17.xyz) + asfloat(r14.xyz)));
      r1.z = asuint((float)(dot(asfloat(r14.xyz), asfloat(r14.xyz))));
      r1.z = asuint((float)(rsqrt(asfloat(r1.z))));
      r17.xyz = asuint((float3)(asfloat(r14.xyz) * asfloat(r1.zzz)));
      r13.z = asuint((float)(dot(asfloat(r10.xyz), r5.yzw)));
      r13.w = cmp(0.0 < asfloat(r13.z)) ? ~0u : 0u;
      r15.w = cmp(asfloat(r13.z) < 0.0) ? ~0u : 0u;
      r13.w = (uint)(-asint(r13.w) + asint(r15.w));
      r13.w = asuint((float)(asint(r13.w)));
      r15.w = asuint((float)(asfloat(r13.z) * asfloat(r13.z) + -1.0));
      r15.w = asuint((float)(asfloat(r15.w) * 0.666860044 + 1.0));
      r15.w = asuint((float)(sqrt(asfloat(r15.w))));
      r13.w = asuint((float)(asfloat(r15.w) * asfloat(r13.w)));
      r13.w = asuint((float)(asfloat(r13.z) * 0.666860044 + -asfloat(r13.w)));
      r18.xyz = float3(0.666860044,0.666860044,0.666860044) * asfloat(r10.xyz);
      r18.xyz = asfloat(r13.www) * r5.yzw + -r18.xyz;
      r19.xyz = -asfloat(r9.xyz) * asfloat(r7.zzz) + -r18.xyz;
      r18.xyz = asfloat(r10.www) * r19.xyz + r18.xyz;
      r13.w = asuint((float)(dot(r18.xyz, r18.xyz)));
      r13.w = asuint((float)(rsqrt(asfloat(r13.w))));
      r18.xyz = r18.xyz * asfloat(r13.www);
      r13.w = asuint((float)(dot(r5.yzw, asfloat(r17.xyz))));
      r13.w = asuint((float)(-abs(asfloat(r13.w)) * abs(asfloat(r13.w)) + 1.0));
      r13.w = asuint((float)(-asfloat(r13.w) * 0.444702327 + 1.0));
      r9.w = asuint((float)(asfloat(r9.w) + asfloat(r9.w)));
      r13.w = asuint((float)(sqrt(asfloat(r13.w))));
      r9.w = asuint((float)(asfloat(r9.w) / asfloat(r13.w)));
      r13.z = asuint((float)(saturate(asfloat(r13.z))));
      r19.xyz = asfloat(r9.xyz) * asfloat(r7.zzz) + SkyLightStruct.m_lightDirection.xyz;
      r13.w = asuint((float)(dot(r19.xyz, r19.xyz)));
      r13.w = asuint((float)(rsqrt(asfloat(r13.w))));
      r19.xyz = r19.xyz * asfloat(r13.www);
      r13.w = asuint((float)(saturate(dot(r5.yzw, r19.xyz))));
      r15.w = asuint((float)(asfloat(r10.w) * asfloat(r10.w)));
      r13.w = asuint((float)(asfloat(r13.w) * asfloat(r13.w)));
      r17.w = asuint((float)(asfloat(r10.w) * asfloat(r10.w) + -1.0));
      r13.w = asuint((float)(asfloat(r13.w) * asfloat(r17.w) + 1.0));
      r13.w = asuint((float)(asfloat(r13.w) * asfloat(r13.w)));
      r13.w = asuint((float)(3.14159274 * asfloat(r13.w)));
      r13.w = asuint((float)(asfloat(r15.w) / asfloat(r13.w)));
      r10.w = asuint((float)(asfloat(r10.w) * 0.5 + 0.5));
      r15.w = asuint((float)(asfloat(r1.w) * asfloat(r1.w)));
      r10.w = asuint((float)(asfloat(r10.w) * asfloat(r10.w)));
      r17.w = asuint((float)(-asfloat(r1.w) * asfloat(r1.w) + 1.0));
      r17.w = asuint((float)(asfloat(r17.w) * asfloat(r10.w)));
      r15.w = asuint((float)(max(1.00000005e-34, asfloat(r15.w))));
      r15.w = asuint((float)(asfloat(r17.w) / asfloat(r15.w)));
      r15.w = asuint((float)(1.0 + asfloat(r15.w)));
      r15.w = asuint((float)(sqrt(asfloat(r15.w))));
      r15.w = asuint((float)(1.0 + asfloat(r15.w)));
      r15.w = asuint((float)(2.0 / asfloat(r15.w)));
      r17.w = asuint((float)(asfloat(r13.z) * asfloat(r13.z)));
      r13.z = asuint((float)(-asfloat(r13.z) * asfloat(r13.z) + 1.0));
      r10.w = asuint((float)(asfloat(r13.z) * asfloat(r10.w)));
      r13.z = asuint((float)(max(1.00000005e-34, asfloat(r17.w))));
      r10.w = asuint((float)(asfloat(r10.w) / asfloat(r13.z)));
      r10.w = asuint((float)(1.0 + asfloat(r10.w)));
      r10.w = asuint((float)(sqrt(asfloat(r10.w))));
      r10.w = asuint((float)(1.0 + asfloat(r10.w)));
      r10.w = asuint((float)(2.0 / asfloat(r10.w)));
      r10.w = asuint((float)(asfloat(r15.w) * asfloat(r10.w)));
      r19.xyz = asfloat(r1.www) * asfloat(r1.www) + float3(1.24869561,1.24878526,1.24869561);
      r19.xyz = sqrt(r19.xyz);
      r20.xyz = r19.zyz + -asfloat(r1.www);
      r19.xyz = r19.xyz + asfloat(r1.www);
      r21.xyz = r20.zyz * r20.zyz;
      r22.xyz = r19.zyz * r19.zyz;
      r22.xyz = r22.xyz + r22.xyz;
      r21.xyz = r21.xyz / r22.xyz;
      r19.xyz = asfloat(r1.www) * r19.xyz + float3(-1.0,-1.0,-1.0);
      r20.xyz = asfloat(r1.www) * r20.xyz + float3(1.0,1.0,1.0);
      r19.xyz = r19.xyz / r20.xyz;
      r19.xyz = r19.xyz * r19.xyz + float3(1.0,1.0,1.0);
      r19.xyz = r21.xyz * r19.xyz;
      r10.w = asuint((float)(asfloat(r13.w) * asfloat(r10.w)));
      r19.xyz = asfloat(r10.www) * r19.xyz;
      r20.xyz = -asfloat(r14.www) * float3(0.0799999982,0.0799999982,0.0799999982) + asfloat(r11.xzw);
      r13.yzw = asuint((float3)(asfloat(r13.yyy) * r20.xyz + asfloat(r8.www)));
      r8.w = asuint((float)(saturate(dot(r5.yzw, -r18.xyz))));
      r14.xyz = asuint((float3)(-asfloat(r14.xyz) * asfloat(r1.zzz) + -r18.xyz));
      r1.z = asuint((float)(dot(asfloat(r14.xyz), asfloat(r14.xyz))));
      r1.z = asuint((float)(rsqrt(asfloat(r1.z))));
      r14.xyz = asuint((float3)(asfloat(r14.xyz) * asfloat(r1.zzz)));
      r1.z = asuint((float)(dot(asfloat(r14.xyz), -asfloat(r17.xyz))));
      r10.w = asuint((float)(saturate(dot(r5.yzw, -asfloat(r17.xyz)))));
      r14.x = asuint((float)(saturate(dot(r5.yzw, asfloat(r14.xyz)))));
      r14.y = asuint((float)(asfloat(r11.y) * asfloat(r11.y)));
      r14.x = asuint((float)(asfloat(r14.x) * asfloat(r14.x)));
      r14.z = asuint((float)(asfloat(r11.y) * asfloat(r11.y) + -1.0));
      r14.x = asuint((float)(asfloat(r14.x) * asfloat(r14.z) + 1.0));
      r14.x = asuint((float)(asfloat(r14.x) * asfloat(r14.x)));
      r14.x = asuint((float)(3.14159274 * asfloat(r14.x)));
      r14.x = asuint((float)(asfloat(r14.y) / asfloat(r14.x)));
      r11.y = asuint((float)(asfloat(r11.y) * 0.5 + 0.5));
      r14.y = asuint((float)(asfloat(r10.w) * asfloat(r10.w)));
      r11.y = asuint((float)(asfloat(r11.y) * asfloat(r11.y)));
      r10.w = asuint((float)(-asfloat(r10.w) * asfloat(r10.w) + 1.0));
      r10.w = asuint((float)(asfloat(r11.y) * asfloat(r10.w)));
      r14.y = asuint((float)(max(1.00000005e-34, asfloat(r14.y))));
      r10.w = asuint((float)(asfloat(r10.w) / asfloat(r14.y)));
      r10.w = asuint((float)(1.0 + asfloat(r10.w)));
      r10.w = asuint((float)(sqrt(asfloat(r10.w))));
      r10.w = asuint((float)(1.0 + asfloat(r10.w)));
      r10.w = asuint((float)(2.0 / asfloat(r10.w)));
      r14.y = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
      r8.w = asuint((float)(-asfloat(r8.w) * asfloat(r8.w) + 1.0));
      r8.w = asuint((float)(asfloat(r11.y) * asfloat(r8.w)));
      r11.y = asuint((float)(max(1.00000005e-34, asfloat(r14.y))));
      r8.w = asuint((float)(asfloat(r8.w) / asfloat(r11.y)));
      r8.w = asuint((float)(1.0 + asfloat(r8.w)));
      r8.w = asuint((float)(sqrt(asfloat(r8.w))));
      r8.w = asuint((float)(1.0 + asfloat(r8.w)));
      r8.w = asuint((float)(2.0 / asfloat(r8.w)));
      r8.w = asuint((float)(asfloat(r10.w) * asfloat(r8.w)));
      r10.w = asuint((float)(dot(asfloat(r13.yzw), float3(0.333333343,0.333333343,0.333333343))));
      r10.w = asuint((float)(saturate(50.0 * asfloat(r10.w))));
      r1.z = asuint((float)(1.0 + -asfloat(r1.z)));
      r11.y = asuint((float)(asfloat(r1.z) * asfloat(r1.z)));
      r11.y = asuint((float)(asfloat(r11.y) * asfloat(r11.y)));
      r14.yzw = asuint((float3)(asfloat(r10.www) + -asfloat(r13.yzw)));
      r14.yzw = asuint((float3)(asfloat(r14.yzw) * asfloat(r11.yyy)));
      r13.yzw = asuint((float3)(asfloat(r14.yzw) * asfloat(r1.zzz) + asfloat(r13.yzw)));
      r1.z = asuint((float)(asfloat(r14.x) * asfloat(r8.w)));
      r13.yzw = asuint((float3)(asfloat(r1.zzz) * asfloat(r13.yzw)));
      r14.xyz = asuint((float3)(-asfloat(r15.xyz) * asfloat(r9.www)));
      r14.xyz = asuint((float3)(exp2(asfloat(r14.xyz))));
      r14.xyz = asuint((float3)(asfloat(r13.yzw) * asfloat(r14.xyz) + r19.xyz));
      r14.xyz = (uint3)(r7.www ? r13.yzw : r14.xyz);
      r14.w = asuint((float)(dot(asfloat(r14.xyz), float3(0.212639004,0.715168655,0.0721923187))));
      r15.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
    } else {
      if (r6.z != 0) {
        r17.xyz = asuint((float3)(float3(0.318309873,0.318309873,0.318309873) * asfloat(r11.xzw)));
        r17.w = asuint((float)(0.0572957806));
        r1.z = asuint((float)(1.0 + -r4.w));
        r16.xyzw = asuint((float4)(asfloat(r17.xyzw) * asfloat(r1.zzzz)));
      } else {
        r1.z = cmp(asint(r5.x) == 3) ? ~0u : 0u;
        if (r1.z != 0) {
          r13.yzw = asuint((float3)(asfloat(r9.xyz) * asfloat(r7.zzz) + SkyLightStruct.m_lightDirection.xyz));
          r1.z = asuint((float)(dot(asfloat(r13.yzw), asfloat(r13.yzw))));
          r1.z = asuint((float)(rsqrt(asfloat(r1.z))));
          r13.yzw = asuint((float3)(asfloat(r13.yzw) * asfloat(r1.zzz)));
          r1.z = asuint((float)(saturate(dot(asfloat(r13.yzw), asfloat(r10.xyz)))));
          r7.w = asuint((float)(0.0799999982 * r4.y));
          r1.z = asuint((float)(1.0 + -asfloat(r1.z)));
          r8.w = asuint((float)(asfloat(r1.z) * asfloat(r1.z)));
          r8.w = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
          r9.w = asuint((float)(-r4.y * 0.0799999982 + 1.0));
          r8.w = asuint((float)(asfloat(r9.w) * asfloat(r8.w)));
          r1.z = asuint((float)(asfloat(r8.w) * asfloat(r1.z) + asfloat(r7.w)));
          r7.w = asuint((float)(saturate(r4.x + r4.x)));
          r17.w = asuint((float)(asfloat(r7.w) * -asfloat(r1.z) + 1.0));
          r17.xyz = asuint((float3)(asfloat(r17.www) * asfloat(r11.xzw)));
          r16.xyzw = asuint((float4)(float4(0.318309873,0.318309873,0.318309873,0.0572957806) * asfloat(r17.xyzw)));
        } else {
          if (r6.y != 0) {
            r13.yzw = asuint((float3)(asfloat(r8.xyz) + -asfloat(r12.xzw)));
            r17.xyz = asuint((float3)(asfloat(r13.yzw) * float3(0.100000001,0.100000001,0.100000001) + asfloat(r12.xzw)));
            r1.z = asuint((float)(dot(asfloat(r17.xyz), asfloat(r17.xyz))));
            r1.z = asuint((float)(rsqrt(asfloat(r1.z))));
            r17.xyz = asuint((float3)(asfloat(r17.xyz) * asfloat(r1.zzz)));
            r13.yzw = asuint((float3)(asfloat(r13.yzw) * float3(0.300000012,0.300000012,0.300000012) + asfloat(r12.xzw)));
            r1.z = asuint((float)(dot(asfloat(r13.yzw), asfloat(r13.yzw))));
            r1.z = asuint((float)(rsqrt(asfloat(r1.z))));
            r13.yzw = asuint((float3)(asfloat(r13.yzw) * asfloat(r1.zzz)));
            r1.z = asuint((float)(dot(asfloat(r12.xzw), SkyLightStruct.m_lightDirection.xyz)));
            r7.w = asuint((float)(dot(asfloat(r17.xyz), SkyLightStruct.m_lightDirection.xyz)));
            r8.w = asuint((float)(dot(asfloat(r13.yzw), SkyLightStruct.m_lightDirection.xyz)));
            r17.z = asuint((float)(asfloat(r1.z) * 0.5 + 0.5));
            r17.w = asuint((float)(r4.z));
            r13.yz = asuint((float2)(asfloat(r17.zw) * float2(0.984375,0.984375) + float2(0.0078125,0.0078125)));
            r13.y = asuint((float)(Global__PreIntegratedSkinDiffuseTexture__TexObj__.SampleLevel(Global__PreIntegratedSkinDiffuseTexture__SampObj__, asfloat(r13.yz), 0.0).x));
            r17.y = asuint((float)(asfloat(r7.w) * 0.5 + 0.5));
            r17.yz = asuint((float2)(asfloat(r17.yw) * float2(0.984375,0.984375) + float2(0.0078125,0.0078125)));
            r13.z = asuint((float)(Global__PreIntegratedSkinDiffuseTexture__TexObj__.SampleLevel(Global__PreIntegratedSkinDiffuseTexture__SampObj__, asfloat(r17.yz), 0.0).y));
            r17.x = asuint((float)(asfloat(r8.w) * 0.5 + 0.5));
            r17.xy = asuint((float2)(asfloat(r17.xw) * float2(0.984375,0.984375) + float2(0.0078125,0.0078125)));
            r13.w = asuint((float)(Global__PreIntegratedSkinDiffuseTexture__TexObj__.SampleLevel(Global__PreIntegratedSkinDiffuseTexture__SampObj__, asfloat(r17.xy), 0.0).z));
            r17.xyz = asuint((float3)(asfloat(r13.yzw) * asfloat(r11.xzw)));
            r17.w = asuint((float)(0.0572957806));
            r16.xyzw = asuint((float4)(float4(0.318309873,0.318309873,0.318309873,1.0) * asfloat(r17.xyzw)));
          } else {
            r1.z = cmp(asint(r5.x) == 5) ? ~0u : 0u;
            r7.w = asuint((float)(dot(asfloat(r12.xzw), SkyLightStruct.m_lightDirection.xyz)));
            r7.w = asuint((float)(-asfloat(r7.w) * asfloat(r7.w) + 1.0));
            r7.w = asuint((float)(sqrt(asfloat(r7.w))));
            r17.xyz = asuint((float3)(float3(0.318309873,0.318309873,0.318309873) * asfloat(r11.xzw)));
            r17.w = asuint((float)(0.0572957806));
            r8.w = asuint((float)(1.0 + -r4.w));
            r17.xyzw = asuint((float4)(asfloat(r17.xyzw) * asfloat(r8.wwww)));
            r18.xyzw = asfloat(r17.xyzw) * asfloat(r7.wwww);
            r18.xyzw = float4(0.5,0.5,0.5,0.5) * r18.xyzw;
            r7.w = asuint((float)(1.0 + -asfloat(r12.y)));
            r18.xyzw = r18.xyzw * asfloat(r7.wwww);
            r16.xyzw = (uint4)(r1.zzzz ? asuint(r18.xyzw) : r17.xyzw);
          }
        }
      }
      if (r6.z != 0) {
        r1.z = asuint((float)(0.0799999982 * r4.y));
        r13.yzw = asuint((float3)(-r4.yyy * float3(0.0799999982,0.0799999982,0.0799999982) + asfloat(r11.xzw)));
        r13.yzw = asuint((float3)(r4.www * asfloat(r13.yzw) + asfloat(r1.zzz)));
        r1.z = asuint((float)(saturate(dot(r5.yzw, asfloat(r10.xyz)))));
        r17.xyz = asuint((float3)(asfloat(r9.xyz) * asfloat(r7.zzz) + SkyLightStruct.m_lightDirection.xyz));
        r7.w = asuint((float)(dot(asfloat(r17.xyz), asfloat(r17.xyz))));
        r7.w = asuint((float)(rsqrt(asfloat(r7.w))));
        r17.xyz = asuint((float3)(asfloat(r17.xyz) * asfloat(r7.www)));
        r7.w = asuint((float)(dot(asfloat(r17.xyz), SkyLightStruct.m_lightDirection.xyz)));
        r8.w = asuint((float)(saturate(dot(r5.yzw, asfloat(r17.xyz)))));
        r9.w = asuint((float)(r4.x * r4.x));
        r8.w = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
        r10.w = asuint((float)(r4.x * r4.x + -1.0));
        r8.w = asuint((float)(asfloat(r8.w) * asfloat(r10.w) + 1.0));
        r8.w = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
        r8.w = asuint((float)(3.14159274 * asfloat(r8.w)));
        r8.w = asuint((float)(asfloat(r9.w) / asfloat(r8.w)));
        r9.w = asuint((float)(r4.x * 0.5 + 0.5));
        r10.w = asuint((float)(asfloat(r1.w) * asfloat(r1.w)));
        r9.w = asuint((float)(asfloat(r9.w) * asfloat(r9.w)));
        r11.y = asuint((float)(-asfloat(r1.w) * asfloat(r1.w) + 1.0));
        r11.y = asuint((float)(asfloat(r11.y) * asfloat(r9.w)));
        r10.w = asuint((float)(max(1.00000005e-34, asfloat(r10.w))));
        r10.w = asuint((float)(asfloat(r11.y) / asfloat(r10.w)));
        r10.w = asuint((float)(1.0 + asfloat(r10.w)));
        r10.w = asuint((float)(sqrt(asfloat(r10.w))));
        r10.w = asuint((float)(1.0 + asfloat(r10.w)));
        r10.w = asuint((float)(2.0 / asfloat(r10.w)));
        r11.y = asuint((float)(asfloat(r1.z) * asfloat(r1.z)));
        r1.z = asuint((float)(-asfloat(r1.z) * asfloat(r1.z) + 1.0));
        r1.z = asuint((float)(asfloat(r9.w) * asfloat(r1.z)));
        r9.w = asuint((float)(max(1.00000005e-34, asfloat(r11.y))));
        r1.z = asuint((float)(asfloat(r1.z) / asfloat(r9.w)));
        r1.z = asuint((float)(1.0 + asfloat(r1.z)));
        r1.z = asuint((float)(sqrt(asfloat(r1.z))));
        r1.z = asuint((float)(1.0 + asfloat(r1.z)));
        r1.z = asuint((float)(2.0 / asfloat(r1.z)));
        r1.z = asuint((float)(asfloat(r10.w) * asfloat(r1.z)));
        r9.w = asuint((float)(dot(asfloat(r13.yzw), float3(0.333333343,0.333333343,0.333333343))));
        r9.w = asuint((float)(saturate(50.0 * asfloat(r9.w))));
        r7.w = asuint((float)(1.0 + -asfloat(r7.w)));
        r10.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
        r10.w = asuint((float)(asfloat(r10.w) * asfloat(r10.w)));
        r17.xyz = asuint((float3)(asfloat(r9.www) + -asfloat(r13.yzw)));
        r17.xyz = asuint((float3)(asfloat(r17.xyz) * asfloat(r10.www)));
        r13.yzw = asuint((float3)(asfloat(r17.xyz) * asfloat(r7.www) + asfloat(r13.yzw)));
        r1.z = asuint((float)(asfloat(r8.w) * asfloat(r1.z)));
        r14.xyz = asuint((float3)(asfloat(r1.zzz) * asfloat(r13.yzw)));
        r14.w = asuint((float)(dot(asfloat(r14.xyz), float3(0.212639004,0.715168655,0.0721923187))));
      } else {
        r1.z = cmp(asint(r5.x) == 3) ? ~0u : 0u;
        if (r1.z != 0) {
          r13.yzw = asuint((float3)(asfloat(r9.xyz) * asfloat(r7.zzz) + SkyLightStruct.m_lightDirection.xyz));
          r1.z = asuint((float)(dot(asfloat(r13.yzw), asfloat(r13.yzw))));
          r1.z = asuint((float)(rsqrt(asfloat(r1.z))));
          r13.yzw = asuint((float3)(asfloat(r13.yzw) * asfloat(r1.zzz)));
          r1.z = asuint((float)(saturate(dot(asfloat(r13.yzw), asfloat(r10.xyz)))));
          r7.w = asuint((float)(0.0799999982 * r4.y));
          r1.z = asuint((float)(1.0 + -asfloat(r1.z)));
          r8.w = asuint((float)(asfloat(r1.z) * asfloat(r1.z)));
          r8.w = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
          r9.w = asuint((float)(-r4.y * 0.0799999982 + 1.0));
          r8.w = asuint((float)(asfloat(r9.w) * asfloat(r8.w)));
          r1.z = asuint((float)(asfloat(r8.w) * asfloat(r1.z) + asfloat(r7.w)));
          r7.w = asuint((float)(saturate(dot(r5.yzw, asfloat(r13.yzw)))));
          r8.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
          r13.yz = asuint((float2)(-asfloat(r7.ww) * asfloat(r7.ww) + float2(1.00000095,1.0)));
          r8.w = asuint((float)(asfloat(r8.w) / asfloat(r13.y)));
          r9.w = asuint((float)(asfloat(r13.z) * asfloat(r13.z)));
          r10.w = asuint((float)(r4.x * r4.x));
          r13.yz = asuint((float2)(r4.xx * r4.xx + float2(9.99999997e-07,1.99999999e-06)));
          r11.y = asuint((float)(asfloat(r13.y) * 4.0 + 1.0));
          r11.y = asuint((float)(3.14159274 * asfloat(r11.y)));
          r11.y = asuint((float)(1.0 / asfloat(r11.y)));
          r8.w = asuint((float)(-asfloat(r8.w) / asfloat(r13.z)));
          r8.w = asuint((float)(1.44269502 * asfloat(r8.w)));
          r8.w = asuint((float)(exp2(asfloat(r8.w))));
          r8.w = asuint((float)(4.0 * asfloat(r8.w)));
          r8.w = asuint((float)(asfloat(r8.w) / asfloat(r9.w)));
          r8.w = asuint((float)(1.0 + asfloat(r8.w)));
          r8.w = asuint((float)(asfloat(r11.y) * asfloat(r8.w)));
          r9.w = asuint((float)(saturate(dot(r5.yzw, asfloat(r10.xyz)))));
          r11.y = asuint((float)(asfloat(r9.w) + asfloat(r1.w)));
          r9.w = asuint((float)(-asfloat(r1.w) * asfloat(r9.w) + asfloat(r11.y)));
          r9.w = asuint((float)(4.0 * asfloat(r9.w)));
          r9.w = asuint((float)(1.0 / asfloat(r9.w)));
          r9.w = asuint((float)(saturate(asfloat(r9.w))));
          r10.w = asuint((float)(2.0 / asfloat(r10.w)));
          r10.w = asuint((float)(-2.0 + asfloat(r10.w)));
          r10.w = asuint((float)(max(1.00000003e-22, asfloat(r10.w))));
          r7.w = asuint((float)(log2(asfloat(r7.w))));
          r7.w = asuint((float)(asfloat(r10.w) * asfloat(r7.w)));
          r7.w = asuint((float)(exp2(asfloat(r7.w))));
          r10.w = asuint((float)(8.0 + asfloat(r10.w)));
          r7.w = asuint((float)(asfloat(r10.w) * asfloat(r7.w)));
          r7.w = asuint((float)(0.0397887342 * asfloat(r7.w)));
          r7.w = asuint((float)(min(1.0, asfloat(r7.w))));
          r10.w = asuint((float)(saturate(r4.x + r4.x)));
          r8.w = asuint((float)(asfloat(r8.w) * asfloat(r9.w) + -asfloat(r7.w)));
          r7.w = asuint((float)(asfloat(r10.w) * asfloat(r8.w) + asfloat(r7.w)));
          r17.xyz = asuint((float3)(asfloat(r7.www) * asfloat(r1.zzz)));
          r17.w = asuint((float)(dot(asfloat(r17.zzz), float3(0.212639004,0.715168655,0.0721923187))));
          r18.xyz = asfloat(r12.xzw);
          r18.w = 1.0;
          r14.xyzw = asuint((float4)(r18.xyzw * asfloat(r17.xyzw)));
        } else {
          if (r6.y != 0) {
            r13.yz = asuint((float2)(float2(0.0799999982,0.400000006) * r4.yx));
            r17.xyz = asuint((float3)(-r4.yyy * float3(0.0799999982,0.0799999982,0.0799999982) + asfloat(r11.xzw)));
            r17.xyz = asuint((float3)(r4.www * asfloat(r17.xyz) + asfloat(r13.yyy)));
            r1.z = asuint((float)(saturate(dot(r5.yzw, asfloat(r10.xyz)))));
            r18.xyz = asfloat(r9.xyz) * asfloat(r7.zzz) + SkyLightStruct.m_lightDirection.xyz;
            r7.w = asuint((float)(dot(r18.xyz, r18.xyz)));
            r7.w = asuint((float)(rsqrt(asfloat(r7.w))));
            r18.xyz = r18.xyz * asfloat(r7.www);
            r7.w = asuint((float)(dot(r18.xyz, SkyLightStruct.m_lightDirection.xyz)));
            r8.w = asuint((float)(saturate(dot(r5.yzw, r18.xyz))));
            r9.w = asuint((float)(r4.x * r4.x));
            r8.w = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
            r10.w = asuint((float)(r4.x * r4.x + -1.0));
            r10.w = asuint((float)(asfloat(r8.w) * asfloat(r10.w) + 1.0));
            r10.w = asuint((float)(asfloat(r10.w) * asfloat(r10.w)));
            r10.w = asuint((float)(3.14159274 * asfloat(r10.w)));
            r9.w = asuint((float)(asfloat(r9.w) / asfloat(r10.w)));
            r13.yw = asuint((float2)(r4.xx * float2(0.5,0.200000003) + float2(0.5,0.5)));
            r10.w = asuint((float)(asfloat(r1.w) * asfloat(r1.w)));
            r13.yw = asuint((float2)(asfloat(r13.yw) * asfloat(r13.yw)));
            r11.y = asuint((float)(-asfloat(r1.w) * asfloat(r1.w) + 1.0));
            r18.xy = asfloat(r13.yw) * asfloat(r11.yy);
            r10.w = asuint((float)(max(1.00000005e-34, asfloat(r10.w))));
            r18.xy = r18.xy / asfloat(r10.ww);
            r18.xy = float2(1.0,1.0) + r18.xy;
            r18.xy = sqrt(r18.xy);
            r18.xy = float2(1.0,1.0) + r18.xy;
            r18.xy = float2(2.0,2.0) / r18.xy;
            r10.w = asuint((float)(asfloat(r1.z) * asfloat(r1.z)));
            r1.z = asuint((float)(-asfloat(r1.z) * asfloat(r1.z) + 1.0));
            r13.yw = asuint((float2)(asfloat(r13.yw) * asfloat(r1.zz)));
            r1.z = asuint((float)(max(1.00000005e-34, asfloat(r10.w))));
            r13.yw = asuint((float2)(asfloat(r13.yw) / asfloat(r1.zz)));
            r13.yw = asuint((float2)(float2(1.0,1.0) + asfloat(r13.yw)));
            r13.yw = asuint((float2)(sqrt(asfloat(r13.yw))));
            r13.yw = asuint((float2)(float2(1.0,1.0) + asfloat(r13.yw)));
            r13.yw = asuint((float2)(float2(2.0,2.0) / asfloat(r13.yw)));
            r13.yw = asuint((float2)(r18.xy * asfloat(r13.yw)));
            r1.z = asuint((float)(dot(asfloat(r17.xyz), float3(0.333333343,0.333333343,0.333333343))));
            r1.z = asuint((float)(saturate(50.0 * asfloat(r1.z))));
            r7.w = asuint((float)(1.0 + -asfloat(r7.w)));
            r10.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
            r10.w = asuint((float)(asfloat(r10.w) * asfloat(r10.w)));
            r18.xyz = asfloat(r1.zzz) + -asfloat(r17.xyz);
            r18.xyz = r18.xyz * asfloat(r10.www);
            r17.xyz = asuint((float3)(r18.xyz * asfloat(r7.www) + asfloat(r17.xyz)));
            r1.z = asuint((float)(asfloat(r13.y) * asfloat(r9.w)));
            r18.xyz = asfloat(r1.zzz) * asfloat(r17.xyz);
            r18.w = dot(r18.xyz, float3(0.212639004,0.715168655,0.0721923187));
            r1.z = asuint((float)(asfloat(r13.z) * asfloat(r13.z)));
            r7.w = asuint((float)(asfloat(r13.z) * asfloat(r13.z) + -1.0));
            r7.w = asuint((float)(asfloat(r8.w) * asfloat(r7.w) + 1.0));
            r7.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
            r7.w = asuint((float)(3.14159274 * asfloat(r7.w)));
            r1.z = asuint((float)(asfloat(r1.z) / asfloat(r7.w)));
            r1.z = asuint((float)(asfloat(r1.z) * asfloat(r13.w)));
            r17.xyz = asuint((float3)(asfloat(r1.zzz) * asfloat(r17.xyz)));
            r17.w = asuint((float)(dot(asfloat(r17.xyz), float3(0.212639004,0.715168655,0.0721923187))));
            r17.xyzw = asuint((float4)(float4(0.150000006,0.150000006,0.150000006,0.150000006) * asfloat(r17.xyzw)));
            r14.xyzw = asuint((float4)(r18.xyzw * float4(0.850000024,0.850000024,0.850000024,0.850000024) + asfloat(r17.xyzw)));
          } else {
            r1.z = cmp(asint(r5.x) == 5) ? ~0u : 0u;
            r7.w = asuint((float)(saturate(dot(asfloat(r11.xzw), float3(0.212639004,0.715168655,0.0721923187)))));
            r7.w = asuint((float)(asfloat(r7.w) * 1.66666663 + 1.33333337));
            r13.yzw = asuint((float3)(asfloat(r12.xzw) * r4.xxx));
            r13.yzw = asuint((float3)(asfloat(r13.yzw) * float3(0.25,0.25,0.25) + r5.yzw));
            r7.w = asuint((float)(1.0 / asfloat(r7.w)));
            r8.w = asuint((float)(dot(-SkyLightStruct.m_lightDirection.xyz, asfloat(r13.yzw))));
            r9.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
            r10.w = asuint((float)(-asfloat(r8.w) * asfloat(r8.w) + 1.0));
            r10.w = asuint((float)(-asfloat(r9.w) * asfloat(r10.w) + 1.0));
            r11.y = asuint((float)(sqrt(asfloat(r10.w))));
            r8.w = asuint((float)(asfloat(r7.w) * asfloat(r8.w) + -asfloat(r11.y)));
            r17.xyz = asuint((float3)(asfloat(r8.www) * asfloat(r13.yzw)));
            r17.xyz = asuint((float3)(asfloat(r7.www) * SkyLightStruct.m_lightDirection.xyz + asfloat(r17.xyz)));
            r8.w = cmp(0.0 < asfloat(r10.w)) ? ~0u : 0u;
            r8.w = asuint((float)(r8.w ? 1.0 : 0.0));
            r18.xyz = asfloat(r17.xyz) * asfloat(r8.www);
            r10.w = asuint((float)(dot(-asfloat(r10.xyz), asfloat(r13.yzw))));
            r11.y = asuint((float)(-asfloat(r10.w) * asfloat(r10.w) + 1.0));
            r9.w = asuint((float)(-asfloat(r9.w) * asfloat(r11.y) + 1.0));
            r11.y = asuint((float)(sqrt(asfloat(r9.w))));
            r10.w = asuint((float)(asfloat(r7.w) * asfloat(r10.w) + -asfloat(r11.y)));
            r13.yzw = asuint((float3)(asfloat(r10.www) * asfloat(r13.yzw)));
            r13.yzw = asuint((float3)(asfloat(r7.www) * asfloat(r10.xyz) + asfloat(r13.yzw)));
            r7.w = cmp(0.0 < asfloat(r9.w)) ? ~0u : 0u;
            r7.w = asuint((float)(r7.w ? 1.0 : 0.0));
            r13.yzw = asuint((float3)(asfloat(r13.yzw) * asfloat(r7.www)));
            r9.xyz = asuint((float3)(asfloat(r9.xyz) * asfloat(r7.zzz) + SkyLightStruct.m_lightDirection.xyz));
            r7.z = asuint((float)(dot(asfloat(r9.xyz), asfloat(r9.xyz))));
            r7.z = asuint((float)(rsqrt(asfloat(r7.z))));
            r9.xyz = asuint((float3)(asfloat(r9.xyz) * asfloat(r7.zzz)));
            r7.z = asuint((float)(saturate(dot(r5.yzw, asfloat(r10.xyz)))));
            r7.w = asuint((float)(saturate(dot(r5.yzw, asfloat(r9.xyz)))));
            r9.w = asuint((float)(dot(asfloat(r9.xyz), SkyLightStruct.m_lightDirection.xyz)));
            r10.w = asuint((float)(saturate(asfloat(r9.w))));
            r11.y = asuint((float)(dot(asfloat(r9.xyz), asfloat(r12.xzw))));
            r19.xyz = asfloat(r12.wxz) * r5.zwy;
            r19.xyz = asfloat(r12.zwx) * r5.wyz + -r19.xyz;
            r17.w = asuint((float)(dot(r19.xyz, r19.xyz)));
            r17.w = asuint((float)(rsqrt(asfloat(r17.w))));
            r19.xyz = r19.xyz * asfloat(r17.www);
            r9.x = asuint((float)(dot(asfloat(r9.xyz), r19.xyz)));
            r9.yz = asuint((float2)(float2(0.0799999982,3.14159274) * r4.yx));
            r20.xyz = -r4.yyy * float3(0.0799999982,0.0799999982,0.0799999982) + asfloat(r11.xzw);
            r20.xyz = r4.www * r20.xyz + asfloat(r9.yyy);
            r9.y = asuint((float)(dot(r20.xyz, float3(0.333333343,0.333333343,0.333333343))));
            r9.y = asuint((float)(saturate(50.0 * asfloat(r9.y))));
            r10.w = asuint((float)(1.0 + -asfloat(r10.w)));
            r17.w = asuint((float)(asfloat(r10.w) * asfloat(r10.w)));
            r17.w = asuint((float)(asfloat(r17.w) * asfloat(r17.w)));
            r21.xyz = asfloat(r9.yyy) + -r20.xyz;
            r22.xyz = r21.xyz * asfloat(r17.www);
            r22.xyz = r22.xyz * asfloat(r10.www) + r20.xyz;
            r9.y = asuint((float)(r4.x * r4.x));
            r10.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
            r11.y = asuint((float)(asfloat(r11.y) * asfloat(r11.y)));
            r11.y = asuint((float)(asfloat(r11.y) / asfloat(r9.y)));
            r9.x = asuint((float)(asfloat(r9.x) * asfloat(r9.x) + asfloat(r11.y)));
            r7.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w) + asfloat(r9.x)));
            r7.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
            r7.w = asuint((float)(asfloat(r7.w) * asfloat(r9.z)));
            r7.w = asuint((float)(1.0 / asfloat(r7.w)));
            r9.x = asuint((float)(asfloat(r1.w) * asfloat(r1.w)));
            r11.y = asuint((float)(-asfloat(r1.w) * asfloat(r1.w) + 1.0));
            r17.w = asuint((float)(asfloat(r11.y) * asfloat(r9.y)));
            r9.x = asuint((float)(max(1.00000005e-34, asfloat(r9.x))));
            r17.w = asuint((float)(asfloat(r17.w) / asfloat(r9.x)));
            r17.w = asuint((float)(1.0 + asfloat(r17.w)));
            r17.w = asuint((float)(sqrt(asfloat(r17.w))));
            r17.w = asuint((float)(1.0 + asfloat(r17.w)));
            r17.w = asuint((float)(2.0 / asfloat(r17.w)));
            r18.w = asfloat(r7.z) * asfloat(r7.z);
            r7.z = asuint((float)(-asfloat(r7.z) * asfloat(r7.z) + 1.0));
            r19.w = asfloat(r9.y) * asfloat(r7.z);
            r18.w = max(1.00000005e-34, r18.w);
            r19.w = r19.w / r18.w;
            r19.w = 1.0 + r19.w;
            r19.w = sqrt(r19.w);
            r19.w = 1.0 + r19.w;
            r19.w = 2.0 / r19.w;
            r17.w = asuint((float)(r19.w * asfloat(r17.w)));
            r7.w = asuint((float)(asfloat(r17.w) * asfloat(r7.w)));
            r22.xyz = saturate(asfloat(r7.www) * r22.xyz);
            r22.xyz = r22.xyz * r4.zzz;
            r23.xyz = float3(0.25,0.25,0.25) * r22.xyz;
            r17.xyz = asuint((float3)(-asfloat(r17.xyz) * asfloat(r8.www) + -asfloat(r13.yzw)));
            r7.w = asuint((float)(dot(asfloat(r17.xyz), asfloat(r17.xyz))));
            r7.w = asuint((float)(rsqrt(asfloat(r7.w))));
            r17.xyz = asuint((float3)(asfloat(r17.xyz) * asfloat(r7.www)));
            r7.w = asuint((float)(saturate(dot(r5.yzw, -r18.xyz))));
            r8.w = asuint((float)(saturate(dot(r5.yzw, -asfloat(r13.yzw)))));
            r13.y = asuint((float)(saturate(dot(r5.yzw, asfloat(r17.xyz)))));
            r13.z = asuint((float)(saturate(dot(asfloat(r17.xyz), -r18.xyz))));
            r13.w = asuint((float)(dot(asfloat(r17.xyz), asfloat(r12.xzw))));
            r17.x = asuint((float)(dot(asfloat(r17.xyz), r19.xyz)));
            r13.z = asuint((float)(1.0 + -asfloat(r13.z)));
            r17.y = asuint((float)(asfloat(r13.z) * asfloat(r13.z)));
            r17.y = asuint((float)(asfloat(r17.y) * asfloat(r17.y)));
            r17.yzw = asuint((float3)(r21.xyz * asfloat(r17.yyy)));
            r17.yzw = asuint((float3)(asfloat(r17.yzw) * asfloat(r13.zzz) + r20.xyz));
            r13.z = asuint((float)(asfloat(r13.w) * asfloat(r13.w)));
            r13.z = asuint((float)(asfloat(r13.z) / asfloat(r9.y)));
            r13.z = asuint((float)(asfloat(r17.x) * asfloat(r17.x) + asfloat(r13.z)));
            r13.y = asuint((float)(asfloat(r13.y) * asfloat(r13.y) + asfloat(r13.z)));
            r13.y = asuint((float)(asfloat(r13.y) * asfloat(r13.y)));
            r9.z = asuint((float)(asfloat(r13.y) * asfloat(r9.z)));
            r9.z = asuint((float)(1.0 / asfloat(r9.z)));
            r13.y = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
            r7.w = asuint((float)(-asfloat(r7.w) * asfloat(r7.w) + 1.0));
            r7.w = asuint((float)(asfloat(r9.y) * asfloat(r7.w)));
            r13.y = asuint((float)(max(1.00000005e-34, asfloat(r13.y))));
            r7.w = asuint((float)(asfloat(r7.w) / asfloat(r13.y)));
            r7.w = asuint((float)(1.0 + asfloat(r7.w)));
            r7.w = asuint((float)(sqrt(asfloat(r7.w))));
            r7.w = asuint((float)(1.0 + asfloat(r7.w)));
            r7.w = asuint((float)(2.0 / asfloat(r7.w)));
            r13.y = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
            r8.w = asuint((float)(-asfloat(r8.w) * asfloat(r8.w) + 1.0));
            r8.w = asuint((float)(asfloat(r9.y) * asfloat(r8.w)));
            r13.y = asuint((float)(max(1.00000005e-34, asfloat(r13.y))));
            r8.w = asuint((float)(asfloat(r8.w) / asfloat(r13.y)));
            r8.w = asuint((float)(1.0 + asfloat(r8.w)));
            r8.w = asuint((float)(sqrt(asfloat(r8.w))));
            r8.w = asuint((float)(1.0 + asfloat(r8.w)));
            r8.w = asuint((float)(2.0 / asfloat(r8.w)));
            r7.w = asuint((float)(asfloat(r8.w) * asfloat(r7.w)));
            r7.w = asuint((float)(asfloat(r9.z) * asfloat(r7.w)));
            r13.yzw = asuint((float3)(saturate(asfloat(r7.www) * asfloat(r17.yzw))));
            r17.xyz = asuint((float3)(sqrt(asfloat(r11.xzw))));
            r13.yzw = asuint((float3)(-r22.xyz * float3(0.25,0.25,0.25) + asfloat(r13.yzw)));
            r17.xyz = asuint((float3)(asfloat(r17.xyz) * asfloat(r13.yzw) + r23.xyz));
            r17.w = asuint((float)(dot(asfloat(r17.xyz), float3(0.212639004,0.715168655,0.0721923187))));
            r7.w = asuint((float)(r4.x * r4.x + -1.0));
            r7.w = asuint((float)(asfloat(r10.w) * asfloat(r7.w) + 1.0));
            r7.w = asuint((float)(asfloat(r7.w) * asfloat(r7.w)));
            r7.w = asuint((float)(3.14159274 * asfloat(r7.w)));
            r7.w = asuint((float)(asfloat(r9.y) / asfloat(r7.w)));
            r8.w = asuint((float)(r4.x * 0.5 + 0.5));
            r8.w = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
            r9.y = asuint((float)(asfloat(r8.w) * asfloat(r11.y)));
            r9.x = asuint((float)(asfloat(r9.y) / asfloat(r9.x)));
            r9.x = asuint((float)(1.0 + asfloat(r9.x)));
            r9.x = asuint((float)(sqrt(asfloat(r9.x))));
            r9.x = asuint((float)(1.0 + asfloat(r9.x)));
            r9.x = asuint((float)(2.0 / asfloat(r9.x)));
            r7.z = asuint((float)(asfloat(r8.w) * asfloat(r7.z)));
            r7.z = asuint((float)(asfloat(r7.z) / r18.w));
            r7.z = asuint((float)(1.0 + asfloat(r7.z)));
            r7.z = asuint((float)(sqrt(asfloat(r7.z))));
            r7.z = asuint((float)(1.0 + asfloat(r7.z)));
            r7.z = asuint((float)(2.0 / asfloat(r7.z)));
            r7.z = asuint((float)(asfloat(r9.x) * asfloat(r7.z)));
            r8.w = asuint((float)(1.0 + -asfloat(r9.w)));
            r9.x = asuint((float)(asfloat(r8.w) * asfloat(r8.w)));
            r9.x = asuint((float)(asfloat(r9.x) * asfloat(r9.x)));
            r9.xyz = asuint((float3)(r21.xyz * asfloat(r9.xxx)));
            r9.xyz = asuint((float3)(asfloat(r9.xyz) * asfloat(r8.www) + r20.xyz));
            r7.z = asuint((float)(asfloat(r7.w) * asfloat(r7.z)));
            r9.xyz = asuint((float3)(asfloat(r7.zzz) * asfloat(r9.xyz)));
            r9.w = asuint((float)(dot(asfloat(r9.xyz), float3(0.212639004,0.715168655,0.0721923187))));
            r14.xyzw = (uint4)(r1.zzzz ? r17.xyzw : r9.xyzw);
          }
        }
      }
      if (r6.z != 0) {
        r15.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
      } else {
        r1.z = cmp(asint(r5.x) == 3) ? ~0u : 0u;
        if (r1.z != 0) {
          r15.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
        } else {
          if (r6.y != 0) {
            r15.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
          } else {
            r1.z = asuint((float)(dot(asfloat(r12.xzw), SkyLightStruct.m_lightDirection.xyz)));
            r1.z = asuint((float)(-asfloat(r1.z) * asfloat(r1.z) + 1.0));
            r1.z = asuint((float)(sqrt(asfloat(r1.z))));
            r6.z = asuint((float)(-1.5 * asfloat(r12.y)));
            r7.z = asuint((float)(dot(asfloat(r8.xyz), SkyLightStruct.m_lightDirection.xyz)));
            r7.w = asuint((float)(-asfloat(r12.y) * -1.5 + asfloat(r7.z)));
            r6.z = asuint((float)(1.0 / -asfloat(r6.z)));
            r6.z = asuint((float)(saturate(asfloat(r7.w) * asfloat(r6.z))));
            r7.w = asuint((float)(asfloat(r6.z) * -2.0 + 3.0));
            r6.z = asuint((float)(asfloat(r6.z) * asfloat(r6.z)));
            r6.z = asuint((float)(asfloat(r7.w) * asfloat(r6.z)));
            r9.xyz = asuint((float3)(float3(0.318309873,0.318309873,0.318309873) * asfloat(r11.xzw)));
            r9.w = asuint((float)(0.0572957806));
            r7.w = asuint((float)(1.0 + -r4.w));
            r9.xyzw = asuint((float4)(asfloat(r9.xyzw) * asfloat(r7.wwww)));
            r9.xyzw = asuint((float4)(asfloat(r9.xyzw) * asfloat(r6.zzzz)));
            r9.xyzw = asuint((float4)(asfloat(r9.xyzw) * asfloat(r1.zzzz)));
            r9.xyzw = asuint((float4)(asfloat(r9.xyzw) * asfloat(r12.yyyy)));
            r9.xyzw = asuint((float4)(float4(0.25,0.25,0.25,0.25) * asfloat(r9.xyzw)));
            r13.yz = cmp(asint(r5.xx) == int2(5,8)) ? ~0u : 0u;
            r1.z = asuint((float)(max(9.99999997e-07, abs(asfloat(r7.z)))));
            r1.z = asuint((float)(rcp(asfloat(r1.z))));
            r1.z = asuint((float)(asfloat(r7.z) * asfloat(r1.z)));
            r6.z = asuint((float)(dot(asfloat(r8.xyz), asfloat(r10.xyz))));
            r7.z = asuint((float)(max(9.99999997e-07, abs(asfloat(r6.z)))));
            r7.z = asuint((float)(rcp(asfloat(r7.z))));
            r6.z = asuint((float)(asfloat(r7.z) * asfloat(r6.z)));
            r1.z = cmp(asfloat(r1.z) == asfloat(r6.z)) ? ~0u : 0u;
            r8.w = (uint)(r1.z ? asuint(0) : asuint(1065353216));
            r17.xyz = asuint((float3)(asfloat(r12.xzw) * asfloat(r7.www)));
            r8.xyz = asuint((float3)(asfloat(r17.xyz) * asfloat(r8.www)));
            r8.xyzw = asuint((float4)(float4(0.318309873,0.318309873,0.318309873,0.180000007) * asfloat(r8.xyzw)));
            r17.xyz = asuint((float3)(asfloat(r12.xxx) * asfloat(r11.xzw)));
            r17.w = asuint(r12.x);
            r17.xyzw = asuint((float4)(float4(0.0795774683,0.0795774683,0.0795774683,0.0143239452) * asfloat(r17.xyzw)));
            r8.xyzw = (uint4)(r13.zzzz ? r8.xyzw : r17.xyzw);
            r15.xyzw = (uint4)(r13.yyyy ? r9.xyzw : r8.xyzw);
          }
        }
      }
    }
    r1.z = (uint)(r6.y ? asuint(1065353216) : r7.x);
    r6.z = asuint((float)(dot(asfloat(r15.xyz), float3(0.212639004,0.715168655,0.0721923187))));
    r7.x = asuint((float)(asfloat(r12.x) * asfloat(r1.x)));
    r6.z = asuint((float)(asfloat(r6.z) + -asfloat(r1.z)));
    r6.z = asuint((float)(asfloat(r7.x) * asfloat(r6.z) + asfloat(r1.z)));
    r1.z = (uint)(asuint(r5.x) ? r1.z : r6.z);
    r8.xyzw = asuint((float4)(asfloat(r14.xyzw) * asfloat(r1.wwww)));
    r8.xyzw = asuint((float4)(asfloat(r16.xyzw) * asfloat(r1.zzzz) + asfloat(r8.xyzw)));
    r8.xyzw = asuint((float4)(asfloat(r8.xyzw) + asfloat(r15.xyzw)));
    r8.xyzw = asuint((float4)(asfloat(r8.xyzw) * asfloat(r1.xxxx)));
    r3.xyz = asuint((float3)(SkyLightStruct.m_lightIrradiance.xyz));
    r3.xyzw = asuint((float4)(asfloat(r8.xyzw) * asfloat(r3.xyzw)));
  } else {
    r3.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
  }
  r2.w = asuint((float)(dot(asfloat(r2.xyz), float3(0.212639004,0.715168655,0.0721923187))));
  if (r6.y != 0) {
    r2.xyz = asuint((float3)(asfloat(r11.xzw) * asfloat(r2.xyz)));
    r8.xyzw = asuint((float4)(float4(0.318309873,0.318309873,0.318309873,0.0572957806) * asfloat(r2.xyzw)));
  } else {
    if (r6.x != 0) {
      r1.xz = asuint((float2)(saturate(asfloat(r12.xy))));
      r1.w = asuint((float)(saturate(r4.w)));
      r7.xzw = asuint((float3)(log2(asfloat(r11.xzw))));
      r9.xyz = asuint((float3)(asfloat(r7.xzw) * asfloat(r1.zzz)));
      r9.xyz = asuint((float3)(float3(-12.7799997,-12.7799997,-12.7799997) * asfloat(r9.xyz)));
      r7.xzw = asuint((float3)(asfloat(r7.xzw) * float3(-0.0199999996,-0.0199999996,-0.0199999996) + asfloat(r9.xyz)));
      r1.z = cmp(asfloat(r1.x) == 0.0) ? ~0u : 0u;
      r1.w = asuint((float)(1.0 + -asfloat(r1.w)));
      r9.xyz = asuint((float3)(asfloat(r11.xzw) * asfloat(r1.www)));
      r9.xyz = asuint((float3)(float3(0.318309873,0.318309873,0.318309873) * asfloat(r9.xyz)));
      r7.xzw = asuint((float3)(asfloat(r7.xzw) * -asfloat(r1.xxx)));
      r7.xzw = asuint((float3)(exp2(asfloat(r7.xzw))));
      r7.xzw = asuint((float3)(asfloat(r7.xzw) * asfloat(r9.xyz)));
      r7.xzw = asuint((float3)(float3(0.444444448,0.444444448,0.444444448) * asfloat(r7.xzw)));
      r9.xyz = (uint3)(r1.zzz ? r9.xyz : r7.xzw);
      r9.w = asuint((float)(0.180000007));
    } else {
      r1.x = cmp(asint(r5.x) == 2) ? ~0u : 0u;
      if (r1.x != 0) {
        r14.xyz = asuint((float3)(float3(0.318309873,0.318309873,0.318309873) * asfloat(r11.xzw)));
        r14.w = asuint((float)(0.0572957806));
        r1.x = asuint((float)(1.0 + -r4.w));
        r9.xyzw = asuint((float4)(asfloat(r14.xyzw) * asfloat(r1.xxxx)));
      } else {
        r1.x = cmp(asint(r5.x) == 3) ? ~0u : 0u;
        if (r1.x != 0) {
          r1.x = asuint((float)(dot(asfloat(r10.xyz), asfloat(r10.xyz))));
          r1.x = asuint((float)(min(1.0, asfloat(r1.x))));
          r1.z = asuint((float)(0.0799999982 * r4.y));
          r1.x = asuint((float)(1.0 + -asfloat(r1.x)));
          r1.w = asuint((float)(asfloat(r1.x) * asfloat(r1.x)));
          r1.w = asuint((float)(asfloat(r1.w) * asfloat(r1.w)));
          r6.y = asuint((float)(-r4.y * 0.0799999982 + 1.0));
          r1.w = asuint((float)(asfloat(r6.y) * asfloat(r1.w)));
          r1.x = asuint((float)(asfloat(r1.w) * asfloat(r1.x) + asfloat(r1.z)));
          r1.z = asuint((float)(saturate(r4.x + r4.x)));
          r14.w = asuint((float)(asfloat(r1.z) * -asfloat(r1.x) + 1.0));
          r14.xyz = asuint((float3)(asfloat(r14.www) * asfloat(r11.xzw)));
          r9.xyzw = asuint((float4)(float4(0.318309873,0.318309873,0.318309873,0.0572957806) * asfloat(r14.xyzw)));
        } else {
          r14.xyz = asuint((float3)(float3(0.318309873,0.318309873,0.318309873) * asfloat(r11.xzw)));
          r14.w = asuint((float)(0.0572957806));
          r15.w = asuint((float)(1.0 + -r4.w));
          r14.xyzw = asuint((float4)(asfloat(r15.wwww) * asfloat(r14.xyzw)));
          r15.xyz = asuint(r14.xyz);
          r16.xyzw = asuint((float4)(float4(0.5,0.5,0.5,0.0286478903) * asfloat(r15.xyzw)));
          r1.x = asuint((float)(1.0 + -asfloat(r12.y)));
          r17.xyzw = asuint((float4)(asfloat(r14.xyzw) * asfloat(r12.yyyy)));
          r17.xyzw = asuint((float4)(float4(0.25,0.25,0.25,0.25) * asfloat(r17.xyzw)));
          r16.xyzw = asuint((float4)(asfloat(r16.xyzw) * asfloat(r1.xxxx) + asfloat(r17.xyzw)));
          r1.xz = cmp(asint(r5.xx) == int2(5,8)) ? ~0u : 0u;
          r1.w = asuint((float)(dot(r5.yzw, asfloat(r10.xyz))));
          r6.y = asuint((float)(max(9.99999997e-07, abs(asfloat(r1.w)))));
          r6.y = asuint((float)(rcp(asfloat(r6.y))));
          r1.w = asuint((float)(asfloat(r6.y) * asfloat(r1.w)));
          r1.w = cmp(asfloat(r1.w) == 0.0) ? ~0u : 0u;
          r17.w = (uint)(r1.w ? asuint(0) : asuint(1065353216));
          r7.xzw = asuint((float3)(asfloat(r15.www) * asfloat(r12.xzw)));
          r17.xyz = asuint((float3)(asfloat(r7.xzw) * asfloat(r17.www)));
          r15.xyzw = asuint((float4)(asfloat(r17.xyzw) * float4(0.318309873,0.318309873,0.318309873,0.180000007) + asfloat(r14.xyzw)));
          r17.xyz = asuint((float3)(asfloat(r12.xxx) * asfloat(r11.xzw)));
          r17.w = asuint(r12.x);
          r14.xyzw = asuint((float4)(asfloat(r17.xyzw) * float4(0.0795774683,0.0795774683,0.0795774683,0.0143239452) + asfloat(r14.xyzw)));
          r14.xyzw = (uint4)(r1.zzzz ? r15.xyzw : r14.xyzw);
          r9.xyzw = (uint4)(r1.xxxx ? r16.xyzw : r14.xyzw);
        }
      }
    }
    r8.xyzw = asuint((float4)(asfloat(r9.xyzw) * asfloat(r2.xyzw)));
  }
  r1.x = asuint((float)(asfloat(r8.w) + asfloat(r3.w)));
  r2.xyz = asuint((float3)(asfloat(r8.xyz) + asfloat(r3.xyz)));
  if (r6.x != 0) {
    r12.xyzw = asuint((float4)(saturate(asfloat(r12.xyzw))));
    r4.xyw = saturate(r4.xyw);
    r1.z = asuint((float)(r4.x * r4.x));
    r3.y = asuint((float)(max(0.00100000005, asfloat(r1.z))));
    r1.z = asuint((float)(asfloat(r12.z) * asfloat(r12.z)));
    r1.z = asuint((float)(max(0.00100000005, asfloat(r1.z))));
    r1.w = asuint((float)(dot(-asfloat(r10.xyz), r5.yzw)));
    r1.w = asuint((float)(asfloat(r1.w) + asfloat(r1.w)));
    r6.xyz = asuint((float3)(r5.yzw * -asfloat(r1.www) + -asfloat(r10.xyz)));
    r1.w = asuint((float)(dot(r5.yzw, asfloat(r6.xyz))));
    r1.w = asuint((float)(-abs(asfloat(r1.w)) * abs(asfloat(r1.w)) + 1.0));
    r1.w = asuint((float)(-asfloat(r1.w) * 0.444702327 + 1.0));
    r2.w = asuint((float)(asfloat(r12.x) + asfloat(r12.x)));
    r1.w = asuint((float)(sqrt(asfloat(r1.w))));
    r1.w = asuint((float)(asfloat(r2.w) / asfloat(r1.w)));
    r7.xzw = asuint((float3)(log2(asfloat(r11.xzw))));
    r8.xyz = asuint((float3)(asfloat(r7.xzw) * asfloat(r12.yyy)));
    r8.xyz = asuint((float3)(float3(-12.7799997,-12.7799997,-12.7799997) * asfloat(r8.xyz)));
    r7.xzw = asuint((float3)(asfloat(r7.xzw) * float3(-0.0199999996,-0.0199999996,-0.0199999996) + asfloat(r8.xyz)));
    r2.w = cmp(asfloat(r12.x) == 0.0) ? ~0u : 0u;
    r3.w = asuint((float)(asfloat(r3.y) * asfloat(r3.y)));
    r3.w = asuint((float)(2.0 / asfloat(r3.w)));
    r3.w = asuint((float)(-2.0 + asfloat(r3.w)));
    r3.w = asuint((float)(max(1.00000003e-22, asfloat(r3.w))));
    r3.w = asuint((float)(sqrt(asfloat(r3.w))));
    r3.w = asuint((float)(-10.0 / asfloat(r3.w)));
    r3.w = asuint((float)(exp2(asfloat(r3.w))));
    r3.w = asuint((float)(-0.000980000012 + asfloat(r3.w)));
    r3.w = asuint((float)(saturate(1.00795019 * asfloat(r3.w))));
    r3.w = asuint((float)(1.0 + -asfloat(r3.w)));
    r8.x = asuint((float)(SkyParaboloidTextureMaxMipIndex * asfloat(r3.w)));
    r8.y = asuint((float)(DynamicCubeMapReflectionTextureMaxMipIndex * asfloat(r3.w)));
    if (r7.y == 0) {
      r8.z = cmp(0.25 >= asfloat(r3.y)) ? ~0u : 0u;
      if (r8.z != 0) {
        r8.z = cmp(r5.w >= 0.25) ? ~0u : 0u;
        if (r8.z != 0) {
          r0.w = asuint((float)(1.0));
          r9.x = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m00_m10_m20_m30)));
          r9.y = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m01_m11_m21_m31)));
          r9.z = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m02_m12_m22_m32)));
          r14.x = asuint((float)(dot(r5.yzw, ViewMatrix._m00_m10_m20)));
          r14.y = asuint((float)(dot(r5.yzw, ViewMatrix._m01_m11_m21)));
          r14.z = asuint((float)(dot(r5.yzw, ViewMatrix._m02_m12_m22)));
          r13.y = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m00_m10_m20)));
          r13.z = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m01_m11_m21)));
          r13.w = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m02_m12_m22)));
          r8.z = asuint((float)(dot(asfloat(r13.yzw), asfloat(r13.yzw))));
          r8.z = asuint((float)(rsqrt(asfloat(r8.z))));
          r15.yzw = asuint((float3)(asfloat(r13.yzw) * asfloat(r8.zzz)));
          r8.z = asuint((float)(dot(v0.xx, ViewportSize.zz)));
          r8.z = asuint((float)(-1.0 + asfloat(r8.z)));
          r8.z = asuint((float)(log2(abs(asfloat(r8.z)))));
          r8.z = asuint((float)(10.0 * asfloat(r8.z)));
          r8.z = asuint((float)(exp2(asfloat(r8.z))));
          r8.z = asuint((float)(asfloat(r8.z) * 0.100000001 + 1.0));
          r15.x = asuint((float)(asfloat(r15.y) / asfloat(r8.z)));
          r8.z = asuint((float)(-0.00999999978 * asfloat(r9.z)));
          r8.z = asuint((float)(max(0.00100000005, asfloat(r8.z))));
          r9.xyz = asuint((float3)(asfloat(r14.xyz) * asfloat(r8.zzz) + asfloat(r9.xyz)));
          r14.xyz = asuint((float3)(asfloat(r15.xzw) * float3(1000.0,1000.0,1000.0) + asfloat(r9.xyz)));
          r9.w = asuint((float)(1.0));
          r15.y = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m00_m10_m20_m30)));
          r15.x = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m01_m11_m21_m31)));
          r8.z = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m03_m13_m23_m33)));
          r14.w = asuint((float)(1.0));
          r9.x = asuint((float)(dot(asfloat(r14.xyzw), ProjectToPixelMatrix._m00_m10_m20_m30)));
          r9.y = asuint((float)(dot(asfloat(r14.xyzw), ProjectToPixelMatrix._m01_m11_m21_m31)));
          r8.w = asuint((float)(dot(asfloat(r14.xyzw), ProjectToPixelMatrix._m03_m13_m23_m33)));
          r8.z = asuint((float)(1.0 / asfloat(r8.z)));
          r8.w = asuint((float)(1.0 / asfloat(r8.w)));
          r13.yz = asuint((float2)(asfloat(r15.xy) * asfloat(r8.zz)));
          r14.xy = asuint((float2)(asfloat(r9.xy) * asfloat(r8.ww)));
          r9.w = asuint((float)(asfloat(r9.z) * asfloat(r8.z)));
          r10.w = asuint((float)(asfloat(r14.z) * asfloat(r8.w)));
          r14.zw = asuint((float2)(float2(-0.5,-0.5) + ViewportSize.yx));
          r15.zw = cmp(asfloat(r14.zw) < asfloat(r14.yx)) ? ~0u : 0u;
          r16.xy = cmp(asfloat(r14.yx) < float2(0.5,0.5)) ? ~0u : 0u;
          r16.xy = (uint2)(asint(r15.zw) | asint(r16.xy));
          r14.zw = (uint2)(r15.zw ? asuint(-asfloat(r14.zw)) : uint2(-1090519040,-1090519040));
          r14.zw = asuint((float2)(asfloat(r9.yx) * asfloat(r8.ww) + asfloat(r14.zw)));
          r9.xy = asuint((float2)(asfloat(r9.yx) * asfloat(r8.ww) + -asfloat(r13.yz)));
          r9.xy = asuint((float2)(asfloat(r14.zw) / asfloat(r9.xy)));
          r9.x = (uint)(asint(r9.x) & asint(r16.x));
          r9.y = asuint((float)(max(asfloat(r9.x), asfloat(r9.y))));
          r9.x = (uint)(r16.y ? r9.y : r9.x);
          r14.zw = asuint((float2)(asfloat(r15.yx) * asfloat(r8.zz) + -asfloat(r14.xy)));
          r14.xy = asuint((float2)(asfloat(r9.xx) * asfloat(r14.zw) + asfloat(r14.xy)));
          r9.y = asuint((float)(asfloat(r8.z) + -asfloat(r8.w)));
          r8.w = asuint((float)(asfloat(r9.x) * asfloat(r9.y) + asfloat(r8.w)));
          r9.y = asuint((float)(asfloat(r9.z) * asfloat(r8.z) + -asfloat(r10.w)));
          r9.x = asuint((float)(asfloat(r9.x) * asfloat(r9.y) + asfloat(r10.w)));
          r14.zw = asuint((float2)(asfloat(r15.yx) * asfloat(r8.zz) + -asfloat(r14.xy)));
          r9.y = asuint((float)(dot(asfloat(r14.zw), asfloat(r14.zw))));
          r9.y = cmp(asfloat(r9.y) < 9.99999975e-05) ? ~0u : 0u;
          r14.zw = asuint((float2)(asfloat(r15.yx) * asfloat(r8.zz) + float2(0.00999999978,0.00999999978)));
          r14.xy = (uint2)(r9.yy ? r14.zw : r14.xy);
          r14.zw = asuint((float2)(-asfloat(r15.yx) * asfloat(r8.zz) + asfloat(r14.xy)));
          r9.y = cmp(abs(asfloat(r14.z)) < abs(asfloat(r14.w))) ? ~0u : 0u;
          r13.yz = (uint2)(r9.yy ? r13.yz : r13.zy);
          r14.xyz = (uint3)(r9.yyy ? r14.ywz : r14.xzw);
          r10.w = cmp(0.0 < asfloat(r14.y)) ? ~0u : 0u;
          r11.y = cmp(asfloat(r14.y) < 0.0) ? ~0u : 0u;
          r10.w = (uint)(-asint(r10.w) + asint(r11.y));
          r15.x = asuint((float)(asint(r10.w)));
          r10.w = asuint((float)(asfloat(r15.x) / asfloat(r14.y)));
          r15.y = asuint((float)(asfloat(r10.w) * asfloat(r14.z)));
          r9.x = asuint((float)(-asfloat(r9.z) * asfloat(r8.z) + asfloat(r9.x)));
          r9.x = asuint((float)(asfloat(r9.x) * asfloat(r10.w)));
          r8.w = asuint((float)(asfloat(r8.w) + -asfloat(r8.z)));
          r8.w = asuint((float)(asfloat(r8.w) * asfloat(r10.w)));
          r10.w = asuint((float)(asfloat(r15.x) * asfloat(r14.x)));
          r11.y = cmp(asfloat(r9.z) >= 99999.7969) ? ~0u : 0u;
          r12.y = cmp(100000.0 >= asfloat(r9.z)) ? ~0u : 0u;
          r11.y = (uint)(asint(r11.y) & asint(r12.y));
          r14.y = asuint((float)(1.0));
          r16.x = asuint(r9.w);
          r16.y = asuint(r8.z);
          r14.zw = asuint((float2)(float2(-1.0,-1.0)));
          r17.xy = asuint(r13.yz);
          r12.y = asuint((float)(0.0));
          r13.w = asuint(r11.y);
          r18.y = asfloat(r9.z);
          r15.z = asuint(r11.y);
          [loop] while (true) {
            r15.w = asuint((float)(asfloat(r17.x) * asfloat(r15.x)));
            r15.w = cmp(asfloat(r10.w) >= asfloat(r15.w)) ? ~0u : 0u;
            r17.z = cmp(asint(r12.y) < 200) ? ~0u : 0u;
            r15.w = (uint)(asint(r15.w) & asint(r17.z));
            r17.z = (uint)(~asint(r15.z));
            r15.w = (uint)(asint(r15.w) & asint(r17.z));
            if (r15.w == 0) break;
            r16.xz = asuint((float2)(asfloat(r9.xx) * float2(5.0,2.5) + asfloat(r16.xx)));
            r16.yw = asuint((float2)(asfloat(r8.ww) * float2(5.0,2.5) + asfloat(r16.yy)));
            r18.x = asfloat(r16.z) / asfloat(r16.w);
            r15.w = cmp(r18.x < r18.y) ? ~0u : 0u;
            r16.zw = (uint2)(r15.ww ? asuint(r18.xy) : asuint(r18.yx));
            r14.zw = (uint2)(r9.yy ? r17.yx : r17.xy);
            r17.zw = asuint((float2)(ViewportSize.zw * asfloat(r14.zw)));
            r14.x = asuint((float)(SSR__SSRDepthTexture__TexObj__.SampleLevel(Viewport__DepthVPSampler__SampObj__, asfloat(r17.zw), 0.0).x));
            r15.w = asuint((float)(dot(asfloat(r14.xy), InvProjectionMatrix._m22_m32)));
            r14.x = asuint((float)(dot(asfloat(r14.xy), InvProjectionMatrix._m23_m33)));
            r14.x = asuint((float)(-asfloat(r15.w) / asfloat(r14.x)));
            r15.w = cmp(-asfloat(r14.x) >= asfloat(r16.z)) ? ~0u : 0u;
            r14.x = asuint((float)(-0.200000003 + -asfloat(r14.x)));
            r14.x = cmp(asfloat(r16.w) >= asfloat(r14.x)) ? ~0u : 0u;
            r15.z = (uint)(asint(r14.x) & asint(r15.w));
            r17.xy = asuint((float2)(asfloat(r15.xy) * float2(5.0,5.0) + asfloat(r17.xy)));
            r12.y = (uint)(asint(r12.y) + 1);
            r13.w = asuint(r15.z);
            r18.y = r18.x;
          }
          if (r13.w != 0) {
            if (asuint(asfloat(-int(GameIsPaused))) == 0) {
              r8.zw = (uint2)((int2)asfloat(r14.zw));
              r8.zw = (uint2)(max(int2(0,0), asint(r8.zw)));
              r9.xy = (uint2)((int2)ViewportSize.xy);
              r9.xy = (uint2)(asint(r9.xy) + int2(-1,-1));
              r9.xy = (uint2)(min(asint(r9.xy), asint(r8.zw)));
              r9.zw = asuint((float2)(float2(0.0,0.0)));
              r13.yz = asuint((float2)(SSR__MotionVectorTexture__TexObj__.Load(asint(r9.xyw)).xy));
              r8.zw = cmp(asfloat(r13.yz) != float2(0.0,0.0)) ? ~0u : 0u;
              r8.z = (uint)(asint(r8.w) & asint(r8.z));
              if (r8.z == 0) {
                r8.zw = asuint((float2)(asint(r9.xy)));
                r9.xy = asuint((float2)(DepthScale.xx * asfloat(r8.zw)));
                r9.xy = (uint2)((int2)asfloat(r9.xy));
                r9.zw = asuint((float2)(float2(0.0,0.0)));
                r9.x = asuint((float)(SSR__SSRDepthTexture__TexObj__.Load(asint(r9.xyw)).x));
                r9.yw = asuint((float2)(float2(1.0,1.0)));
                r9.z = asuint((float)(dot(asfloat(r9.xy), InvProjectionMatrix._m22_m32)));
                r9.x = asuint((float)(dot(asfloat(r9.xy), InvProjectionMatrix._m23_m33)));
                r9.x = asuint((float)(-asfloat(r9.z) / asfloat(r9.x)));
                r8.zw = asuint((float2)(asfloat(r8.zw) * ViewportSize.zw + float2(-0.5,-0.5)));
                r8.zw = asuint((float2)(CameraNearPlaneSize.xy * asfloat(r8.zw)));
                r15.xy = asuint((float2)(float2(1.0,-1.0) * asfloat(r8.zw)));
                r8.z = asuint((float)(asfloat(r9.x) / CameraDistances.near));
                r15.z = asuint((float)(-CameraDistances.near));
                r9.xyz = asuint((float3)(asfloat(r15.xyz) * asfloat(r8.zzz)));
                r14.x = asuint((float)(dot(asfloat(r9.xyzw), ProjectionMatrix._m00_m10_m20_m30)));
                r14.y = asuint((float)(dot(asfloat(r9.xyzw), ProjectionMatrix._m01_m11_m21_m31)));
                r8.z = asuint((float)(dot(asfloat(r9.xyzw), ProjectionMatrix._m03_m13_m23_m33)));
                r15.x = asuint((float)(dot(asfloat(r9.xyzw), CameraSpaceToPreviousProjectedSpace._m00_m10_m20_m30)));
                r15.y = asuint((float)(dot(asfloat(r9.xyzw), CameraSpaceToPreviousProjectedSpace._m01_m11_m21_m31)));
                r8.w = asuint((float)(dot(asfloat(r9.xyzw), CameraSpaceToPreviousProjectedSpace._m03_m13_m23_m33)));
                r8.w = asuint((float)(max(9.99999975e-05, asfloat(r8.w))));
                r9.xy = asuint((float2)(asfloat(r15.xy) / asfloat(r8.ww)));
                r8.zw = asuint((float2)(asfloat(r14.xy) / asfloat(r8.zz)));
                r8.zw = asuint((float2)(asfloat(r8.zw) + -asfloat(r9.xy)));
                r13.yw = asuint((float2)(float2(0.5,0.5) * asfloat(r8.zw)));
                r13.z = asuint((float)(-asfloat(r13.w)));
              }
            } else {
              r13.yz = asuint((float2)(float2(0.0,0.0)));
            }
            r9.xy = asuint((float2)(asfloat(r14.zw) * ViewportSize.zw + -asfloat(r13.yz)));
            r8.zw = asuint((float2)(v0.xy + -asfloat(r14.zw)));
            r8.z = asuint((float)(dot(asfloat(r8.zw), asfloat(r8.zw))));
            r8.z = asuint((float)(sqrt(asfloat(r8.z))));
            r8.w = cmp(asfloat(r8.z) >= 700.0) ? ~0u : 0u;
            r8.z = asuint((float)(-700.0 + asfloat(r8.z)));
            r8.z = asuint((float)(-asfloat(r8.z) * 0.00333333341 + 1.0));
            r8.z = (uint)(r8.w ? r8.z : asuint(1065353216));
            r9.z = asuint((float)(1.0 + -asfloat(r9.y)));
            r9.zw = asuint((float2)(saturate(float2(10.0,10.0) * asfloat(r9.yz))));
            r8.w = asuint((float)(asfloat(r9.z) * asfloat(r9.w)));
            r8.z = asuint((float)(asfloat(r8.z) * asfloat(r8.w)));
            r8.w = cmp(0.136999995 < asfloat(r3.y)) ? ~0u : 0u;
            r9.z = asuint((float)(-asfloat(r3.y) * 4.0 + 1.0));
            r9.z = asuint((float)(max(0.0, asfloat(r9.z))));
            r9.z = asuint((float)(asfloat(r9.z) * asfloat(r8.z)));
            r8.z = (uint)(r8.w ? r9.z : r8.z);
          } else {
            r9.xy = asuint((float2)(float2(0.0,0.0)));
            r8.z = asuint((float)(0.0));
          }
          r8.w = cmp(0.0 < asfloat(r8.z)) ? ~0u : 0u;
          if (r8.w != 0) {
            r3.w = asuint((float)(SSRTextureMaxMipIndex * asfloat(r3.w)));
            r9.xyz = asuint((float3)(SSR__SSRTexture__TexObj__.SampleLevel(ColorClamp, asfloat(r9.xy) - ssrJitterUV, asfloat(r3.w) + reflectionMipBias.x).xyz));
          } else {
            r9.xyz = asuint((float3)(float3(0.0,0.0,0.0)));
          }
        } else {
          r9.xyz = asuint((float3)(float3(0.0,0.0,0.0)));
          r8.z = asuint((float)(0.0));
        }
      } else {
        r9.xyz = asuint((float3)(float3(0.0,0.0,0.0)));
        r8.z = asuint((float)(0.0));
      }
    } else {
      r9.xyz = asuint((float3)(float3(0.0,0.0,0.0)));
      r8.z = asuint((float)(0.0));
    }
    r3.w = cmp(0.0 < asfloat(r8.z)) ? ~0u : 0u;
    if (r3.w != 0) {
      r9.xyz = asuint((float3)(asfloat(r9.xyz) / ExposureScale.xxx));
      r3.w = cmp(asfloat(r8.z) < 1.0) ? ~0u : 0u;
      if (r3.w != 0) {
        if (asuint(asfloat(-int(UseOnlySkyReflection))) == 0) {
          r0.w = asuint((float)(1.0));
          r14.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
          r3.w = asuint((float)(1.0));
          r8.w = asuint((float)(0.0));
          [loop] while (true) {
            r10.w = cmp(r8.w >= asuint(15)) ? ~0u : 0u;
            if (r10.w != 0) break;
            r10.w = (uint)(r8.w * asuint(7));
            r15.x = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint(asint(r10.w)) / 7].inverseTransform)[(uint(asint(r10.w)) % 7)].xyzw)));
            r15.y = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r10.w) + 1)) / 7].inverseTransform)[(uint((asint(r10.w) + 1)) % 7)].xyzw)));
            r15.z = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r10.w) + 2)) / 7].inverseTransform)[(uint((asint(r10.w) + 2)) % 7)].xyzw)));
            r13.yzw = cmp(asfloat(r15.xyz) >= float3(0.0,0.0,0.0)) ? ~0u : 0u;
            r13.yzw = (uint3)(r13.yzw ? asuint(ReflectionVolumes[uint(asint(r10.w)) / 7].rcpFadeRangePositive.xyz) : asuint(ReflectionVolumes[uint(asint(r10.w)) / 7].rcpFadeRangeNegative.xyz));
            r15.xyz = asuint((float3)(float3(1.0,1.0,1.0) + -abs(asfloat(r15.xyz))));
            r13.yzw = asuint((float3)(saturate(asfloat(r15.xyz) * asfloat(r13.yzw))));
            r11.y = asuint((float)(asfloat(r13.y) * asfloat(r13.z)));
            r11.y = asuint((float)(asfloat(r11.y) * asfloat(r13.w)));
            r12.y = cmp(0.0 < asfloat(r11.y)) ? ~0u : 0u;
            if (r12.y != 0) {
              r15.x = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint(asint(r10.w)) / 7].inverseTransform)[(uint(asint(r10.w)) % 7)].xyz)));
              r15.y = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r10.w) + 1)) / 7].inverseTransform)[(uint((asint(r10.w) + 1)) % 7)].xyz)));
              r15.z = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r10.w) + 2)) / 7].inverseTransform)[(uint((asint(r10.w) + 2)) % 7)].xyz)));
              r11.y = asuint((float)(ReflectionVolumes[uint(asint(r10.w)) / 7].fadeFactor * asfloat(r11.y)));
              r15.w = asuint((float)(ReflectionVolumes[uint(asint(r10.w)) / 7].textureArrayIndexAsFloat));
              r15.xyzw = asuint((float4)(Viewport__DynamicCubeMapReflectionTextureArray.SampleLevel(ColorWrap, asfloat(r15.xyzw), asfloat(r8.y) + reflectionMipBias.y).xyzw));
              r15.xyzw = asuint((float4)(ReflectionVolumes[uint(asint(r10.w)) / 7].multipliers.xxxy * asfloat(r15.xyzw)));
              r10.w = asuint((float)(min(asfloat(r11.y), asfloat(r3.w))));
              r15.xyzw = asuint((float4)(asfloat(r15.xyzw) * asfloat(r10.wwww) + asfloat(r14.xyzw)));
              r10.w = asuint((float)(-asfloat(r10.w) + asfloat(r3.w)));
              r11.y = cmp(0.0 >= asfloat(r10.w)) ? ~0u : 0u;
              if (r11.y != 0) {
                r14.xyzw = asuint(r15.xyzw);
                r3.w = asuint(r10.w);
                break;
              }
              r14.xyzw = asuint(r15.xyzw);
              r3.w = asuint(r10.w);
            }
            r8.w = (uint)(asint(r8.w) + 1);
          }
        } else {
          r14.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
          r3.w = asuint((float)(1.0));
        }
        r8.w = asuint((float)(asfloat(r14.w) + asfloat(r3.w)));
        r8.w = asuint((float)(asfloat(r8.w) * asfloat(r1.y)));
        r10.w = cmp(0.0 < asfloat(r8.w)) ? ~0u : 0u;
        if (r10.w != 0) {
          r10.w = asuint((float)(asfloat(r6.z) + -abs(asfloat(r6.z))));
          r3.w = asuint((float)(asfloat(r3.w) * asfloat(r10.w) + abs(asfloat(r6.z))));
          r3.w = asuint((float)(asfloat(r3.w) * 2.0 + 2.0));
          r13.yz = asuint((float2)(float2(-1.0,1.0) / asfloat(r3.ww)));
          r13.yz = asuint((float2)(asfloat(r13.yz) * asfloat(r6.yx)));
          r13.yz = asuint((float2)(asfloat(r13.yz) * float2(0.949999988,0.949999988) + float2(0.5,0.5)));
          r13.yzw = asuint((float3)(Viewport__SkyParaboloidTexture.SampleLevel(ColorClamp, asfloat(r13.yz), asfloat(r8.x) + reflectionMipBias.x).xyz));
          r15.xyz = asuint((float3)(saturate(asfloat(r13.yzw))));
          r13.yzw = (uint3)(asuint(asfloat(-int3(UseOnlySkyReflection.xxx))) ? r15.xyz : r13.yzw);
          r13.yzw = asuint((float3)(asfloat(r13.yzw) / ExposureScale.xxx));
          r14.xyz = asuint((float3)(asfloat(r13.yzw) * asfloat(r8.www) + asfloat(r14.xyz)));
        }
        r8.z = asuint((float)(saturate(asfloat(r8.z))));
        r13.yzw = asuint((float3)(-asfloat(r14.xyz) + asfloat(r9.xyz)));
        r9.xyz = asuint((float3)(asfloat(r8.zzz) * asfloat(r13.yzw) + asfloat(r14.xyz)));
      }
    } else {
      if (asuint(asfloat(-int(UseOnlySkyReflection))) == 0) {
        r0.w = asuint((float)(1.0));
        r9.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
        r3.w = asuint((float)(1.0));
        r8.z = asuint((float)(0.0));
        [loop] while (true) {
          r8.w = cmp(r8.z >= asuint(15)) ? ~0u : 0u;
          if (r8.w != 0) break;
          r8.w = (uint)(r8.z * asuint(7));
          r14.x = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint(asint(r8.w)) / 7].inverseTransform)[(uint(asint(r8.w)) % 7)].xyzw)));
          r14.y = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r8.w) + 1)) / 7].inverseTransform)[(uint((asint(r8.w) + 1)) % 7)].xyzw)));
          r14.z = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r8.w) + 2)) / 7].inverseTransform)[(uint((asint(r8.w) + 2)) % 7)].xyzw)));
          r13.yzw = cmp(asfloat(r14.xyz) >= float3(0.0,0.0,0.0)) ? ~0u : 0u;
          r13.yzw = (uint3)(r13.yzw ? asuint(ReflectionVolumes[uint(asint(r8.w)) / 7].rcpFadeRangePositive.xyz) : asuint(ReflectionVolumes[uint(asint(r8.w)) / 7].rcpFadeRangeNegative.xyz));
          r14.xyz = asuint((float3)(float3(1.0,1.0,1.0) + -abs(asfloat(r14.xyz))));
          r13.yzw = asuint((float3)(saturate(asfloat(r14.xyz) * asfloat(r13.yzw))));
          r10.w = asuint((float)(asfloat(r13.y) * asfloat(r13.z)));
          r10.w = asuint((float)(asfloat(r10.w) * asfloat(r13.w)));
          r11.y = cmp(0.0 < asfloat(r10.w)) ? ~0u : 0u;
          if (r11.y != 0) {
            r14.x = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint(asint(r8.w)) / 7].inverseTransform)[(uint(asint(r8.w)) % 7)].xyz)));
            r14.y = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r8.w) + 1)) / 7].inverseTransform)[(uint((asint(r8.w) + 1)) % 7)].xyz)));
            r14.z = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r8.w) + 2)) / 7].inverseTransform)[(uint((asint(r8.w) + 2)) % 7)].xyz)));
            r10.w = asuint((float)(ReflectionVolumes[uint(asint(r8.w)) / 7].fadeFactor * asfloat(r10.w)));
            r14.w = asuint((float)(ReflectionVolumes[uint(asint(r8.w)) / 7].textureArrayIndexAsFloat));
            r14.xyzw = asuint((float4)(Viewport__DynamicCubeMapReflectionTextureArray.SampleLevel(ColorWrap, asfloat(r14.xyzw), asfloat(r8.y) + reflectionMipBias.y).xyzw));
            r14.xyzw = asuint((float4)(ReflectionVolumes[uint(asint(r8.w)) / 7].multipliers.xxxy * asfloat(r14.xyzw)));
            r8.w = asuint((float)(min(asfloat(r10.w), asfloat(r3.w))));
            r14.xyzw = asuint((float4)(asfloat(r14.xyzw) * asfloat(r8.wwww) + asfloat(r9.xyzw)));
            r8.w = asuint((float)(-asfloat(r8.w) + asfloat(r3.w)));
            r10.w = cmp(0.0 >= asfloat(r8.w)) ? ~0u : 0u;
            if (r10.w != 0) {
              r9.xyzw = asuint(r14.xyzw);
              r3.w = asuint(r8.w);
              break;
            }
            r9.xyzw = asuint(r14.xyzw);
            r3.w = asuint(r8.w);
          }
          r8.z = (uint)(asint(r8.z) + 1);
        }
      } else {
        r9.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
        r3.w = asuint((float)(1.0));
      }
      r8.y = asuint((float)(asfloat(r9.w) + asfloat(r3.w)));
      r8.y = asuint((float)(asfloat(r8.y) * asfloat(r1.y)));
      r8.z = cmp(0.0 < asfloat(r8.y)) ? ~0u : 0u;
      if (r8.z != 0) {
        r8.z = asuint((float)(asfloat(r6.z) + -abs(asfloat(r6.z))));
        r3.w = asuint((float)(asfloat(r3.w) * asfloat(r8.z) + abs(asfloat(r6.z))));
        r3.w = asuint((float)(asfloat(r3.w) * 2.0 + 2.0));
        r8.zw = asuint((float2)(float2(-1.0,1.0) / asfloat(r3.ww)));
        r8.zw = asuint((float2)(asfloat(r8.zw) * asfloat(r6.yx)));
        r8.zw = asuint((float2)(asfloat(r8.zw) * float2(0.949999988,0.949999988) + float2(0.5,0.5)));
        r8.xzw = asuint((float3)(Viewport__SkyParaboloidTexture.SampleLevel(ColorClamp, asfloat(r8.zw), asfloat(r8.x) + reflectionMipBias.x).xyz));
        r13.yzw = asuint((float3)(saturate(asfloat(r8.xzw))));
        r8.xzw = (uint3)(asuint(asfloat(-int3(UseOnlySkyReflection.xxx))) ? r13.yzw : r8.xzw);
        r8.xzw = asuint((float3)(asfloat(r8.xzw) / ExposureScale.xxx));
        r9.xyz = asuint((float3)(asfloat(r8.xzw) * asfloat(r8.yyy) + asfloat(r9.xyz)));
      }
    }
    r3.w = asuint((float)(0.0799999982 * r4.y));
    r8.x = asuint((float)(dot(asfloat(r3.www), float3(0.333333343,0.333333343,0.333333343))));
    r8.x = asuint((float)(50.0 * asfloat(r8.x)));
    r8.x = asuint((float)(min(1.0, asfloat(r8.x))));
    r3.x = asuint((float)(saturate(dot(r5.yzw, asfloat(r10.xyz)))));
    r8.yz = asuint((float2)(Global__IBLBRDFTexture.SampleLevel(ColorClamp, asfloat(r3.xy), 0.0).xy));
    r3.w = asuint((float)(asfloat(r3.w) * asfloat(r8.y) + asfloat(r8.z)));
    r3.w = asuint((float)(asfloat(r3.w) * asfloat(r8.x)));
    r8.xyz = asuint((float3)(asfloat(r9.xyz) * asfloat(r3.www)));
    r8.xyz = asuint((float3)(asfloat(r8.xyz) * asfloat(r6.www)));
    r1.z = asuint((float)(asfloat(r3.y) + asfloat(r1.z)));
    r3.z = asuint((float)(min(1.0, asfloat(r1.z))));
    r1.z = cmp(0.899999976 < r4.w) ? ~0u : 0u;
    r3.y = asuint((float)(asfloat(r3.z) * asfloat(r3.z)));
    r3.y = asuint((float)(2.0 / asfloat(r3.y)));
    r3.y = asuint((float)(-2.0 + asfloat(r3.y)));
    r3.y = asuint((float)(max(1.00000003e-22, asfloat(r3.y))));
    r3.y = asuint((float)(sqrt(asfloat(r3.y))));
    r3.y = asuint((float)(-10.0 / asfloat(r3.y)));
    r3.y = asuint((float)(exp2(asfloat(r3.y))));
    r3.y = asuint((float)(-0.000980000012 + asfloat(r3.y)));
    r3.y = asuint((float)(1.00795019 * asfloat(r3.y)));
    r3.y = asuint((float)(max(0.0, asfloat(r3.y))));
    r3.y = asuint((float)(1.0 + -asfloat(r3.y)));
    r3.w = asuint((float)(SkyParaboloidTextureMaxMipIndex * asfloat(r3.y)));
    r8.w = asuint((float)(DynamicCubeMapReflectionTextureMaxMipIndex * asfloat(r3.y)));
    if (r7.y == 0) {
      r9.x = cmp(0.25 >= asfloat(r3.z)) ? ~0u : 0u;
      if (r9.x != 0) {
        r9.x = cmp(r5.w >= 0.25) ? ~0u : 0u;
        if (r9.x != 0) {
          r0.w = asuint((float)(1.0));
          r9.x = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m00_m10_m20_m30)));
          r9.y = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m01_m11_m21_m31)));
          r9.z = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m02_m12_m22_m32)));
          r14.x = asuint((float)(dot(r5.yzw, ViewMatrix._m00_m10_m20)));
          r14.y = asuint((float)(dot(r5.yzw, ViewMatrix._m01_m11_m21)));
          r14.z = asuint((float)(dot(r5.yzw, ViewMatrix._m02_m12_m22)));
          r13.y = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m00_m10_m20)));
          r13.z = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m01_m11_m21)));
          r13.w = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m02_m12_m22)));
          r9.w = asuint((float)(dot(asfloat(r13.yzw), asfloat(r13.yzw))));
          r9.w = asuint((float)(rsqrt(asfloat(r9.w))));
          r15.yzw = asuint((float3)(asfloat(r13.yzw) * asfloat(r9.www)));
          r9.w = asuint((float)(dot(v0.xx, ViewportSize.zz)));
          r9.w = asuint((float)(-1.0 + asfloat(r9.w)));
          r9.w = asuint((float)(log2(abs(asfloat(r9.w)))));
          r9.w = asuint((float)(10.0 * asfloat(r9.w)));
          r9.w = asuint((float)(exp2(asfloat(r9.w))));
          r9.w = asuint((float)(asfloat(r9.w) * 0.100000001 + 1.0));
          r15.x = asuint((float)(asfloat(r15.y) / asfloat(r9.w)));
          r9.w = asuint((float)(-0.00999999978 * asfloat(r9.z)));
          r9.w = asuint((float)(max(0.00100000005, asfloat(r9.w))));
          r9.xyz = asuint((float3)(asfloat(r14.xyz) * asfloat(r9.www) + asfloat(r9.xyz)));
          r14.xyz = asuint((float3)(asfloat(r15.xzw) * float3(1000.0,1000.0,1000.0) + asfloat(r9.xyz)));
          r9.w = asuint((float)(1.0));
          r15.y = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m00_m10_m20_m30)));
          r15.x = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m01_m11_m21_m31)));
          r9.x = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m03_m13_m23_m33)));
          r14.w = asuint((float)(1.0));
          r16.x = asuint((float)(dot(asfloat(r14.xyzw), ProjectToPixelMatrix._m00_m10_m20_m30)));
          r16.y = asuint((float)(dot(asfloat(r14.xyzw), ProjectToPixelMatrix._m01_m11_m21_m31)));
          r9.y = asuint((float)(dot(asfloat(r14.xyzw), ProjectToPixelMatrix._m03_m13_m23_m33)));
          r9.x = asuint((float)(1.0 / asfloat(r9.x)));
          r9.y = asuint((float)(1.0 / asfloat(r9.y)));
          r13.yz = asuint((float2)(asfloat(r15.xy) * asfloat(r9.xx)));
          r14.xy = asuint((float2)(asfloat(r16.xy) * asfloat(r9.yy)));
          r9.w = asuint((float)(asfloat(r9.z) * asfloat(r9.x)));
          r10.w = asuint((float)(asfloat(r14.z) * asfloat(r9.y)));
          r14.zw = asuint((float2)(float2(-0.5,-0.5) + ViewportSize.yx));
          r15.zw = cmp(asfloat(r14.zw) < asfloat(r14.yx)) ? ~0u : 0u;
          r16.zw = cmp(asfloat(r14.yx) < float2(0.5,0.5)) ? ~0u : 0u;
          r16.zw = (uint2)(asint(r15.zw) | asint(r16.zw));
          r14.zw = (uint2)(r15.zw ? asuint(-asfloat(r14.zw)) : uint2(-1090519040,-1090519040));
          r14.zw = asuint((float2)(asfloat(r16.yx) * asfloat(r9.yy) + asfloat(r14.zw)));
          r15.zw = asuint((float2)(asfloat(r16.yx) * asfloat(r9.yy) + -asfloat(r13.yz)));
          r14.zw = asuint((float2)(asfloat(r14.zw) / asfloat(r15.zw)));
          r11.y = (uint)(asint(r14.z) & asint(r16.z));
          r12.y = asuint((float)(max(asfloat(r11.y), asfloat(r14.w))));
          r11.y = (uint)(r16.w ? r12.y : r11.y);
          r14.zw = asuint((float2)(asfloat(r15.yx) * asfloat(r9.xx) + -asfloat(r14.xy)));
          r14.xy = asuint((float2)(asfloat(r11.yy) * asfloat(r14.zw) + asfloat(r14.xy)));
          r12.y = asuint((float)(asfloat(r9.x) + -asfloat(r9.y)));
          r9.y = asuint((float)(asfloat(r11.y) * asfloat(r12.y) + asfloat(r9.y)));
          r12.y = asuint((float)(asfloat(r9.z) * asfloat(r9.x) + -asfloat(r10.w)));
          r10.w = asuint((float)(asfloat(r11.y) * asfloat(r12.y) + asfloat(r10.w)));
          r14.zw = asuint((float2)(asfloat(r15.yx) * asfloat(r9.xx) + -asfloat(r14.xy)));
          r11.y = asuint((float)(dot(asfloat(r14.zw), asfloat(r14.zw))));
          r11.y = cmp(asfloat(r11.y) < 9.99999975e-05) ? ~0u : 0u;
          r14.zw = asuint((float2)(asfloat(r15.yx) * asfloat(r9.xx) + float2(0.00999999978,0.00999999978)));
          r14.xy = (uint2)(r11.yy ? r14.zw : r14.xy);
          r14.zw = asuint((float2)(-asfloat(r15.yx) * asfloat(r9.xx) + asfloat(r14.xy)));
          r11.y = cmp(abs(asfloat(r14.z)) < abs(asfloat(r14.w))) ? ~0u : 0u;
          r13.yz = (uint2)(r11.yy ? r13.yz : r13.zy);
          r14.xyz = (uint3)(r11.yyy ? r14.ywz : r14.xzw);
          r12.y = cmp(0.0 < asfloat(r14.y)) ? ~0u : 0u;
          r13.w = cmp(asfloat(r14.y) < 0.0) ? ~0u : 0u;
          r12.y = (uint)(-asint(r12.y) + asint(r13.w));
          r15.x = asuint((float)(asint(r12.y)));
          r12.y = asuint((float)(asfloat(r15.x) / asfloat(r14.y)));
          r15.y = asuint((float)(asfloat(r12.y) * asfloat(r14.z)));
          r10.w = asuint((float)(-asfloat(r9.z) * asfloat(r9.x) + asfloat(r10.w)));
          r10.w = asuint((float)(asfloat(r10.w) * asfloat(r12.y)));
          r9.y = asuint((float)(asfloat(r9.y) + -asfloat(r9.x)));
          r9.y = asuint((float)(asfloat(r9.y) * asfloat(r12.y)));
          r12.y = asuint((float)(asfloat(r15.x) * asfloat(r14.x)));
          r13.w = cmp(asfloat(r9.z) >= 99999.7969) ? ~0u : 0u;
          r14.x = cmp(100000.0 >= asfloat(r9.z)) ? ~0u : 0u;
          r13.w = (uint)(asint(r13.w) & asint(r14.x));
          r14.y = asuint((float)(1.0));
          r16.xy = asuint(r9.wx);
          r14.zw = asuint((float2)(float2(-1.0,-1.0)));
          r15.z = asuint((float)(0.0));
          r15.w = asuint(r13.w);
          r18.y = asfloat(r9.z);
          r17.xyz = asuint(r13.yzw);
          [loop] while (true) {
            r17.w = asuint((float)(asfloat(r17.x) * asfloat(r15.x)));
            r17.w = cmp(asfloat(r12.y) >= asfloat(r17.w)) ? ~0u : 0u;
            r18.z = asfloat(cmp(asint(r15.z) < 200) ? ~0u : 0u);
            r17.w = (uint)(asint(r17.w) & asint(r18.z));
            r18.z = asfloatbits(~asint(r17.z));
            r17.w = (uint)(asint(r17.w) & asint(r18.z));
            if (r17.w == 0) break;
            r16.xz = asuint((float2)(asfloat(r10.ww) * float2(5.0,2.5) + asfloat(r16.xx)));
            r16.yw = asuint((float2)(asfloat(r9.yy) * float2(5.0,2.5) + asfloat(r16.yy)));
            r18.x = asfloat(r16.z) / asfloat(r16.w);
            r16.z = cmp(r18.x < r18.y) ? ~0u : 0u;
            r16.zw = (uint2)(r16.zz ? asuint(r18.xy) : asuint(r18.yx));
            r14.zw = (uint2)(r11.yy ? r17.yx : r17.xy);
            r18.zw = ViewportSize.zw * asfloat(r14.zw);
            r14.x = asuint((float)(SSR__SSRDepthTexture__TexObj__.SampleLevel(Viewport__DepthVPSampler__SampObj__, r18.zw, 0.0).x));
            r17.w = asuint((float)(dot(asfloat(r14.xy), InvProjectionMatrix._m22_m32)));
            r14.x = asuint((float)(dot(asfloat(r14.xy), InvProjectionMatrix._m23_m33)));
            r14.x = asuint((float)(-asfloat(r17.w) / asfloat(r14.x)));
            r16.z = cmp(-asfloat(r14.x) >= asfloat(r16.z)) ? ~0u : 0u;
            r14.x = asuint((float)(-0.200000003 + -asfloat(r14.x)));
            r14.x = cmp(asfloat(r16.w) >= asfloat(r14.x)) ? ~0u : 0u;
            r17.z = (uint)(asint(r14.x) & asint(r16.z));
            r17.xy = asuint((float2)(asfloat(r15.xy) * float2(5.0,5.0) + asfloat(r17.xy)));
            r15.z = (uint)(asint(r15.z) + 1);
            r15.w = asuint(r17.z);
            r18.y = r18.x;
          }
          if (r15.w != 0) {
            if (asuint(asfloat(-int(GameIsPaused))) == 0) {
              r9.xy = (uint2)((int2)asfloat(r14.zw));
              r9.xy = (uint2)(max(int2(0,0), asint(r9.xy)));
              r9.zw = (uint2)((int2)ViewportSize.xy);
              r9.zw = (uint2)(asint(r9.zw) + int2(-1,-1));
              r9.xy = (uint2)(min(asint(r9.xy), asint(r9.zw)));
              r9.zw = asuint((float2)(float2(0.0,0.0)));
              r13.yz = asuint((float2)(SSR__MotionVectorTexture__TexObj__.Load(asint(r9.xyw)).xy));
              r9.zw = cmp(asfloat(r13.yz) != float2(0.0,0.0)) ? ~0u : 0u;
              r9.z = (uint)(asint(r9.w) & asint(r9.z));
              if (r9.z == 0) {
                r9.xy = asuint((float2)(asint(r9.xy)));
                r9.zw = asuint((float2)(DepthScale.xx * asfloat(r9.xy)));
                r15.xy = (uint2)((int2)asfloat(r9.zw));
                r15.zw = asuint((float2)(float2(0.0,0.0)));
                r9.z = asuint((float)(SSR__SSRDepthTexture__TexObj__.Load(asint(r15.xyw)).x));
                r9.w = asuint((float)(1.0));
                r10.w = asuint((float)(dot(asfloat(r9.zw), InvProjectionMatrix._m22_m32)));
                r9.z = asuint((float)(dot(asfloat(r9.zw), InvProjectionMatrix._m23_m33)));
                r9.z = asuint((float)(-asfloat(r10.w) / asfloat(r9.z)));
                r9.xy = asuint((float2)(asfloat(r9.xy) * ViewportSize.zw + float2(-0.5,-0.5)));
                r9.xy = asuint((float2)(CameraNearPlaneSize.xy * asfloat(r9.xy)));
                r15.xy = asuint((float2)(float2(1.0,-1.0) * asfloat(r9.xy)));
                r9.x = asuint((float)(asfloat(r9.z) / CameraDistances.near));
                r15.z = asuint((float)(-CameraDistances.near));
                r9.xyz = asuint((float3)(asfloat(r15.xyz) * asfloat(r9.xxx)));
                r9.w = asuint((float)(1.0));
                r14.x = asuint((float)(dot(asfloat(r9.xyzw), ProjectionMatrix._m00_m10_m20_m30)));
                r14.y = asuint((float)(dot(asfloat(r9.xyzw), ProjectionMatrix._m01_m11_m21_m31)));
                r10.w = asuint((float)(dot(asfloat(r9.xyzw), ProjectionMatrix._m03_m13_m23_m33)));
                r15.x = asuint((float)(dot(asfloat(r9.xyzw), CameraSpaceToPreviousProjectedSpace._m00_m10_m20_m30)));
                r15.y = asuint((float)(dot(asfloat(r9.xyzw), CameraSpaceToPreviousProjectedSpace._m01_m11_m21_m31)));
                r9.x = asuint((float)(dot(asfloat(r9.xyzw), CameraSpaceToPreviousProjectedSpace._m03_m13_m23_m33)));
                r9.x = asuint((float)(max(9.99999975e-05, asfloat(r9.x))));
                r9.xy = asuint((float2)(asfloat(r15.xy) / asfloat(r9.xx)));
                r9.zw = asuint((float2)(asfloat(r14.xy) / asfloat(r10.ww)));
                r9.xy = asuint((float2)(asfloat(r9.zw) + -asfloat(r9.xy)));
                r13.yw = asuint((float2)(float2(0.5,0.5) * asfloat(r9.xy)));
                r13.z = asuint((float)(-asfloat(r13.w)));
              }
            } else {
              r13.yz = asuint((float2)(float2(0.0,0.0)));
            }
            r9.xy = asuint((float2)(asfloat(r14.zw) * ViewportSize.zw + -asfloat(r13.yz)));
            r13.yz = asuint((float2)(v0.xy + -asfloat(r14.zw)));
            r9.w = asuint((float)(dot(asfloat(r13.yz), asfloat(r13.yz))));
            r9.w = asuint((float)(sqrt(asfloat(r9.w))));
            r10.w = cmp(asfloat(r9.w) >= 700.0) ? ~0u : 0u;
            r9.w = asuint((float)(-700.0 + asfloat(r9.w)));
            r9.w = asuint((float)(-asfloat(r9.w) * 0.00333333341 + 1.0));
            r9.w = (uint)(r10.w ? r9.w : asuint(1065353216));
            r9.z = asuint((float)(1.0 + -asfloat(r9.y)));
            r13.yz = asuint((float2)(saturate(float2(10.0,10.0) * asfloat(r9.yz))));
            r9.z = asuint((float)(asfloat(r13.y) * asfloat(r13.z)));
            r9.z = asuint((float)(asfloat(r9.w) * asfloat(r9.z)));
            r9.w = cmp(0.136999995 < asfloat(r3.z)) ? ~0u : 0u;
            r10.w = asuint((float)(-asfloat(r3.z) * 4.0 + 1.0));
            r10.w = asuint((float)(max(0.0, asfloat(r10.w))));
            r10.w = asuint((float)(asfloat(r10.w) * asfloat(r9.z)));
            r9.z = (uint)(r9.w ? r10.w : r9.z);
          } else {
            r9.xyz = asuint((float3)(float3(0.0,0.0,0.0)));
          }
          r9.w = cmp(0.0 < asfloat(r9.z)) ? ~0u : 0u;
          if (r9.w != 0) {
            r3.y = asuint((float)(SSRTextureMaxMipIndex * asfloat(r3.y)));
            r9.xyw = asuint((float3)(SSR__SSRTexture__TexObj__.SampleLevel(ColorClamp, asfloat(r9.xy) - ssrJitterUV, asfloat(r3.y) + reflectionMipBias.x).xyz));
          } else {
            r9.xyw = asuint((float3)(float3(0.0,0.0,0.0)));
          }
        } else {
          r9.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
        }
      } else {
        r9.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
      }
    } else {
      r9.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
    }
    r3.y = cmp(0.0 < asfloat(r9.z)) ? ~0u : 0u;
    if (r3.y != 0) {
      r14.xyz = asuint((float3)(asfloat(r9.xyw) / ExposureScale.xxx));
      r3.y = cmp(asfloat(r9.z) < 1.0) ? ~0u : 0u;
      if (r3.y != 0) {
        r3.y = cmp(asint(asfloat(-int(UseOnlySkyReflection))) != 0) ? ~0u : 0u;
        if (r3.y == 0) {
          r0.w = asuint((float)(1.0));
          r15.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
          r9.xy = asuint((float2)(float2(1.0,0.0)));
          [loop] while (true) {
            r9.w = cmp(r9.y >= asuint(15)) ? ~0u : 0u;
            if (r9.w != 0) break;
            r9.w = (uint)(r9.y * asuint(7));
            r16.x = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint(asint(r9.w)) / 7].inverseTransform)[(uint(asint(r9.w)) % 7)].xyzw)));
            r16.y = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r9.w) + 1)) / 7].inverseTransform)[(uint((asint(r9.w) + 1)) % 7)].xyzw)));
            r16.z = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r9.w) + 2)) / 7].inverseTransform)[(uint((asint(r9.w) + 2)) % 7)].xyzw)));
            r13.yzw = cmp(asfloat(r16.xyz) >= float3(0.0,0.0,0.0)) ? ~0u : 0u;
            r13.yzw = (uint3)(r13.yzw ? asuint(ReflectionVolumes[uint(asint(r9.w)) / 7].rcpFadeRangePositive.xyz) : asuint(ReflectionVolumes[uint(asint(r9.w)) / 7].rcpFadeRangeNegative.xyz));
            r16.xyz = asuint((float3)(float3(1.0,1.0,1.0) + -abs(asfloat(r16.xyz))));
            r13.yzw = asuint((float3)(saturate(asfloat(r16.xyz) * asfloat(r13.yzw))));
            r10.w = asuint((float)(asfloat(r13.y) * asfloat(r13.z)));
            r10.w = asuint((float)(asfloat(r10.w) * asfloat(r13.w)));
            r11.y = cmp(0.0 < asfloat(r10.w)) ? ~0u : 0u;
            if (r11.y != 0) {
              r16.x = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint(asint(r9.w)) / 7].inverseTransform)[(uint(asint(r9.w)) % 7)].xyz)));
              r16.y = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r9.w) + 1)) / 7].inverseTransform)[(uint((asint(r9.w) + 1)) % 7)].xyz)));
              r16.z = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r9.w) + 2)) / 7].inverseTransform)[(uint((asint(r9.w) + 2)) % 7)].xyz)));
              r10.w = asuint((float)(ReflectionVolumes[uint(asint(r9.w)) / 7].fadeFactor * asfloat(r10.w)));
              r16.w = asuint((float)(ReflectionVolumes[uint(asint(r9.w)) / 7].textureArrayIndexAsFloat));
              r16.xyzw = asuint((float4)(Viewport__DynamicCubeMapReflectionTextureArray.SampleLevel(ColorWrap, asfloat(r16.xyzw), asfloat(r8.w) + reflectionMipBias.y).xyzw));
              r16.xyzw = asuint((float4)(ReflectionVolumes[uint(asint(r9.w)) / 7].multipliers.xxxy * asfloat(r16.xyzw)));
              r9.w = asuint((float)(min(asfloat(r10.w), asfloat(r9.x))));
              r16.xyzw = asuint((float4)(asfloat(r16.xyzw) * asfloat(r9.wwww) + asfloat(r15.xyzw)));
              r9.w = asuint((float)(asfloat(r9.x) + -asfloat(r9.w)));
              r10.w = cmp(0.0 >= asfloat(r9.w)) ? ~0u : 0u;
              if (r10.w != 0) {
                r15.xyzw = asuint(r16.xyzw);
                r9.x = asuint(r9.w);
                break;
              }
              r15.xyzw = asuint(r16.xyzw);
              r9.x = asuint(r9.w);
            }
            r9.y = (uint)(asint(r9.y) + 1);
          }
        } else {
          r15.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
          r9.x = asuint((float)(1.0));
        }
        r9.y = asuint((float)(asfloat(r15.w) + asfloat(r9.x)));
        r9.y = asuint((float)(asfloat(r9.y) * asfloat(r1.y)));
        r9.w = cmp(0.0 < asfloat(r9.y)) ? ~0u : 0u;
        if (r9.w != 0) {
          r9.w = asuint((float)(asfloat(r6.z) + -abs(asfloat(r6.z))));
          r9.x = asuint((float)(asfloat(r9.x) * asfloat(r9.w) + abs(asfloat(r6.z))));
          r9.x = asuint((float)(asfloat(r9.x) * 2.0 + 2.0));
          r9.xw = asuint((float2)(float2(-1.0,1.0) / asfloat(r9.xx)));
          r9.xw = asuint((float2)(asfloat(r9.xw) * asfloat(r6.yx)));
          r9.xw = asuint((float2)(asfloat(r9.xw) * float2(0.949999988,0.949999988) + float2(0.5,0.5)));
          r13.yzw = asuint((float3)(Viewport__SkyParaboloidTexture.SampleLevel(ColorClamp, asfloat(r9.xw), asfloat(r3.w) + reflectionMipBias.x).xyz));
          r9.x = (uint)(~asint(r1.z));
          r3.y = (uint)(asint(r3.y) & asint(r9.x));
          r16.xyz = asuint((float3)(saturate(asfloat(r13.yzw))));
          r13.yzw = (uint3)(r3.yyy ? r16.xyz : r13.yzw);
          r13.yzw = asuint((float3)(asfloat(r13.yzw) / ExposureScale.xxx));
          r15.xyz = asuint((float3)(asfloat(r13.yzw) * asfloat(r9.yyy) + asfloat(r15.xyz)));
        }
        r9.z = asuint((float)(saturate(asfloat(r9.z))));
        r9.xyw = asuint((float3)(-asfloat(r15.xyz) + asfloat(r14.xyz)));
        r14.xyz = asuint((float3)(asfloat(r9.zzz) * asfloat(r9.xyw) + asfloat(r15.xyz)));
      }
    } else {
      if (asuint(asfloat(-int(UseOnlySkyReflection))) == 0) {
        r0.w = asuint((float)(1.0));
        r14.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
        r3.y = asuint((float)(1.0));
        r9.x = asuint((float)(0.0));
        [loop] while (true) {
          r9.y = cmp(r9.x >= asuint(15)) ? ~0u : 0u;
          if (r9.y != 0) break;
          r9.y = (uint)(r9.x * asuint(7));
          r15.x = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint(asint(r9.y)) / 7].inverseTransform)[(uint(asint(r9.y)) % 7)].xyzw)));
          r15.y = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r9.y) + 1)) / 7].inverseTransform)[(uint((asint(r9.y) + 1)) % 7)].xyzw)));
          r15.z = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r9.y) + 2)) / 7].inverseTransform)[(uint((asint(r9.y) + 2)) % 7)].xyzw)));
          r13.yzw = cmp(asfloat(r15.xyz) >= float3(0.0,0.0,0.0)) ? ~0u : 0u;
          r13.yzw = (uint3)(r13.yzw ? asuint(ReflectionVolumes[uint(asint(r9.y)) / 7].rcpFadeRangePositive.xyz) : asuint(ReflectionVolumes[uint(asint(r9.y)) / 7].rcpFadeRangeNegative.xyz));
          r15.xyz = asuint((float3)(float3(1.0,1.0,1.0) + -abs(asfloat(r15.xyz))));
          r13.yzw = asuint((float3)(saturate(asfloat(r15.xyz) * asfloat(r13.yzw))));
          r9.z = asuint((float)(asfloat(r13.y) * asfloat(r13.z)));
          r9.z = asuint((float)(asfloat(r9.z) * asfloat(r13.w)));
          r9.w = cmp(0.0 < asfloat(r9.z)) ? ~0u : 0u;
          if (r9.w != 0) {
            r15.x = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint(asint(r9.y)) / 7].inverseTransform)[(uint(asint(r9.y)) % 7)].xyz)));
            r15.y = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r9.y) + 1)) / 7].inverseTransform)[(uint((asint(r9.y) + 1)) % 7)].xyz)));
            r15.z = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r9.y) + 2)) / 7].inverseTransform)[(uint((asint(r9.y) + 2)) % 7)].xyz)));
            r9.z = asuint((float)(ReflectionVolumes[uint(asint(r9.y)) / 7].fadeFactor * asfloat(r9.z)));
            r15.w = asuint((float)(ReflectionVolumes[uint(asint(r9.y)) / 7].textureArrayIndexAsFloat));
            r15.xyzw = asuint((float4)(Viewport__DynamicCubeMapReflectionTextureArray.SampleLevel(ColorWrap, asfloat(r15.xyzw), asfloat(r8.w) + reflectionMipBias.y).xyzw));
            r15.xyzw = asuint((float4)(ReflectionVolumes[uint(asint(r9.y)) / 7].multipliers.xxxy * asfloat(r15.xyzw)));
            r9.y = asuint((float)(min(asfloat(r9.z), asfloat(r3.y))));
            r15.xyzw = asuint((float4)(asfloat(r15.xyzw) * asfloat(r9.yyyy) + asfloat(r14.xyzw)));
            r9.y = asuint((float)(-asfloat(r9.y) + asfloat(r3.y)));
            r9.z = cmp(0.0 >= asfloat(r9.y)) ? ~0u : 0u;
            if (r9.z != 0) {
              r14.xyzw = asuint(r15.xyzw);
              r3.y = asuint(r9.y);
              break;
            }
            r14.xyzw = asuint(r15.xyzw);
            r3.y = asuint(r9.y);
          }
          r9.x = (uint)(asint(r9.x) + 1);
        }
      } else {
        r14.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
        r3.y = asuint((float)(1.0));
      }
      r8.w = asuint((float)(asfloat(r14.w) + asfloat(r3.y)));
      r8.w = asuint((float)(asfloat(r8.w) * asfloat(r1.y)));
      r9.x = cmp(0.0 < asfloat(r8.w)) ? ~0u : 0u;
      if (r9.x != 0) {
        r9.x = asuint((float)(asfloat(r6.z) + -abs(asfloat(r6.z))));
        r3.y = asuint((float)(asfloat(r3.y) * asfloat(r9.x) + abs(asfloat(r6.z))));
        r3.y = asuint((float)(asfloat(r3.y) * 2.0 + 2.0));
        r9.xy = asuint((float2)(float2(-1.0,1.0) / asfloat(r3.yy)));
        r6.xy = asuint((float2)(asfloat(r9.xy) * asfloat(r6.yx)));
        r6.xy = asuint((float2)(asfloat(r6.xy) * float2(0.949999988,0.949999988) + float2(0.5,0.5)));
        r6.xyz = asuint((float3)(Viewport__SkyParaboloidTexture.SampleLevel(ColorClamp, asfloat(r6.xy), asfloat(r3.w) + reflectionMipBias.x).xyz));
        r3.y = cmp(asint(asfloat(-int(UseOnlySkyReflection))) != 0) ? ~0u : 0u;
        r1.z = (uint)(~asint(r1.z));
        r1.z = (uint)(asint(r1.z) & asint(r3.y));
        r9.xyz = asuint((float3)(saturate(asfloat(r6.xyz))));
        r6.xyz = (uint3)(r1.zzz ? r9.xyz : r6.xyz);
        r6.xyz = asuint((float3)(asfloat(r6.xyz) / ExposureScale.xxx));
        r14.xyz = asuint((float3)(asfloat(r6.xyz) * asfloat(r8.www) + asfloat(r14.xyz)));
      }
    }
    r1.z = asuint((float)(0.0799999982 * asfloat(r12.w)));
    r6.xyz = asuint((float3)(-asfloat(r12.www) * float3(0.0799999982,0.0799999982,0.0799999982) + asfloat(r11.xzw)));
    r6.xyz = asuint((float3)(r4.www * asfloat(r6.xyz) + asfloat(r1.zzz)));
    r1.z = asuint((float)(dot(asfloat(r6.xyz), float3(0.333333343,0.333333343,0.333333343))));
    r1.z = asuint((float)(saturate(50.0 * asfloat(r1.z))));
    r3.xy = asuint((float2)(Global__IBLBRDFTexture.SampleLevel(ColorClamp, asfloat(r3.xz), 0.0).xy));
    r3.xyz = asuint((float3)(asfloat(r6.xyz) * asfloat(r3.xxx) + asfloat(r3.yyy)));
    r3.xyz = asuint((float3)(asfloat(r3.xyz) * asfloat(r1.zzz)));
    r3.xyz = asuint((float3)(asfloat(r14.xyz) * asfloat(r3.xyz)));
    r3.xyz = asuint((float3)(asfloat(r3.xyz) * asfloat(r6.www)));
    r6.xyz = asuint((float3)(-asfloat(r7.xzw) * asfloat(r1.www)));
    r6.xyz = asuint((float3)(exp2(asfloat(r6.xyz))));
    r6.xyz = asuint((float3)(asfloat(r3.xyz) * asfloat(r6.xyz) + asfloat(r8.xyz)));
    r3.xyz = (uint3)(r2.www ? r3.xyz : r6.xyz);
    r1.z = asuint((float)(dot(asfloat(r3.xyz), float3(0.212639004,0.715168655,0.0721923187))));
  } else {
    r1.w = cmp(asint(r5.x) == 5) ? ~0u : 0u;
    if (r1.w != 0) {
      r1.w = asuint((float)(dot(-asfloat(r10.xyz), r5.yzw)));
      r1.w = asuint((float)(asfloat(r1.w) + asfloat(r1.w)));
      r6.xyz = asuint((float3)(r5.yzw * -asfloat(r1.www) + -asfloat(r10.xyz)));
      r1.w = asuint((float)(dot(asfloat(r6.xyz), asfloat(r12.xzw))));
      r2.w = asuint((float)(dot(asfloat(r6.xyz), r5.yzw)));
      r6.xyz = asuint((float3)(r5.yzw * asfloat(r2.www)));
      r6.xyz = asuint((float3)(asfloat(r12.xzw) * asfloat(r1.www) + asfloat(r6.xyz)));
      r1.w = asuint((float)(dot(asfloat(r12.xzw), asfloat(r10.xyz))));
      r1.w = asuint((float)(-asfloat(r1.w) * asfloat(r1.w) + 1.0));
      r1.w = asuint((float)(sqrt(asfloat(r1.w))));
      r2.w = asuint((float)(r4.x * r4.x));
      r2.w = asuint((float)(2.0 / asfloat(r2.w)));
      r2.w = asuint((float)(-2.0 + asfloat(r2.w)));
      r2.w = asuint((float)(max(1.00000003e-22, asfloat(r2.w))));
      r2.w = asuint((float)(sqrt(asfloat(r2.w))));
      r2.w = asuint((float)(-10.0 / asfloat(r2.w)));
      r2.w = asuint((float)(exp2(asfloat(r2.w))));
      r2.w = asuint((float)(-0.000980000012 + asfloat(r2.w)));
      r2.w = asuint((float)(saturate(1.00795019 * asfloat(r2.w))));
      r2.w = asuint((float)(1.0 + -asfloat(r2.w)));
      if (asuint(asfloat(-int(UseOnlySkyReflection))) == 0) {
        r3.w = asuint((float)(DynamicCubeMapReflectionTextureMaxMipIndex * asfloat(r2.w)));
        r0.w = asuint((float)(1.0));
        r8.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
        r5.x = 1.0;
        r7.x = asuint((float)(0.0));
        [loop] while (true) {
          r7.z = cmp(r7.x >= asuint(15)) ? ~0u : 0u;
          if (r7.z != 0) break;
          r7.z = (uint)(r7.x * asuint(7));
          r9.x = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint(asint(r7.z)) / 7].inverseTransform)[(uint(asint(r7.z)) % 7)].xyzw)));
          r9.y = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r7.z) + 1)) / 7].inverseTransform)[(uint((asint(r7.z) + 1)) % 7)].xyzw)));
          r9.z = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r7.z) + 2)) / 7].inverseTransform)[(uint((asint(r7.z) + 2)) % 7)].xyzw)));
          r12.xyz = cmp(asfloat(r9.xyz) >= float3(0.0,0.0,0.0)) ? ~0u : 0u;
          r12.xyz = (uint3)(r12.xyz ? asuint(ReflectionVolumes[uint(asint(r7.z)) / 7].rcpFadeRangePositive.xyz) : asuint(ReflectionVolumes[uint(asint(r7.z)) / 7].rcpFadeRangeNegative.xyz));
          r9.xyz = asuint((float3)(float3(1.0,1.0,1.0) + -abs(asfloat(r9.xyz))));
          r9.xyz = asuint((float3)(saturate(asfloat(r9.xyz) * asfloat(r12.xyz))));
          r7.w = asuint((float)(asfloat(r9.x) * asfloat(r9.y)));
          r7.w = asuint((float)(asfloat(r7.w) * asfloat(r9.z)));
          r9.x = cmp(0.0 < asfloat(r7.w)) ? ~0u : 0u;
          if (r9.x != 0) {
            r9.x = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint(asint(r7.z)) / 7].inverseTransform)[(uint(asint(r7.z)) % 7)].xyz)));
            r9.y = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r7.z) + 1)) / 7].inverseTransform)[(uint((asint(r7.z) + 1)) % 7)].xyz)));
            r9.z = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r7.z) + 2)) / 7].inverseTransform)[(uint((asint(r7.z) + 2)) % 7)].xyz)));
            r7.w = asuint((float)(ReflectionVolumes[uint(asint(r7.z)) / 7].fadeFactor * asfloat(r7.w)));
            r9.w = asuint((float)(ReflectionVolumes[uint(asint(r7.z)) / 7].textureArrayIndexAsFloat));
            r9.xyzw = asuint((float4)(Viewport__DynamicCubeMapReflectionTextureArray.SampleLevel(ColorWrap, asfloat(r9.xyzw), asfloat(r3.w) + reflectionMipBias.y).xyzw));
            r9.xyzw = asuint((float4)(ReflectionVolumes[uint(asint(r7.z)) / 7].multipliers.xxxy * asfloat(r9.xyzw)));
            r7.z = asuint((float)(min(asfloat(r7.w), r5.x)));
            r9.xyzw = asuint((float4)(asfloat(r9.xyzw) * asfloat(r7.zzzz) + asfloat(r8.xyzw)));
            r7.z = asuint((float)(-asfloat(r7.z) + r5.x));
            r7.w = cmp(0.0 >= asfloat(r7.z)) ? ~0u : 0u;
            if (r7.w != 0) {
              r8.xyzw = asuint(r9.xyzw);
              r5.x = asfloat(r7.z);
              break;
            }
            r8.xyzw = asuint(r9.xyzw);
            r5.x = asfloat(r7.z);
          }
          r7.x = (uint)(asint(r7.x) + 1);
        }
      } else {
        r8.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
        r5.x = 1.0;
      }
      r3.w = asuint((float)(asfloat(r8.w) + r5.x));
      r3.w = asuint((float)(asfloat(r3.w) * asfloat(r1.y)));
      r7.x = cmp(0.0 < asfloat(r3.w)) ? ~0u : 0u;
      if (r7.x != 0) {
        r2.w = asuint((float)(SkyParaboloidTextureMaxMipIndex * asfloat(r2.w)));
        r7.x = asuint((float)(asfloat(r6.z) + -abs(asfloat(r6.z))));
        r5.x = r5.x * asfloat(r7.x) + abs(asfloat(r6.z));
        r5.x = r5.x * 2.0 + 2.0;
        r7.xz = asuint((float2)(float2(-1.0,1.0) / r5.xx));
        r6.xy = asuint((float2)(asfloat(r7.xz) * asfloat(r6.yx)));
        r6.xy = asuint((float2)(asfloat(r6.xy) * float2(0.949999988,0.949999988) + float2(0.5,0.5)));
        r6.xyz = asuint((float3)(Viewport__SkyParaboloidTexture.SampleLevel(ColorClamp, asfloat(r6.xy), asfloat(r2.w) + reflectionMipBias.x).xyz));
        r7.xzw = asuint((float3)(saturate(asfloat(r6.xyz))));
        r6.xyz = (uint3)(asuint(asfloat(-int3(UseOnlySkyReflection.xxx))) ? r7.xzw : r6.xyz);
        r6.xyz = asuint((float3)(asfloat(r6.xyz) / ExposureScale.xxx));
        r8.xyz = asuint((float3)(asfloat(r6.xyz) * asfloat(r3.www) + asfloat(r8.xyz)));
      }
      r6.xyz = asuint((float3)(sqrt(asfloat(r11.xzw))));
      r2.w = asuint((float)(dot(asfloat(r11.xzw), float3(0.212639004,0.715168655,0.0721923187))));
      r6.xyz = asuint((float3)(asfloat(r6.xyz) * float3(4.0,4.0,4.0) + -asfloat(r6.www)));
      r6.xyz = asuint((float3)(asfloat(r2.www) * asfloat(r6.xyz) + asfloat(r6.www)));
      r6.xyz = asuint((float3)(asfloat(r8.xyz) * asfloat(r6.xyz)));
      r2.w = asuint((float)(0.0799999982 * r4.y));
      r7.xzw = asuint((float3)(-r4.yyy * float3(0.0799999982,0.0799999982,0.0799999982) + asfloat(r11.xzw)));
      r7.xzw = asuint((float3)(r4.www * asfloat(r7.xzw) + asfloat(r2.www)));
      r2.w = asuint((float)(dot(asfloat(r7.xzw), float3(0.333333343,0.333333343,0.333333343))));
      r2.w = asuint((float)(saturate(50.0 * asfloat(r2.w))));
      r4.z = saturate(dot(r5.yzw, asfloat(r10.xyz)));
      r8.xy = asuint((float2)(Global__IBLBRDFTexture.SampleLevel(ColorClamp, r4.zx, 0.0).xy));
      r7.xzw = asuint((float3)(asfloat(r7.xzw) * asfloat(r8.xxx) + asfloat(r8.yyy)));
      r7.xzw = asuint((float3)(asfloat(r7.xzw) * asfloat(r2.www)));
      r7.xzw = asuint((float3)(asfloat(r7.xzw) * asfloat(r1.www)));
      r3.xyz = asuint((float3)(asfloat(r7.xzw) * asfloat(r6.xyz)));
      r1.z = asuint((float)(dot(asfloat(r3.xyz), float3(0.212639004,0.715168655,0.0721923187))));
    } else {
      r1.w = asuint((float)(saturate(asfloat(r13.x) + r4.x)));
      r2.w = cmp(0.899999976 < r4.w) ? ~0u : 0u;
      r3.w = asuint((float)(dot(-asfloat(r10.xyz), r5.yzw)));
      r3.w = asuint((float)(asfloat(r3.w) + asfloat(r3.w)));
      r6.xyz = asuint((float3)(r5.yzw * -asfloat(r3.www) + -asfloat(r10.xyz)));
      r3.w = asuint((float)(asfloat(r1.w) * asfloat(r1.w)));
      r3.w = asuint((float)(2.0 / asfloat(r3.w)));
      r3.w = asuint((float)(-2.0 + asfloat(r3.w)));
      r3.w = asuint((float)(max(1.00000003e-22, asfloat(r3.w))));
      r3.w = asuint((float)(sqrt(asfloat(r3.w))));
      r3.w = asuint((float)(-10.0 / asfloat(r3.w)));
      r3.w = asuint((float)(exp2(asfloat(r3.w))));
      r3.w = asuint((float)(-0.000980000012 + asfloat(r3.w)));
      r3.w = asuint((float)(saturate(1.00795019 * asfloat(r3.w))));
      r3.w = asuint((float)(1.0 + -asfloat(r3.w)));
      r5.x = SkyParaboloidTextureMaxMipIndex * asfloat(r3.w);
      r7.x = asuint((float)(DynamicCubeMapReflectionTextureMaxMipIndex * asfloat(r3.w)));
      if (r7.y == 0) {
        r7.y = cmp(0.25 >= asfloat(r1.w)) ? ~0u : 0u;
        if (r7.y != 0) {
          r7.y = cmp(r5.w >= 0.25) ? ~0u : 0u;
          if (r7.y != 0) {
            r0.w = asuint((float)(1.0));
            r8.x = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m00_m10_m20_m30)));
            r8.y = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m01_m11_m21_m31)));
            r8.z = asuint((float)(dot(asfloat(r0.xyzw), ViewMatrix._m02_m12_m22_m32)));
            r9.x = asuint((float)(dot(r5.yzw, ViewMatrix._m00_m10_m20)));
            r9.y = asuint((float)(dot(r5.yzw, ViewMatrix._m01_m11_m21)));
            r9.z = asuint((float)(dot(r5.yzw, ViewMatrix._m02_m12_m22)));
            r7.y = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m00_m10_m20)));
            r7.z = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m01_m11_m21)));
            r7.w = asuint((float)(dot(asfloat(r6.xyz), ViewMatrix._m02_m12_m22)));
            r8.w = asuint((float)(dot(asfloat(r7.yzw), asfloat(r7.yzw))));
            r8.w = asuint((float)(rsqrt(asfloat(r8.w))));
            r12.yzw = asuint((float3)(asfloat(r8.www) * asfloat(r7.yzw)));
            r7.y = asuint((float)(dot(v0.xx, ViewportSize.zz)));
            r7.y = asuint((float)(-1.0 + asfloat(r7.y)));
            r7.y = asuint((float)(log2(abs(asfloat(r7.y)))));
            r7.y = asuint((float)(10.0 * asfloat(r7.y)));
            r7.y = asuint((float)(exp2(asfloat(r7.y))));
            r7.y = asuint((float)(asfloat(r7.y) * 0.100000001 + 1.0));
            r12.x = asuint((float)(asfloat(r12.y) / asfloat(r7.y)));
            r7.y = asuint((float)(-0.00999999978 * asfloat(r8.z)));
            r7.y = asuint((float)(max(0.00100000005, asfloat(r7.y))));
            r8.xyz = asuint((float3)(asfloat(r9.xyz) * asfloat(r7.yyy) + asfloat(r8.xyz)));
            r9.xyz = asuint((float3)(asfloat(r12.xzw) * float3(1000.0,1000.0,1000.0) + asfloat(r8.xyz)));
            r8.w = asuint((float)(1.0));
            r12.y = asuint((float)(dot(asfloat(r8.xyzw), ProjectToPixelMatrix._m00_m10_m20_m30)));
            r12.x = asuint((float)(dot(asfloat(r8.xyzw), ProjectToPixelMatrix._m01_m11_m21_m31)));
            r7.y = asuint((float)(dot(asfloat(r8.xyzw), ProjectToPixelMatrix._m03_m13_m23_m33)));
            r9.w = asuint((float)(1.0));
            r8.x = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m00_m10_m20_m30)));
            r8.y = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m01_m11_m21_m31)));
            r7.z = asuint((float)(dot(asfloat(r9.xyzw), ProjectToPixelMatrix._m03_m13_m23_m33)));
            r7.y = asuint((float)(1.0 / asfloat(r7.y)));
            r7.z = asuint((float)(1.0 / asfloat(r7.z)));
            r9.xy = asuint((float2)(asfloat(r12.xy) * asfloat(r7.yy)));
            r12.zw = asuint((float2)(asfloat(r8.xy) * asfloat(r7.zz)));
            r7.w = asuint((float)(asfloat(r8.z) * asfloat(r7.y)));
            r8.w = asuint((float)(asfloat(r9.z) * asfloat(r7.z)));
            r9.zw = asuint((float2)(float2(-0.5,-0.5) + ViewportSize.yx));
            r13.xy = cmp(asfloat(r9.zw) < asfloat(r12.wz)) ? ~0u : 0u;
            r13.zw = cmp(asfloat(r12.wz) < float2(0.5,0.5)) ? ~0u : 0u;
            r13.zw = (uint2)(asint(r13.zw) | asint(r13.xy));
            r9.zw = (uint2)(r13.xy ? asuint(-asfloat(r9.zw)) : uint2(-1090519040,-1090519040));
            r9.zw = asuint((float2)(asfloat(r8.yx) * asfloat(r7.zz) + asfloat(r9.zw)));
            r8.xy = asuint((float2)(asfloat(r8.yx) * asfloat(r7.zz) + -asfloat(r9.xy)));
            r8.xy = asuint((float2)(asfloat(r9.zw) / asfloat(r8.xy)));
            r8.x = (uint)(asint(r8.x) & asint(r13.z));
            r8.y = asuint((float)(max(asfloat(r8.x), asfloat(r8.y))));
            r8.x = (uint)(r13.w ? r8.y : r8.x);
            r9.zw = asuint((float2)(asfloat(r12.yx) * asfloat(r7.yy) + -asfloat(r12.zw)));
            r9.zw = asuint((float2)(asfloat(r8.xx) * asfloat(r9.zw) + asfloat(r12.zw)));
            r8.y = asuint((float)(asfloat(r7.y) + -asfloat(r7.z)));
            r7.z = asuint((float)(asfloat(r8.x) * asfloat(r8.y) + asfloat(r7.z)));
            r8.y = asuint((float)(asfloat(r8.z) * asfloat(r7.y) + -asfloat(r8.w)));
            r8.x = asuint((float)(asfloat(r8.x) * asfloat(r8.y) + asfloat(r8.w)));
            r8.yw = asuint((float2)(asfloat(r12.yx) * asfloat(r7.yy) + -asfloat(r9.zw)));
            r8.y = asuint((float)(dot(asfloat(r8.yw), asfloat(r8.yw))));
            r8.y = cmp(asfloat(r8.y) < 9.99999975e-05) ? ~0u : 0u;
            r12.zw = asuint((float2)(asfloat(r12.yx) * asfloat(r7.yy) + float2(0.00999999978,0.00999999978)));
            r13.xy = (uint2)(r8.yy ? r12.zw : r9.zw);
            r13.zw = asuint((float2)(-asfloat(r12.yx) * asfloat(r7.yy) + asfloat(r13.xy)));
            r8.y = cmp(abs(asfloat(r13.z)) < abs(asfloat(r13.w))) ? ~0u : 0u;
            r9.xy = (uint2)(r8.yy ? r9.xy : r9.yx);
            r12.xyz = (uint3)(r8.yyy ? r13.ywz : r13.xzw);
            r8.w = cmp(0.0 < asfloat(r12.y)) ? ~0u : 0u;
            r9.z = cmp(asfloat(r12.y) < 0.0) ? ~0u : 0u;
            r8.w = (uint)(-asint(r8.w) + asint(r9.z));
            r13.x = asuint((float)(asint(r8.w)));
            r8.w = asuint((float)(asfloat(r13.x) / asfloat(r12.y)));
            r13.y = asuint((float)(asfloat(r8.w) * asfloat(r12.z)));
            r8.x = asuint((float)(-asfloat(r8.z) * asfloat(r7.y) + asfloat(r8.x)));
            r8.x = asuint((float)(asfloat(r8.x) * asfloat(r8.w)));
            r7.z = asuint((float)(asfloat(r7.z) + -asfloat(r7.y)));
            r7.z = asuint((float)(asfloat(r7.z) * asfloat(r8.w)));
            r8.w = asuint((float)(asfloat(r13.x) * asfloat(r12.x)));
            r9.z = cmp(asfloat(r8.z) >= 99999.7969) ? ~0u : 0u;
            r9.w = cmp(100000.0 >= asfloat(r8.z)) ? ~0u : 0u;
            r9.z = (uint)(asint(r9.w) & asint(r9.z));
            r12.y = asuint((float)(1.0));
            r14.xy = asuint(r7.wy);
            r12.zw = asuint((float2)(float2(-1.0,-1.0)));
            r15.xy = asuint(r9.xy);
            r9.w = asuint((float)(0.0));
            r10.w = asuint(r9.z);
            r16.y = asuint(r8.z);
            r11.y = asuint(r9.z);
            [loop] while (true) {
              r13.z = asuint((float)(asfloat(r15.x) * asfloat(r13.x)));
              r13.z = cmp(asfloat(r8.w) >= asfloat(r13.z)) ? ~0u : 0u;
              r13.w = cmp(asint(r9.w) < 200) ? ~0u : 0u;
              r13.z = (uint)(asint(r13.w) & asint(r13.z));
              r13.w = (uint)(~asint(r11.y));
              r13.z = (uint)(asint(r13.w) & asint(r13.z));
              if (r13.z == 0) break;
              r14.xz = asuint((float2)(asfloat(r8.xx) * float2(5.0,2.5) + asfloat(r14.xx)));
              r14.yw = asuint((float2)(asfloat(r7.zz) * float2(5.0,2.5) + asfloat(r14.yy)));
              r16.x = asuint((float)(asfloat(r14.z) / asfloat(r14.w)));
              r13.z = cmp(asfloat(r16.x) < asfloat(r16.y)) ? ~0u : 0u;
              r13.zw = (uint2)(r13.zz ? r16.xy : r16.yx);
              r12.zw = (uint2)(r8.yy ? r15.yx : r15.xy);
              r14.zw = asuint((float2)(ViewportSize.zw * asfloat(r12.zw)));
              r12.x = asuint((float)(SSR__SSRDepthTexture__TexObj__.SampleLevel(Viewport__DepthVPSampler__SampObj__, asfloat(r14.zw), 0.0).x));
              r14.z = asuint((float)(dot(asfloat(r12.xy), InvProjectionMatrix._m22_m32)));
              r12.x = asuint((float)(dot(asfloat(r12.xy), InvProjectionMatrix._m23_m33)));
              r12.x = asuint((float)(-asfloat(r14.z) / asfloat(r12.x)));
              r13.z = cmp(-asfloat(r12.x) >= asfloat(r13.z)) ? ~0u : 0u;
              r12.x = asuint((float)(-0.200000003 + -asfloat(r12.x)));
              r12.x = cmp(asfloat(r13.w) >= asfloat(r12.x)) ? ~0u : 0u;
              r11.y = (uint)(asint(r12.x) & asint(r13.z));
              r15.xy = asuint((float2)(asfloat(r13.xy) * float2(5.0,5.0) + asfloat(r15.xy)));
              r9.w = (uint)(asint(r9.w) + 1);
              r10.w = asuint(r11.y);
              r16.y = asuint(r16.x);
            }
            if (r10.w != 0) {
              if (asuint(asfloat(-int(GameIsPaused))) == 0) {
                r7.yz = (uint2)((int2)asfloat(r12.zw));
                r7.yz = (uint2)(max(int2(0,0), asint(r7.yz)));
                r8.xy = (uint2)((int2)ViewportSize.xy);
                r8.xy = (uint2)(asint(r8.xy) + int2(-1,-1));
                r8.xy = (uint2)(min(asint(r8.xy), asint(r7.yz)));
                r8.zw = asuint((float2)(float2(0.0,0.0)));
                r7.yz = asuint((float2)(SSR__MotionVectorTexture__TexObj__.Load(asint(r8.xyw)).xy));
                r8.zw = cmp(asfloat(r7.yz) != float2(0.0,0.0)) ? ~0u : 0u;
                r8.z = (uint)(asint(r8.w) & asint(r8.z));
                if (r8.z == 0) {
                  r8.xy = asuint((float2)(asint(r8.xy)));
                  r8.zw = asuint((float2)(DepthScale.xx * asfloat(r8.xy)));
                  r9.xy = (uint2)((int2)asfloat(r8.zw));
                  r9.zw = asuint((float2)(float2(0.0,0.0)));
                  r8.z = asuint((float)(SSR__SSRDepthTexture__TexObj__.Load(asint(r9.xyw)).x));
                  r8.w = asuint((float)(1.0));
                  r9.x = asuint((float)(dot(asfloat(r8.zw), InvProjectionMatrix._m22_m32)));
                  r8.z = asuint((float)(dot(asfloat(r8.zw), InvProjectionMatrix._m23_m33)));
                  r8.z = asuint((float)(-asfloat(r9.x) / asfloat(r8.z)));
                  r8.xy = asuint((float2)(asfloat(r8.xy) * ViewportSize.zw + float2(-0.5,-0.5)));
                  r8.xy = asuint((float2)(CameraNearPlaneSize.xy * asfloat(r8.xy)));
                  r9.xy = asuint((float2)(float2(1.0,-1.0) * asfloat(r8.xy)));
                  r8.x = asuint((float)(asfloat(r8.z) / CameraDistances.near));
                  r9.z = asuint((float)(-CameraDistances.near));
                  r8.xyz = asuint((float3)(asfloat(r9.xyz) * asfloat(r8.xxx)));
                  r8.w = asuint((float)(1.0));
                  r9.x = asuint((float)(dot(asfloat(r8.xyzw), ProjectionMatrix._m00_m10_m20_m30)));
                  r9.y = asuint((float)(dot(asfloat(r8.xyzw), ProjectionMatrix._m01_m11_m21_m31)));
                  r9.z = asuint((float)(dot(asfloat(r8.xyzw), ProjectionMatrix._m03_m13_m23_m33)));
                  r12.x = asuint((float)(dot(asfloat(r8.xyzw), CameraSpaceToPreviousProjectedSpace._m00_m10_m20_m30)));
                  r12.y = asuint((float)(dot(asfloat(r8.xyzw), CameraSpaceToPreviousProjectedSpace._m01_m11_m21_m31)));
                  r8.x = asuint((float)(dot(asfloat(r8.xyzw), CameraSpaceToPreviousProjectedSpace._m03_m13_m23_m33)));
                  r8.x = asuint((float)(max(9.99999975e-05, asfloat(r8.x))));
                  r8.xy = asuint((float2)(asfloat(r12.xy) / asfloat(r8.xx)));
                  r8.zw = asuint((float2)(asfloat(r9.xy) / asfloat(r9.zz)));
                  r8.xy = asuint((float2)(asfloat(r8.zw) + -asfloat(r8.xy)));
                  r7.yw = asuint((float2)(float2(0.5,0.5) * asfloat(r8.xy)));
                  r7.z = asuint((float)(-asfloat(r7.w)));
                }
              } else {
                r7.yz = asuint((float2)(float2(0.0,0.0)));
              }
              r7.yz = asuint((float2)(asfloat(r12.zw) * ViewportSize.zw + -asfloat(r7.yz)));
              r8.xy = asuint((float2)(v0.xy + -asfloat(r12.zw)));
              r8.x = asuint((float)(dot(asfloat(r8.xy), asfloat(r8.xy))));
              r8.x = asuint((float)(sqrt(asfloat(r8.x))));
              r8.y = cmp(asfloat(r8.x) >= 700.0) ? ~0u : 0u;
              r8.x = asuint((float)(-700.0 + asfloat(r8.x)));
              r8.x = asuint((float)(-asfloat(r8.x) * 0.00333333341 + 1.0));
              r8.x = (uint)(r8.y ? r8.x : asuint(1065353216));
              r7.w = asuint((float)(1.0 + -asfloat(r7.z)));
              r8.yz = asuint((float2)(saturate(float2(10.0,10.0) * asfloat(r7.zw))));
              r7.w = asuint((float)(asfloat(r8.y) * asfloat(r8.z)));
              r7.w = asuint((float)(asfloat(r8.x) * asfloat(r7.w)));
              r8.x = cmp(0.136999995 < asfloat(r1.w)) ? ~0u : 0u;
              r1.w = asuint((float)(-asfloat(r1.w) * 4.0 + 1.0));
              r1.w = asuint((float)(max(0.0, asfloat(r1.w))));
              r1.w = asuint((float)(asfloat(r7.w) * asfloat(r1.w)));
              r1.w = (uint)(r8.x ? r1.w : r7.w);
            } else {
              r7.yz = asuint((float2)(float2(0.0,0.0)));
              r1.w = asuint((float)(0.0));
            }
            r7.w = cmp(0.0 < asfloat(r1.w)) ? ~0u : 0u;
            if (r7.w != 0) {
              r3.w = asuint((float)(SSRTextureMaxMipIndex * asfloat(r3.w)));
              r7.yzw = asuint((float3)(SSR__SSRTexture__TexObj__.SampleLevel(ColorClamp, asfloat(r7.yz) - ssrJitterUV, asfloat(r3.w) + reflectionMipBias.x).xyz));
            } else {
              r7.yzw = asuint((float3)(float3(0.0,0.0,0.0)));
            }
          } else {
            r7.yzw = asuint((float3)(float3(0.0,0.0,0.0)));
            r1.w = asuint((float)(0.0));
          }
        } else {
          r7.yzw = asuint((float3)(float3(0.0,0.0,0.0)));
          r1.w = asuint((float)(0.0));
        }
      } else {
        r7.yzw = asuint((float3)(float3(0.0,0.0,0.0)));
        r1.w = asuint((float)(0.0));
      }
      r3.w = cmp(0.0 < asfloat(r1.w)) ? ~0u : 0u;
      if (r3.w != 0) {
        r8.xyz = asuint((float3)(asfloat(r7.yzw) / ExposureScale.xxx));
        r3.w = cmp(asfloat(r1.w) < 1.0) ? ~0u : 0u;
        if (r3.w != 0) {
          r3.w = cmp(asint(asfloat(-int(UseOnlySkyReflection))) != 0) ? ~0u : 0u;
          if (r3.w == 0) {
            r0.w = asuint((float)(1.0));
            r9.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
            r7.yz = asuint((float2)(float2(1.0,0.0)));
            [loop] while (true) {
              r7.w = cmp(r7.z >= asuint(15)) ? ~0u : 0u;
              if (r7.w != 0) break;
              r7.w = (uint)(r7.z * asuint(7));
              r12.x = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint(asint(r7.w)) / 7].inverseTransform)[(uint(asint(r7.w)) % 7)].xyzw)));
              r12.y = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r7.w) + 1)) / 7].inverseTransform)[(uint((asint(r7.w) + 1)) % 7)].xyzw)));
              r12.z = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r7.w) + 2)) / 7].inverseTransform)[(uint((asint(r7.w) + 2)) % 7)].xyzw)));
              r13.xyz = cmp(asfloat(r12.xyz) >= float3(0.0,0.0,0.0)) ? ~0u : 0u;
              r13.xyz = (uint3)(r13.xyz ? asuint(ReflectionVolumes[uint(asint(r7.w)) / 7].rcpFadeRangePositive.xyz) : asuint(ReflectionVolumes[uint(asint(r7.w)) / 7].rcpFadeRangeNegative.xyz));
              r12.xyz = asuint((float3)(float3(1.0,1.0,1.0) + -abs(asfloat(r12.xyz))));
              r12.xyz = asuint((float3)(saturate(asfloat(r12.xyz) * asfloat(r13.xyz))));
              r10.w = asuint((float)(asfloat(r12.x) * asfloat(r12.y)));
              r10.w = asuint((float)(asfloat(r10.w) * asfloat(r12.z)));
              r11.y = cmp(0.0 < asfloat(r10.w)) ? ~0u : 0u;
              if (r11.y != 0) {
                r12.x = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint(asint(r7.w)) / 7].inverseTransform)[(uint(asint(r7.w)) % 7)].xyz)));
                r12.y = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r7.w) + 1)) / 7].inverseTransform)[(uint((asint(r7.w) + 1)) % 7)].xyz)));
                r12.z = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r7.w) + 2)) / 7].inverseTransform)[(uint((asint(r7.w) + 2)) % 7)].xyz)));
                r10.w = asuint((float)(ReflectionVolumes[uint(asint(r7.w)) / 7].fadeFactor * asfloat(r10.w)));
                r12.w = asuint((float)(ReflectionVolumes[uint(asint(r7.w)) / 7].textureArrayIndexAsFloat));
                r12.xyzw = asuint((float4)(Viewport__DynamicCubeMapReflectionTextureArray.SampleLevel(ColorWrap, asfloat(r12.xyzw), asfloat(r7.x) + reflectionMipBias.y).xyzw));
                r12.xyzw = asuint((float4)(ReflectionVolumes[uint(asint(r7.w)) / 7].multipliers.xxxy * asfloat(r12.xyzw)));
                r7.w = asuint((float)(min(asfloat(r10.w), asfloat(r7.y))));
                r12.xyzw = asuint((float4)(asfloat(r12.xyzw) * asfloat(r7.wwww) + asfloat(r9.xyzw)));
                r7.w = asuint((float)(asfloat(r7.y) + -asfloat(r7.w)));
                r10.w = cmp(0.0 >= asfloat(r7.w)) ? ~0u : 0u;
                if (r10.w != 0) {
                  r9.xyzw = asuint(r12.xyzw);
                  r7.y = asuint(r7.w);
                  break;
                }
                r9.xyzw = asuint(r12.xyzw);
                r7.y = asuint(r7.w);
              }
              r7.z = (uint)(asint(r7.z) + 1);
            }
          } else {
            r9.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
            r7.y = asuint((float)(1.0));
          }
          r7.z = asuint((float)(asfloat(r9.w) + asfloat(r7.y)));
          r7.z = asuint((float)(asfloat(r7.z) * asfloat(r1.y)));
          r7.w = cmp(0.0 < asfloat(r7.z)) ? ~0u : 0u;
          if (r7.w != 0) {
            r7.w = asuint((float)(asfloat(r6.z) + -abs(asfloat(r6.z))));
            r7.y = asuint((float)(asfloat(r7.y) * asfloat(r7.w) + abs(asfloat(r6.z))));
            r7.y = asuint((float)(asfloat(r7.y) * 2.0 + 2.0));
            r7.yw = asuint((float2)(float2(-1.0,1.0) / asfloat(r7.yy)));
            r7.yw = asuint((float2)(asfloat(r7.yw) * asfloat(r6.yx)));
            r7.yw = asuint((float2)(asfloat(r7.yw) * float2(0.949999988,0.949999988) + float2(0.5,0.5)));
            r12.xyz = asuint((float3)(Viewport__SkyParaboloidTexture.SampleLevel(ColorClamp, asfloat(r7.yw), r5.x + reflectionMipBias.x).xyz));
            r7.y = (uint)(~asint(r2.w));
            r3.w = (uint)(asint(r3.w) & asint(r7.y));
            r13.xyz = asuint((float3)(saturate(asfloat(r12.xyz))));
            r12.xyz = (uint3)(r3.www ? r13.xyz : r12.xyz);
            r12.xyz = asuint((float3)(asfloat(r12.xyz) / ExposureScale.xxx));
            r9.xyz = asuint((float3)(asfloat(r12.xyz) * asfloat(r7.zzz) + asfloat(r9.xyz)));
          }
          r1.w = asuint((float)(saturate(asfloat(r1.w))));
          r7.yzw = asuint((float3)(-asfloat(r9.xyz) + asfloat(r8.xyz)));
          r8.xyz = asuint((float3)(asfloat(r1.www) * asfloat(r7.yzw) + asfloat(r9.xyz)));
        }
      } else {
        if (asuint(asfloat(-int(UseOnlySkyReflection))) == 0) {
          r0.w = asuint((float)(1.0));
          r8.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
          r1.w = asuint((float)(1.0));
          r3.w = asuint((float)(0.0));
          [loop] while (true) {
            r7.y = cmp(r3.w >= asuint(15)) ? ~0u : 0u;
            if (r7.y != 0) break;
            r7.y = (uint)(r3.w * asuint(7));
            r9.x = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint(asint(r7.y)) / 7].inverseTransform)[(uint(asint(r7.y)) % 7)].xyzw)));
            r9.y = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r7.y) + 1)) / 7].inverseTransform)[(uint((asint(r7.y) + 1)) % 7)].xyzw)));
            r9.z = asuint((float)(dot(asfloat(r0.xyzw), transpose(ReflectionVolumes[uint((asint(r7.y) + 2)) / 7].inverseTransform)[(uint((asint(r7.y) + 2)) % 7)].xyzw)));
            r12.xyz = cmp(asfloat(r9.xyz) >= float3(0.0,0.0,0.0)) ? ~0u : 0u;
            r12.xyz = (uint3)(r12.xyz ? asuint(ReflectionVolumes[uint(asint(r7.y)) / 7].rcpFadeRangePositive.xyz) : asuint(ReflectionVolumes[uint(asint(r7.y)) / 7].rcpFadeRangeNegative.xyz));
            r9.xyz = asuint((float3)(float3(1.0,1.0,1.0) + -abs(asfloat(r9.xyz))));
            r9.xyz = asuint((float3)(saturate(asfloat(r9.xyz) * asfloat(r12.xyz))));
            r7.z = asuint((float)(asfloat(r9.x) * asfloat(r9.y)));
            r7.z = asuint((float)(asfloat(r7.z) * asfloat(r9.z)));
            r7.w = cmp(0.0 < asfloat(r7.z)) ? ~0u : 0u;
            if (r7.w != 0) {
              r9.x = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint(asint(r7.y)) / 7].inverseTransform)[(uint(asint(r7.y)) % 7)].xyz)));
              r9.y = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r7.y) + 1)) / 7].inverseTransform)[(uint((asint(r7.y) + 1)) % 7)].xyz)));
              r9.z = asuint((float)(dot(asfloat(r6.xyz), transpose(ReflectionVolumes[uint((asint(r7.y) + 2)) / 7].inverseTransform)[(uint((asint(r7.y) + 2)) % 7)].xyz)));
              r7.z = asuint((float)(ReflectionVolumes[uint(asint(r7.y)) / 7].fadeFactor * asfloat(r7.z)));
              r9.w = asuint((float)(ReflectionVolumes[uint(asint(r7.y)) / 7].textureArrayIndexAsFloat));
              r9.xyzw = asuint((float4)(Viewport__DynamicCubeMapReflectionTextureArray.SampleLevel(ColorWrap, asfloat(r9.xyzw), asfloat(r7.x) + reflectionMipBias.y).xyzw));
              r9.xyzw = asuint((float4)(ReflectionVolumes[uint(asint(r7.y)) / 7].multipliers.xxxy * asfloat(r9.xyzw)));
              r7.y = asuint((float)(min(asfloat(r7.z), asfloat(r1.w))));
              r9.xyzw = asuint((float4)(asfloat(r9.xyzw) * asfloat(r7.yyyy) + asfloat(r8.xyzw)));
              r7.y = asuint((float)(-asfloat(r7.y) + asfloat(r1.w)));
              r7.z = cmp(0.0 >= asfloat(r7.y)) ? ~0u : 0u;
              if (r7.z != 0) {
                r8.xyzw = asuint(r9.xyzw);
                r1.w = asuint(r7.y);
                break;
              }
              r8.xyzw = asuint(r9.xyzw);
              r1.w = asuint(r7.y);
            }
            r3.w = (uint)(asint(r3.w) + 1);
          }
        } else {
          r8.xyzw = asuint((float4)(float4(0.0,0.0,0.0,0.0)));
          r1.w = asuint((float)(1.0));
        }
        r0.x = asuint((float)(asfloat(r8.w) + asfloat(r1.w)));
        r0.x = asuint((float)(asfloat(r0.x) * asfloat(r1.y)));
        r0.y = cmp(0.0 < asfloat(r0.x)) ? ~0u : 0u;
        if (r0.y != 0) {
          r0.y = asuint((float)(asfloat(r6.z) + -abs(asfloat(r6.z))));
          r0.y = asuint((float)(asfloat(r1.w) * asfloat(r0.y) + abs(asfloat(r6.z))));
          r0.y = asuint((float)(asfloat(r0.y) * 2.0 + 2.0));
          r0.yz = asuint((float2)(float2(-1.0,1.0) / asfloat(r0.yy)));
          r0.yz = asuint((float2)(asfloat(r6.yx) * asfloat(r0.yz)));
          r0.yz = asuint((float2)(asfloat(r0.yz) * float2(0.949999988,0.949999988) + float2(0.5,0.5)));
          r0.yzw = asuint((float3)(Viewport__SkyParaboloidTexture.SampleLevel(ColorClamp, asfloat(r0.yz), r5.x + reflectionMipBias.x).xyz));
          r1.y = cmp(asint(asfloat(-int(UseOnlySkyReflection))) != 0) ? ~0u : 0u;
          r1.w = (uint)(~asint(r2.w));
          r1.y = (uint)(asint(r1.w) & asint(r1.y));
          r6.xyz = asuint((float3)(saturate(asfloat(r0.yzw))));
          r0.yzw = (uint3)(r1.yyy ? r6.xyz : r0.yzw);
          r0.yzw = asuint((float3)(asfloat(r0.yzw) / ExposureScale.xxx));
          r8.xyz = asuint((float3)(asfloat(r0.yzw) * asfloat(r0.xxx) + asfloat(r8.xyz)));
        }
      }
      r0.x = asuint((float)(0.0799999982 * r4.y));
      r0.yzw = asuint((float3)(-r4.yyy * float3(0.0799999982,0.0799999982,0.0799999982) + asfloat(r11.xzw)));
      r0.xyz = asuint((float3)(r4.www * asfloat(r0.yzw) + asfloat(r0.xxx)));
      r0.w = asuint((float)(dot(asfloat(r0.xyz), float3(0.333333343,0.333333343,0.333333343))));
      r0.w = asuint((float)(saturate(50.0 * asfloat(r0.w))));
      r4.z = saturate(dot(r5.yzw, asfloat(r10.xyz)));
      r1.yw = asuint((float2)(Global__IBLBRDFTexture.SampleLevel(ColorClamp, r4.zx, 0.0).xy));
      r0.xyz = asuint((float3)(asfloat(r0.xyz) * asfloat(r1.yyy) + asfloat(r1.www)));
      r0.xyz = asuint((float3)(asfloat(r0.xyz) * asfloat(r0.www)));
      r0.xyz = asuint((float3)(asfloat(r8.xyz) * asfloat(r0.xyz)));
      r3.xyz = asuint((float3)(asfloat(r0.xyz) * asfloat(r6.www)));
      r1.z = asuint((float)(dot(asfloat(r3.xyz), float3(0.212639004,0.715168655,0.0721923187))));
    }
  }
  r0.x = asuint((float)(asfloat(r1.x) + asfloat(r1.z)));
  r0.yzw = asuint((float3)(asfloat(r3.xyz) + asfloat(r2.xyz)));
  r0.xyzw = asuint((float4)(ExposureScale.xxxx * asfloat(r0.xyzw)));
  r0.xyzw = asuint((float4)(max(float4(0.0,0.0,0.0,0.0), asfloat(r0.xyzw))));
  o0.xyzw = min(float4(64512.0,64512.0,64512.0,64512.0), asfloat(r0.yzwx));
}