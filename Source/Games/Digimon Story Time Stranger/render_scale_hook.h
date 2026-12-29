#pragma once
// Live render-scale hook for Digimon Story Time Stranger (single TU, included by main.cpp).
// Requires MinHook.h and reshade headers to be included before this file.
// Verified RVAs (exe-relative): view size 0x14029B970, apply view resolution 0x14028B110.
// No byte-signature check existed in the source range, so none is invented here.
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>

struct ViewSizeArg
{
   uint32_t width;
   uint32_t height;
   uint32_t flag;
   uint32_t pad;
};

typedef void* (__fastcall* ViewSizeFn)(void* self, const ViewSizeArg* size);

static ViewSizeFn s_view_size_original = nullptr;
static float s_view_scale = 0.5f;              // scale the engine graph is currently built with
static float s_pending_scale = 0.5f;           // latest slider target (does not touch the graph)
static volatile LONG s_slider_active = 0;      // slider held down this frame (set by ImGui)
static volatile LONG s_slider_active_tick = 0; // GetTickCount() of the last "slider active" report
static volatile LONG s_view_hits = 0;
static volatile LONG s_view_src_w = 0;
static volatile LONG s_view_src_h = 0;
static volatile LONG g_graph_width = 0;
static volatile LONG g_graph_height = 0;
static volatile LONG g_sr_bypass = 0;

// SR bypass forces jitter off in production; the legacy forcejit.txt override is gone.
static bool JitterForcedOff()
{
   return g_sr_bypass != 0;
}

static const char* const s_sr_config_section = "Luma SR";

// Live rebuild state. Replayed at a frame boundary by ApplyPendingViewScale().
static void* volatile s_view_self = nullptr;   // resource 'this' of the last engine call
static volatile LONG s_view_flag = 0;          // its flag field, replayed unchanged
static volatile LONG s_view_thread_id = 0;     // engine thread that last touched the graph
static volatile LONG s_apply_change_tick = 0;  // GetTickCount() of the last slider change
static volatile LONG s_apply_pending = 0;      // slider changed, waiting for debounce
static volatile LONG s_sr_reset_pending = 0;   // one frame of SR history reset after rebuild
static volatile LONG s_sr_cooldown_frames = 0; // SR stays off this many frames after rebuild
static volatile LONG s_sr_recreate_pending = 0;// legacy flag kept for ABI/tooling compatibility
static float s_applied_scale = 0.5f;           // scale the graph was last built with

// Even-aligned scaled dimension, clamped to [64, src] and never above src.
static uint32_t ComputeScaledViewDim(uint32_t src, float scale)
{
   if (scale >= 0.999f)
      return src;
   uint32_t scaled = (uint32_t)((float)src * scale + 0.5f) & ~1u;
   if (scaled < 64u)
      scaled = 64u;
   const uint32_t max_even = src & ~1u;
   if (scaled > max_even)
      scaled = max_even;
   return scaled;
}

static bool ReadIniFloat(const char* key, float& out)
{
   char text[64] = {};
   size_t len = sizeof(text);
   if (!reshade::get_config_value(nullptr, s_sr_config_section, key, text, &len))
      return false;
   char* end = nullptr;
   const double value = strtod(text, &end);
   if (end == text)
      return false;
   out = (float)value;
   return true;
}

// Queued from the ImGui slider; debounced and applied on the present thread.
// Only records the target here: the engine graph keeps s_view_scale until commit.
static void RequestViewScaleChange(float scale)
{
   if (!(scale > 0.05f && scale <= 1.0f))
      return;
   if (fabsf(scale - s_pending_scale) < 0.0005f)
      return;
   s_pending_scale = scale;
   InterlockedExchange(&s_apply_change_tick, (LONG)GetTickCount());
   InterlockedExchange(&s_apply_pending, 1);
}

// Runs on the render thread inside the engine: no logging, no allocation.
static void* __fastcall ViewSizeDetour(void* self, const ViewSizeArg* size)
{
   if (size == nullptr || s_view_size_original == nullptr)
      return nullptr;

   const uint32_t src_w = size->width;
   const uint32_t src_h = size->height;
   InterlockedIncrement(&s_view_hits);
   if (src_w > 16 && src_h > 16)
   {
      InterlockedExchange(&s_view_src_w, (LONG)src_w);
      InterlockedExchange(&s_view_src_h, (LONG)src_h);
      // Keep what a live rebuild needs later: resource object, flag field, engine thread.
      InterlockedExchangePointer(&s_view_self, self);
      InterlockedExchange(&s_view_flag, (LONG)size->flag);
      InterlockedExchange(&s_view_thread_id, (LONG)GetCurrentThreadId());
   }

   if (s_view_scale > 0.05f && s_view_scale < 0.999f && src_w > 16 && src_h > 16)
   {
      ViewSizeArg scaled;
      scaled.width = ComputeScaledViewDim(src_w, s_view_scale);
      scaled.height = ComputeScaledViewDim(src_h, s_view_scale);
      scaled.flag = size->flag;
      scaled.pad = 0;
      InterlockedExchange(&g_graph_width, (LONG)scaled.width);
      InterlockedExchange(&g_graph_height, (LONG)scaled.height);
      return s_view_size_original(self, &scaled);
   }

   InterlockedExchange(&g_graph_width, (LONG)src_w);
   InterlockedExchange(&g_graph_height, (LONG)src_h);
   return s_view_size_original(self, size);
}

// Frame boundary replay of the graph build (present thread only). OnPresent only, never from a
// draw hook: tearing engine resources down while draws are recorded is what crashed in A6.
// Calls the engine's own "apply view resolution" (0x14028B110), which publishes the view,
// clears the composer dirty bit, updates TLS state and drives the window/swapchain resize.
// The hooked view-size function re-applies s_view_scale on the way in, so this passes the
// window size, never the already scaled size (which would scale twice).
// First phase of a live rebuild (present thread only): wait until the slider is released and
// the target has been stable for 350 ms, then hand the parameters to main.cpp, which resets
// transient state, drains the GPU and calls CommitPendingViewScale() without holding locks.
// Called from DrawImGuiSettings every frame the panel is drawn. The timestamp lets a stale
// "still dragging" flag self-heal: if the user closes the overlay mid-drag (Home), ImGui stops
// calling us and the new scale must still apply without reopening the overlay.
static void SetViewScaleSliderActive(bool active)
{
   if (active)
   {
      InterlockedExchange(&s_slider_active_tick, (LONG)GetTickCount());
      InterlockedExchange(&s_slider_active, 1);
   }
   else
   {
      InterlockedExchange(&s_slider_active, 0);
   }
}

static bool ShouldApplyPendingViewScale(float& out_scale, uint32_t& out_src_w, uint32_t& out_src_h,
                                        uint32_t& out_flag)
{
   if (InterlockedCompareExchange(&s_apply_pending, 0, 0) == 0)
      return false;
   if (InterlockedCompareExchange(&s_slider_active, 0, 0) != 0)
   {
      const LONG active_tick = InterlockedCompareExchange(&s_slider_active_tick, 0, 0);
      if ((LONG)GetTickCount() - active_tick < 250)
         return false;
      InterlockedExchange(&s_slider_active, 0); // overlay closed mid-drag; treat as released
   }
   const LONG change_tick = InterlockedCompareExchange(&s_apply_change_tick, 0, 0);
   if (change_tick != 0 && (LONG)GetTickCount() - change_tick < 350)
      return false;

   const float scale = s_pending_scale;
   const LONG src_w = InterlockedCompareExchange(&s_view_src_w, 0, 0);
   const LONG src_h = InterlockedCompareExchange(&s_view_src_h, 0, 0);
   if (s_view_self == nullptr || s_view_size_original == nullptr || src_w <= 16 || src_h <= 16)
   {
      InterlockedExchange(&s_apply_pending, 0);
      return false;
   }
   if (fabsf(scale - s_applied_scale) < 0.0005f)
   {
      InterlockedExchange(&s_apply_pending, 0); // graph already matches the slider
      return false;
   }

   out_scale = scale;
   out_src_w = (uint32_t)src_w;
   out_src_h = (uint32_t)src_h;
   out_flag = (uint32_t)InterlockedCompareExchange(&s_view_flag, 0, 0);
   return true;
}

// Second phase: actually rebuild the engine view. Call without any SR mutex held.
// The hooked view-size function re-applies s_view_scale on the way in, so this passes the
// window size, never the already scaled size (which would scale twice).
// Never touches the DLSS/FSR backend: core's UpdateSettings() rebuilds the feature/context
// cleanly for the new size, while a repeated NGX Shutdown1+Init leaks ~319 MiB per rebuild.
static void CommitPendingViewScale(float scale, uint32_t src_w, uint32_t src_h, uint32_t flag)
{
   const LONG change_tick = InterlockedCompareExchange(&s_apply_change_tick, 0, 0);
   const uint32_t want_graph_w = ComputeScaledViewDim(src_w, scale);
   const uint32_t want_graph_h = ComputeScaledViewDim(src_h, scale);

   s_view_scale = scale;

   ViewSizeArg want;
   want.width = src_w;
   want.height = src_h;
   want.flag = flag;
   want.pad = 0;

   typedef void* (__fastcall* ApplyViewResFn)(const ViewSizeArg* size);
   ApplyViewResFn apply_view_res = (ApplyViewResFn)((char*)GetModuleHandleW(nullptr) +
      (__int64)(0x14028B110ull - 0x140000000ull));
   InterlockedExchange(&g_graph_width, (LONG)want_graph_w);
   InterlockedExchange(&g_graph_height, (LONG)want_graph_h);
   apply_view_res(&want); // engine applies the new view and rewires its camera mirror itself

   s_applied_scale = scale;
   char text[32];
   sprintf_s(text, "%.4f", (double)scale);
   reshade::set_config_value(nullptr, s_sr_config_section, "RenderScale", static_cast<const char*>(text));
   // Only clear the pending flag if no newer slider change arrived during the rebuild.
   if (InterlockedCompareExchange(&s_apply_change_tick, change_tick, change_tick) == change_tick)
      InterlockedExchange(&s_apply_pending, 0);
   InterlockedExchange(&s_sr_reset_pending, 1);   // stale SR history would smear a frame
   InterlockedExchange(&s_sr_recreate_pending, 0);
   InterlockedExchange(&s_sr_cooldown_frames, 6); // settle in pure engine rendering first

   char buffer[160];
   sprintf_s(buffer, "SR: view rebuilt %ux%u (src %ux%u), scale %.4f",
      (unsigned)want_graph_w, (unsigned)want_graph_h, (unsigned)want.width, (unsigned)want.height, (double)scale);
   reshade::log::message(reshade::log::level::info, buffer);
}

static void InstallViewSizeHook()
{
   // Build 110 default: 0.5. [Luma SR] RenderScale is the persisted setting.
   s_view_scale = 0.5f;
   float value = 0.0f;
   if (ReadIniFloat("RenderScale", value) && value > 0.05f && value <= 1.0f)
      s_view_scale = value;
   s_pending_scale = s_view_scale;
   s_applied_scale = s_view_scale;
   InterlockedExchange(&s_slider_active, 0);

   const MH_STATUS initialized = MH_Initialize();
   if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
   {
      reshade::log::message(reshade::log::level::error, "SR: MinHook init failed");
      return;
   }

   HMODULE exe = GetModuleHandleW(nullptr);
   void* target = (char*)exe + (__int64)(0x14029B970ull - 0x140000000ull);
   if (MH_CreateHook(target, (void*)&ViewSizeDetour, (void**)&s_view_size_original) != MH_OK ||
       MH_EnableHook(target) != MH_OK)
   {
      s_view_size_original = nullptr;
      reshade::log::message(reshade::log::level::error, "SR: view hook failed, engine untouched");
      return;
   }

   char buffer[160];
   sprintf_s(buffer, "SR: view size hook at %p, render scale %.4f", target, (double)s_view_scale);
   reshade::log::message(reshade::log::level::info, buffer);
}

static void UninstallViewSizeHook()
{
   HMODULE exe = GetModuleHandleW(nullptr);
   if (exe == nullptr || s_view_size_original == nullptr)
      return;
   void* target = (char*)exe + (__int64)(0x14029B970ull - 0x140000000ull);
   MH_DisableHook(target);
   MH_RemoveHook(target);
   s_view_size_original = nullptr;
}
