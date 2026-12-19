#include "../Includes/Common.hlsl"
#include "../Includes/DICE.hlsl"
#include "../Includes/Reinhard.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"

Texture2D<float4> lutTexture : register(t1);
Texture2D<float4> sceneTexture : register(t0);

SamplerState s1_s : register(s1);
SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0)
{
  float4 cb0[5];
}

#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif

// TODO: test with this off, it will probably look better (though we'd need to add hue restoration)
#ifndef ENABLE_LUT_EXTRAPOLATION
#define ENABLE_LUT_EXTRAPOLATION 1
#endif

// The no LUT branch of the tonemapper was empty, just a texture copy
#define HAS_LUT (!_DD377C05)
// If true, we are using a modern RGB grading lut, otherwise it's a 1D "contrast" LUT (re-applied to each channel)
#define HAS_RGB_LUT (_845B2CFD || _9CBB3D2D)
#define HAS_BRIGHTNESS_CONTRAST (_12E5FE2B || _845B2CFD)
#define HAS_SATURATION (_12E5FE2B || _871453FD)

// Gamma space in and out. 0-1 range in and out.
float4 SampleVanillaLUT(float3 sceneColor)
{
#if HAS_RGB_LUT
  // Note: Vanilla floors the blue slice so it incurs into extra quantization.
  const uint lutSize = asuint(cb0[4].x);
  const float3 coord = saturate(sceneColor.rgb) * (lutSize - 1); // Luma: added saturate on source in case the texture was upgraded to FLOAT
  const float2 uv = (float2(coord.r + floor(coord.b) * lutSize, coord.g) + 0.5) / cb0[3].zw;
  return lutTexture.SampleLevel(s0_s, uv, 0);
#else // !HAS_RGB_LUT
  // Note: Vanilla was using a nearest neighbor sampler (and still does here), which butchered detail beyond 8bit (that's why the LUT input colors (UVs) didn't acknowledge the half texel offset).
  float4 redLUT = lutTexture.Sample(s0_s, float2(sceneColor.r, 0.125)).rgba;
  float4 greenLUT = lutTexture.Sample(s0_s, float2(sceneColor.g, 0.375)).rgba;
  float4 blueLUT = lutTexture.Sample(s0_s, float2(sceneColor.b, 0.625)).rgba;
  return float4(redLUT.r, greenLUT.g, blueLUT.b, 1.0);
#endif // HAS_RGB_LUT
}

void main(
  float4 v0 : SV_POSITION0,
  float2 v1 : TEXCOORD0,
  float2 w1 : TEXCOORD1,
  out float4 o0 : SV_Target0)
{
  const bool vanilla = !ENABLE_LUMA || (ShouldForceSDR(w1.xy, true) && LumaSettings.DisplayMode == 1);

#if _DD377C05 
  float4 sceneColor = sceneTexture.SampleLevel(s0_s, w1.xy, 0);
#else // !_DD377C05
  float4 sceneColor = sceneTexture.SampleLevel(s1_s, w1.xy, 0);
#endif // _DD377C05
  if (vanilla)
  {
    sceneColor = saturate(sceneColor);
  }
  
  float3 linearSceneColor = gamma_to_linear(sceneColor.rgb, GCT_MIRROR);
  if (!vanilla)
  {
    FixColorGradingLUTNegativeLuminance(linearSceneColor); // Fix up any possible invalid luminance that might have made it here, before we pass through LUT etc (negative values are likely garbage anyway)
    sceneColor.rgb = linear_to_gamma(linearSceneColor, GCT_MIRROR);
  }

  float3 gradedSceneColor = sceneColor.rgb;
  float3 gradedSceneColorLinear = linearSceneColor.rgb;
  
#if HAS_LUT

  float brightness = cb0[2].x;
  float contrast = cb0[2].y;
  float saturation = cb0[2].z;

#if HAS_RGB_LUT

  if (!vanilla)
  {
    const uint lutSize = asuint(cb0[4].x);

#if 0 // Copy of some code in the non "HAS_RGB_LUT" path
    float3 tonemappedSceneColorLinear = saturate(linearSceneColor);
#else
    float clipShoulderStart = MidGray;
    float clipHighlightsHardness = 1.0;
    float3 tonemappedSceneColorLinear = saturate(Reinhard::ReinhardAdvanced(linearSceneColor, clipShoulderStart, FLT_MAX, 1.0, clipHighlightsHardness));
#endif

#if 1 // TODO: it'd probably be better to tonemap "linearSceneColor" per channel before doing the SDR LUT reprojection on it, so the ratios on highlights apply similarly, however doing hue restoration before it is probably good enough
    // Keep some of the hue the LUT gave the "clipped" SDR highlights.
    static const float hueRestore = 0.333; // Breaks highlights due to clipping
    static const float chromaRestore = 0.2;
    gradedSceneColorLinear = RestoreHueAndChrominance(gradedSceneColorLinear, tonemappedSceneColorLinear, hueRestore, chromaRestore);
#endif

    float3 tonemappedSceneColorGamma = linear_to_gamma(tonemappedSceneColorLinear);

#if 1 // Emulate the blue flooring error from the game, without the same quantization. This is arguable, we don't know if the intended look had this blue reduction or not.
    float lutMax = lutSize - 1.0;
    float blueOffset = 0.5 / lutMax;
    float weight = saturate(min(tonemappedSceneColorGamma.b, 1.0 - tonemappedSceneColorGamma.b) * lutMax);
    tonemappedSceneColorGamma.b -= blueOffset * weight; // Don't port this back to "tonemappedSceneColorLinear" or it wouldn't reproject in "RestorePostProcessFromBlack"
#endif

    // The games uses a 32^3 LUTs packed horizontally.
    const float3 tonemappedGradedSceneColorLinear = gamma_to_linear(SampleLUT(lutTexture, s0_s, tonemappedSceneColorGamma, lutSize, true));
    const float4 gradedBlack = lutTexture.Load(int3(0, 0, 0));
    const static float raisedBlacksCorrection = 0.5; // TODO: expose for all usages
    gradedSceneColorLinear = RestorePostProcessFromBlack(gradedSceneColorLinear, tonemappedSceneColorLinear, tonemappedGradedSceneColorLinear, gamma_to_linear(gradedBlack.rgb), raisedBlacksCorrection);

    sceneColor.a = gradedBlack.a; // TODO: expand "SampleLUT" to return float4, instead of using the black sample alpha!!! It's probably unnecessary after tonemapping anyway (the LUT is all 1 on alpha)
  }

#else // !HAS_RGB_LUT

  // The game uses a 256x4 LUT, with the horizontal axis being contrast, and each vertical line being a different color (rgb, 4th axis is unknown, seems never used, probably just to make the texture res even)
  float lutWidth;
  float lutHeight;
  lutTexture.GetDimensions(lutWidth, lutHeight);
  float xScale = (lutWidth - 1.f) / lutWidth;
  float xOffset = 1.f / (2.f * lutWidth);
  if (vanilla)
  {
    xScale = 1.0;
    xOffset = 0.0;
  }
  
#if !ENABLE_LUT_EXTRAPOLATION

  // Same as the "HAS_RGB_LUT" path (duplicated for now): tonemap the HDR scene to SDR, run it through the LUT, and re-apply the LUT changes onto the HDR scene
  if (!vanilla)
  {
    float clipShoulderStart = MidGray;
    float clipHighlightsHardness = 1.0; // 2 would look more similar to clipping but can be too harsh!
    float3 tonemappedSceneColorLinear = saturate(Reinhard::ReinhardAdvanced(linearSceneColor, clipShoulderStart, FLT_MAX, 1.0, clipHighlightsHardness));

#if 1
    // Keep some of the hue the LUT gave the "clipped" SDR highlights.
    static const float hueRestore = 0.333; // Breaks highlights due to clipping
    static const float chromaRestore = 0.2;
    gradedSceneColorLinear = RestoreHueAndChrominance(gradedSceneColorLinear, tonemappedSceneColorLinear, hueRestore, chromaRestore);
#endif

    // One row per channel (rows 0 1 2, out of 4)
    float3 tonemappedGradedSceneColorGamma;
#if 1 // Smooth the 8 bit quantization steps of the LUT (each texel is replaced by the average of its neighbors), they cause banding otherwise
    tonemappedGradedSceneColorGamma = Sample1DLUTWithSmoothing(lutTexture, lutWidth - 1.0, linear_to_gamma(tonemappedSceneColorLinear), 0, 1, 2).rgb;
#else // Sampled at the texel centers (vanilla used a point sampler without the half texel offset)
    const float3 lutEncodedInput = (linear_to_gamma(tonemappedSceneColorLinear) * xScale) + xOffset;
    tonemappedGradedSceneColorGamma.r = lutTexture.SampleLevel(s1_s, float2(lutEncodedInput.r, 0.125), 0).r;
    tonemappedGradedSceneColorGamma.g = lutTexture.SampleLevel(s1_s, float2(lutEncodedInput.g, 0.375), 0).g;
    tonemappedGradedSceneColorGamma.b = lutTexture.SampleLevel(s1_s, float2(lutEncodedInput.b, 0.625), 0).b;
#endif
    const float3 tonemappedGradedSceneColorLinear = gamma_to_linear(tonemappedGradedSceneColorGamma);

    const float3 gradedBlack = float3(lutTexture.Load(int3(0, 0, 0)).r, lutTexture.Load(int3(0, 1, 0)).g, lutTexture.Load(int3(0, 2, 0)).b); // The first texel is never smoothed
    const static float raisedBlacksCorrection = 0.5;
    gradedSceneColorLinear = RestorePostProcessFromBlack(gradedSceneColorLinear, tonemappedSceneColorLinear, tonemappedGradedSceneColorLinear, gamma_to_linear(gradedBlack), raisedBlacksCorrection);
  }

#else // ENABLE_LUT_EXTRAPOLATION

  float3 lutEncodedInput = sceneColor.rgb;
  float3 lutMin = 0.0;
  float3 lutMax = 1.0;
  if (!vanilla)
  {
    Find1DLUTClippingEdges(lutTexture, 256, 0.0375, 0, 1, 2, lutMin, lutMax); // TODO: move this to the vertex shader or something? It can be extremely slow per pixel, though for now we lowered the max search range so much that it doesn't matter!
#if DEVELOPMENT && 0 // Print purple when LUTs present clipping
    bool eq = false;
#if 0 // Disable the double checked testing, this is only needed to verify "Find1DLUTClippingEdges" is working properly!
    bool rEq = abs(lutTexture.Load(int3(0, 0, 0)).r - lutTexture.Load(int3(1, 0, 0)).r) <= 0.001;
    bool gEq = abs(lutTexture.Load(int3(0, 1, 0)).g - lutTexture.Load(int3(1, 1, 0)).g) <= 0.001;
    bool bEq = abs(lutTexture.Load(int3(0, 2, 0)).b - lutTexture.Load(int3(1, 2, 0)).b) <= 0.001;
    eq = rEq || gEq || bEq;
#endif
    if (any(lutMin != 0.0) || any(lutMax != 1.0) || eq)
    {
      o0 = float4(1, 0, 1, 1);
      return;
    }
#endif // DEVELOPMENT
  }
  // Compress the input to be 100% within the LUT clipping range. Some LUTs clipped inputs like 1 2 and 3 (out of 255) to 0 in this game. Possibly the same for highlights (but mirrored).
  // Note that this might expand the gamut, possibly in weird ways!
  lutEncodedInput = remap(lutEncodedInput, 0, 1, lutMin, lutMax);

  gradedSceneColor = Sample1DLUTWithExtrapolation(lutTexture, s1_s, lutEncodedInput, 0, 1, 2, 0, 1, 2, 3, false, !vanilla, !vanilla).rgb;

  // Re-expand the LUT output from its clipping range, to the full range, preventing colors from clipping. This possibly generates a wider gamut too.
  gradedSceneColor = remap(gradedSceneColor, lutMin, lutMax, 0, 1);

  // Hues correction
  if (!vanilla)
  {
    float4 redBlackLUT = lutTexture.Sample(s1_s, float2((0 * xScale) + xOffset, 0.125)).rgba;
    float4 greenBlackLUT = lutTexture.Sample(s1_s, float2((0 * xScale) + xOffset, 0.375)).rgba;
    float4 blueBlackLUT = lutTexture.Sample(s1_s, float2((0 * xScale) + xOffset, 0.625)).rgba;
    float3 gradedBlackColorLinear = gamma_to_linear(float3(redBlackLUT.r, greenBlackLUT.g, blueBlackLUT.b));

// Draw purple if the LUT is pre-clipped (e.g. going full black before the min input point, and going full white before the max input point).
// We don't care for the case where LUTs don't reach 1 on the max input point, because LUT extrapolation will take care of the rest.
// And the case where the min input point is raised beyond 0, is already handled below.
#if TEST && 0 // TODO: add min/max scaling to LUTs to unclip them (because this happens!)
    float redBlackPlus1LUT = lutTexture.Load(float3(1, 0, 0)).r;
    float greenBlackPlus1LUT = lutTexture.Load(float3(1, 1, 0)).g;
    float blueBlackPlus1LUT = lutTexture.Load(float3(1, 2, 0)).b;

    float redWhiteMinus1LUT = lutTexture.Load(float3(lutWidth - 2, 0, 0)).r;
    float greenWhiteMinus1LUT = lutTexture.Load(float3(lutWidth - 2, 1, 0)).g;
    float blueWhiteMinus1LUT = lutTexture.Load(float3(lutWidth - 2, 2, 0)).b;

    if (redBlackPlus1LUT <= FLT_MIN || greenBlackPlus1LUT <= FLT_MIN  || blueBlackPlus1LUT <= FLT_MIN || redWhiteMinus1LUT >= (1.0 - FLT_MIN) || greenWhiteMinus1LUT >= (1.0 - FLT_MIN) || blueWhiteMinus1LUT >= (1.0 - FLT_MIN))
    {
      o0 = float4(1, 0, 1, 1);
      return;
    }
#endif // TEST

    float lutMidGreyIn = 0.75; // Customize it (bad naming)
    float4 redMidGreyLUT = lutTexture.Sample(s1_s, float2((lutMidGreyIn * xScale) + xOffset, 0.125)).rgba;
    float4 greenMidGreyLUT = lutTexture.Sample(s1_s, float2((lutMidGreyIn * xScale) + xOffset, 0.375)).rgba;
    float4 blueMidGreyLUT = lutTexture.Sample(s1_s, float2((lutMidGreyIn * xScale) + xOffset, 0.625)).rgba;
    float3 gradedMidGreyColorLinear = gamma_to_linear(float3(redMidGreyLUT.r, greenMidGreyLUT.g, blueMidGreyLUT.b));

    gradedSceneColorLinear = gamma_to_linear(gradedSceneColor, GCT_MIRROR);
    FixColorGradingLUTNegativeLuminance(gradedSceneColorLinear.rgb); // Fix up invalid LUT extrapolation colors (it has no concept of luminance given that it works by channel)

    // Fix potentially raised LUT floor
    float3 blackFloorFixColorLinear = gradedSceneColorLinear - (gradedBlackColorLinear * (1.0 - saturate(gradedSceneColorLinear * 10.0)));
    float3 blackFloorFixColorOklab = Oklab::linear_srgb_to_oklab(blackFloorFixColorLinear);
    float3 gradedSceneColorOklab = Oklab::linear_srgb_to_oklab(gradedSceneColorLinear);
    gradedSceneColorOklab.x = lerp(gradedSceneColorOklab.x, blackFloorFixColorOklab.x, 2.0 / 3.0); // Keep the hue and chrominance of the raised/tinted shadow, but restore much of the original shadow level for contrast
    gradedSceneColorLinear = Oklab::oklab_to_linear_srgb(gradedSceneColorOklab);

#if 0 // Clipping is too extreme here, any bright highlight would turn to full white, loosing hue nuance and breaking gradients (especially due to hue restoration below)
    float3 tonemappedGradedSceneColorLinear = saturate(gradedSceneColorLinear);
#else
    float clipShoulderStart = MidGray; // Higher looks more like clipping but is too harsh.
    float clipHighlightsHardness = 1.0; // 2 would look more similar to clipping but can be too harsh!
    float3 tonemappedGradedSceneColorLinear = saturate(Reinhard::ReinhardAdvanced(gradedSceneColorLinear, clipShoulderStart, FLT_MAX, 1.0, clipHighlightsHardness)); // We could gamut map here but it's unlikely to make a difference or look closer to vanilla
#endif

    float minChrominanceChange = 0.8; // Mostly desaturation for now, we only want the hue shifts (e.g. turning white into yellow)
    float maxChrominanceChange = FLT_MAX; // Setting this to 1 works too, it prevents the clipped color from boosting saturation, however, that's very unlikely to happen
    float3 clippedColorOklab = Oklab::linear_srgb_to_oklab(tonemappedGradedSceneColorLinear);
    float hueStrength = 0.0;
    float chrominanceStrength = 0.8 * saturate(clippedColorOklab.x); // Desaturate bright colors more
    gradedSceneColorLinear = RestoreHueAndChrominance(gradedSceneColorLinear, tonemappedGradedSceneColorLinear, hueStrength, chrominanceStrength, minChrominanceChange, maxChrominanceChange);
    // TODO: just increase blowout later?
    
    hueStrength = 0.8; // Never restore hue to 100%, it messes up
    // Restore the highlights color filter on new highlights, this helps avoiding turning highlights to pure white/yellow
    hueStrength *= max(saturate(clippedColorOklab.x) - (2.0 / 3.0), 0.0) * 3.0;
#if 0 // Disabled as this is arguable, the hue check below is likely enough already. This would also prevent restoring the hue of very bright pure colors which isn't right.
    // As we get overly bright, diminish the hue restoration as there would be no hue, SDR would be fully clipped
    float oklabBrightnessStart = 1.0;
    float oklabBrightnessRangeAfterStart = 1.0;
    hueStrength *= 1.0 - saturate((gradedSceneColorOklab.x - oklabBrightnessStart) / oklabBrightnessRangeAfterStart);
#endif

#if 1
    // Don't restore hue on near greyscale colors, it'd get messed up
    const float sdrMax = max3(tonemappedGradedSceneColorLinear);
    const float sdrSaturation = (sdrMax - min3(tonemappedGradedSceneColorLinear)) / max(sdrMax, 1e-6);
    float restorationWeight = smoothstep(0.005, 0.333, sdrSaturation);
    if (DVS1) // TODO
    hueStrength *= restorationWeight;
#endif

    gradedSceneColorLinear = RestoreHueAndChrominance(gradedSceneColorLinear, gradedMidGreyColorLinear, hueStrength, 0.0);
  }

#endif // !ENABLE_LUT_EXTRAPOLATION

#endif // HAS_RGB_LUT

  if (!vanilla)
  {
#if HAS_SATURATION
    // Luma: fixed slightly wrong BT.709 luminance, and calculating it in linear
#if 0 // Linearly blended saturation (doesn't look close to vanilla)
    float gradedSceneColorLuminance = GetLuminance(gradedSceneColorLinear);
    gradedSceneColorLinear = lerp(gradedSceneColorLuminance, gradedSceneColorLinear, pow(saturation, 0.5)); // Do an arbitrary pow on saturation to align it with vanilla
    gradedSceneColor = linear_to_gamma(gradedSceneColorLinear, GCT_MIRROR);
#elif 1 // Keep blending it in gamma, saturation in linear looks very different (even if it'd look better)
    float gradedSceneColorLuminance = linear_to_gamma1(max(GetLuminance(gradedSceneColorLinear), 0.0));
    gradedSceneColor = linear_to_gamma(gradedSceneColorLinear, GCT_MIRROR);
    gradedSceneColor = lerp(gradedSceneColorLuminance, gradedSceneColor, saturation);
#else // ~Vanilla saturation, looks about the same as the improved one above
    gradedSceneColor = linear_to_gamma(gradedSceneColorLinear, GCT_MIRROR);
    float gradedSceneColorLuminance = GetLuminance(gradedSceneColor);
    gradedSceneColor = lerp(gradedSceneColorLuminance, gradedSceneColor, saturation);
#endif
#else // !HAS_SATURATION
    gradedSceneColor = linear_to_gamma(gradedSceneColorLinear, GCT_MIRROR);
#endif // HAS_SATURATION

#if HAS_BRIGHTNESS_CONTRAST

    gradedSceneColor *= brightness; // Applying this in linear or gamma space is the same (we need to convert "brightness" to linear too if we want to apply it in linear space)
  
    float contrastMidPoint = 0.5;
#if 1 // Better matches vanilla, given that it also increases saturation

    gradedSceneColor = ((gradedSceneColor - contrastMidPoint) * contrast) + contrastMidPoint;

#else // Luma modern contrast method that doesn't raise blacks not generate invalid colors

	  // Empirical value to match the original game constrast formula look more.
	  // This has been carefully researched and applies to both positive and negative contrast.
#if 0 // Keep doing it in gamma space, it should be all right (it will boost saturation too)
    gradedSceneColor = linear_to_gamma(gradedSceneColor, GCT_MIRROR);
    contrastMidPoint = gamma_to_linear1(contrastMidPoint);
#endif
	  const float adjustedContrast = pow(contrast, 1.25); // The pow was set to 2 in Starfield Luma but looks neutral at ~1 here.
	  // Do abs() to avoid negative power, even if it doesn't make 100% sense, these formulas are fine as long as they look good
	  gradedSceneColor = pow(abs(gradedSceneColor) / contrastMidPoint, adjustedContrast) * contrastMidPoint * sign(gradedSceneColor);
#if 0
    gradedSceneColor = gamma_to_linear(gradedSceneColor, GCT_MIRROR);
#endif

#endif

#endif // HAS_BRIGHTNESS_CONTRAST
  }
  else
  {
    float4 gradedSceneColor4 = SampleVanillaLUT(sceneColor.rgb);
    gradedSceneColor = gradedSceneColor4.rgb;
#if HAS_RGB_LUT // The LUT overrides the alpha output too in this permutation
    sceneColor.a = gradedSceneColor4.a;
#endif // HAS_RGB_LUT

#if HAS_SATURATION
    float gradedSceneColorLuminance = dot(gradedSceneColor, float3(0.22,0.707,0.071)); // Wrong luminance vector, doesn't sum up to 1 either
    gradedSceneColor = lerp(gradedSceneColorLuminance, gradedSceneColor, saturation);
#endif // HAS_SATURATION
  
#if HAS_BRIGHTNESS_CONTRAST
    gradedSceneColor *= brightness; // Game brightness slider, goes from 0.1 to 2.0, possibly affected by other things too (causes raw clipping in native SDR, but in Luma it's ok in SDR and HDR, still, it's better left at default as it works in gamma space). It's also weird that brightness was done before contrast, as the contrast center doesn't shift...
    gradedSceneColor = ((gradedSceneColor - 0.5) * contrast) + 0.5; // Note that this will generate invalid colors and colors beyond the Rec.709 gamut
#endif // HAS_BRIGHTNESS_CONTRAST
  }

#endif // HAS_LUT

#if ENABLE_LUMA
  gradedSceneColorLinear = gamma_to_linear(gradedSceneColor, GCT_MIRROR);
#if defined(ENABLE_COLOR_GRADING) && !ENABLE_COLOR_GRADING // Undo color grading
  float3 sceneColorLinear = gamma_to_linear(sceneColor.rgb, GCT_MIRROR);
  float colorGradingStrength = 0.0;
  gradedSceneColorLinear = lerp(sceneColorLinear, gradedSceneColorLinear, colorGradingStrength);
#endif

  const float paperWhite = LumaSettings.GamePaperWhiteNits / sRGB_WhiteLevelNits;
  const float peakWhite = LumaSettings.PeakWhiteNits / sRGB_WhiteLevelNits;
  if (vanilla)
  {
    gradedSceneColorLinear = saturate(gradedSceneColorLinear); // This isn't even needed really
  }
#if 0 // TODO: disabled as videos are HDR to begin with so they can happily go through the other path HDR path below! We can clean the c++ side code.
  // AutoHDR on videos
  else if (LumaData.CustomData1)
  {
    gradedSceneColorLinear = PumboAutoHDR(gradedSceneColorLinear, lerp(sRGB_WhiteLevelNits, 400.0, LumaData.CustomData3), LumaSettings.GamePaperWhiteNits);
  }
#endif
  // TODO: try Reinhard for all. it seems next to identical?
  else if (LumaSettings.DisplayMode == 1)
  {
    // The game doesn't have many bright highlights, the dynamic range is relatively low, this helps alleviate that.
    // All values found empyrically
    float normalizationPoint = 0.02;
    float fakeHDRIntensity = 0.4;
    
    float3 fakeHDRColor = FakeHDR(gradedSceneColorLinear, normalizationPoint, fakeHDRIntensity, 0.0); // TODO: try boosting saturation here
    
    // Boost saturation
    float highlightsSaturationIntensity = 0.25; // Anything more is deep fried.
    float luminanceTonemap = saturate(Reinhard::ReinhardAdvanced(GetLuminance(gradedSceneColorLinear), MidGray, FLT_MAX, 1.0).x);
    fakeHDRColor = Oklab::linear_srgb_to_oklab(fakeHDRColor);
    fakeHDRColor.yz *= lerp(1.0, max(pow(luminanceTonemap, 1.0 / DefaultGamma) + 0.5, 1.0), highlightsSaturationIntensity); // Arbitrary formula
	  fakeHDRColor = Oklab::oklab_to_linear_srgb(fakeHDRColor);
    
    gradedSceneColorLinear = lerp(gradedSceneColorLinear, fakeHDRColor, LumaData.CustomData3);

#if 1 // More perceptually accurate and better expands into BT.2020
    gradedSceneColorLinear = Oklab::linear_srgb_to_oklab(gradedSceneColorLinear);
    gradedSceneColorLinear.yz *= 1.0 + LumaData.CustomData4;
    gradedSceneColorLinear = Oklab::oklab_to_linear_srgb(gradedSceneColorLinear);
#else
    gradedSceneColorLinear = Saturation(gradedSceneColorLinear, 1.0 + LumaData.CustomData4);
#endif

    bool perChannel = true; // There's little difference in this game beside is some very bright scenes (e.g. lava), and per channel looks a lot closer to vanilla
    DICESettings settings = DefaultDICESettings(perChannel ? DICE_TYPE_BY_CHANNEL_PQ : DICE_TYPE_BY_LUMINANCE_PQ_CORRECT_CHANNELS_BEYOND_PEAK_WHITE);
    settings.Mirrored = true; // Do DICE mirrored to better handle excessive saturation through negative numbers (it generally makes no difference)
    gradedSceneColorLinear = DICETonemap(gradedSceneColorLinear * paperWhite, peakWhite, settings) / paperWhite;
    
#if GAMUT_MAPPING_TYPE == 0
    gradedSceneColorLinear = BT2020_To_BT709(CorrectOutOfRangeColor(BT709_To_BT2020(gradedSceneColorLinear), true, false, 0.5, peakWhite / paperWhite, 0.0, CS_BT2020));
#endif

#if ENABLE_DITHERING // HDR only, it's hard to see it in SDR
    static const float HDR10_MaxWhite = HDR10_MaxWhiteNits / sRGB_WhiteLevelNits;
    gradedSceneColorLinear = Linear_to_PQ(gradedSceneColorLinear * paperWhite / HDR10_MaxWhite, GCT_MIRROR);
    ApplyDithering(gradedSceneColorLinear, w1.xy, true, 1.0, DITHERING_BIT_DEPTH, LumaSettings.FrameIndex, true); // 9 bit dither seems to be the best balance
    gradedSceneColorLinear = PQ_to_Linear(gradedSceneColorLinear, GCT_MIRROR) / paperWhite * HDR10_MaxWhite;
#endif
  }
  else
  {
    float shoulderStart = LumaData.CustomData1 ? 0.75 : MidGray; // On lava mid grey looks great, in other places 0.75 or so might do.
    float3 gradedSceneColorLinearLuminanceTM = RestoreLuminance(gradedSceneColorLinear, Reinhard::ReinhardAdvanced(GetLuminance(gradedSceneColorLinear), shoulderStart, FLT_MAX, peakWhite / paperWhite).x, true);
    float3 gradedSceneColorLinearChannelTM = Reinhard::ReinhardAdvanced(gradedSceneColorLinear, shoulderStart, FLT_MAX, peakWhite / paperWhite);
#if 0 // Test: SDR clip
    gradedSceneColorLinear = saturate(gradedSceneColorLinear);
#elif 1 // Most accurate to Vanilla, however also inherits some of its defects, but the art is made for it, at least when we are constraned to the SDR range
    gradedSceneColorLinear = gradedSceneColorLinearChannelTM;
#elif 1 // Looks average on lava
    gradedSceneColorLinear = gradedSceneColorLinearLuminanceTM;
#else // Looks terrible on lava
    // Restore per channel chrominance on luminance TM
    gradedSceneColorLinear = RestoreHueAndChrominance(gradedSceneColorLinearLuminanceTM, gradedSceneColorLinearChannelTM, 0.0, 0.8);
#endif

#if GAMUT_MAPPING_TYPE == 0 && 0 // Looks bad with "RestoreHueAndChrominance". Not needed with "gradedSceneColorLinearChannelTM".
    float desaturationVsDarkeningRatio = DVS1; // 0.5
    gradedSceneColorLinear = CorrectOutOfRangeColor(gradedSceneColorLinear, true, true, desaturationVsDarkeningRatio, peakWhite / paperWhite);
#endif
  }

#if UI_DRAW_TYPE == 2
  gradedSceneColorLinear *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
#endif // UI_DRAW_TYPE == 2

  gradedSceneColor = linear_to_gamma(gradedSceneColorLinear, GCT_MIRROR);
#endif // ENABLE_LUMA
  
  o0.xyz = gradedSceneColor;
  o0.w = sceneColor.a;
  
  o0 = ApplyFP16StoreRoundingCorrection(o0);
}