#pragma once

// Halton (2,3) camera jitter applied to the GPU copy of RenderView (VS cb0) so CPU motion vector history stays unjittered.

#include <atomic>
#include <cmath>
#include <cstdint>

namespace SS2Jitter
{
   inline std::atomic<bool> g_requested = false;
   inline bool g_toggle = false;
   inline uint32_t g_phases_override = 0;
   inline float g_fallback_width = 0.f;
   inline float g_fallback_height = 0.f;

   inline uint32_t g_patched_writes_last_frame = 0;
   inline uint32_t g_skipped_ortho_last_frame = 0;
   inline uint32_t g_index_last_frame = 0;

   struct State
   {
      float pixels[2] = {};
      uint32_t phases = 8;
   };
   inline State g_current;
   inline std::atomic<uint32_t> g_patched_writes = 0;
   inline std::atomic<uint32_t> g_skipped_ortho = 0;
   inline uint32_t g_frame = 0;

   inline bool IsActive()
   {
      return g_requested.load(std::memory_order_relaxed) || g_toggle;
   }

   inline uint32_t GetJitterPhases()
   {
      return g_current.phases;
   }
   // Pixel offset in [-0.5, 0.5] (x right, y down).
   inline void GetJitterPixels(float& x, float& y)
   {
      x = g_current.pixels[0];
      y = g_current.pixels[1];
   }

   inline uint32_t ComputePhases()
   {
      if (g_phases_override > 0)
         return g_phases_override;
      return uint32_t((std::max)(std::lrintf(float(SR::GetDefaultJitterPhases())), 1l));
   }

   inline void OnPresent(float scene_width, float scene_height)
   {
      g_patched_writes_last_frame = g_patched_writes.exchange(0);
      g_skipped_ortho_last_frame = g_skipped_ortho.exchange(0);
      g_fallback_width = scene_width;
      g_fallback_height = scene_height;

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
      g_current = next;
      g_index_last_frame = index;
   }

   // Only patch perspective projections (row2.w == -1, row3.w == 0), skipping orthographic HUD projections.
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
