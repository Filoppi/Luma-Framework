#pragma once

// Development-only CPU timers around the draw handlers (see "main.cpp"), exposed as "perf.*" MCP counters.
// Windows headers come from "core.hpp", which must be included first. Draws are assumed to come from one thread; nested scopes overlap (DrawTotal contains the others).

#include <cstdint>

namespace BatmanPerf
{
   enum Timer : uint32_t
   {
      DrawTotal,
      Capture,
      MotionVectors,
      UI,
      Count
   };

   // Average microseconds per frame and average draw handler calls per frame, over the last window (updated in "OnPresent()")
   inline uint32_t g_avg_us[Count] = {};
   inline uint32_t g_draws_avg = 0;

#if DEVELOPMENT
   inline int64_t g_ticks[Count] = {};
   inline uint32_t g_draws_window = 0;
   inline uint32_t g_frames_window = 0;
   constexpr uint32_t window_frames = 128;

   struct Scope
   {
      explicit Scope(Timer timer) : timer(timer)
      {
         LARGE_INTEGER now;
         QueryPerformanceCounter(&now);
         start = now.QuadPart;
      }
      ~Scope()
      {
         LARGE_INTEGER now;
         QueryPerformanceCounter(&now);
         g_ticks[timer] += now.QuadPart - start;
      }
      Scope(const Scope&) = delete;
      Scope& operator=(const Scope&) = delete;

   private:
      Timer timer;
      int64_t start;
   };

   inline void CountDraw()
   {
      g_draws_window++;
   }

   inline void OnPresent()
   {
      if (++g_frames_window < window_frames)
         return;

      LARGE_INTEGER frequency;
      QueryPerformanceFrequency(&frequency);
      for (uint32_t i = 0; i < Count; i++)
      {
         const double us_per_frame = (double)g_ticks[i] * 1000000.0 / (double)frequency.QuadPart / (double)window_frames;
         g_avg_us[i] = (uint32_t)us_per_frame;
         g_ticks[i] = 0;
      }
      g_draws_avg = g_draws_window / window_frames;
      g_draws_window = 0;
      g_frames_window = 0;
   }
#else
   struct Scope
   {
      explicit Scope(Timer)
      {
      }
   };
   inline void CountDraw()
   {
   }
   inline void OnPresent()
   {
   }
#endif
} // namespace BatmanPerf
