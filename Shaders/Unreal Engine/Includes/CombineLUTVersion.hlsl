#ifndef LUMA_COMBINE_LUT_VERSION
#define LUMA_COMBINE_LUT_VERSION

// Version values are integers: UE 4.11 = 411, UE 5.8 = 508.
// A count of zero means the neutral LUT only; 1..4 adds that many SDR LUTs.
#ifndef LUMA_UE_VERSION
#error Define LUMA_UE_VERSION, for example 411 or 508
#endif
#if !((LUMA_UE_VERSION >= 400 && LUMA_UE_VERSION <= 427) || (LUMA_UE_VERSION >= 500 && LUMA_UE_VERSION <= 509))
#error Unsupported Unreal version
#endif
#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif
#ifndef LUMA_UE_LUT_COUNT
#define LUMA_UE_LUT_COUNT 0
#endif
#if LUMA_UE_LUT_COUNT < 0 || LUMA_UE_LUT_COUNT > 4
#error LUMA_UE_LUT_COUNT must be 0 through 4
#endif
#ifndef LUMA_UE_LEADING_REGISTERS
#define LUMA_UE_LEADING_REGISTERS 0
#endif
#if LUMA_UE_LEADING_REGISTERS < 0 || LUMA_UE_LEADING_REGISTERS > 15 || (LUMA_UE_LEADING_REGISTERS > 0 && (LUMA_UE_VERSION < 400 || LUMA_UE_VERSION > 427))
#error LUMA_UE_LEADING_REGISTERS must be 0 through 15, and only applies to the UE 4.0-4.27 global cbuffer
#endif
#ifndef LUMA_UE_LUT_2D
#define LUMA_UE_LUT_2D 0
#endif
#if LUMA_UE_LUT_2D != 0 && LUMA_UE_LUT_2D != 1
#error LUMA_UE_LUT_2D must be 0 or 1
#endif
#ifndef LUMA_UE_COMPUTE
#define LUMA_UE_COMPUTE 0
#endif
// Size of the combined LUT. UE 4.8-5.1 hard-coded it to 32, both here and in the tonemappers (which Luma patches to match, when changed).
#ifndef LUMA_UE_LUT_SIZE
#define LUMA_UE_LUT_SIZE 32
#endif
#if LUMA_UE_LUT_SIZE != 32 && (LUMA_UE_VERSION < 408 || LUMA_UE_VERSION > 501)
#error LUMA_UE_LUT_SIZE can only be changed in UE 4.8-5.1
#endif
// The stops range of the LUT input log encoding. UE 4.8-5.7 hard-coded it to 14, both here and in the tonemappers (which Luma patches to match, when changed).
#ifndef LUMA_UE_LOG_RANGE
#define LUMA_UE_LOG_RANGE 14.0
#endif
#ifndef CALL_TYPE
#define CALL_TYPE 0
#endif
// Uses the pixel shader cbuffer layout but through a compute shader dispatch
// 5.8+ always uses compute inputs so this has become useless.
#ifndef LUMA_UE_COMPUTE_FROM_PIXEL
#define LUMA_UE_COMPUTE_FROM_PIXEL (CALL_TYPE >= 2)
#endif
// Was 8 until 5.6 but we always force the new size, or override it from code
#ifndef THREADGROUP_SIZE
#define THREADGROUP_SIZE 4
#endif
#ifndef SKIP_TEMPERATURE
#define SKIP_TEMPERATURE 0
#endif
#define LUMA_UE_GEARBOX_OAK (LUMA_UE_VERSION == 420 && (GAME_BORDERLANDS_3 || GAME_TINY_TINAS_WONDERLANDS))
#ifndef OUTPUT_DEVICE_SRGB
#define OUTPUT_DEVICE_SRGB 0
#endif
// Direct LUT HDR uses the committed Gamma Studios type 1 filmic suite.
// Native HDR output devices remain excluded.
#define USE_COLOR_MATRIX 1
#define USE_SHADOW_TINT 1
#define USE_CONTRAST 1
// On desktop SM5 these engine half types are 32-bit floats. Spell out that
// alias so Luma's strict compiler does not need the legacy /Gec option.
#define half float
#define half2 float2
#define half3 float3
#define half4 float4
#endif
