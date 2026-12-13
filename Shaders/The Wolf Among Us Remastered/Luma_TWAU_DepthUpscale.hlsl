// The Wolf Among Us Remastered - nearest neighbour depth upscale from the top-left render rect to the output size.

#include "Includes/Common.hlsl"

Texture2D<float2> LinearDepth : register(t0);
Texture2D<float> Depth : register(t1);

void main(
  float4 pos : SV_Position,
  out float2 outLinearDepth : SV_Target0,
  out float outDepth : SV_Depth)
{
  uint outW;
  uint outH;
  LinearDepth.GetDimensions(outW, outH);
  float2 OutputSize = float2(outW, outH);

  float2 RenderScale = float2(LumaSettings.GameSettings.RenderScaleX, LumaSettings.GameSettings.RenderScaleY);
  int2 renderSize = int2(round(OutputSize * RenderScale));

  int2 src = min(int2(pos.xy * RenderScale), renderSize - 1);

  outLinearDepth = LinearDepth.Load(int3(src, 0));
  outDepth = Depth.Load(int3(src, 0));
}
