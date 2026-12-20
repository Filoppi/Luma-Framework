#define cmp
#define asfloatbits(value) asfloat((asuint(value) * 3u) * 0xaaaaaaabu)

cbuffer Viewport : register(b0)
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

cbuffer PostFxMotionBlur : register(b1)
{
  float4x4 CurrentInvViewMatrix : packoffset(c0);
  float4 DepthUVScaleOffset : packoffset(c4);
  float4 InvSourceTextureSize : packoffset(c5);
  float4x4 PreviousProjectionMatrix : packoffset(c6);
  float4x4 PreviousViewMatrix : packoffset(c10);
  float4 QuadParams : packoffset(c14);
  float4 SampleOffsets[13] : packoffset(c15);
  float4 SampleWeights[13] : packoffset(c28);
  float BlurDistanceFactor : packoffset(c41);
  float DeltaTime : packoffset(c41.y);
  float Intensity : packoffset(c41.z);
}

#if _5EA57AF3
SamplerState PostFxMotionBlur__SourceTextureSampler__SampObj__ : register(s0);
Texture2DMS<float> Viewport__DepthVPSamplerMS : register(t0);
Texture2DMS<float4> PostFxMotionBlur__VelocityTextureSamplerMS : register(t2);
#else
SamplerState ColorPointClamp : register(s0);
SamplerState PostFxMotionBlur__SourceTextureSampler__SampObj__ : register(s1);
SamplerState PostFxMotionBlur__VelocityTextureSampler__SampObj__ : register(s2);
Texture2D<float4> Viewport__DepthVPSampler__TexObj__ : register(t0);
Texture2D<float4> PostFxMotionBlur__VelocityTextureSampler__TexObj__ : register(t2);
#endif
Texture2D<float4> PostFxMotionBlur__SourceTextureSampler__TexObj__ : register(t1);

void main(
  linear centroid float3 v0 : TEXCOORD0,
  linear centroid float3 v1 : TEXCOORD1,
#if _5EA57AF3
  linear centroid float4 v2 : TEXCOORD2,
#else
  linear centroid float2 v2 : TEXCOORD2,
#endif
  float4 v3 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3,r4;

  r0.x = (DeltaTime > 0.0) ? (0.0166666675 / DeltaTime) : 0.0; // Luma: protect against unlikely division by 0
  r0.x = Intensity * r0.x;
#if _5EA57AF3
  int2 pixelCoords = int2(v2.zw);
  r0.yz = PostFxMotionBlur__VelocityTextureSamplerMS.Load(pixelCoords, 0).xy;
#else
  r0.yz = PostFxMotionBlur__VelocityTextureSampler__TexObj__.Sample(PostFxMotionBlur__VelocityTextureSampler__SampObj__, v2.xy).xy;
#endif
  r1.xy = asfloat(cmp(r0.yz != float2(0.0,0.0)) ? ~0u : 0u);
  r0.w = asfloatbits(asint(r1.y) & asint(r1.x));
  if (asuint(r0.w) != 0) {
    r0.yz = r0.yz + r0.yz;
  } else {
#if _5EA57AF3
    r1.x = Viewport__DepthVPSamplerMS.Load(pixelCoords, 0);
#else
    r1.x = Viewport__DepthVPSampler__TexObj__.Sample(ColorPointClamp, v2.xy).x;
#endif
    r1.yw = float2(1.0,1.0);
    r1.z = dot(r1.xy, InvProjectionMatrix._m22_m32);
    r1.x = dot(r1.xy, InvProjectionMatrix._m23_m33);
    r1.x = -r1.z / r1.x;
    r1.x = -r1.x / v0.z;
    r1.xyz = v0.xyz * r1.xxx;
    r2.x = dot(r1.xyzw, CurrentInvViewMatrix._m00_m10_m20_m30);
    r2.y = dot(r1.xyzw, CurrentInvViewMatrix._m01_m11_m21_m31);
    r2.z = dot(r1.xyzw, CurrentInvViewMatrix._m02_m12_m22_m32);
    r2.w = 1.0;
    r1.x = dot(r2.xyzw, PreviousViewMatrix._m00_m10_m20_m30);
    r1.y = dot(r2.xyzw, PreviousViewMatrix._m01_m11_m21_m31);
    r1.z = dot(r2.xyzw, PreviousViewMatrix._m02_m12_m22_m32);
    r1.w = 1.0;
    r2.x = dot(r1.xyzw, PreviousProjectionMatrix._m00_m10_m20_m30);
    r2.y = dot(r1.xyzw, PreviousProjectionMatrix._m01_m11_m21_m31);
    r1.x = dot(r1.xyzw, PreviousProjectionMatrix._m03_m13_m23_m33);
    r1.x = max(9.99999975e-05, r1.x);
    r1.xy = r2.xy / r1.xx;
    r1.z = max(abs(r1.x), abs(r1.y));
    r1.z = 0.5 * r1.z;
    r1.z = max(1.0, r1.z);
    r1.xy = r1.xy / r1.zz;
    r1.zw = v1.xy / v1.zz;
    r0.yw = r1.zw + -r1.xy;
    r0.z = -r0.w;
  }
  r1.xy = r0.yz * r0.xx;
  r2.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, v2.xy).xyzw;
  r3.xyzw = r1.xyxy * float4(-4.0,-4.0,-3.0,-3.0) + v2.xyxy;
  r4.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, r3.xy).xyzw;
  // TODO: After super resolution, keep the inverted post-FX mask in scene alpha point sampled.
  // Interpolating it across boundaries breaks the exact comparisons used to reject blur taps. See "LUMA_SUPER_RESOLUTION_PLACEMENT".
  r0.w = asfloat(cmp(r2.w == r4.w) ? ~0u : 0u);
  r1.z = asuint(r0.w) ? 1.0 : 0.0;
  r2.xyz = r4.xyz * r1.zzz + r2.xyz;
  r0.w = asfloatbits(asuint(r0.w) ? asuint(1073741824) : asuint(1065353216));
  r3.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, r3.zw).xyzw;
  r1.z = asfloat(cmp(r2.w == r3.w) ? ~0u : 0u);
  r1.z = asuint(r1.z) ? 1.0 : 0.0;
  r2.xyz = r3.xyz * r1.zzz + r2.xyz;
  r0.w = r1.z + r0.w;
  r3.xyzw = r1.xyxy * float4(-2.0,-2.0,3.0,3.0) + v2.xyxy;
  r4.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, r3.xy).xyzw;
  r1.z = asfloat(cmp(r2.w == r4.w) ? ~0u : 0u);
  r1.z = asuint(r1.z) ? 1.0 : 0.0;
  r2.xyz = r4.xyz * r1.zzz + r2.xyz;
  r0.w = r1.z + r0.w;
  r1.zw = -r0.yz * r0.xx + v2.xy;
  r4.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, r1.zw).xyzw;
  r1.z = asfloat(cmp(r2.w == r4.w) ? ~0u : 0u);
  r1.z = asuint(r1.z) ? 1.0 : 0.0;
  r2.xyz = r4.xyz * r1.zzz + r2.xyz;
  r0.w = r1.z + r0.w;
  r0.xy = r0.yz * r0.xx + v2.xy;
  r4.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, r0.xy).xyzw;
  r0.x = asfloat(cmp(r2.w == r4.w) ? ~0u : 0u);
  r0.x = asuint(r0.x) ? 1.0 : 0.0;
  r2.xyz = r4.xyz * r0.xxx + r2.xyz;
  r0.x = r0.w + r0.x;
  r0.yz = r1.xy * float2(2.0,2.0) + v2.xy;
  r4.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, r0.yz).xyzw;
  r0.y = asfloat(cmp(r2.w == r4.w) ? ~0u : 0u);
  r0.y = asuint(r0.y) ? 1.0 : 0.0;
  r2.xyz = r4.xyz * r0.yyy + r2.xyz;
  r0.x = r0.x + r0.y;
  r3.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, r3.zw).xyzw;
  r0.y = asfloat(cmp(r2.w == r3.w) ? ~0u : 0u);
  r0.y = asuint(r0.y) ? 1.0 : 0.0;
  r2.xyz = r3.xyz * r0.yyy + r2.xyz;
  r0.x = r0.x + r0.y;
  r0.yz = r1.xy * float2(4.0,4.0) + v2.xy;
  r3.xyzw = PostFxMotionBlur__SourceTextureSampler__TexObj__.Sample(PostFxMotionBlur__SourceTextureSampler__SampObj__, r0.yz).xyzw;
  r0.y = asfloat(cmp(r2.w == r3.w) ? ~0u : 0u);
  r0.y = asuint(r0.y) ? 1.0 : 0.0;
  r2.xyz = r3.xyz * r0.yyy + r2.xyz;
  r0.x = r0.x + r0.y;
  o0.xyz = r2.xyz / r0.xxx;

  // Luma: Keep the 16:9 blur weight for the same motion in pixels at a fixed height. The sample offsets are already in UV space.
  uint width, height;
  PostFxMotionBlur__SourceTextureSampler__TexObj__.GetDimensions(width, height);
  r1.x *= (float(width) / float(height)) / (16.0 / 9.0);
  o0.w = saturate(1000.0 * length(r1.xy));
}