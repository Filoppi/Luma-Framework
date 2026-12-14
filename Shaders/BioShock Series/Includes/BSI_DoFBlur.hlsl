void main(
  float4 v[(BLUR_TAP_COUNT + 1) / 2] : TEXCOORD0,
  float4 center : TEXCOORD8,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1)
{
  // Luma: The vertex shader already applied the offsets. Keep the center velocity intact.
  float2 velocity = InfoTexture.Sample(InfoTexture_s, center.xy).xy;
  float3 color = 0.0;
  float2 blurInfo = 0.0;

#if ENABLE_LUMA
  uint2 size;
  RGBMTexture.GetDimensions(size.x, size.y);
  float2 span = abs(v[0].xy - v[0].wz);
  int2 axis = span.x > span.y ? int2(1, 0) : int2(0, 1);
  int4 bounds = clamp(int4(SampleMaskRect * size.xyxy), 0, int4(size.xyxy) - 1);

  [loop]
  for (int i = 0; i < BLUR_TAP_COUNT - 1; ++i)
  {
    float4 pair = v[(uint)i >> 1];
    float2 uv = (i & 1) ? pair.wz : pair.xy;
    float2 texel = uv * size - 0.5 * axis;
    int2 p = int2(floor(texel));
    float fraction = dot(frac(texel), axis);
    int3 a = int3(clamp(p, bounds.xy, bounds.zw), 0);
    int3 b = int3(clamp(p + axis, bounds.xy, bounds.zw), 0);
    color += lerp(RGBMTexture.Load(a).xyz, RGBMTexture.Load(b).xyz, fraction) * SampleWeights[i].xyz;
    blurInfo += lerp(InfoTexture.Load(a).zw, InfoTexture.Load(b).zw, fraction) * SampleWeights[i].xy;
  }
#else
  [loop]
  for (int i = 0; i < (BLUR_TAP_COUNT & ~1); i += 2)
  {
    float4 taps = clamp(v[(uint)i >> 1].xywz, SampleMaskRect.xyxy, SampleMaskRect.zwzw);
    color += RGBMTexture.Sample(RGBMTexture_s, taps.xy).xyz * SampleWeights[i].xyz;
    blurInfo += InfoTexture.Sample(InfoTexture_s, taps.xy).zw * SampleWeights[i].xy;
    color += RGBMTexture.Sample(RGBMTexture_s, taps.zw).xyz * SampleWeights[i + 1].xyz;
    blurInfo += InfoTexture.Sample(InfoTexture_s, taps.zw).zw * SampleWeights[i + 1].xy;
  }
#endif

#if ENABLE_LUMA || (BLUR_TAP_COUNT & 1)
  // Luma: An odd tap count leaves the last UV in .xy of its own interpolator.
  float4 lastPair = v[(BLUR_TAP_COUNT - 1) / 2];
  float2 lastUV = clamp((BLUR_TAP_COUNT & 1) ? lastPair.xy : lastPair.wz, SampleMaskRect.xy, SampleMaskRect.zw);
  color += RGBMTexture.Sample(RGBMTexture_s, lastUV).xyz * SampleWeights[BLUR_TAP_COUNT - 1].xyz;
  blurInfo += InfoTexture.Sample(InfoTexture_s, lastUV).zw * SampleWeights[BLUR_TAP_COUNT - 1].xy;
#endif

  o0 = color.xyzz;
  o1 = float4(velocity, blurInfo);
}
