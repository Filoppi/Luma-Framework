// System Shock 2: 25th Anniversary Remaster - sprite and particle motion vectors (see "sprite_motion_vectors.h").
// The game's DarkWS shaders (VS 0x9A7F695E; PS 0x3D545ECB alpha test off, 0x56F299D6 alpha test on) plus the motion vector output: the batcher's vertices are
// already in world space, a second vertex stream (slot 1, PREVPOS) holds where each one was last frame. Same colour output as the game's shaders.
// Entry points: "sprite_vs", "sprite_ps" (SS2_SPRITE_ALPHATEST 0 or 1).

#include "Includes/SS2MotionVectors.hlsl"

#ifndef SS2_SPRITE_ALPHATEST
#define SS2_SPRITE_ALPHATEST 0
#endif

// The game's RenderView (rows 0-3 projection, 4-7 view, as its VS reads them)
cbuffer RenderView : register(b0)
{
	float4 ViewRows[8];
}

struct VSInput
{
	float3 pos : ATTRIB0;
	float2 uv : ATTRIB1;
	float4 color : ATTRIB2;
	float3 prevPos : PREVPOS;
};

struct VSOutput
{
	float4 position : SV_Position;
	float2 uv : TEXCOORD0;
	float4 color : COLOR0;
	float3 worldPos : TEXCOORD1;
	float3 prevWorldPos : TEXCOORD2;
};

VSOutput sprite_vs(VSInput input)
{
	// Same operation order as the game's VS (view, then projection)
	float4 view = input.pos.yyyy * ViewRows[5];
	view = ViewRows[4] * input.pos.xxxx + view;
	view = ViewRows[6] * input.pos.zzzz + view;
	view = view + ViewRows[7];
	float4 clip = view.yyyy * ViewRows[1];
	clip = ViewRows[0] * view.xxxx + clip;
	clip = ViewRows[2] * view.zzzz + clip;
	clip = ViewRows[3] * view.wwww + clip;

	VSOutput output;
	output.position = clip;
	output.uv = input.uv;
	output.color = input.color;
	output.worldPos = input.pos;
	output.prevWorldPos = input.prevPos;
	return output;
}

#if SS2_SPRITE_ALPHATEST
cbuffer DarkWS_AlphaTest : register(b0)
{
	float uAlphaRef;
}
#endif

Texture2D<float4> tDefaultTex : register(t0);
SamplerState sDefaultTex : register(s0);

struct PSOutput
{
	float4 color : SV_Target0;
	float2 motion : SV_Target1;
};

PSOutput sprite_ps(VSOutput input)
{
	float4 texel = tDefaultTex.Sample(sDefaultTex, input.uv);
#if SS2_SPRITE_ALPHATEST
	clip(texel.a - uAlphaRef);
#endif
	PSOutput output;
	output.color = texel * input.color;
	output.motion = 0.0;
	if (SS2MV_Enabled != 0)
		output.motion = SS2MV_Motion(input.worldPos, input.prevWorldPos);
	return output;
}
