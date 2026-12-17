// System Shock 2: 25th Anniversary Remaster - Dark model vertex shader, stretchy skinned characters (DarkMMModel, quaternion rotated vertices).
// A faithful translation of the original (0x7C33A70C): with "ENABLE_SS2_MOTION_VECTORS 0" (and SS2_MV_VANILLA_DIFF_ONLY) it compiles to the same instructions.
// Luma: it also outputs the vertex's world position of the previous frame (PREVWORLDPOS0), from the previous draw command, nodes and quaternions
// of the same object (t8, t9, t10, t11), for the motion vectors written by the object pixel shaders. Objects without history output the current one.
#include "Includes/DarkModelVS.hlsl"

StructuredBuffer<float4> quatArray : register(t3);
#if ENABLE_SS2_MOTION_VECTORS
StructuredBuffer<float4> prevQuatArray : register(t10);
#endif

float4 slerp_from_identity(float4 q2, float t)
{
	float q1_w = 1;
	float dotProduct = q2.w;

	if (dotProduct < 0.0)
	{
		q1_w = -1;
		dotProduct = -dotProduct;
	}

	const float threshold = 0.9995;
	if (dotProduct > threshold)
	{
		float4 nq;
		nq.xyz = q2.xyz * t;
		nq.w = lerp(q1_w, q2.w, t);
		return normalize(nq);
	}

	float theta_0 = acos(dotProduct);
	float theta = theta_0 * t;

	float4 q_perp, result;
	float sin_theta;

	q_perp.xyz = q2.xyz;
	q_perp.w = q2.w - dotProduct * q1_w;
	q_perp = normalize(q_perp);
	sin_theta = sin(theta);

	result.xyz = q_perp.xyz * sin_theta;
	result.w = q1_w * cos(theta) + q_perp.w * sin_theta;

	return result;
}

float3 rotateVector(float4 q, float3 v)
{
	float3 qVector = q.xyz;
	float qScalar = q.w;

	return 2.0 * cross(v * qScalar + cross(v, qVector), qVector) + v;
}

void main(
	float3 v0 : ATTRIB0,
	float2 v1 : ATTRIB1,
	float3 v2 : ATTRIB2,
	uint v3 : ATTRIB3,
	float v4 : ATTRIB4,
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
	float4x4 mtxProjModelView = mul(uProjectionMatrix, uModelViewMatrix);

	float4 q2 = quatArray[nTransformStart + nTransformID];

	float weight = v4;

	float4 q = slerp_from_identity(q2, weight);

	float3 qv = rotateVector(q, v0);

	float4 vertex = float4(qv, 1.0);
	float4 vertexPosition = mul(nodesArray[nTransformStart + nTransformID], vertex);

	float3x3 normalMatrix = (float3x3)nodesArray[nTransformStart + nTransformID];

	float3 normalNodeSpace = rotateVector(q, v2);
	float3 normalWorldSpace = normalize(mul(normalMatrix, normalNodeSpace));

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

	o3 = DarkMaterialComputeTexCoord(v1);

	o2 = vertexPosition.xyz;
	o1 = normalWorldSpace;

	o5 = DarkComputeFog(iFogZonePlusOne, vertexPosition);

	o0 = mul(mtxProjModelView, vertexPosition);

#if ENABLE_SS2_MOTION_VECTORS
	// The same skinning with the previous frame's draw command, nodes and quaternions
	const int prevIndex = SS2MV_ObjectHistoryValid != 0 ? prevDrawIndexRemap[nDrawIndex] : -1;
	o6 = vertexPosition.xyz;
	if (prevIndex >= 0)
	{
		const int prevTransform = prevDrawCommandsArray[prevIndex].nTransformStart + nTransformID;
		// The same quaternion as this frame's (stationary bone): the slerp result is the same, reuse it
		const float4 prevQuat = prevQuatArray[prevTransform];
		const float4 prevQ = all(prevQuat == q2) ? q : slerp_from_identity(prevQuat, weight);
		o6 = mul(prevNodesArray[prevTransform], float4(rotateVector(prevQ, v0), 1.0)).xyz;
	}
#endif
}
