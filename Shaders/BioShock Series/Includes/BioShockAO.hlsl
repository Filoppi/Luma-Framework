// Luma: AO samples the center texel of each 1x1, 2x2 or 4x4 block. Keep the depth and normal taps aligned.
uint2 BioShockAODepthCoord(uint2 pixel, Texture2D depth, RWTexture2D<float> aoDepth)
{
   uint2 size, aoSize;
   depth.GetDimensions(size.x, size.y);
   aoDepth.GetDimensions(aoSize.x, aoSize.y);
   uint scale = (size.y + aoSize.y / 2) / aoSize.y;
   return min(pixel * scale + scale / 2, size - 1);
}

// Luma: Bilinear upsampling weighted by relative view depth. If no depth matches (e.g. grazing surfaces), take the closest one.
float BioShockUpsampleAO(uint2 pixel, Texture2D visibility, Texture2D depth, Texture2D aoDepth, SamplerState pointClamp)
{
   uint2 size, aoSize;
   depth.GetDimensions(size.x, size.y);
   visibility.GetDimensions(aoSize.x, aoSize.y);
   float ao;
   [branch] if (size.y == aoSize.y)
      ao = visibility.Load(int3(pixel, 0)).x;
   else
   {
      float scale = round(float(size.y) / aoSize.y);
      float2 pos = (float2(pixel) - scale * 0.5) / scale;
      float2 uv = (floor(pos) + 1.0) / aoSize;
      float2 f = frac(pos);
      float4 weights = float4(1.0 - f.x, f.x, 1.0 - f.x, f.x) * float4(1.0 - f.yy, f.yy);
      float z = XeGTAO_ScreenSpaceToViewSpaceDepth(depth.Load(int3(pixel, 0)).x);
      float4 distances = abs(aoDepth.GatherRed(pointClamp, uv).wzxy - z) / max(z, 1e-5);
      float4 values = visibility.GatherRed(pointClamp, uv).wzxy;
      weights *= exp2(-64.0 * distances);
      float total = dot(weights, 1.0);
      if (total > 1e-4)
         ao = dot(values, weights) / total;
      else
      {
         float4 closest = float4(distances == min(min(distances.x, distances.y), min(distances.z, distances.w)));
         ao = dot(values, closest) / dot(closest, 1.0);
      }
   }
   return saturate(ao);
}
