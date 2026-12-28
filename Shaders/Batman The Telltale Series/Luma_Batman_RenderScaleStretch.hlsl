// Render scale: stretches a render size buffer (the top left sub-rect of the texture) to the texture's full size, point sampled (depths and packed
// depth / AO values must not blend). Run once right after the upscaler for every render size buffer the later passes read (see "main.cpp").
// "STRETCH_DEPTH" 0: a colour copy (RTV), 1: a depth copy (SV_Depth, drawn with the depth comparison "always").

cbuffer StretchConstants : register(b0)
{
   // The sub-rect's size over the texture's size (output pixel -> source pixel)
   float2 Ratio;
   // The sub-rect's size in pixels (the last pixel the source reads is Extent - 1)
   float2 Extent;
};

#ifndef STRETCH_DEPTH
#define STRETCH_DEPTH 0
#endif

#if STRETCH_DEPTH
Texture2D<float> Source : register(t0);

void main(float4 pos : SV_Position, out float outDepth : SV_Depth)
{
   const int2 src = min(int2(floor(pos.xy * Ratio)), int2(Extent) - 1);
   outDepth = Source.Load(int3(src, 0));
}
#else
Texture2D<float4> Source : register(t0);

float4 main(float4 pos : SV_Position) : SV_Target0
{
   const int2 src = min(int2(floor(pos.xy * Ratio)), int2(Extent) - 1);
   return Source.Load(int3(src, 0));
}
#endif
