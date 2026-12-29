#pragma once

// HDR swapchain/color-space helpers for Digimon Story Time Stranger.
// Included by main.cpp after "../../Core/core.hpp" (single translation unit).

static reshade::api::effect_runtime* s_main_effect_runtime = nullptr;
static int s_hdr_enforce_frames = 0;

static void ResetHdrEnforceCountdown(int frames = 8)
{
   InterlockedExchange(reinterpret_cast<volatile LONG*>(&s_hdr_enforce_frames), frames);
}

static void OnDigimonInitEffectRuntime(reshade::api::effect_runtime* runtime)
{
   s_main_effect_runtime = runtime;
}
static void OnDigimonReShadePresent(reshade::api::effect_runtime* runtime)
{
   s_main_effect_runtime = runtime;
}
static void OnDigimonDestroyEffectRuntime(reshade::api::effect_runtime* runtime)
{
   if (s_main_effect_runtime == runtime)
      s_main_effect_runtime = nullptr;
}
static void OnDigimonDestroySwapchain(reshade::api::swapchain* swapchain, bool /*resize*/)
{
   if (s_main_effect_runtime != nullptr &&
       swapchain != nullptr &&
       s_main_effect_runtime->get_back_buffer_count() > 0 &&
       swapchain->get_back_buffer_count() > 0 &&
       s_main_effect_runtime->get_back_buffer(0).handle == swapchain->get_back_buffer(0).handle)
   {
      s_main_effect_runtime = nullptr;
   }
}
static void RegisterHdrSwapchainEvents()
{
   reshade::register_event<reshade::addon_event::init_effect_runtime>(OnDigimonInitEffectRuntime);
   reshade::register_event<reshade::addon_event::reshade_present>(OnDigimonReShadePresent);
   reshade::register_event<reshade::addon_event::destroy_effect_runtime>(OnDigimonDestroyEffectRuntime);
   reshade::register_event<reshade::addon_event::destroy_swapchain>(OnDigimonDestroySwapchain);
}
static void UnregisterHdrSwapchainEvents()
{
   reshade::unregister_event<reshade::addon_event::init_effect_runtime>(OnDigimonInitEffectRuntime);
   reshade::unregister_event<reshade::addon_event::reshade_present>(OnDigimonReShadePresent);
   reshade::unregister_event<reshade::addon_event::destroy_effect_runtime>(OnDigimonDestroyEffectRuntime);
   reshade::unregister_event<reshade::addon_event::destroy_swapchain>(OnDigimonDestroySwapchain);
}

// Called by DigimonSTTSGame::OnInitSwapchain right after Core's OnInitSwapchain.
static void SyncSwapchainColorSpaceOnInit(reshade::api::swapchain* swapchain)
{
   ResetHdrEnforceCountdown(8);
   if (swapchain == nullptr)
      return;
   if (swapchain_format_upgrade_type != TextureFormatUpgradesType::AllowedEnabled ||
       swapchain_upgrade_type <= SwapchainUpgradeType::None)
      return;

   DXGI_COLOR_SPACE_TYPE color_space;
   reshade::api::color_space rs_color_space;
   if (swapchain_upgrade_type == SwapchainUpgradeType::scRGB)
   {
      color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
      rs_color_space = reshade::api::color_space::extended_srgb_linear;
   }
   else if (hdr_enabled_display)
   {
      color_space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
      rs_color_space = reshade::api::color_space::hdr10_st2084;
   }
   else
   {
      color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
      rs_color_space = reshade::api::color_space::srgb_nonlinear;
   }
   IDXGISwapChain* native_swapchain = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native());
   if (native_swapchain == nullptr)
      return;
   com_ptr<IDXGISwapChain3> swapchain3;
   if (FAILED(native_swapchain->QueryInterface(&swapchain3)) || swapchain3.get() == nullptr)
      return;
   if (FAILED(swapchain3->SetColorSpace1(color_space)))
      return;

   // SpecialK and ReShade use this private data GUID to track the current swap chain color space.
   constexpr GUID SKID_SwapChainColorSpace = { 0x18b57e4, 0x1493, 0x4953, { 0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x5, 0xe5 } };
   swapchain3->SetPrivateData(SKID_SwapChainColorSpace, sizeof(color_space), &color_space);
   if (s_main_effect_runtime != nullptr)
      s_main_effect_runtime->set_color_space(rs_color_space);
}

// HDR10 color space guard: the game resets the swapchain color space to G22_NONE_P709 right
// after CreateSwapChainForHwnd (0x1402EF297) when its own HDR option is off. Re-assert PQ/BT.2020
// (or G22 in SDR mode) and HDR10 metadata before presenting whenever it drifts or after init.
static void EnforceHdr10SwapchainState(const DeviceData& device_data, bool force = false)
{
   if (swapchain_format_upgrade_type != TextureFormatUpgradesType::AllowedEnabled ||
       swapchain_upgrade_type != SwapchainUpgradeType::HDR10)
      return;

   reshade::api::swapchain* swapchain = nullptr;
   if (!device_data.swapchains.empty())
      swapchain = *device_data.swapchains.begin();

   const bool want_hdr10 = hdr_enabled_display && cb_luma_global_settings.DisplayMode != DisplayModeType::SDR;
   const DXGI_COLOR_SPACE_TYPE want_dxgi = want_hdr10
      ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
      : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
   const reshade::api::color_space want_rs = want_hdr10
      ? reshade::api::color_space::hdr10_st2084
      : reshade::api::color_space::srgb_nonlinear;

   static float s_last_paper = -1.f;
   static float s_last_peak = -1.f;
   static DXGI_COLOR_SPACE_TYPE s_last_logged_cs = (DXGI_COLOR_SPACE_TYPE)-1;
   const bool meta_changed = s_hdr_paper_white != s_last_paper || s_hdr_peak_white != s_last_peak;
   const LONG countdown = InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&s_hdr_enforce_frames), 0, 0);
   bool cs_mismatch = false;
   if (swapchain != nullptr)
      cs_mismatch = swapchain->get_color_space() != want_rs;
   const bool enforce_cs = force || countdown > 0 || cs_mismatch;
   if (!enforce_cs && !meta_changed)
      return;
   if (countdown > 0)
      InterlockedDecrement(reinterpret_cast<volatile LONG*>(&s_hdr_enforce_frames));

   IDXGISwapChain* native_swapchain = swapchain != nullptr ? reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()) : nullptr;
   if (native_swapchain == nullptr)
      return;
   com_ptr<IDXGISwapChain3> swapchain3;
   HRESULT hr_cs = S_OK;
   if (FAILED(native_swapchain->QueryInterface(&swapchain3)) || swapchain3.get() == nullptr)
      return;

   bool did_set_cs = false;
   if (enforce_cs)
   {
      hr_cs = swapchain3->SetColorSpace1(want_dxgi);
      if (SUCCEEDED(hr_cs))
      {
         constexpr GUID SKID_SwapChainColorSpace = { 0x18b57e4, 0x1493, 0x4953, { 0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x5, 0xe5 } };
         swapchain3->SetPrivateData(SKID_SwapChainColorSpace, sizeof(want_dxgi), &want_dxgi);
         did_set_cs = true;
         if (s_main_effect_runtime != nullptr)
            s_main_effect_runtime->set_color_space(want_rs);
      }
   }

   HRESULT meta_hr = S_OK;
   if (want_hdr10 && (enforce_cs || meta_changed))
   {
      com_ptr<IDXGISwapChain4> swapchain4;
      meta_hr = native_swapchain->QueryInterface(&swapchain4);
      if (SUCCEEDED(meta_hr) && swapchain4.get() != nullptr)
      {
         DXGI_HDR_METADATA_HDR10 meta = {};
         // Standard BT.2020 primaries and D65 white point (units of 1/50000).
         meta.RedPrimary[0] = 35400;   meta.RedPrimary[1] = 14600;
         meta.GreenPrimary[0] = 8500;  meta.GreenPrimary[1] = 39850;
         meta.BluePrimary[0] = 6550;   meta.BluePrimary[1] = 2300;
         meta.WhitePoint[0] = 15635;   meta.WhitePoint[1] = 16450;
         float peak_clamped = s_hdr_peak_white;
         if (peak_clamped < 400.f) peak_clamped = 400.f;
         if (peak_clamped > 10000.f) peak_clamped = 10000.f;
         meta.MaxMasteringLuminance = (UINT)peak_clamped; // units of 1 nit
         meta.MinMasteringLuminance = 10;                 // units of 0.0001 nit => 0.001 nit
         float peak_meta = s_hdr_peak_white > 0.f ? s_hdr_peak_white : 0.f;
         if (peak_meta > 65535.f) peak_meta = 65535.f;
         float paper_meta = s_hdr_paper_white > 0.f ? s_hdr_paper_white : 0.f;
         if (paper_meta > 65535.f) paper_meta = 65535.f;
         meta.MaxContentLightLevel = (UINT16)peak_meta;       // units of 1 nit
         meta.MaxFrameAverageLightLevel = (UINT16)paper_meta; // units of 1 nit
         meta_hr = swapchain4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(meta), &meta);
      }
      else
         meta_hr = E_NOINTERFACE;
   }
   s_last_paper = s_hdr_paper_white;
   s_last_peak = s_hdr_peak_white;

   if (did_set_cs && (want_dxgi != s_last_logged_cs || cs_mismatch))
   {
      reshade::log::message(reshade::log::level::info, want_hdr10
         ? "Digimon STTS: enforced HDR10 swapchain color space (PQ/BT.2020)."
         : "Digimon STTS: enforced SDR swapchain color space (sRGB).");
      s_last_logged_cs = want_dxgi;
   }
}
