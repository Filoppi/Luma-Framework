# Spectre color helpers

`Spectre.hlsl` holds standalone LMS color helpers for SDR and HDR. Include it directly:
it has no engine includes, resources, constant buffers or Luma settings dependencies.
All symbols are in the `Spectre` namespace. Unreal's `LumaHDR.hlsl` uses its hue and chroma restoration.

## Color spaces

Colors are linear. RGB inputs are BT.709 (`colorSpace` 0) or BT.2020 (`colorSpace` 1), with a D65 white point,
unless a function takes its own matrices. `colorSpace` is local to these helpers: its values are not Luma's `CS_*` constants.

- `BT709ToLMS`, `BT2020ToLMS`, `AP1ToLMS` (and their inverses) convert to and from the normalized Stockman-Sharpe LMS space.
- `AP1D60ToLMS` and `LMSToAP1D60` do the same for ACES AP1 with its D60 white point (the D60 to D65 adaptation is included).
- `RGBToLMS` and `LMSToRGB` pick the conversion from `colorSpace`, or take custom RGB to XYZ matrices (relative to D65).
- `LMSToMacLeodBoynton` and `MacLeodBoyntonToLMS` convert LMS to a perceptual MacLeod-Boynton space,
  where hue and chroma don't change when the LMS color is scaled.

## Hue, chroma and gamut

- `RestoreHueChromaLuminanceLMS` (and its RGB version `RestoreHueChromaLuminanceRGB`) moves a color's hue, chroma
  and luminance towards the ones of a reference color, each by its own amount (0 to 1).
- `GamutMapPurityMB` reduces chroma until a color is within the target gamut, keeping its perceived luminance and hue.
- `AdvancedGamutMap` gamut maps to a peak white, with the options in `AdvancedGamutMapSettings`
  (see `GetAdvancedGamutMapDefaultSettings()`).

```hlsl
#include "Spectre.hlsl"

// Restore the hue of "reference" on "color" (both linear BT.709)
float3 RestoreHue(float3 color, float3 reference)
{
    return Spectre::RestoreHueChromaLuminanceRGB(0, reference, color, true, 1.0, 0.0, 0.0);
}
```
