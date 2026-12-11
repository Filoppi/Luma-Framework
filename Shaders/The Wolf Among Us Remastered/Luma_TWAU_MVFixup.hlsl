// The Wolf Among Us Remastered - motion vector fixup for render scale.
// The 3D scene is drawn into the top-left render rect, so MVs are rescaled from render UV to output UV.

#include "Includes/Common.hlsl"

Texture2D<float2> MVs : register(t0);

float2 main(float4 pos : SV_Position) : SV_Target0
{
  float2 mv = MVs.Load(int3(pos.xy, 0));

  uint outW;
  uint outH;
  MVs.GetDimensions(outW, outH);
  float2 OutputSize = float2(outW, outH);

  float2 RenderScale = float2(LumaSettings.GameSettings.RenderScaleX, LumaSettings.GameSettings.RenderScaleY);

  // Exactly zero = never written by the depth prepass (the clear value), keep it static
  if (all(mv == 0.0)) return 0.0;
  return mv + (pos.xy / OutputSize) * (1.0 / RenderScale - 1.0);
}
