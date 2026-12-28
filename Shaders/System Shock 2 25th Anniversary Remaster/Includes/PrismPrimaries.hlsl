// Authored with the Prism Primary Tool (https://oopydoopy.github.io/Prism-Primary-Tool/), Flight-First Oklab, gamut BT.709, strength 1, R 75%/6 deg, G 85%/-2 deg, B 78%/0 deg.
// SS2 primaries for "Includes/Prism.hlsl". Same layout as the PRISM_DEFAULT_* macros there (row-major, 9 values each).

#ifndef SS2_PRISM_PRIMARIES_HLSL
#define SS2_PRISM_PRIMARIES_HLSL

// Pre-tone formation (BT.709 to formation).
#define SS2_PRISM_INSET float3x3( \
	0.722870501f, 0.215897356f, 0.061232142f, \
	0.085309256f, 0.816556990f, 0.098133754f, \
	0.063217175f, 0.172480004f, 0.764302821f)
// Post-tone formation (formation to BT.709).
#define SS2_PRISM_OUTSET float3x3( \
	1.432315985f, -0.364346774f, -0.067969211f, \
	-0.139177176f, 1.294197307f, -0.155020130f, \
	-0.087061946f, -0.261925217f, 1.348987163f)
// Formation RGB to XYZ, corresponding to the inset and outset above.
#define SS2_PRISM_INSET_TO_XYZ float3x3( \
	0.525193347f, 0.265258962f, 0.160003619f, \
	0.198745886f, 0.829186054f, -0.027931941f, \
	-0.071656531f, -0.101749899f, 1.262464180f)

#endif  // SS2_PRISM_PRIMARIES_HLSL
