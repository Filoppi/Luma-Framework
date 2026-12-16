// Luma: Slice directions spread evenly around the view vector, for XeGTAO and VB-GTAO (as in GT-VBAO).
#ifndef LUMA_XEGTAO_VIEW_CENTERED_SLICES_HLSL
#define LUMA_XEGTAO_VIEW_CENTERED_SLICES_HLSL

// Luma: XeGTAO and VB-GTAO share the slice geometry before the horizon or bitmask integration.
// Enabling view-centered slices leaves VISIBILITY_BITMASK unchanged.
#ifndef XE_GTAO_VIEW_CENTERED_SLICES
#define XE_GTAO_VIEW_CENTERED_SLICES (!XE_GTAO_CUSTOM_VIEWSPACE_POSITION)
#endif
#if XE_GTAO_VIEW_CENTERED_SLICES && XE_GTAO_CUSTOM_VIEWSPACE_POSITION
#error "XE_GTAO_VIEW_CENTERED_SLICES needs the default linear view space reconstruction"
#endif

#if XE_GTAO_VIEW_CENTERED_SLICES
// Returns the unit view space direction at "angle" (given as cos and sin) around the view vector, orthogonal to it.
// The frame is the screen center's (x right, y up, view vector (0, 0, -1)), turned by the shortest rotation onto "viewVec".
// At the screen center this matches the screen space slices, (cos, sin, 0).
float3 XeGTAO_ViewCenteredSliceDirection(float3 viewVec, float cosAngle, float sinAngle)
{
   // Rotation from (0, 0, -1) to viewVec, applied to the x and y axes. viewVec faces the camera, so 1 - viewVec.z is never near 0.
   const float k = rcp(1.0 - viewVec.z);
   const float xy = -viewVec.x * viewVec.y * k;
   const float3 axisX = float3(1.0 - viewVec.x * viewVec.x * k, xy, viewVec.x);
   const float3 axisY = float3(xy, 1.0 - viewVec.y * viewVec.y * k, viewVec.y);
   return axisX * cosAngle + axisY * sinAngle;
}

// Luma: Project the slice tangent into pixel space using the signed XY change per pixel at unit depth.
float2 XeGTAO_ProjectSlice(float3 sliceDir, float3 pixCenterPos, float2 viewMulPixelSize)
{
   return normalize((sliceDir.xy * pixCenterPos.z - pixCenterPos.xy * sliceDir.z) / viewMulPixelSize);
}
#endif

#endif
