// Motion vectors fill, before DLSS: the pixels no patched scene draw wrote (sky, refused or blended-only ones) keep the sentinel "batman.mv" was
// cleared to at the frame's first scene draw (see "motion_vectors.h"). Those get the camera motion, reprojected from the scene depth (unjittered,
// UV space, previous minus current, as the patched draws write them). Other pixels are left as they are. With the fill off, or no depth to read,
// the sentinel pixels get zero, so DLSS never reads the sentinel.

// Read the sentinel as a float16 test: anything at or above it (NaN included, it fails "< sentinel") is a pixel no draw wrote.
#define MOTION_VECTOR_SENTINEL 65504.0

cbuffer MotionVectorFillConstants : register(b0)
{
   // Current clip space to the previous frame's, row vectors: previous = float4(ndc, 1) * reprojection. It is inverse(current VP) * previous VP,
   // in double on the CPU, so a pixel whose VP's are equal (no camera motion) gets exactly zero: the reprojection is then the identity
   // (its previous clip is its current one), and prev_uv - uv is zero. The identity is also what the fill uses without a camera pair.
   row_major float4x4 reprojection;
   // 1: reproject the sentinel pixels from the depth; 0: only turn them to zero (the toggle is off, or the depth can't be read)
   uint reproject;
   // The render size: the scene (and its motion vectors) fill the top left of the target (render scale), the rest is not read by the upscaler
   uint2 RenderSize;
   uint padding;
};

// The scene's device depth (reversed Z: far = 0), as R32_FLOAT
Texture2D<float> scene_depth : register(t0);
// The motion vector target (UV space, previous minus current)
RWTexture2D<float2> motion_vectors : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
   const uint2 size = RenderSize;
   if (any(id.xy >= size))
      return;
   // A pixel a patched draw wrote stays as it is
   if (motion_vectors[id.xy].x < MOTION_VECTOR_SENTINEL)
      return;
   if (reproject == 0) {
      motion_vectors[id.xy] = float2(0.0, 0.0);
      return;
   }
   // The pixel center, unjittered (the jitter is in the viewport, not in the constants), and its device depth
   const float2 uv = (float2(id.xy) + 0.5) / float2(size);
   const float4 current = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, scene_depth.Load(int3(id.xy, 0)), 1.0);
   const float4 previous = mul(current, reprojection);
   const float2 previous_uv = float2(previous.x / previous.w * 0.5 + 0.5, 0.5 - previous.y / previous.w * 0.5);
   const float2 motion = previous_uv - uv;
   // A point at the camera's plane or a NaN (depth at the far plane) gives zero rather than a NaN
   motion_vectors[id.xy] = isfinite(motion.x) && isfinite(motion.y) ? motion : float2(0.0, 0.0);
}
