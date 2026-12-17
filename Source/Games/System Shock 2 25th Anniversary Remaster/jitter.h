#pragma once

// Sub-pixel camera jitter (Halton 2,3) for a future DLSS/FSR consumer. Only the GPU copy of the game's "RenderView" constant buffer (VS cb0) is jittered,
// in "motion_history.h" where its writes are redirected: the CPU shadow keeps the game's unjittered values, so every motion vector path stays unjittered.
// Rows 0-3 are the projection (clip = sum over view space components k of viewPos[k] * row_k): adding ndc * row_k.w to row_k.xy shifts the clip position by
// ndc * clip.w, a constant NDC shift after the divide. Only perspective projections (row2.w == -1, row3.w == 0) are touched, never the HUD's orthographic one.
// Row 52.w = view width and row 53.x = view height (pixels) of the write being patched.

#include <atomic>
#include <cmath>
#include <cstdint>

namespace SS2Jitter
{
   inline bool g_requested = false; // Set by a future super resolution consumer
   inline bool g_toggle = false;    // DEVELOPMENT "MV Jitter": jitter without an upscaler makes the image shake
   inline float g_render_height = 0.f; // 0 = unknown (same as the output)
   inline float g_output_height = 0.f;
   inline uint32_t g_phases_override = 0; // The upscaler's own phase count (0 = the NVIDIA formula below)
   inline float g_fallback_width = 0.f; // The scene size, used if the view size rows of a write are unusable
   inline float g_fallback_height = 0.f;

   // The "jitter.*" counters (MCP): the last finished frame's values
   inline uint32_t g_patched_writes_last_frame = 0;
   inline uint32_t g_skipped_ortho_last_frame = 0;
   inline uint32_t g_index_last_frame = 0;

   struct State
   {
      float pixels[2] = {};
      float ndc[2] = {};
      uint32_t phases = 8;
   };
   inline State g_current;
   inline State g_previous;
   inline std::atomic<uint32_t> g_patched_writes = 0;
   inline std::atomic<uint32_t> g_skipped_ortho = 0;
   inline uint32_t g_frame = 0;

   inline bool IsActive() { return g_requested || g_toggle; }

   inline uint32_t GetJitterPhases() { return g_current.phases; }
   inline uint32_t GetPreviousJitterPhases() { return g_previous.phases; }
   // This frame's (and the previous frame's) offset in pixels ([-0.5, 0.5]) and in NDC (y up)
   inline void GetJitterPixels(float& x, float& y) { x = g_current.pixels[0]; y = g_current.pixels[1]; }
   inline void GetJitterNDC(float& x, float& y) { x = g_current.ndc[0]; y = g_current.ndc[1]; }
   inline void GetPreviousJitterPixels(float& x, float& y) { x = g_previous.pixels[0]; y = g_previous.pixels[1]; }
   inline void GetPreviousJitterNDC(float& x, float& y) { x = g_previous.ndc[0]; y = g_previous.ndc[1]; }

   // The NVIDIA suggested count: 8 * (output height / render height)^2
   inline uint32_t ComputePhases()
   {
      if (g_phases_override > 0)
         return g_phases_override;
      const int base = SR::GetDefaultJitterPhases();
      float ratio = 1.f;
      if (g_render_height > 0.f && g_output_height > 0.f)
         ratio = (std::max)(g_output_height / g_render_height, 1.f);
      return uint32_t((std::max)(std::lrintf(float(base) * ratio * ratio), 1l));
   }

   // Per presented frame. The offset is computed from the pixel offset and the view size at patch time (the view size is per write).
   inline void OnPresent(float scene_width, float scene_height)
   {
      g_patched_writes_last_frame = g_patched_writes.exchange(0);
      g_skipped_ortho_last_frame = g_skipped_ortho.exchange(0);
      g_fallback_width = scene_width;
      g_fallback_height = scene_height;

      g_previous = g_current;
      if (!IsActive())
      {
         g_current = State{};
         g_current.phases = ComputePhases();
         g_index_last_frame = 0;
         return;
      }
      State next;
      next.phases = ComputePhases();
      const uint32_t index = g_frame++ % next.phases;
      next.pixels[0] = SR::HaltonSequence(index, 2);
      next.pixels[1] = SR::HaltonSequence(index, 3);
      if (scene_width > 0.f && scene_height > 0.f)
      {
         next.ndc[0] = 2.f * next.pixels[0] / scene_width;
         next.ndc[1] = -2.f * next.pixels[1] / scene_height;
      }
      g_current = next;
      g_index_last_frame = index;
   }

   // "rows" = rows 0-3 of a RenderView write (16 floats), "view_width"/"view_height" = rows 52.w / 53.x of that write. Returns true if it was jittered.
   inline bool PatchProjectionRows(float* rows, float view_width, float view_height)
   {
      if (!IsActive())
         return false;
      if (rows[2 * 4 + 3] != -1.f || rows[3 * 4 + 3] != 0.f)
      {
         g_skipped_ortho++;
         return false;
      }
      if (!(view_width >= 1.f) || !(view_height >= 1.f))
      {
         view_width = g_fallback_width;
         view_height = g_fallback_height;
      }
      if (!(view_width >= 1.f) || !(view_height >= 1.f))
         return false;
      const float ndc_x = 2.f * g_current.pixels[0] / view_width;
      const float ndc_y = -2.f * g_current.pixels[1] / view_height;
      for (int k = 0; k < 4; k++)
      {
         rows[k * 4 + 0] += ndc_x * rows[k * 4 + 3];
         rows[k * 4 + 1] += ndc_y * rows[k * 4 + 3];
      }
      g_patched_writes++;
      return true;
   }
} // namespace SS2Jitter
