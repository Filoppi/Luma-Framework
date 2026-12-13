// The Walking Dead Definitive Series - motion vector fixup for SR jitter.
// The game's MVs include this frame's sub-pixel jitter (on a static camera they equal jitter / output size), so it is subtracted to make a static camera yield zero motion.

#include "Includes/Common.hlsl"

Texture2D<float2> MVs : register(t0);

float2 main(float4 pos : SV_Position) : SV_Target0
{
  float2 mv = MVs.Load(int3(pos.xy, 0));

  uint outW;
  uint outH;
  MVs.GetDimensions(outW, outH);
  float2 OutputSize = float2(outW, outH);

  float2 SRJitter = float2(LumaSettings.GameSettings.SRJitterX, LumaSettings.GameSettings.SRJitterY);

  // Exactly zero = never written by the depth prepass (the clear value), keep it static
  if (all(mv == 0.0)) return 0.0;
  return mv - SRJitter / OutputSize;
}
