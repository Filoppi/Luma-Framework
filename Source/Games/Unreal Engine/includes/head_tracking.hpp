#pragma once

#if defined(LUMA_PREMIUM) && LUMA_PREMIUM
#include "../../../Premium/Games/Unreal Engine/head_tracking.hpp"
#else
// Head tracking isn't available in this version. This keeps the interface used by the camera hook, and never moves the view.

#include <atomic>

namespace UE::HeadTracking
{
   inline constexpr bool supported = false;

   constexpr float default_screen_width_mm = 600.f;
   constexpr float default_viewing_distance_mm = 650.f;

   struct Settings
   {
      std::atomic<bool> enabled = false;
   };
   inline Settings settings;

   // Head position relative to the rest pose, in millimeters
   struct Output
   {
      std::atomic<bool> active = false;
      std::atomic<float> right = 0.f;
      std::atomic<float> up = 0.f;
      std::atomic<float> forward = 0.f; // Towards the screen
      std::atomic<float> viewing_distance = default_viewing_distance_mm; // Of the rest pose from the screen
      std::atomic<float> screen_width = default_screen_width_mm;
   };
   inline Output output;

   inline void Update(bool active) {}
   inline void Recenter() {}
   inline void LoadConfigs(reshade::api::effect_runtime* runtime, const char* section) {}
   inline void DrawSettings(reshade::api::effect_runtime* runtime, const char* section) {}
}
#endif
