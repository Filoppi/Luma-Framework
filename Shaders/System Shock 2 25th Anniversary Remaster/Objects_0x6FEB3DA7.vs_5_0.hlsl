// System Shock 2: 25th Anniversary Remaster - Dark model vertex shader, rigid/jointed objects (DarkMDModel with shape keys): doors, items, weapons...
// A faithful translation of the original (0x6FEB3DA7): with "ENABLE_SS2_MOTION_VECTORS 0" (and SS2_MV_VANILLA_DIFF_ONLY) it compiles to the same instructions.
// Luma: it also outputs the vertex's world position of the previous frame (PREVWORLDPOS0), from the previous draw commands, nodes and shape key
// weights of the same object (t8, t9, t11), for the motion vectors written by the object pixel shaders. Objects without history output the current one.
#include "Includes/DarkModelVS.hlsl"

StructuredBuffer<float4x4> normalNodesArray : register(t3);

#if ENABLE_SS2_MOTION_VECTORS
// The vertex's world position of the previous frame (same skinning as below, previous draw command and nodes).
// "currentOffsetPosition" is this frame's shape key offset of the vertex: when the previous draw command has the same shape key parameters (uniform per
// draw, the common case) it is reused instead of loading and blending the shape keys a second time.
float3 PreviousWorldPosition(int prevIndex, float3 position, uint nTransformID, uint shapeKeyIndex, float3 currentOffsetPosition)
{
	const darkMDDrawCmd_s cmd = prevDrawCommandsArray[prevIndex];
	const DarkModelShapeKeyParams currentSk = drawCommandsArray[nDrawIndex].sk;
	float3 offset_position = currentOffsetPosition;
	if (!(all(cmd.sk.uSKParam == currentSk.uSKParam) && all(cmd.sk.uSKWeight == currentSk.uSKWeight) && cmd.sk.uTexU == currentSk.uTexU))
	{
		const uint shapeKeyID = cmd.sk.uTexU + shapeKeyIndex;
		const uint sk_u = shapeKeyID & (kShapekeys_TextureWidth - 1);
		const uint sk_v = (shapeKeyID >> kShapekeys_TextureWidthShift) << kShapekeys_TexInfoShift;
		offset_position = uTex_tShapeKeyTex.Load(int3(sk_u, sk_v + cmd.sk.uSKParam[0] + 0, 0)).xyz * cmd.sk.uSKWeight[0];
		[loop]
		for (int i = 1; i < 4; i++)
			offset_position += uTex_tShapeKeyTex.Load(int3(sk_u, sk_v + cmd.sk.uSKParam[i] + 0, 0)).xyz * cmd.sk.uSKWeight[i];
	}
	return mul(prevNodesArray[cmd.nTransformStart + nTransformID], float4(position + offset_position, 1.0)).xyz;
}
#endif

void main(
	float3 v0 : ATTRIB0,
	float3 v1 : ATTRIB1,
	float2 v2 : ATTRIB2,
	uint v3 : ATTRIB3,
	uint v4 : ATTRIB4,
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

	uint nTransformID = v3;

	const uint shapeKeyID = drawCommandsArray[nDrawIndex].sk.uTexU + v4;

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

	float4x4 mtxProjModelView = mul(uProjectionMatrix, uModelViewMatrix);
	float4 vertex = float4(v0 + offset_position, 1.0);
	float4 vertexPosition = mul(nodesArray[nTransformStart + nTransformID], vertex);

	float3x3 normalMatrix = (float3x3)normalNodesArray[nTransformStart + nTransformID];

	float3 normalWorldSpace = normalize(mul(normalMatrix, v1 + offset_normal));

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

	o3 = DarkMaterialComputeTexCoord(v2 + offset_uv);

	o2 = vertexPosition.xyz;
	o1 = normalWorldSpace;

	o5 = DarkComputeFog(iFogZonePlusOne, vertexPosition);

	o0 = mul(mtxProjModelView, vertexPosition);

#if ENABLE_SS2_MOTION_VECTORS
	const int prevIndex = SS2MV_ObjectHistoryValid != 0 ? prevDrawIndexRemap[nDrawIndex] : -1;
	o6 = prevIndex >= 0 ? PreviousWorldPosition(prevIndex, v0, nTransformID, v4, offset_position) : vertexPosition.xyz;
#endif
}
