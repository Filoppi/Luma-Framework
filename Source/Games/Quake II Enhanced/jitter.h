#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace Q2Jitter
{
   inline std::atomic<bool> g_requested = false;
   inline bool g_toggle = false;
   inline uint32_t g_phases_override = 0;
   inline float g_scene_width = 0.f;
   inline float g_scene_height = 0.f;
   inline float g_render_height = 0.f;

   inline uint32_t g_patched_writes_last_frame = 0;
   inline uint32_t g_skipped_ortho_last_frame = 0;
   inline uint32_t g_skipped_size_last_frame = 0;
   inline uint32_t g_index_last_frame = 0;

   struct State
   {
      float pixels[2] = {};
      uint32_t phases = 8;
   };
   inline State g_current;
   inline std::atomic<uint32_t> g_patched_writes = 0;
   inline std::atomic<uint32_t> g_skipped_ortho = 0;
   inline std::atomic<uint32_t> g_skipped_size = 0;
   inline uint32_t g_frame = 0;

   inline bool IsActive()
   {
      return g_requested.load(std::memory_order_relaxed) || g_toggle;
   }
   inline uint32_t GetJitterPhases()
   {
      return g_current.phases;
   }
   inline void GetJitterPixels(float& x, float& y)
   {
      x = g_current.pixels[0];
      y = g_current.pixels[1];
   }

   inline uint32_t ComputePhases()
   {
      if (g_phases_override > 0)
         return g_phases_override;
      if (g_render_height >= 1.f && g_scene_height >= 1.f && g_render_height < g_scene_height)
      {
         const float ratio = g_scene_height / g_render_height;
         return uint32_t((std::max)(std::lrintf(float(SR::GetDefaultJitterPhases()) * ratio * ratio), 1l));
      }
      return uint32_t((std::max)(std::lrintf(float(SR::GetDefaultJitterPhases())), 1l));
   }

   inline void OnPresent(float scene_width, float scene_height, float render_height)
   {
      g_patched_writes_last_frame = g_patched_writes.exchange(0);
      g_skipped_ortho_last_frame = g_skipped_ortho.exchange(0);
      g_skipped_size_last_frame = g_skipped_size.exchange(0);
      g_scene_width = scene_width;
      g_scene_height = scene_height;
      g_render_height = (render_height >= 1.f) ? render_height : scene_height;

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

   // Dual-projection shift: applies identical jitter to cur and prev projections so native RT1 MVs cancel it to zero.
   inline bool PatchProjectionRows(float* cur_rows, float* prev_rows, float view_width, float view_height, float scale_x, float scale_y)
   {
      if (!IsActive())
         return false;
      if (cur_rows[2 * 4 + 3] != -1.f || cur_rows[3 * 4 + 3] != 0.f)
      {
         g_skipped_ortho++;
         return false;
      }
      if (g_scene_width >= 1.f && g_scene_height >= 1.f && view_width >= 1.f && view_height >= 1.f)
      {
         if (std::abs(view_width - g_scene_width) > 2.f || std::abs(view_height - g_scene_height) > 2.f)
         {
            g_skipped_size++;
            return false;
         }
      }
      if (!(view_width >= 1.f) || !(view_height >= 1.f))
      {
         view_width = g_scene_width;
         view_height = g_scene_height;
      }
      if (!(view_width >= 1.f) || !(view_height >= 1.f))
         return false;

      const float eff_sx = (scale_x > 0.05f && scale_x <= 1.f) ? scale_x : 1.f;
      const float eff_sy = (scale_y > 0.05f && scale_y <= 1.f) ? scale_y : 1.f;
      const float eff_w = view_width * eff_sx;
      const float eff_h = view_height * eff_sy;

      const float ndc_x = 2.f * g_current.pixels[0] / eff_w;
      const float ndc_y = -2.f * g_current.pixels[1] / eff_h;

      for (int k = 0; k < 4; k++)
      {
         cur_rows[k * 4 + 0] += ndc_x * cur_rows[k * 4 + 3];
         cur_rows[k * 4 + 1] += ndc_y * cur_rows[k * 4 + 3];
      }
      if (prev_rows && prev_rows[2 * 4 + 3] == -1.f && prev_rows[3 * 4 + 3] == 0.f)
      {
         for (int k = 0; k < 4; k++)
         {
            prev_rows[k * 4 + 0] += ndc_x * prev_rows[k * 4 + 3];
            prev_rows[k * 4 + 1] += ndc_y * prev_rows[k * 4 + 3];
         }
      }
      g_patched_writes++;
      return true;
   }
} // namespace Q2Jitter
