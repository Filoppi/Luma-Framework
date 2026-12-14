void main(
  float4 offsets[(BLUR_TAP_COUNT + 1) / 2] : TEXCOORD0,
  float4 uv : TEXCOORD8,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1)
{
  float3 info = InfoTexture.Sample(InfoTexture_s, uv.xy).xyw;
  float2 velocity = (info.xy - 0.5) * 8.0;
  // Luma: The original signed comparison masks implement sign(), including zero.
  float4 motion = velocity.xyxy * sign(velocity.xxyy);
  float4 axes = lerp(float4(1, 0, 0, 1), motion, info.z);
  float motionWeight = min(1.0, 8.0 * dot(velocity, velocity));
  float3 color = 0.0;
  float2 blurInfo = 0.0;

#if ENABLE_LUMA
  // Luma: Unpack each bilinear DoF tap into its two texels. For motion, spread
  // the doubled tap count evenly over the original radius in each direction.
  uint2 size;
  RGBMTexture.GetDimensions(size.x, size.y);
#if BLUR_TAP_COUNT == 11
  float2 endOffset = offsets[BLUR_TAP_COUNT / 2].xy;
#else
  float2 endOffset = offsets[BLUR_TAP_COUNT / 2 - 1].wz;
#endif
  float2 axis = abs(endOffset.x) > abs(endOffset.y) ? float2(1, 0) : float2(0, 1);
  float2 texel = axis / size;
  float2 motionEnd = endOffset.x * motion.xy + endOffset.y * motion.zw;
  float2 motionStep = 2.0 * motionEnd / (2 * BLUR_TAP_COUNT - 1);

  [loop]
  for (int i = 0; i < BLUR_TAP_COUNT; ++i)
  {
    float4 pair = offsets[(uint)i >> 1];
    float2 offset = (i & 1) ? pair.wz : pair.xy;
    float2 center = (i & 1) ? uv.wz : uv.xy;
    float fraction = frac(dot(offset * size, axis));
    float2 lo = offset - fraction * texel;
    // Luma: The last Gaussian tap is unpaired and already sits at the end of the kernel.
    float4 dofOffsets = i == BLUR_TAP_COUNT - 1 ? offset.xyxy : float4(lo, lo + texel);
    float2 motionLo = (2 * i) * motionStep - motionEnd;
    float4 taps = center.xyxy + lerp(dofOffsets, float4(motionLo, motionLo + motionStep), info.z);
    taps = clamp(taps, SampleMaskRect.xyxy, SampleMaskRect.zwzw);

    float3 weight = SampleWeights[i].xyz;
    float3 weightA = lerp(weight * (1.0 - fraction), 0.5 / BLUR_TAP_COUNT, motionWeight);
    float3 weightB = lerp(weight * fraction, 0.5 / BLUR_TAP_COUNT, motionWeight);
    color += RGBMTexture.Sample(RGBMTexture_s, taps.xy).xyz * weightA;
    color += RGBMTexture.Sample(RGBMTexture_s, taps.zw).xyz * weightB;
    blurInfo += InfoTexture.Sample(InfoTexture_s, taps.xy).zw * weightA.xy;
    blurInfo += InfoTexture.Sample(InfoTexture_s, taps.zw).zw * weightB.xy;
  }
#else
  [loop]
  for (int i = 0; i < BLUR_TAP_COUNT - 1; i += 2)
  {
    float4 pair = offsets[(uint)i >> 1];
    float4 taps = uv.xywz + (pair.xxww * axes.xyxy + pair.yyzz * axes.zwzw);
    taps = clamp(taps, SampleMaskRect.xyxy, SampleMaskRect.zwzw);
    float3 sampleColor = RGBMTexture.Sample(RGBMTexture_s, taps.xy).xyz;
    float3 weight = lerp(SampleWeights[i].xyz, 1.0 / BLUR_TAP_COUNT, motionWeight);
    color += sampleColor * weight;
    blurInfo += InfoTexture.Sample(InfoTexture_s, taps.xy).zw * weight.xy;
    sampleColor = RGBMTexture.Sample(RGBMTexture_s, taps.zw).xyz;
    weight = lerp(SampleWeights[1 + i].xyz, 1.0 / BLUR_TAP_COUNT, motionWeight);
    color += sampleColor * weight;
    blurInfo += InfoTexture.Sample(InfoTexture_s, taps.zw).zw * weight.xy;
  }
#if BLUR_TAP_COUNT == 11
  float2 tap = uv.xy + (offsets[BLUR_TAP_COUNT / 2].x * axes.xy + offsets[BLUR_TAP_COUNT / 2].y * axes.zw);
  tap = clamp(tap, SampleMaskRect.xy, SampleMaskRect.zw);
  float3 sampleColor = RGBMTexture.Sample(RGBMTexture_s, tap).xyz;
  float3 weight = lerp(SampleWeights[BLUR_TAP_COUNT - 1].xyz, 1.0 / BLUR_TAP_COUNT, motionWeight);
  color += sampleColor * weight;
  blurInfo += InfoTexture.Sample(InfoTexture_s, tap).zw * weight.xy;
#endif
#endif

  o0 = color.xyzz;
  o1 = float4(info.xy, blurInfo);
}