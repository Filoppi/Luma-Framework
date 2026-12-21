#ifndef SRC_HILL_ACES_HLSL
#define SRC_HILL_ACES_HLSL

// The game's ACES tonemapper (also baked in its color grading LUTs, with the same 0.822 pow applied on the input before it)

// The fitted RRT+ODT curve, per channel.
// Its negative offset crushes everything below ~0.00325 (~0.00094 before the game's pow) to zero or below, and compresses the shadows above that.
// With "fixShadows", the offset is faded in (smootherstep) over the numerator's range up to 3 times the offset, so the curve stays positive, monotonic and smooth,
// and is identical to the original one above ~0.0083 (~0.0029 before the game's pow), mid gray included.
float3 ACESFittedCurve(float3 color, bool fixShadows = false)
{
  const float shadowOffset = 0.000090537;
  float3 numerator = color * (color + 0.0245786);
  float3 denominator = color * (0.983729 * color + 0.4329510) + 0.238081;
  float3 offsetWeight = 1.0;
  if (fixShadows)
  {
    float3 t = saturate(numerator / (3.0 * shadowOffset));
    offsetWeight = t * t * t * (t * (6.0 * t - 15.0) + 10.0);
  }
  return (numerator - shadowOffset * offsetWeight) / denominator;
}

// Inverse of the original "ACESFittedCurve()" (without the shadows fix), for outputs between 0 and ~0.05,
// where the linear term of the quadratic below is positive and this form of its positive root is stable.
float3 ACESFittedCurveInverse(float3 curveColor)
{
  const float shadowOffset = 0.000090537;
  // (1 - y * 0.983729) * x^2 + (0.0245786 - y * 0.4329510) * x - (shadowOffset + y * 0.238081) = 0
  float3 a = 1.0 - curveColor * 0.983729;
  float3 b = 0.0245786 - curveColor * 0.4329510;
  float3 c = shadowOffset + curveColor * 0.238081;
  return (2.0 * c) / (b + sqrt(b * b + 4.0 * a * c));
}

// sRGB => XYZ => D65_2_D60 => AP1 => RRT_SAT
// Baked with 0.96 RRT input desaturation
static const float3x3 ACESFittedInputMat = {
  { 0.59719, 0.35458, 0.04823 },
  { 0.07600, 0.90834, 0.01566 },
  { 0.02840, 0.13383, 0.83777 }
};
static const float3x3 ACESFittedInputMatInverse = {
  { 1.764740972, -0.6757776782, -0.0889632938 },
  { -0.147027852, 1.1602515117, -0.0132236597 },
  { -0.0363368301, -0.1624364369, 1.198773267 }
};

// Finds the input (in the same space as "color", before the pow) for which the original ACES fit (without blue correction) outputs
// what the one with the shadows fix outputs for "color". It's "color" where the fix doesn't change the curve,
// below that it's higher (where the original curve crushed to black, it's where that crosses zero, ~0.00094 on grey).
float3 FindACESFittedInputForFixedShadowsOutput(float3 color, float powValue)
{
  const float shadowOffset = 0.000090537;
  float3 curveInput = mul(ACESFittedInputMat, pow(abs(color), powValue) * sign(color));
  float3 numerator = curveInput * (curveInput + 0.0245786);
  float3 matchedCurveInput = ACESFittedCurveInverse(ACESFittedCurve(curveInput, true));
  // Only where the fix changed the curve, elsewhere it would only add float errors
  curveInput = numerator < 3.0 * shadowOffset ? matchedCurveInput : curveInput;
  // Saturated colors can go negative through the inverse matrix
  return pow(max(mul(ACESFittedInputMatInverse, curveInput), 0.0), 1.0 / powValue);
}

#ifndef ACES_BLUE_CORRECTION
#define ACES_BLUE_CORRECTION 1
#endif // ACES_BLUE_CORRECTION

// From Stephen Hill
// Luma: optionally extends the curve for HDR. That happens in the space the curve works in (between the two matrices), where it's purely per channel,
// so every channel switches to the extension exactly where its own curve reaches mid gray, without steps.
// "powValue" is the pow the caller applied on the input, the mid gray constants below were found for the game's one (0.822), the extension only meets the curve with that.
float3 ACESFittedAP1(float3 color, bool allowBlueCorrect = true, bool extendForHDR = false, float powValue = 1.0, bool fixShadows = false)
{
  // ODT_SAT => XYZ => D60_2_D65 => sRGB
  // Baked with 0.93 RRT output desaturation
  static const float3x3 ACESOutputMat = {
    { 1.60475, -0.53108, -0.07367 },
    { -0.10208, 1.10813, -0.00605 },
    { -0.00327, -0.07276, 1.07602 }
  };

  // Grey stays grey through the matrices, so these were found numerically on the grey curve (the shadows fix doesn't change it there)
  const float midGrayIn = 0.263146682; // Curve input mapped to mid gray (with the pow)
  const float linearMidGrayIn = 0.197167459; // Same, without the pow
  const float midGraySlope = 0.991893682; // Curve slope at mid gray, against the input without the pow

  color = mul(ACESFittedInputMat, color);
  const float3 uncorrectedColor = color;

#if ACES_BLUE_CORRECTION // Luma: blue correction (as in Unreal Engine)
  // The AP1 blue primary is way beyond the sRGB one, so sRGB blues end up with a lot of AP1 blue and little red and green,
  // which the per channel curve compresses unevenly, skewing their hue (e.g. towards purple) as they get brighter.
  // Pulling red and green towards blue before the curve desaturates blues (as if the blue primary was smaller), and that is undone after it.
  // Grey is unaffected. It fades out in the shadows, where the curve would crush the small red and green values it moved blue into.
  float2 blueCorrectionRG = 1.0;
  const float blueCorrection = 0.6; // Unreal's default
  // Unreal fades it in by the brightest channel ("max3"), but that has a corner wherever two channels cross, which puts a kink in hue gradients (in the shadows, where the fade happens).
  // A p-norm is a smooth maximum (8 is close to the max, at most ~15% above it, with 3 equal channels).
  float3 color8 = color * color; color8 *= color8; color8 *= color8;
  float brightness = sqrt(sqrt(sqrt(color8.r + color8.g + color8.b)));
  float blueCorrectionAmount = blueCorrection * smoothstep(0.0, midGrayIn, brightness);
  if (allowBlueCorrect)
  {
    blueCorrectionRG = lerp(1.0, float2(0.9386393778, 0.8307941329), blueCorrectionAmount);
    color.rg = lerp(color.bb, color.rg, blueCorrectionRG); // Blue remains unchanged
  }
#endif

  float3 curveColor = ACESFittedCurve(color, fixShadows);

  if (extendForHDR)
  {
    // Continue the curve beyond mid gray with its tangent at output mid gray (the display mapping happens later, in the swapchain copy).
    // The input here went through the game's 0.822 pow, which the line undoes, so highlights keep growing linearly with the scene light.
    float3 extendedColor = MidGray + (pow(abs(color), 1.0 / powValue) - linearMidGrayIn) * midGraySlope;
    curveColor = color >= midGrayIn ? extendedColor : curveColor;
  }

#if ACES_BLUE_CORRECTION // Luma: undo the blue correction
  if (allowBlueCorrect)
  {
    curveColor.rg = lerp(curveColor.bb, curveColor.rg, 1.0 / blueCorrectionRG);
#if 0 // Disabled: this hard floor puts a kink (not a step) in gradients of dark saturated blues/violets where it kicks in, and the slightly wider gamut is fine in HDR
    // Dark saturated blues can come out of the round trip with negative red/green, don't let them go lower than the curve would have taken them without it
    curveColor.rg = max(min(ACESFittedCurve(uncorrectedColor, fixShadows).rg, 0.0), curveColor.rg);
#endif
  }
#endif

  color = mul(ACESOutputMat, curveColor);

  return color;
}

#endif // SRC_HILL_ACES_HLSL