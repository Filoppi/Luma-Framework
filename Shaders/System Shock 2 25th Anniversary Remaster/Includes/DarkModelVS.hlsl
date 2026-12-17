#ifndef SS2_DARK_MODEL_VS_HLSL
#define SS2_DARK_MODEL_VS_HLSL

// Shared declarations of the Dark model vertex shaders (Objects_0x6FEB3DA7, Objects_0x7C33A70C, Objects_0x7FCE6D95), as in the game's DarkModel.inc.
// The t3 buffer (normals or quaternions) is declared by each shader, as its type differs; so is t10 (the previous frame's t3) by the shaders that have a t3 quaternion buffer (MM, EMM: "prevQuatArray").
#include "SS2MotionVectors.hlsl"

cbuffer RenderView : register(b0)
{
	float4x4 uProjectionMatrix : packoffset(c0);
	float4x4 uModelViewMatrix : packoffset(c4);
}

cbuffer DarkNewParams : register(b1)
{
	float2 uTerrainScale;
	float2 uLightMapDimensions;
	float uFogStart;
	float uFogEnd;
	int uFogEnabled;
	int nDrawIndex;
	int iFogZonePlusOne;
	int pad0;
	int pad1;
	int pad2;
}

struct DarkMaterialConstants
{
	float3x3 UVMatrix;
	float4 Color;
	float4 Illumination;
	int Shade;
	float LODBias;
	int CubeMap;
	int AlphaIncidenceMap;
	float AlphaIncidenceMaxDist;
	int ColorIncidenceMap;
	float ColorIncidenceMaxDist;
};

cbuffer DarkMaterial_Params : register(b2)
{
	DarkMaterialConstants g_DarkMaterialConsts;
}

struct DarkModelShapeKeyParams
{
	int4 uSKParam;
	float4 uSKWeight;
	int uTexU;
	int pad0;
	int pad1;
	int pad2;
};

struct darkMDDrawCmd_s
{
	DarkModelShapeKeyParams sk;
	float4 ambientColor;
	int nLightStart;
	int nLightBits;
	int nTransformStart;
	float uAlphaRef;
};

struct darkLight_s
{
	float4 pos;
	float4 color;
};

StructuredBuffer<darkLight_s> lightsArray : register(t0);
StructuredBuffer<darkMDDrawCmd_s> drawCommandsArray : register(t1);
StructuredBuffer<float4x4> nodesArray : register(t2);
StructuredBuffer<float4> cellFogZones : register(t4);
Texture2D<float4> uTex_tShapeKeyTex : register(t7);

#if ENABLE_SS2_MOTION_VECTORS
StructuredBuffer<darkMDDrawCmd_s> prevDrawCommandsArray : register(t8);
StructuredBuffer<float4x4> prevNodesArray : register(t9);
Buffer<int> prevDrawIndexRemap : register(t11);
#endif

static const uint kShapekeys_TextureWidth = 4096;
static const uint kShapekeys_TextureWidthShift = 12;
static const uint kShapekeys_TexInfoShift = 1;

float3 ComputeModelVertexLights(float4 v, float3 normalWorldSpace)
{
	int nNearLights = drawCommandsArray[nDrawIndex].nLightBits & 0xFFFF;
	int nFarLights = (drawCommandsArray[nDrawIndex].nLightBits >> 16) & 0xFFFF;
	int nLightStart = drawCommandsArray[nDrawIndex].nLightStart;

	float3 finalColor = drawCommandsArray[nDrawIndex].ambientColor.xyz;

	for (int i = 0; i < nNearLights; i++)
	{
		float3 lightVector = lightsArray[nLightStart + i].pos.xyz - v.xyz;
		float lt = max(0.0, dot(normalWorldSpace, lightVector));
		float d2 = dot(lightVector, lightVector);
		float sign_d2 = sign(d2);
		float distance_faded_lt = lt * (sign_d2 / (d2 + 1.0 - sign_d2));
		finalColor += distance_faded_lt * lightsArray[nLightStart + i].color.xyz;
	}

	int nTotalLights = nNearLights + nFarLights;
	for (int j = nNearLights; j < nTotalLights; j++)
	{
		float3 lightVector = lightsArray[nLightStart + j].pos.xyz;
		float lt = max(0.0, dot(normalWorldSpace, lightVector));
		finalColor += lt * lightsArray[nLightStart + j].color.xyz;
	}
	return finalColor;
}

float4 DarkComputeFog(uint iZonePlusOne, float4 vertexPosition)
{
	if ((uFogEnabled != 0) && (iZonePlusOne != 0))
	{
		float4 worldPos = mul(uModelViewMatrix, vertexPosition);
		float fogDistance = abs(worldPos.z);

		float fogFactor = clamp((uFogEnd - fogDistance) / (uFogEnd - uFogStart), 0.0, 1.0);

		float3 fogColor = cellFogZones[iZonePlusOne - 1].xyz;

		return float4(fogColor, fogFactor);
	}
	else
	{
		return float4(0, 0, 0, 1);
	}
}

float2 DarkMaterialComputeTexCoord(float2 inputUV)
{
	float3 uvCoords = mul(g_DarkMaterialConsts.UVMatrix, float3(inputUV, 1));
	return uvCoords.xy;
}

#endif
