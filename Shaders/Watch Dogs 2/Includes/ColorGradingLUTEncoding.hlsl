#ifndef SRC_COLOR_GRADING_LUT_ENCODING_HLSL
#define SRC_COLOR_GRADING_LUT_ENCODING_HLSL

static const float LUTSize = 32.0;
static const float LUTMax = LUTSize - 1.0;

// The game's LUT input encoding: log2, from ~0.0005 (anything below is clipped) to ~30
float3 EncodeLUTInput(float3 color)
{
  return saturate(log2(abs(color)) * 0.0632478595 + 0.690302372); // LUT Log encoding (Abs+Saturate because it's free) (negative values are probably not supported)
}
float3 DecodeLUTInput(float3 color)
{
  return exp2((color - 0.690302372) / 0.0632478595); // LUT Log decoding (this decodes the LUT input back, not necessarily the LUT output, which might be linear already)
}

// The encoding of the blended LUT, the one the tonemapper samples.
#if HIGH_QUALITY_LUT == 2
// The same log2 distribution and peak as the game's, but shifted to start from 0, so nothing is clipped near black.
static const float BlendedLUTMinInput = 0.000518186535; // "DecodeLUTInput(0)"
static const float BlendedLUTLog2MinInput = -10.9142408527; // "log2(BlendedLUTMinInput)"
static const float BlendedLUTLog2Range = 15.8108368459; // "log2(DecodeLUTInput(1) + BlendedLUTMinInput) - BlendedLUTLog2MinInput"
float3 EncodeBlendedLUTInput(float3 color)
{
  return saturate((log2(max(color, 0.0) + BlendedLUTMinInput) - BlendedLUTLog2MinInput) / BlendedLUTLog2Range);
}
float3 DecodeBlendedLUTInput(float3 color)
{
  return max(exp2(color * BlendedLUTLog2Range + BlendedLUTLog2MinInput) - BlendedLUTMinInput, 0.0);
}
#else
float3 EncodeBlendedLUTInput(float3 color) { return EncodeLUTInput(color); }
float3 DecodeBlendedLUTInput(float3 color) { return DecodeLUTInput(color); }
#endif

#endif // SRC_COLOR_GRADING_LUT_ENCODING_HLSL
