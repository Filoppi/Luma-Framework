#include "../Includes/Common.hlsl"
#include "../Includes/Reinhard.hlsl"

Texture2D<float4> t1 : register(t1);
Texture2D<float4> t0 : register(t0);

SamplerState s1_s : register(s1);
SamplerState s0_s : register(s0);

cbuffer cb2 : register(b2)
{
  float4 cb2[3];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[17];
}

// Luma: Keep the horizontal fade the same width at a given height for all light types.
float GetShaftEdgeMask(float2 uv)
{
  float2 size;
  t0.GetDimensions(size.x, size.y);
  float2 p = (uv - cb0[10].xy) / cb0[10].zw;
  float aspectScale = size.x / size.y * (9.0 / 16.0);
  if (aspectScale > 1.0)
    p.x = min(min(p.x, 1.0 - p.x) * aspectScale, 0.5);
  float edge = 1.0 - 8.0 * (p.x * (1.0 - p.x) * p.y * (1.0 - p.y));
  return (edge * edge) * (edge * edge);
}

#if _148046D1 || _871C6B82 // Luma: Point and spot lights use world-space attenuation.
void main(float2 uv : TEXCOORD0, float3 viewRay : TEXCOORD1, out float4 o0 : SV_Target0)
{
  float2 taps[4] = { uv, uv - cb0[15].zw, uv - cb0[16].xy, uv - cb0[16].zw };
  float3 color = 0.0;
  float4 depth, distances, cone;
  [unroll]
  for (int i = 0; i < 4; ++i)
  {
    color += t0.Sample(s0_s, taps[i]).rgb;
    float z = t1.Sample(s1_s, taps[i]).x;
    depth[i] = -cb2[2].x / min(z - (1.0 - cb2[2].y), -1e-12);
    float3 toPixel = viewRay * depth[i] + cb0[9].xyz - cb0[6].xyz;
    distances[i] = length(toPixel);
#if _871C6B82
    cone[i] = dot(toPixel, cb0[7].xyz) / distances[i];
#endif
  }
  color *= 0.25;
  float luminance = max(dot(color, float3(0.30, 0.59, 0.11)), 6.10351999e-5);
  color = color * cb0[12].y / luminance * max(luminance - cb0[13].w, 0.0);
  float edge = GetShaftEdgeMask(uv);
  color = (color + color) * (1.0 - edge) * (1.0 - cb0[14].x);

  float4 radius = distances / cb0[6].w;
  float foreground = 1.0 - saturate((cb0[9].w - length(viewRay * depth.x)) / cb0[6].w);
  float occlusion = max(foreground, dot(saturate(radius), 0.25.xxxx));
  occlusion *= occlusion;
  float falloff = 1.0 - dot(saturate(3.0 * radius), 0.25.xxxx);
  o0.rgb = color * (falloff * falloff);
  o0.a = max(max(edge, occlusion * occlusion), cb0[14].x * cb0[14].x);
#if _871C6B82
  float spot = dot(saturate((cone - cb0[8].x) * cb0[8].y), 0.25.xxxx);
  o0.rgb *= spot * spot;
  o0.a = max(o0.a, 1.0 - spot * spot);
#endif
}
#else // Directional light
void main(
  float4 v0 : TEXCOORD0,
  float3 v1 : TEXCOORD1,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3;
  r0.xyz = t0.Sample(s0_s, v0.xy).xyz;
  r1.xy = -cb0[15].zw + v0.xy;
  r2.xyz = t0.Sample(s0_s, r1.xy).xyz;
  r0.w = t1.Sample(s1_s, r1.xy).x;
  r0.xyz = r2.xyz + r0.xyz;
  r1.xyzw = -cb0[16].xyzw + v0.xyxy;
  r2.xyz = t0.Sample(s0_s, r1.xy).xyz;
  r0.xyz = r2.xyz + r0.xyz;
  r2.xyz = t0.Sample(s0_s, r1.zw).xyz;
  r0.xyz = r2.xyz + r0.xyz;
  r0.xyz = float3(0.25,0.25,0.25) * r0.xyz;
  r2.xyz = cb0[12].yyy * r0.xyz;
  r0.x = GetLuminance(r0.xyz); // Luma: fixed BT.601 luminance
  r0.x = max(6.10351999e-005, r0.x);
  r2.xyz = r2.xyz / r0.xxx;
  r0.x = -cb0[13].w + r0.x;
  r0.x = max(0, r0.x);
  r0.xyz = r2.xyz * r0.xxx;
  r0.xyz = r0.xyz + r0.xyz;
  r2.x = 0.5 / cb0[12].x;
  r2.y = 1 + -cb2[2].y;
  r0.w = -r2.y + r0.w;
  r0.w = min(-9.99999996e-013, r0.w);
  r3.y = -cb2[2].x / r0.w;
  r0.w = t1.Sample(s1_s, r1.xy).x;
  r1.x = t1.Sample(s1_s, r1.zw).x;
  r1.x = r1.x + -r2.y;
  r1.x = min(-9.99999996e-013, r1.x);
  r3.w = -cb2[2].x / r1.x;
  r0.w = r0.w + -r2.y;
  r0.w = min(-9.99999996e-013, r0.w);
  r3.z = -cb2[2].x / r0.w;
  r0.w = t1.Sample(s1_s, v0.xy).x;
  r0.w = r0.w + -r2.y;
  r0.w = min(-9.99999996e-013, r0.w);
  r3.x = -cb2[2].x / r0.w;
  r1.xyzw = r3.xyzw + -r2.xxxx;
  r2.xyzw = saturate(cb0[12].xxxx * r3.xyzw); // Luma: remove these sat? They end up being waaaayyy too strong... Maybe we could TM it later? It doesn't seem to be necessary, they end up HDR anyway
  r0.w = dot(r2.xyzw, float4(0.25,0.25,0.25,0.25));
  r1.xyzw = saturate(cb0[12].xxxx * r1.xyzw);
  r1.x = dot(r1.xyzw, float4(0.25,0.25,0.25,0.25));
  r0.xyz = r1.xxx * r0.xyz;
  float edge = GetShaftEdgeMask(v0.xy);
  o0.w = max(edge, r0.w);
  r0.xyz *= 1.0 - edge;
  r1.xy = -v0.xy * cb0[11].zw + cb0[5].xy;
  r0.w = dot(r1.xy, r1.xy);
  r0.w = sqrt(r0.w);
  // Luma: Match the radius used by the radial blur.
  r0.w *= 5.0 * max(1.0, cb0[11].y * (9.0 / 16.0));
  r0.w = min(1, r0.w);
  r0.w = 1 + -r0.w;
  r0.w = r0.w * r0.w;
  o0.xyz = r0.www * r0.xyz;
  
  // Luma:
  //o0.rgb = Reinhard::ReinhardAdvanced(o0.rgb, 0.5, FLT_MAX, 1.0);
}
#endif
