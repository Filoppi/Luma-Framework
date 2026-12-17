// System Shock 2: 25th Anniversary Remaster - Dark model vertex shader, enhanced skinned characters (DarkEMMModel: 4 weighted bones with bind offsets and
// shape keys). A faithful translation of the original (0x7FCE6D95): with "ENABLE_SS2_MOTION_VECTORS 0" (and SS2_MV_VANILLA_DIFF_ONLY) it compiles to the same instructions.
// Luma: it also outputs the vertex's world position of the previous frame (PREVWORLDPOS0), from the previous draw command (shape key weights),
// nodes and bind offsets of the same object (t8, t9, t10, t11), for the motion vectors written by the object pixel shaders. Objects without
// history output the current one.
#include "Includes/DarkModelVS.hlsl"

StructuredBuffer<float4> quatArray : register(t3);
#if ENABLE_SS2_MOTION_VECTORS
StructuredBuffer<float4> prevQuatArray : register(t10);
#endif

void main(
	float3 v0 : ATTRIB0,
	float2 v1 : ATTRIB1,
	float3 v2 : ATTRIB2,
	uint4 v3 : ATTRIB3,
	float4 v4 : ATTRIB4,
	uint v5 : ATTRIB5,
	out float4 o0 : SV_POSITION0,
	out float3 o1 : NORMAL0,
	out float3 o2 : FRAGCOORD0,
	out float2 o3 : TEXCOORD0,
	out float4 o4 : COLOR0,
	out float4 o5 : FOG0
#if ENABLE_SS2_MOTION_VECTORS
	, out float3 o6 : PREVWORLDPOS0
#endif
	)
{
	int nTransformStart = drawCommandsArray[nDrawIndex].nTransformStart;

	const uint shapeKeyID = drawCommandsArray[nDrawIndex].sk.uTexU + v5;

	const uint sk_u = shapeKeyID & (kShapekeys_TextureWidth - 1);
	const uint sk_v = (shapeKeyID >> kShapekeys_TextureWidthShift) << kShapekeys_TexInfoShift;
	float4 cA = uTex_tShapeKeyTex.Load(int3(sk_u, sk_v + drawCommandsArray[nDrawIndex].sk.uSKParam[0] + 0, 0));
	float4 cB = uTex_tShapeKeyTex.Load(int3(sk_u, sk_v + drawCommandsArray[nDrawIndex].sk.uSKParam[0] + 1, 0));

	float3 offset_position = cA.xyz * drawCommandsArray[nDrawIndex].sk.uSKWeight[0];
	float3 offset_normal = cB.xyz * drawCommandsArray[nDrawIndex].sk.uSKWeight[0];
	float2 offset_uv = float2(cA.w, cB.w) * drawCommandsArray[nDrawIndex].sk.uSKWeight[0];

	for (int i = 1; i < 4; i++)
	{
		cA = uTex_tShapeKeyTex.Load(int3(sk_u, sk_v + drawCommandsArray[nDrawIndex].sk.uSKParam[i] + 0, 0));
		cB = uTex_tShapeKeyTex.Load(int3(sk_u, sk_v + drawCommandsArray[nDrawIndex].sk.uSKParam[i] + 1, 0));

		offset_position += cA.xyz * drawCommandsArray[nDrawIndex].sk.uSKWeight[i];
		offset_normal += cB.xyz * drawCommandsArray[nDrawIndex].sk.uSKWeight[i];
		offset_uv += float2(cA.w, cB.w) * drawCommandsArray[nDrawIndex].sk.uSKWeight[i];
	}

	uint4 j = v3;
	float4x4 mtxProjModelView = mul(uProjectionMatrix, uModelViewMatrix);
	float4 vertex = float4(v0 + offset_position, 1.0);
	float4 w = v4;

	float4x4 wM0 = w[0] * nodesArray[nTransformStart + j[0]];
	float4x4 wM1 = w[1] * nodesArray[nTransformStart + j[1]];
	float4x4 wM2 = w[2] * nodesArray[nTransformStart + j[2]];
	float4x4 wM3 = w[3] * nodesArray[nTransformStart + j[3]];

	float4 vtx_0 = mul(wM0, (vertex - quatArray[nTransformStart + j[0]]));
	float4 vtx_1 = mul(wM1, (vertex - quatArray[nTransformStart + j[1]]));
	float4 vtx_2 = mul(wM2, (vertex - quatArray[nTransformStart + j[2]]));
	float4 vtx_3 = mul(wM3, (vertex - quatArray[nTransformStart + j[3]]));

	float4 vertexPosition = (vtx_0 + vtx_1 + vtx_2 + vtx_3);

	float3x3 normalMatrix = (float3x3)(wM0 + wM1 + wM2 + wM3);

	float3 normalWorldSpace = normalize(mul(normalMatrix, v2 + offset_normal));

	bool shade = g_DarkMaterialConsts.Shade == 1;
	float3 lightColor;
	if (shade)
	{
		lightColor = ComputeModelVertexLights(vertexPosition, normalWorldSpace);
	}

	float4 finalColor = g_DarkMaterialConsts.Color;

	if (shade)
	{
		finalColor.xyz = finalColor.xyz * (lightColor + g_DarkMaterialConsts.Illumination.xyz);
	}
	o4 = finalColor;

	o3 = DarkMaterialComputeTexCoord(v1 + offset_uv);

	o2 = vertexPosition.xyz;
	o1 = normalWorldSpace;

	o5 = DarkComputeFog(iFogZonePlusOne, vertexPosition);

	o0 = mul(mtxProjModelView, vertexPosition);

#if ENABLE_SS2_MOTION_VECTORS
	// The same skinning with the previous frame's draw command (shape key weights), nodes and bind offsets
	const int prevIndex = SS2MV_ObjectHistoryValid != 0 ? prevDrawIndexRemap[nDrawIndex] : -1;
	o6 = vertexPosition.xyz;
	if (prevIndex >= 0)
	{
		const darkMDDrawCmd_s prevCmd = prevDrawCommandsArray[prevIndex];
		// The same shape key parameters as this frame's command (uniform per draw, the common case): reuse this frame's offset
		float3 prevOffsetPosition = offset_position;
		if (!(all(prevCmd.sk.uSKParam == drawCommandsArray[nDrawIndex].sk.uSKParam) && all(prevCmd.sk.uSKWeight == drawCommandsArray[nDrawIndex].sk.uSKWeight) && prevCmd.sk.uTexU == drawCommandsArray[nDrawIndex].sk.uTexU))
		{
			const uint prevShapeKeyID = prevCmd.sk.uTexU + v5;
			const uint prev_sk_u = prevShapeKeyID & (kShapekeys_TextureWidth - 1);
			const uint prev_sk_v = (prevShapeKeyID >> kShapekeys_TextureWidthShift) << kShapekeys_TexInfoShift;
			prevOffsetPosition = uTex_tShapeKeyTex.Load(int3(prev_sk_u, prev_sk_v + prevCmd.sk.uSKParam[0] + 0, 0)).xyz * prevCmd.sk.uSKWeight[0];
			[loop]
			for (int k = 1; k < 4; k++)
				prevOffsetPosition += uTex_tShapeKeyTex.Load(int3(prev_sk_u, prev_sk_v + prevCmd.sk.uSKParam[k] + 0, 0)).xyz * prevCmd.sk.uSKWeight[k];
		}
		const float4 prevVertex = float4(v0 + prevOffsetPosition, 1.0);

		float4 prevPosition = 0.0;
		[unroll]
		for (int b = 0; b < 4; b++)
		{
			const uint prevTransform = prevCmd.nTransformStart + j[b];
			prevPosition += mul(w[b] * prevNodesArray[prevTransform], prevVertex - prevQuatArray[prevTransform]);
		}
		o6 = prevPosition.xyz;
	}
#endif
}
