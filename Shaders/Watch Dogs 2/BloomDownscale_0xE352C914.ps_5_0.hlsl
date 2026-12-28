#include "Includes/Common.hlsl"

SamplerState ColorClamp : register(s0);
Texture2D<float4> Downscale__LinearTexture__TexObj__ : register(t0);

void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
#if ENABLE_LUMA
  // Only the first (4x) downscale reads scene color. The following 2x passes already have stable inputs.
  float2 sourceSize;
  Downscale__LinearTexture__TexObj__.GetDimensions(sourceSize.x, sourceSize.y);
  if (all(sourceSize == LumaData.GameData.RenderResolution))
    v0.xy += GetDownscaleJitterPixels() / sourceSize;
#endif

  float4 r0,r1;
  r0.xyzw = Downscale__LinearTexture__TexObj__.Sample(ColorClamp, v0.xy, int2(1, -1)).xyzw;
  r1.xyzw = Downscale__LinearTexture__TexObj__.Sample(ColorClamp, v0.xy, int2(1, 1)).xyzw;
  r0.xyzw = r1.xyzw + r0.xyzw;
  r1.xyzw = Downscale__LinearTexture__TexObj__.Sample(ColorClamp, v0.xy, int2(-1, -1)).xyzw;
  r0.xyzw = r1.xyzw + r0.xyzw;
  r1.xyzw = Downscale__LinearTexture__TexObj__.Sample(ColorClamp, v0.xy, int2(-1, 1)).xyzw;
  r0.xyzw = r1.xyzw + r0.xyzw;
  o0.xyzw = float4(0.25,0.25,0.25,0.25) * r0.xyzw;
}