#include "../Includes/Common.hlsl"

cbuffer M_Common_PSConstants_Renderable : register(b5)
{
  float4 mPixTest : packoffset(c0);
  float4 mFinalTint : packoffset(c1);
  float4 mFinalAdd : packoffset(c2);
  float2 mScreenReflectionParams : packoffset(c3);
  float2 mAmbientColorParams : packoffset(c3.z);
}

// Note: this is used for more than just black bars, in some screen space reflections pass
void main(
  float4 v0 : COLOR0,
  float4 v1 : TEXCOORD0,
  out float4 o0 : SV_TARGET0)
{
  float4 r0;
  r0.xyzw = v0.xyzw * mFinalTint.xyzw + mFinalAdd.xyzw;
  o0.xyz = sqrt(r0.xyz);
  o0.w = r0.w;
#if 1 // Luma: disable black bars
if (LumaData.CustomData1 != 0
    // Values for the black bars calls seem to be 0 0 0 0, 1 1 1 1, 0 0 0 0, ....
    && all(v0.xyzw == float4(0.0, 0.0, 0.0, 1.0))
    && all(mFinalTint.xyzw == 1.0)
    && all(mFinalAdd.xyzw == 0.0))
  {
    o0 = 0;
    discard;
  }
#endif
}