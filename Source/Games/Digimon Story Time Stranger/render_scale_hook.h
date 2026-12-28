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
static float s_view_scale = 0.5f;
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
static volatile LONG s_sr_recreate_pending = 0;// re-create SR backend for the new render size
static float s_applied_scale = 0.5f;           // scale the graph was last built with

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
static void RequestViewScaleChange(float scale)
{
   if (!(scale > 0.05f && scale <= 1.0f))
      return;
   if (fabsf(scale - s_view_scale) < 0.0005f)
      return;
   s_view_scale = scale;
   InterlockedExchange(&s_apply_change_tick, (LONG)GetTickCount());
   InterlockedExchange(&s_apply_pending, 1);
   char text[32];
   sprintf_s(text, "%.4f", (double)scale);
   reshade::set_config_value(nullptr, s_sr_config_section, "RenderScale", static_cast<const char*>(text));
}

// Runs on the render thread inside the engine: no logging, no allocation.
static void* __fastcall ViewSizeDetour(void* self, const ViewSizeArg* size)
{
   if (size == nullptr || s_view_size_original == nullptr)
      return nullptr;

   const uint32_t src_w = size->width;
   const uint32_t src_h = size->height;
   InterlockedIncrement(&s_view_hits);
   InterlockedExchange(&s_view_src_w, (LONG)src_w);
   InterlockedExchange(&s_view_src_h, (LONG)src_h);
   // Keep what a live rebuild needs later: resource object, flag field, engine thread.
   InterlockedExchangePointer(&s_view_self, self);
   InterlockedExchange(&s_view_flag, (LONG)size->flag);
   InterlockedExchange(&s_view_thread_id, (LONG)GetCurrentThreadId());

   if (s_view_scale > 0.05f && s_view_scale < 0.999f && src_w > 16 && src_h > 16)
   {
      ViewSizeArg scaled;
      scaled.width = (uint32_t)((float)src_w * s_view_scale + 0.5f);
      scaled.height = (uint32_t)((float)src_h * s_view_scale + 0.5f);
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
static void ApplyPendingViewScale()
{
   if (InterlockedCompareExchange(&s_apply_pending, 0, 0) == 0)
      return;
   // Debounce: the slider reports every tick while dragged; rebuild once the
   // value has been stable for a moment instead of once per tick.
   const LONG change_tick = InterlockedCompareExchange(&s_apply_change_tick, 0, 0);
   if (change_tick != 0 && (LONG)GetTickCount() - change_tick < 350)
      return;

   void* self = s_view_self;
   const float scale = s_view_scale;
   const LONG src_w = InterlockedCompareExchange(&s_view_src_w, 0, 0);
   const LONG src_h = InterlockedCompareExchange(&s_view_src_h, 0, 0);
   if (self == nullptr || s_view_size_original == nullptr || src_w <= 16 || src_h <= 16)
   {
      InterlockedExchange(&s_apply_pending, 0);
      return;
   }
   if (fabsf(scale - s_applied_scale) < 0.0005f)
   {
      InterlockedExchange(&s_apply_pending, 0); // graph already matches the slider
      return;
   }

   ViewSizeArg want;
   want.width = (uint32_t)src_w;
   want.height = (uint32_t)src_h;
   want.flag = (uint32_t)InterlockedCompareExchange(&s_view_flag, 0, 0);
   want.pad = 0;
   const uint32_t want_graph_w = (uint32_t)((float)src_w * scale + 0.5f);
   const uint32_t want_graph_h = (uint32_t)((float)src_h * scale + 0.5f);

   typedef void* (__fastcall* ApplyViewResFn)(const ViewSizeArg* size);
   ApplyViewResFn apply_view_res = (ApplyViewResFn)((char*)GetModuleHandleW(nullptr) +
      (__int64)(0x14028B110ull - 0x140000000ull));
   InterlockedExchange(&g_graph_width, (LONG)want_graph_w);
   InterlockedExchange(&g_graph_height, (LONG)want_graph_h);
   apply_view_res(&want); // engine applies the new view and rewires its camera mirror itself

   s_applied_scale = scale;
   InterlockedExchange(&s_apply_pending, 0);
   InterlockedExchange(&s_sr_reset_pending, 1);   // stale SR history would smear a frame
   InterlockedExchange(&s_sr_recreate_pending, 1);// DLSS/FSR state is tied to the old size
   InterlockedExchange(&s_sr_cooldown_frames, 4); // settle in pure engine rendering first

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
   s_applied_scale = s_view_scale;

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
