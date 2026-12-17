// System Shock 2: 25th Anniversary Remaster (Nightdive KEX engine, native x64 D3D11) Luma mod.

#define GAME_SYSTEM_SHOCK_2_25TH_ANNIVERSARY_REMASTER 1

//// Define all the global "core" defines before including its files: ////

// Enable support for Geometry Shaders (GS), rather rare.
#define GEOMETRY_SHADER_SUPPORT 0

// Enable to stop "You can now attach the debugger" popup.
#define DISABLE_AUTO_DEBUGGER 1

// Report Core asserts in the ReShade overlay log instead of blocking message boxes.
// The shared-texture assert (core.hpp, OnInitResource) fires on a texture opened from another device (e.g. the store overlay) that Luma cannot upgrade; it is informational.
#define PREFER_OVERLAY_MESSAGE_ASSERTS 1

// DLSS/FSR are toggled via the "Luma Properties" page in the project properties (UseLumaNGX/UseLumaFSR).

// Luma Bloom (optional replacement of the game's bloom): core registers the "Bloom ..." passes from "Luma_Bloom_impl.hlsl".
#define ENABLE_BLOOM 1
// Gives "OnDrawOrDispatch()" the original draw in all builds (by default only DEVELOPMENT ones get it): the UI separation fix draws the UI itself
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1

#include "..\..\Core\core.hpp"
#include <mutex>
#include "object_identity.h"
#include "jitter.h"
#include "motion_history.h"
#include "sprite_history.h"
#include "motion_vectors.h"
#include "sprite_motion_vectors.h"
#include "motion_fill.h"
#include "mv_warp_test.h"
#include "scene_depth.h"
#include "super_resolution.h"

struct SS2GameDeviceData final : public GameDeviceData
{
   // Last frame's model buffers, remaps and camera, for the motion vectors (see "motion_history.h")
   SS2MotionHistory::DeviceState motion_history;
   // The motion vector target and the per renderer b10 (see "motion_vectors.h")
   SS2MotionVectors::State motion_vectors;
   // The sprites' previous position stream and cloned input layouts (see "sprite_motion_vectors.h")
   SS2SpriteMotionVectors::State sprite_motion_vectors;
   // The camera motion fill of the pixels no model wrote (see "motion_fill.h")
   SS2MotionFill::State motion_fill;
   // The full scene depth for the upscaler: the world depth saved before the mid frame clear, composited with the view model's (see "scene_depth.h")
   SS2SceneDepth::State scene_depth;
   // The upscaler's output texture and history bookkeeping (see "super_resolution.h")
   SS2SR::State super_resolution;
#if DEVELOPMENT
   // The motion vector acceptance test (see "mv_warp_test.h")
   SS2MVWarpTest::State mv_warp_test;
   uint64_t mv_warp_test_frame = UINT64_MAX; // The frame it last ran in
#endif

   // Guards the lazily created textures and "lightmap_clipped_distances" (never held across draws)
   std::mutex resources_mutex;

   // Luma Bloom
   bool has_drawn_luma_bloom = false;
   bool skipping_game_bloom = false;                  // Luma Bloom replaces the game's: its passes are skipped from its prefilter to the final composite
   ComPtr<ID3D11Texture2D> luma_bloom_source_texture; // Linear, Karis averaged scene (the bloom's input)
   ComPtr<ID3D11UnorderedAccessView> luma_bloom_source_uav;
   ComPtr<ID3D11ShaderResourceView> luma_bloom_source_srv;
   ComPtr<ID3D11ShaderResourceView> srv_luma_bloom; // Core "DrawBloom" mip 0 (half resolution), valid for the current frame

   // HDR lighting: per lightmap atlas, the distance into its clipped discs (see "Luma_SS2_LightmapReconstruct.hlsl"), rebuilt once per frame
   struct LightmapClippedDistance
   {
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11UnorderedAccessView> uav;
      ComPtr<ID3D11ShaderResourceView> srv;
      UINT width = 0;
      UINT height = 0;
      uint64_t last_computed_frame = UINT64_MAX;
      ID3D11ComputeShader* computed_with = nullptr; // Recomputed after a shader reload (only compared)
      uint64_t last_used_frame = 0;
      ComPtr<ID3D11Resource> atlas; // Held, so its address (the key) can't be re-used by another texture while it's cached
   };
   std::unordered_map<ID3D11Resource*, LightmapClippedDistance> lightmap_clipped_distances; // Keyed by the atlas, entries unused for a while are dropped in "OnPresent()"

   // HDR10 output: the game's draws on the swapchain go to this float texture instead (a 10 bit UNORM swapchain would clip the scene at SDR white),
   // which the display composition reads (see "RedirectSwapchainDrawForHDR10()")
   ComPtr<ID3D11Texture2D> hdr10_scene_texture;
   ComPtr<ID3D11RenderTargetView> hdr10_scene_rtv;
   ComPtr<ID3D11ShaderResourceView> hdr10_scene_srv;
   uint64_t frame = 0;

   // XeGTAO, replacing the game's ASSAO (see "Luma_SS2_XeGTAO.hlsl"). The chain runs at full resolution right before the ASSAO apply.
   bool ao_taken_over = false;                    // This frame's ASSAO chain is skipped and ours runs (decided at its first pass, once everything is ready)
   ComPtr<ID3D11ShaderResourceView> ao_depth_srv; // The game's full res depth (first ASSAO pass, PS t0), valid for the current frame
   ComPtr<ID3D11Buffer> ao_assao_cb;              // The game's ASSAO_Params (first ASSAO pass, PS b1), valid for the current frame
   ComPtr<ID3D11Resource> ao_normals_resource;    // The game's view space normals (first ASSAO pass, u4)
   ComPtr<ID3D11ShaderResourceView> ao_normals_srv;
   ComPtr<ID3D11Texture2D> ao_depth_mips_texture; // Linear depth pyramid, 5 mips
   ComPtr<ID3D11UnorderedAccessView> ao_depth_mip_uavs[5];
   ComPtr<ID3D11ShaderResourceView> ao_depth_mips_srv;
   ComPtr<ID3D11Texture2D> ao_working_textures[2]; // AO + edges, R8G8
   ComPtr<ID3D11UnorderedAccessView> ao_working_uavs[2];
   ComPtr<ID3D11ShaderResourceView> ao_working_srvs[2];
   ComPtr<ID3D11Texture2D> ao_final_texture; // The final full res AO, R8
   ComPtr<ID3D11UnorderedAccessView> ao_final_uav;
   ComPtr<ID3D11ShaderResourceView> ao_final_srv;
   ComPtr<ID3D11Buffer> ao_knobs_cb; // "LumaGTAO" in "Luma_SS2_XeGTAO.hlsl" (b11)
   UINT ao_width = 0;
   UINT ao_height = 0;
   // Copy of the scene the ASSAO apply multiplies into, taken just before it (for the AO to leave HDR highlights alone)
   ComPtr<ID3D11Texture2D> ao_scene_copy_texture;
   ComPtr<ID3D11ShaderResourceView> ao_scene_copy_srv;

   // Boost mask: the world and objects shaders write, per pixel, how much of it their boosts above SDR white make up (HDR lighting, HDR reflections,
   // emissives, see "WriteBoostMask()"), so the final composite's hue and saturation correction and the Luma Bloom source leave the boosts alone.
   // Same size as the scene.
   ComPtr<ID3D11Texture2D> boost_mask_texture;
   ComPtr<ID3D11UnorderedAccessView> boost_mask_uav;
   ComPtr<ID3D11ShaderResourceView> boost_mask_srv;
   uint64_t boost_mask_frame = UINT64_MAX;        // The frame it was cleared and written in
   ID3D11Resource* scene_render_target = nullptr; // The world shader's render target this frame (only compared)
};

namespace
{
   // Free texture slot of the final composites that add the bloom (they declare t0 scene and t1 bloom)
   constexpr UINT luma_bloom_slot = 2;
   // Free texture slot of the world shader (it declares t0-t6)
   constexpr UINT lightmap_clipped_distance_slot = 7;
   // Gaussian sigma per bloom mip (in mip texels, so resolution independent). Wider than the Mass Effect Luma mod's { 1.5, 2, 2, 2, 1, 0.5 }:
   // that put half of the bloom within ~3 pixels of the source (the upsample blends each mip 50/50), which read as an outline hugging bright objects.
   // These spread it like the game's own bloom (measured: half of its edge value at ~16 pixels at 1440p).
   constexpr float luma_bloom_sigmas[] = {4.f, 3.f, 3.f, 3.f, 3.f, 3.f};

   // The game's Intel ASSAO passes (see the header of "Luma_SS2_XeGTAO.hlsl"), per frame after the world and objects
   constexpr uint32_t ao_prepare_hash = 0x925ED8E7;    // Prepare depths + normals (1 draw): the normals are written at full resolution
   constexpr uint32_t ao_depth_mips_hash = 0x45375040; // Depth mips (x3)
   constexpr uint32_t ao_generate_hash = 0xB500D766;   // Generate AO (x4, one per interleave layer)
   constexpr uint32_t ao_blur_hash = 0xAD6F8CF2;       // Smart blur (x4)
   constexpr uint32_t ao_apply_hash = 0xDC1397E9;      // Apply (1 draw): multiplies the AO into the scene
   constexpr UINT ao_apply_xegtao_slot = 1;            // Free texture slots of the apply (it declares t0)
   constexpr UINT ao_apply_scene_slot = 2;
   constexpr UINT ao_prepare_normals_uav_slot = 4; // The prepare pass writes its normals to u4 (the outputs 0-3 are render targets)
   constexpr UINT ao_prepare_cbuffer_slot = 1;     // ASSAO_Params in the prepare pass (the apply has it at b0)
   // Boost mask: written by the world and objects shaders (u2 for opaque draws, u3 for blended ones, after the objects' two render targets: the scene
   // and the motion vectors, which a UAV can't share a slot with), read by the final composites (t3, after t0-t2) and the Luma Bloom source (CS t1)
   constexpr UINT boost_mask_uav_slot = 2;
   constexpr UINT boost_mask_composite_slot = 3;
   // HDR10 output: the float scene, read by the display composition (its HLSL hardcodes t64, see "Luma_SS2_DisplayComposition.hlsl").
   // A slot neither the game nor the core's composition (t0-t4) uses, so the binding from the frame's last swapchain draw lasts until "Present()".
   constexpr UINT hdr10_scene_slot = 64;
   constexpr uint32_t dev_bypass_bloom_unboosted_source = 1u << 6; // "SS2_BYPASS_BLOOM_UNBOOSTED_SOURCE" in HDR.hlsl

   // The Dark material shaders (all replaced): world, lightmapped or unlit (bilinear and bicubic lightmap variants), and objects (plain and alpha tested)
   constexpr uint32_t world_pixel_shader_hashes[] = {0x80336E8B, 0xA6CC80BC};
   constexpr uint32_t objects_pixel_shader_hashes[] = {0xF9570072, 0xB93962EF};
   // DEVELOPMENT slider: XeGTAO's darkness dial (visibility ^ power), to calibrate against the game's ASSAO live
   float g_xegtao_final_value_power = 1.f;
   // "Asset Highlight Boost": the boosts above SDR white (light pools, reflections, lamps and screens); off is vanilla
   bool g_highlight_boosts = true;
   // "Auto Boost": the tuned defaults instead of the sliders (both carried over to the display, see "UpdateAppliedHighlightBoosts()")
   bool g_auto_highlight_boosts = true;
   // "Enthusiast Tooltips": technical tooltips instead of the plain ones
   bool g_enthusiast_tooltips = false;
   // HDR output is always HDR10 (PQ BT.2020, 10 bit). The swapchain gets it when a display is in HDR at device creation ("OnInitDevice()"): with Windows
   // HDR off, a PQ swapchain would show a washed out picture, so SDR keeps a 16 bit float (scRGB) one, which Windows shows as SDR.
   bool g_output_hdr10_active = false; // What the swapchain was created with

   // Whether one of the adapter's displays is in HDR (Windows HDR on). Multi monitor: any display of the game's GPU counts.
   bool IsAdapterOutputInHDR(ID3D11Device* native_device)
   {
      ComPtr<IDXGIDevice> dxgi_device;
      ComPtr<IDXGIAdapter> adapter;
      if (FAILED(native_device->QueryInterface(IID_PPV_ARGS(dxgi_device.put()))) || FAILED(dxgi_device->GetAdapter(adapter.put())))
         return false;
      for (UINT i = 0;; i++)
      {
         ComPtr<IDXGIOutput> output;
         if (adapter->EnumOutputs(i, output.put()) == DXGI_ERROR_NOT_FOUND)
            break;
         ComPtr<IDXGIOutput6> output6;
         DXGI_OUTPUT_DESC1 desc = {};
         if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(output6.put()))) && SUCCEEDED(output6->GetDesc1(&desc)) && desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
            return true;
      }
      return false;
   }

   constexpr uint32_t tonemap_type_hash = char_ptr_crc32("TONEMAP_TYPE");

   // The video Auto HDR and deband are toggles: their strength when on
   constexpr float video_auto_hdr_on = 1.f;
   constexpr float video_deband_on = 0.5f;

   // Highlight boosts scaled to the display ("UpdateAppliedHighlightBoosts()").
   // The sliders are what the boosts do on the display they were tuned on. On any other peak or paper white, each boost's reference highlight (a white
   // surface at the deepest light pool, the whitest reflection, the whitest lamp texel) is put at the same perceptual (PQ) position between paper white and
   // the peak that it had there, after the highlight rolloff. The rolloff is strictly increasing, so it's inverted by bisection.
   constexpr double highlight_boosts_reference_peak_nits = 1060.0;
   constexpr double highlight_boosts_reference_paper_white_nits = 203.0;
   constexpr uint32_t dev_bypass_highlight_boosts_peak_scaling = 1u << 7; // "SS2_BYPASS_HIGHLIGHT_BOOSTS_PEAK_SCALING" in HDR.hlsl
   constexpr float reflection_boost_max = 2.f;                            // The slider's top (HDRReflections 1): the reflections' quadratic gets steep, 8 bit cube maps band above it

   // Mirrors "FinalSceneToHDR()": "Tonemap::CInfinityRollOff::Apply()" by max channel, anchored at paper white (1), strength 1.5, in paper whites
   double HighlightRolloff(double x, double peak)
   {
      constexpr double anchor = 1.0;
      constexpr double strength = 1.5;
      peak = (std::max)(peak, 1.001);
      const double distance = x - anchor;
      if (distance <= 0.0)
         return x;
      const double shoulder = peak - anchor;
      const double inverse_position = shoulder / (strength * distance);
      return anchor + shoulder / (strength * inverse_position + std::exp2(-inverse_position));
   }
   // The input that "HighlightRolloff()" maps to "y" (which must be below the peak)
   double InverseHighlightRolloff(double y, double peak)
   {
      if (y <= 1.0)
         return y;
      double low = 1.0, high = 2.0;
      while (HighlightRolloff(high, peak) < y && high < 1e6)
         high *= 2.0;
      for (int i = 0; i < 64; i++)
      {
         const double middle = 0.5 * (low + high);
         (HighlightRolloff(middle, peak) < y ? low : high) = middle;
      }
      return 0.5 * (low + high);
   }
   double NitsToPQ(double nits)
   {
      constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
      const double y = std::pow((std::max)(nits, 0.0) / 10000.0, m1);
      return std::pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
   }
   double PQToNits(double pq)
   {
      constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
      const double p = std::pow((std::max)(pq, 0.0), 1.0 / m2);
      return 10000.0 * std::pow((std::max)(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
   }
   // A highlight at "reference_scale" paper whites (before the rolloff) on the reference display, to the scale that lands at the same perceptual position
   // between paper white and the peak on this one. 1 stays 1, and a display with no headroom gets no boost.
   double ScaleHighlightToDisplay(double reference_scale, double peak_nits, double paper_white_nits)
   {
      if (reference_scale <= 1.0 || paper_white_nits <= 0.0)
         return reference_scale;
      const double peak = peak_nits / paper_white_nits;
      if (peak <= 1.001)
         return 1.0;
      constexpr double reference_peak = highlight_boosts_reference_peak_nits / highlight_boosts_reference_paper_white_nits;
      const double reference_nits = HighlightRolloff(reference_scale, reference_peak) * highlight_boosts_reference_paper_white_nits;
      const double reference_paper_white_pq = NitsToPQ(highlight_boosts_reference_paper_white_nits);
      const double position = (NitsToPQ(reference_nits) - reference_paper_white_pq) / (NitsToPQ(highlight_boosts_reference_peak_nits) - reference_paper_white_pq);
      const double paper_white_pq = NitsToPQ(paper_white_nits);
      const double target_nits = PQToNits(paper_white_pq + position * (NitsToPQ(peak_nits) - paper_white_pq));
      return InverseHighlightRolloff(target_nits / paper_white_nits, peak);
   }
   // What the deepest light pools reach (in gamma space): "GetLightmapHDRScale()" at the 12 texel distance cap of "Luma_SS2_LightmapReconstruct.hlsl"
   double DeepestLightPoolScale(double boost)
   {
      return boost > 0.0 ? 1.0 + boost * (1.0 - std::exp(-0.06 * 12.0 / boost)) : 1.0;
   }

   // The scene's gamma above SDR white (>= 1) to linear and back, as "DecodeForHDR()" and "EncodeLikeDisplayComposition()" do it there:
   // with "GAMMA_CORRECTION_RANGE_TYPE" 1 the excess above 1 follows the vanilla curve (sRGB by default, which is ~4% brighter than gamma 2.2 at 1.5
   // and ~14% at 3), unless "GAMMA_CORRECTION_TYPE" >= 2 (gamma 2.2 throughout).
   bool SceneHighlightsAreSRGB()
   {
      return GetShaderDefineCompiledNumericalValue(GAMMA_CORRECTION_TYPE_HASH) < 2 && GetShaderDefineCompiledNumericalValue(VANILLA_ENCODING_TYPE_HASH) == 0;
   }
   double DecodeSceneHighlight(double gamma, bool srgb)
   {
      gamma = (std::max)(gamma, 1.0);
      return srgb ? std::pow((gamma + 0.055) / 1.055, 2.4) : std::pow(gamma, 2.2);
   }
   double EncodeSceneHighlight(double linear, bool srgb)
   {
      linear = (std::max)(linear, 1.0);
      return srgb ? 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055 : std::pow(linear, 1.0 / 2.2);
   }

   // Mirrors "RemapEmissiveExcess()" in DarkMaterial.hlsl: the emissives' brightness above paper white ("excess", in paper whites) goes through
   // e / (1 + curve * e), which leaves everything up to paper white as it is, has slope 1 there (no kink), and puts the whitest texels
   // ("top_excess") where "UpdateAppliedHighlightBoosts()" wants them. Past them (only possible with an Illumination above 1) it continues linearly.
   double RemapEmissiveExcess(double excess, double curve, double top_excess)
   {
      if (curve == 0.0 || excess <= 0.0)
         return excess;
      const double e = (std::min)(excess, top_excess);
      const double denominator = 1.0 + curve * e;
      return e / denominator + (excess - e) / (denominator * denominator);
   }

   // The settings the game's shaders don't read: plain C++ state, saved in ReShade.ini like the others. The Applied* boosts carry the light pool,
   // reflection and emissive ones over to the shaders (see "UpdateAppliedHighlightBoosts()"), and "AmbientOcclusion" picks the AO the apply reads.
   struct SS2UserSettings
   {
      float HDRLighting;        // 0-1: clipped lightmap reconstruction, boost 0-2 (the dome tends to 1 + boost; the 12 texel distance cap stops it at ~1.51x at 0.5, ~1.60x at 1)
      float HDRReflections;     // 0-1: cube map reflection expansion, max boost 0-2
      float EmissiveBrightness; // 1-4: linear scale of the self-illuminated objects' own light (1 = vanilla)
      float EmissiveHighlights; // 1-10: linear brightness their whitest texels reach (1 = vanilla), see "GetEmissiveBoost()"
      float AmbientOcclusion;   // 0 = the game's ASSAO, 1 = XeGTAO (the user's toggle)
   };
   SS2UserSettings default_user_settings = {};
   SS2UserSettings user_settings = {};

   // Sets the boosts the shaders apply ("Applied*"): none with the Asset Highlight Boost off, the tuned defaults with Auto Boost on, the sliders otherwise,
   // carried over from the reference display to the current peak and paper white (all are 1:1 on the reference display).
   // The light pools and reflections are boosted in the scene's gamma space, the emissives in linear.
   void UpdateAppliedHighlightBoostsValues(const SS2UserSettings& user, CB::LumaGameSettings& settings, float peak_nits, float paper_white_nits, bool scale_to_display)
   {
      const SS2UserSettings& source = g_auto_highlight_boosts ? default_user_settings : user;
      const double light_pool_boost = g_highlight_boosts ? source.HDRLighting * 2.0 : 0.0;
      const double reflection_boost = g_highlight_boosts ? source.HDRReflections * 2.0 : 0.0;
      const float emissive_brightness = g_highlight_boosts ? (std::max)(source.EmissiveBrightness, 1.f) : 1.f;
      const float emissive_highlights = g_highlight_boosts ? (std::max)(source.EmissiveHighlights, 1.f) : 1.f;
      settings.AppliedLightPoolBoost = float(light_pool_boost);
      settings.AppliedReflectionBoost = float(reflection_boost);
      settings.AppliedEmissiveBrightness = emissive_brightness;
      settings.AppliedEmissiveHighlights = emissive_highlights;
      settings.AppliedEmissiveExcessCurve = 0.f;
      if (!scale_to_display)
         return;
      const bool srgb = SceneHighlightsAreSRGB();

      // Light pools: only ever lowered (raising the boost barely moves them, the 12 texel distance cap limits them). A lower boost keeps the edge slope.
      if (light_pool_boost > 0.0)
      {
         const double reference_scale = DecodeSceneHighlight(DeepestLightPoolScale(light_pool_boost), srgb);
         const double target_scale = ScaleHighlightToDisplay(reference_scale, peak_nits, paper_white_nits);
         if (target_scale < reference_scale)
         {
            double low = 0.0, high = light_pool_boost;
            for (int i = 0; i < 48; i++)
            {
               const double middle = 0.5 * (low + high);
               (DecodeSceneHighlight(DeepestLightPoolScale(middle), srgb) < target_scale ? low : high) = middle;
            }
            settings.AppliedLightPoolBoost = float((std::max)(0.5 * (low + high), 1e-3)); // Never 0, which would be "off"
         }
      }
      // Reflections: their whitest texel reaches (1 + boost) in gamma space
      if (reflection_boost > 0.0)
      {
         const double target_scale = ScaleHighlightToDisplay(DecodeSceneHighlight(1.0 + reflection_boost, srgb), peak_nits, paper_white_nits);
         settings.AppliedReflectionBoost = float(std::clamp(EncodeSceneHighlight(target_scale, srgb) - 1.0, 0.0, double(reflection_boost_max)));
      }
      // Emissives: the sliders' boost is applied as set (their whitest texels reach brightness * highlights in linear), then only what's above
      // paper white is remapped, so the parts that stay below it (frames, housings, screen backgrounds) are the same on every display.
      const double emissive_top_excess = double(emissive_brightness) * emissive_highlights - 1.0;
      if (emissive_top_excess > 1e-4)
      {
         const double target_excess = (std::max)(ScaleHighlightToDisplay(1.0 + emissive_top_excess, peak_nits, paper_white_nits) - 1.0, 1e-4);
         settings.AppliedEmissiveExcessCurve = float((emissive_top_excess / target_excess - 1.0) / emissive_top_excess);
      }
   }
} // namespace

// Carries the boosts over to "settings" (see "UpdateAppliedHighlightBoostsValues()"). Returns whether any Applied* value changed (the cbuffer then needs an upload).
bool UpdateAppliedHighlightBoosts(const SS2UserSettings& user, CB::LumaGameSettings& settings, float peak_nits, float paper_white_nits, bool scale_to_display)
{
   const CB::LumaGameSettings previous = settings;
   UpdateAppliedHighlightBoostsValues(user, settings, peak_nits, paper_white_nits, scale_to_display);
   return std::memcmp(&previous, &settings, sizeof(settings)) != 0;
}

class SS2Game final : public Game
{
   static SS2GameDeviceData& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<SS2GameDeviceData*>(device_data.game);
   }

   // Builds the Luma Bloom from the scene the final composite is about to read (PS t0), and returns it in "srv_luma_bloom"
   // "boost_mask_written": the boosts are taken out of the bloom source, so the glow stays the game's (unless the dev bypass is on)
   static void DrawLumaBloom(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, bool boost_mask_written)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      game_device_data.srv_luma_bloom.reset();

      ComPtr<ID3D11ShaderResourceView> srv_scene;
      native_device_context->PSGetShaderResources(0, 1, srv_scene.put());
      const auto source_cs = device_data.native_compute_shaders.find("SS2 Bloom Source CS"_h);
      if (!srv_scene || source_cs == device_data.native_compute_shaders.end() || !source_cs->second)
         return;

      ComPtr<ID3D11Resource> scene_resource;
      srv_scene->GetResource(scene_resource.put());
      ComPtr<ID3D11Texture2D> scene_texture;
      if (FAILED(scene_resource->QueryInterface(scene_texture.put())))
         return;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_texture->GetDesc(&scene_desc);

      // (Re)create the bloom source on resolution changes
      D3D11_TEXTURE2D_DESC source_desc = {};
      if (game_device_data.luma_bloom_source_texture)
         game_device_data.luma_bloom_source_texture->GetDesc(&source_desc);
      if (!game_device_data.luma_bloom_source_texture || source_desc.Width != scene_desc.Width || source_desc.Height != scene_desc.Height)
      {
         game_device_data.luma_bloom_source_srv.reset();
         game_device_data.luma_bloom_source_uav.reset();
         game_device_data.luma_bloom_source_texture.reset();

         source_desc = {};
         source_desc.Width = scene_desc.Width;
         source_desc.Height = scene_desc.Height;
         source_desc.MipLevels = 1;
         source_desc.ArraySize = 1;
         source_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         source_desc.SampleDesc.Count = 1;
         source_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         if (FAILED(native_device->CreateTexture2D(&source_desc, nullptr, game_device_data.luma_bloom_source_texture.put())) || FAILED(native_device->CreateUnorderedAccessView(game_device_data.luma_bloom_source_texture.get(), nullptr, game_device_data.luma_bloom_source_uav.put())) || FAILED(native_device->CreateShaderResourceView(game_device_data.luma_bloom_source_texture.get(), nullptr, game_device_data.luma_bloom_source_srv.put())))
         {
            game_device_data.luma_bloom_source_srv.reset();
            game_device_data.luma_bloom_source_uav.reset();
            game_device_data.luma_bloom_source_texture.reset();
            return;
         }
      }

      // Scene (gamma space) to linear, Karis averaged
      {
         DrawStateStack<DrawStateStackType::Compute> compute_state;
         compute_state.Cache(native_device_context, device_data.uav_max_count);

         bool unboosted_source = boost_mask_written;
#if DEVELOPMENT
         unboosted_source &= (cb_luma_global_settings.GameSettings.DevBypassFlags & dev_bypass_bloom_unboosted_source) == 0;
#endif
         ID3D11ShaderResourceView* const srvs[2] = {srv_scene.get(), unboosted_source ? game_device_data.boost_mask_srv.get() : nullptr};
         ID3D11UnorderedAccessView* const uav = game_device_data.luma_bloom_source_uav.get();
         native_device_context->CSSetShader(source_cs->second.get(), nullptr, 0);
         native_device_context->CSSetShaderResources(0, 2, srvs);
         native_device_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
         const UINT groups_x = (scene_desc.Width + 8 - 1) / 8;
         const UINT groups_y = (scene_desc.Height + 8 - 1) / 8;
         native_device_context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(native_device_context, "Luma Bloom Source", groups_x, groups_y, 1);
#endif
         ID3D11UnorderedAccessView* const null_uav = nullptr;
         native_device_context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
         ID3D11ShaderResourceView* const null_srvs[2] = {nullptr, nullptr};
         native_device_context->CSSetShaderResources(0, 2, null_srvs);

         compute_state.Restore(native_device_context);
      }

      // Pyramid bloom (its prefilter reads the threshold from the Luma settings cbuffer)
      {
         DrawStateStack<DrawStateStackType::FullGraphics> bloom_state;
         bloom_state.Cache(native_device_context, device_data.uav_max_count);

         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);
         DrawBloom(native_device, native_device_context, device_data, game_device_data.luma_bloom_source_srv.get(), (int)std::size(luma_bloom_sigmas), luma_bloom_sigmas, game_device_data.srv_luma_bloom.put());

         bloom_state.Restore(native_device_context);
      }
   }

   // Returns the clipped distance texture of the lightmap atlas the world draw is about to read (PS t1), computing it if this frame hasn't yet
   static ID3D11ShaderResourceView* GetLightmapClippedDistance(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data)
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      ComPtr<ID3D11ShaderResourceView> srv_atlas;
      native_device_context->PSGetShaderResources(1, 1, srv_atlas.put());
      const auto reconstruct_cs = device_data.native_compute_shaders.find("SS2 Lightmap Reconstruct CS"_h);
      if (!srv_atlas || reconstruct_cs == device_data.native_compute_shaders.end() || !reconstruct_cs->second)
         return nullptr;
      ComPtr<ID3D11Resource> atlas_resource;
      srv_atlas->GetResource(atlas_resource.put());
      ComPtr<ID3D11Texture2D> atlas_texture;
      if (FAILED(atlas_resource->QueryInterface(atlas_texture.put())))
         return nullptr;
      D3D11_TEXTURE2D_DESC atlas_desc;
      atlas_texture->GetDesc(&atlas_desc);

      std::unique_lock resources_lock(game_device_data.resources_mutex);
      auto& entry = game_device_data.lightmap_clipped_distances[atlas_resource.get()];
      if (!entry.texture || entry.width != atlas_desc.Width || entry.height != atlas_desc.Height)
      {
         entry = {};
         D3D11_TEXTURE2D_DESC desc = {};
         desc.Width = atlas_desc.Width;
         desc.Height = atlas_desc.Height;
         desc.MipLevels = 1;
         desc.ArraySize = 1;
         desc.Format = DXGI_FORMAT_R16_FLOAT;
         desc.SampleDesc.Count = 1;
         desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         if (FAILED(native_device->CreateTexture2D(&desc, nullptr, entry.texture.put())) || FAILED(native_device->CreateUnorderedAccessView(entry.texture.get(), nullptr, entry.uav.put())) || FAILED(native_device->CreateShaderResourceView(entry.texture.get(), nullptr, entry.srv.put())))
         {
            game_device_data.lightmap_clipped_distances.erase(atlas_resource.get());
            return nullptr;
         }
         entry.atlas = atlas_resource;
         entry.width = atlas_desc.Width;
         entry.height = atlas_desc.Height;
      }
      entry.last_used_frame = game_device_data.frame;

      resources_lock.unlock(); // The draws below run without it
      // An immutable atlas can't change, so it's computed once. Any other is computed once per frame, so lightmap updates are picked up
      // (it's ~1M texels with an early out on the not clipped ones).
      const bool atlas_immutable = atlas_desc.Usage == D3D11_USAGE_IMMUTABLE;
      ID3D11ComputeShader* const reconstruct_shader = reconstruct_cs->second.get();
      if (entry.last_computed_frame == UINT64_MAX || entry.computed_with != reconstruct_shader || (!atlas_immutable && entry.last_computed_frame != game_device_data.frame))
      {
         entry.last_computed_frame = game_device_data.frame;
         entry.computed_with = reconstruct_shader;

         DrawStateStack<DrawStateStackType::Compute> compute_state;
         compute_state.Cache(native_device_context, device_data.uav_max_count);

         ID3D11ShaderResourceView* const srv = srv_atlas.get();
         ID3D11UnorderedAccessView* const uav = entry.uav.get();
         native_device_context->CSSetShader(reconstruct_shader, nullptr, 0);
         native_device_context->CSSetShaderResources(0, 1, &srv);
         native_device_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
         const UINT groups_x = (entry.width + 16 - 1) / 16;
         const UINT groups_y = (entry.height + 16 - 1) / 16;
         native_device_context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(native_device_context, "Luma Lightmap Clipped Distance", groups_x, groups_y, 1);
#endif
         ID3D11UnorderedAccessView* const null_uav = nullptr;
         native_device_context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);

         compute_state.Restore(native_device_context);
      }
      return entry.srv.get();
   }

   // Texture and resource of a 2D view (false for anything else)
   static bool GetView2DTexture(ID3D11View* view, ComPtr<ID3D11Resource>& resource, D3D11_TEXTURE2D_DESC& desc)
   {
      if (!view)
         return false;
      view->GetResource(resource.put());
      ComPtr<ID3D11Texture2D> texture;
      if (!resource || FAILED(resource->QueryInterface(texture.put())))
         return false;
      texture->GetDesc(&desc);
      return true;
   }

   static void ReleaseXeGTAOScratch(SS2GameDeviceData& game_device_data)
   {
      game_device_data.ao_depth_mips_texture.reset();
      game_device_data.ao_depth_mips_srv.reset();
      game_device_data.ao_final_texture.reset();
      game_device_data.ao_final_uav.reset();
      game_device_data.ao_final_srv.reset();
      for (auto& uav : game_device_data.ao_depth_mip_uavs)
         uav.reset();
      for (int i = 0; i < 2; i++)
      {
         game_device_data.ao_working_textures[i].reset();
         game_device_data.ao_working_uavs[i].reset();
         game_device_data.ao_working_srvs[i].reset();
      }
      game_device_data.ao_width = game_device_data.ao_height = 0;
   }

   static ID3D11ComputeShader* GetNativeComputeShader(DeviceData& device_data, uint32_t hash)
   {
      const auto it = device_data.native_compute_shaders.find(hash);
      return it != device_data.native_compute_shaders.end() ? it->second.get() : nullptr;
   }

   // At the first ASSAO pass (it writes the game's full resolution normals): captures what the XeGTAO chain reads and builds its scratch.
   // Returns whether the chain is ours this frame; when anything is missing the game's ASSAO runs whole.
   static bool PrepareXeGTAO(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      game_device_data.ao_taken_over = false;
      game_device_data.ao_depth_srv.reset();
      game_device_data.ao_assao_cb.reset();

      if (!GetNativeComputeShader(device_data, "SS2 XeGTAO Prefilter Depths CS"_h) || !GetNativeComputeShader(device_data, "SS2 XeGTAO Main Pass CS"_h) || !GetNativeComputeShader(device_data, "SS2 XeGTAO Denoise Pass 1 CS"_h) || !GetNativeComputeShader(device_data, "SS2 XeGTAO Denoise Pass 2 CS"_h))
         return false;

      ComPtr<ID3D11ShaderResourceView> srv_depth;
      native_device_context->PSGetShaderResources(0, 1, srv_depth.put());
      ComPtr<ID3D11Buffer> assao_cb;
      native_device_context->PSGetConstantBuffers(ao_prepare_cbuffer_slot, 1, assao_cb.put());
      ComPtr<ID3D11UnorderedAccessView> uav_normals;
      native_device_context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, ao_prepare_normals_uav_slot, 1, uav_normals.put());
      if (!srv_depth || !assao_cb || !uav_normals)
         return false;

      ComPtr<ID3D11Resource> depth_resource;
      D3D11_TEXTURE2D_DESC depth_desc;
      ComPtr<ID3D11Resource> normals_resource;
      D3D11_TEXTURE2D_DESC normals_desc;
      if (!GetView2DTexture(srv_depth.get(), depth_resource, depth_desc) || !GetView2DTexture(uav_normals.get(), normals_resource, normals_desc))
         return false;
      // The normals are signed 8 bit (or fp16 if upgraded): anything else (e.g. unorm, which would need a *2-1) isn't decoded
      if (normals_desc.Width != depth_desc.Width || normals_desc.Height != depth_desc.Height || (normals_desc.Format != DXGI_FORMAT_R8G8B8A8_SNORM && normals_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) || depth_desc.SampleDesc.Count != 1 || normals_desc.SampleDesc.Count != 1)
         return false;

      if (game_device_data.ao_normals_resource.get() != normals_resource.get() || !game_device_data.ao_normals_srv)
      {
         game_device_data.ao_normals_srv.reset();
         game_device_data.ao_normals_resource.reset();
         if (FAILED(native_device->CreateShaderResourceView(normals_resource.get(), nullptr, game_device_data.ao_normals_srv.put())))
            return false;
         game_device_data.ao_normals_resource = normals_resource;
      }

      const UINT width = depth_desc.Width;
      const UINT height = depth_desc.Height;
      if (game_device_data.ao_width != width || game_device_data.ao_height != height || !game_device_data.ao_final_srv)
      {
         ReleaseXeGTAOScratch(game_device_data);

         D3D11_TEXTURE2D_DESC desc = {};
         desc.Width = width;
         desc.Height = height;
         desc.MipLevels = 5; // XE_GTAO_DEPTH_MIP_LEVELS
         desc.ArraySize = 1;
         desc.Format = DXGI_FORMAT_R32_FLOAT;
         desc.SampleDesc.Count = 1;
         desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         bool ok = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, game_device_data.ao_depth_mips_texture.put()));
         D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
         uav_desc.Format = desc.Format;
         uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
         for (UINT i = 0; ok && i < 5; i++)
         {
            uav_desc.Texture2D.MipSlice = i;
            ok = SUCCEEDED(native_device->CreateUnorderedAccessView(game_device_data.ao_depth_mips_texture.get(), &uav_desc, game_device_data.ao_depth_mip_uavs[i].put()));
         }
         ok = ok && SUCCEEDED(native_device->CreateShaderResourceView(game_device_data.ao_depth_mips_texture.get(), nullptr, game_device_data.ao_depth_mips_srv.put()));

         const auto create_scratch = [&](ComPtr<ID3D11Texture2D>& texture, ComPtr<ID3D11UnorderedAccessView>& uav, ComPtr<ID3D11ShaderResourceView>& srv, DXGI_FORMAT format)
         {
            D3D11_TEXTURE2D_DESC scratch_desc = {};
            scratch_desc.Width = width;
            scratch_desc.Height = height;
            scratch_desc.MipLevels = 1;
            scratch_desc.ArraySize = 1;
            scratch_desc.Format = format;
            scratch_desc.SampleDesc.Count = 1;
            scratch_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            return SUCCEEDED(native_device->CreateTexture2D(&scratch_desc, nullptr, texture.put())) && SUCCEEDED(native_device->CreateUnorderedAccessView(texture.get(), nullptr, uav.put())) && SUCCEEDED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv.put()));
         };
         for (int i = 0; ok && i < 2; i++)
            ok = create_scratch(game_device_data.ao_working_textures[i], game_device_data.ao_working_uavs[i], game_device_data.ao_working_srvs[i], DXGI_FORMAT_R8G8_UNORM);
         ok = ok && create_scratch(game_device_data.ao_final_texture, game_device_data.ao_final_uav, game_device_data.ao_final_srv, DXGI_FORMAT_R8_UNORM);
         if (!ok)
         {
            ReleaseXeGTAOScratch(game_device_data);
            return false;
         }
         game_device_data.ao_width = width;
         game_device_data.ao_height = height;
      }

      // Knobs (b11, 8 floats uploaded): only slot 0 (FinalValuePower) is used, the rest are zero
      if (!game_device_data.ao_knobs_cb)
      {
         D3D11_BUFFER_DESC buffer_desc = {};
         buffer_desc.ByteWidth = 32;
         buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
         buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
         if (FAILED(native_device->CreateBuffer(&buffer_desc, nullptr, game_device_data.ao_knobs_cb.put())))
            return false;
      }
      D3D11_MAPPED_SUBRESOURCE mapped;
      if (FAILED(native_device_context->Map(game_device_data.ao_knobs_cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
         return false;
      const float knobs[8] = {g_xegtao_final_value_power, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
      std::memcpy(mapped.pData, knobs, sizeof(knobs));
      native_device_context->Unmap(game_device_data.ao_knobs_cb.get(), 0);

      game_device_data.ao_depth_srv = srv_depth;
      game_device_data.ao_assao_cb = assao_cb;
      game_device_data.ao_taken_over = true;
      return true;
   }

   // Runs the XeGTAO chain (depth prefilter, main pass, 2 denoise passes) into "ao_final_srv"
   static void DrawXeGTAO(ID3D11DeviceContext* native_device_context, DeviceData& device_data)
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      // Their existence was checked in "PrepareXeGTAO()"
      ID3D11ComputeShader* const cs_prefilter = GetNativeComputeShader(device_data, "SS2 XeGTAO Prefilter Depths CS"_h);
      ID3D11ComputeShader* const cs_main = GetNativeComputeShader(device_data, "SS2 XeGTAO Main Pass CS"_h);
      ID3D11ComputeShader* const cs_denoise_1 = GetNativeComputeShader(device_data, "SS2 XeGTAO Denoise Pass 1 CS"_h);
      ID3D11ComputeShader* const cs_denoise_2 = GetNativeComputeShader(device_data, "SS2 XeGTAO Denoise Pass 2 CS"_h);

      DrawStateStack<DrawStateStackType::Compute> compute_state;
      compute_state.Cache(native_device_context, device_data.uav_max_count);

      // The game's depth is still bound as the depth target here, which makes D3D bind its SRV as null: unbind the outputs for our chain
      ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* dsv = nullptr;
      native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
      native_device_context->OMSetRenderTargets(0, nullptr, nullptr);

      ID3D11Buffer* const assao_cb = game_device_data.ao_assao_cb.get();
      ID3D11Buffer* const knobs_cb = game_device_data.ao_knobs_cb.get();
      ID3D11SamplerState* const sampler = device_data.sampler_state_point.get();
      native_device_context->CSSetConstantBuffers(1, 1, &assao_cb);
      native_device_context->CSSetConstantBuffers(11, 1, &knobs_cb);
      native_device_context->CSSetSamplers(0, 1, &sampler);

      // Every pass sets its UAVs before its SRVs and unbinds them after: an SRV of a resource still bound as a UAV is bound as null
      const auto dispatch = [&](ID3D11ComputeShader* shader, const char* name, std::initializer_list<ID3D11ShaderResourceView*> srvs, std::initializer_list<ID3D11UnorderedAccessView*> uavs, UINT groups_x, UINT groups_y)
      {
         static ID3D11ShaderResourceView* const srv_nulls[2] = {};
         static ID3D11UnorderedAccessView* const uav_nulls[5] = {};
         native_device_context->CSSetShaderResources(0, (UINT)std::size(srv_nulls), srv_nulls);
         native_device_context->CSSetUnorderedAccessViews(0, (UINT)uavs.size(), uavs.begin(), nullptr);
         native_device_context->CSSetShaderResources(0, (UINT)srvs.size(), srvs.begin());
         native_device_context->CSSetShader(shader, nullptr, 0);
         native_device_context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(native_device_context, name, groups_x, groups_y, 1);
#endif
         native_device_context->CSSetUnorderedAccessViews(0, (UINT)uavs.size(), uav_nulls, nullptr);
      };

      const UINT width = game_device_data.ao_width;
      const UINT height = game_device_data.ao_height;
      // Prefilter: the game's depth to linear view depth and its mips (2x2 per thread, 16x16 per group)
      dispatch(cs_prefilter, "XeGTAO Prefilter Depths", {game_device_data.ao_depth_srv.get()}, {game_device_data.ao_depth_mip_uavs[0].get(), game_device_data.ao_depth_mip_uavs[1].get(), game_device_data.ao_depth_mip_uavs[2].get(), game_device_data.ao_depth_mip_uavs[3].get(), game_device_data.ao_depth_mip_uavs[4].get()}, (width + 15) / 16, (height + 15) / 16);
      // Main pass: depth pyramid + the game's normals -> AO and edges
      dispatch(cs_main, "XeGTAO Main Pass", {game_device_data.ao_depth_mips_srv.get(), game_device_data.ao_normals_srv.get()}, {game_device_data.ao_working_uavs[0].get()}, (width + 7) / 8, (height + 7) / 8);
      // Denoise, twice (no temporal accumulation; 2 horizontal pixels per thread): the second writes the final AO
      dispatch(cs_denoise_1, "XeGTAO Denoise 1", {game_device_data.ao_working_srvs[0].get()}, {game_device_data.ao_working_uavs[1].get()}, (width + 15) / 16, (height + 7) / 8);
      dispatch(cs_denoise_2, "XeGTAO Denoise 2", {game_device_data.ao_working_srvs[1].get()}, {game_device_data.ao_final_uav.get()}, (width + 15) / 16, (height + 7) / 8);

      compute_state.Restore(native_device_context);

      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
      for (ID3D11RenderTargetView* rtv : rtvs)
         if (rtv)
            rtv->Release();
      if (dsv)
         dsv->Release();
   }

   // Copies the render target the ASSAO apply is about to multiply into, and returns the copy (null if it can't)
   static ID3D11ShaderResourceView* CopySceneForAOApply(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data)
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      ComPtr<ID3D11RenderTargetView> rtv;
      native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
      ComPtr<ID3D11Resource> scene_resource;
      D3D11_TEXTURE2D_DESC scene_desc;
      if (!GetView2DTexture(rtv.get(), scene_resource, scene_desc) || scene_desc.SampleDesc.Count != 1)
         return nullptr;

      D3D11_TEXTURE2D_DESC copy_desc = {};
      if (game_device_data.ao_scene_copy_texture)
         game_device_data.ao_scene_copy_texture->GetDesc(&copy_desc);
      if (!game_device_data.ao_scene_copy_texture || copy_desc.Width != scene_desc.Width || copy_desc.Height != scene_desc.Height || copy_desc.Format != scene_desc.Format)
      {
         game_device_data.ao_scene_copy_srv.reset();
         game_device_data.ao_scene_copy_texture.reset();

         copy_desc = scene_desc;
         copy_desc.MipLevels = 1;
         copy_desc.ArraySize = 1;
         copy_desc.Usage = D3D11_USAGE_DEFAULT;
         copy_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
         copy_desc.CPUAccessFlags = 0;
         copy_desc.MiscFlags = 0;
         if (FAILED(native_device->CreateTexture2D(&copy_desc, nullptr, game_device_data.ao_scene_copy_texture.put())) || FAILED(native_device->CreateShaderResourceView(game_device_data.ao_scene_copy_texture.get(), nullptr, game_device_data.ao_scene_copy_srv.put())))
         {
            game_device_data.ao_scene_copy_srv.reset();
            game_device_data.ao_scene_copy_texture.reset();
            return nullptr;
         }
      }
      native_device_context->CopyResource(game_device_data.ao_scene_copy_texture.get(), scene_resource.get());
      return game_device_data.ao_scene_copy_srv.get();
   }

public:
   void OnInit(bool async) override
   {
      // These will be defined in the shaders, so they can be used to do static branches in them.
      // Ideally they should also be defined in the game's Settings.hlsl file.
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", /*default value*/ '1', true, false, /*tooltip*/ "0 - Vanilla SDR\n1 - Luma HDR (Vanilla+)", /*max value*/ 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      assert(shader_defines_data.size() < MAX_SHADER_DEFINES); // Make sure there's room for at least one extra custom define to add for development (this isn't really relevant outside of development)

      // Define these according to the game's original technical details and the mod's implementation (see their declarations for more).
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('0'); // What space are the colors in? Was the swapchain linear (sRGB texture format)? Did we change post processing to store in linear space?
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0');  // Whether we do gamma correction and paper white scaling during post processing or we delay them until the final display composition pass
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('0');   // What SDR transfer curve was the game using? Most modern games used sRGB in SDR
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');   // What SDR transfer curve to we want to emulate? This is relevant even if we work in linear space, as there can be a gamma mismatch on it
      // The UI draws on its own texture (the draws after the final composite, on its render target: the swapchain), which the display composition
      // puts on top of the scene at the UI paper white (see the UI separation fix in "OnDrawOrDispatch()").
      // 2 would also work: the final composite then scales the scene by "game paper white / UI paper white".
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('3');
      // Auto: BT.709 in SDR, BT.2020 in HDR (the HDR10 output's gamut).
      GetShaderDefineData(GAMUT_MAPPING_TYPE_HASH).SetDefaultValue('1');
      // For "UI_DRAW_TYPE" 3. The UI is gamma space and the vanilla swapchain clipped it to 0-1: a UNORM texture keeps its blends as they were, 16 bit for smoother ones.
      enable_ui_separation = true;
      ui_separation_format = DXGI_FORMAT_R16G16B16A16_UNORM;

      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12; // Needed for debugging textures and having custom per pass data (including handling the final pass properly).
      luma_ui_cbuffer_index = -1;   // Optional, see "UI_DRAW_TYPE" (this is for type 1)

      default_luma_global_game_settings.DevBypassFlags = cb_luma_global_settings.GameSettings.DevBypassFlags = 0;
      default_luma_global_game_settings.VideoAutoHDR = cb_luma_global_settings.GameSettings.VideoAutoHDR = video_auto_hdr_on; // Toggle, on by default (off keeps the videos SDR)
      default_luma_global_game_settings.VideoDeband = cb_luma_global_settings.GameSettings.VideoDeband = video_deband_on;     // Toggle, on by default (1 8 bit code threshold)
      default_luma_global_game_settings.VideoBicubicChroma = cb_luma_global_settings.GameSettings.VideoBicubicChroma = 1.f;
      default_luma_global_game_settings.LumaBloom = cb_luma_global_settings.GameSettings.LumaBloom = 1.f; // On by default (off is the game's bloom)
      default_luma_global_game_settings.LumaBloomIntensity = cb_luma_global_settings.GameSettings.LumaBloomIntensity = 1.f;
      default_luma_global_game_settings.LumaBloomThreshold = cb_luma_global_settings.GameSettings.LumaBloomThreshold = 0.45f; // The game's Dark bloom threshold (0.7, gamma space) in linear

      default_user_settings.HDRLighting = user_settings.HDRLighting = 0.5f;                                         // The deepest lightmap disc centers up to ~1.51x (~2.5x brighter), see the slider's readout
      default_user_settings.HDRReflections = user_settings.HDRReflections = 0.5f;                                   // Cube map reflections up to 2x
      default_luma_global_game_settings.HueCorrection = cb_luma_global_settings.GameSettings.HueCorrection = 0.75f; // Luma's suggested hue restoration sweet spot
      default_luma_global_game_settings.ChrominanceCorrection = cb_luma_global_settings.GameSettings.ChrominanceCorrection = 0.75f;
      default_luma_global_game_settings.ShoulderStrength = cb_luma_global_settings.GameSettings.ShoulderStrength = 1.f;
      default_user_settings.EmissiveBrightness = user_settings.EmissiveBrightness = 1.f; // Vanilla
      default_user_settings.EmissiveHighlights = user_settings.EmissiveHighlights = 4.f; // Measured with a shader test: corridor lamp panels ~690 nits median, ~1300 at the 90th percentile (203 nits paper white, no correction)
      // Set from the sliders every frame ("UpdateAppliedHighlightBoosts()"), these are their values on the reference display (1060 nits peak, 203 nits paper white)
      default_luma_global_game_settings.AppliedLightPoolBoost = cb_luma_global_settings.GameSettings.AppliedLightPoolBoost = 1.f;
      default_luma_global_game_settings.AppliedReflectionBoost = cb_luma_global_settings.GameSettings.AppliedReflectionBoost = 1.f;
      default_luma_global_game_settings.AppliedEmissiveExcessCurve = cb_luma_global_settings.GameSettings.AppliedEmissiveExcessCurve = 0.f;
      default_luma_global_game_settings.AppliedEmissiveBrightness = cb_luma_global_settings.GameSettings.AppliedEmissiveBrightness = 1.f;
      default_luma_global_game_settings.AppliedEmissiveHighlights = cb_luma_global_settings.GameSettings.AppliedEmissiveHighlights = 4.f;
      default_luma_global_game_settings.SDRTonemap = cb_luma_global_settings.GameSettings.SDRTonemap = 0.f; // Off: SDR is the original's clipped look
      default_luma_global_game_settings.Dithering = cb_luma_global_settings.GameSettings.Dithering = 1.f;

      default_user_settings.AmbientOcclusion = user_settings.AmbientOcclusion = 1.f;                                                // XeGTAO (0 = the game's ASSAO)
      default_luma_global_game_settings.AmbientOcclusionActive = cb_luma_global_settings.GameSettings.AmbientOcclusionActive = 0.f; // Set per frame
      default_luma_global_game_settings.SuperResolutionActive = cb_luma_global_settings.GameSettings.SuperResolutionActive = 0.f;   // Set per frame

      native_shaders_definitions.emplace("SS2 Bloom Source CS"_h, ShaderDefinition{"Luma_SS2_BloomSource", reshade::api::pipeline_subobject_type::compute_shader});
      // The sprites' motion vector draw: the game's DarkWS VS/PS plus the previous position input and SV_Target1 (see "sprite_motion_vectors.h")
      native_shaders_definitions.emplace(SS2SpriteMotionVectors::kVertexShaderName, ShaderDefinition{"Luma_SS2_SpriteMV", reshade::api::pipeline_subobject_type::vertex_shader, nullptr, "sprite_vs"});
      native_shaders_definitions.emplace(SS2SpriteMotionVectors::kPixelShaderNames[0], ShaderDefinition{"Luma_SS2_SpriteMV", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, "sprite_ps", {{"SS2_SPRITE_ALPHATEST", "0"}}});
      native_shaders_definitions.emplace(SS2SpriteMotionVectors::kPixelShaderNames[1], ShaderDefinition{"Luma_SS2_SpriteMV", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, "sprite_ps", {{"SS2_SPRITE_ALPHATEST", "1"}}});
      native_shaders_definitions.emplace("SS2 MV Fill CS"_h, ShaderDefinition{"Luma_SS2_MVFill", reshade::api::pipeline_subobject_type::compute_shader});
      native_shaders_definitions.emplace("SS2 Scene Depth CS"_h, ShaderDefinition{"Luma_SS2_SceneDepth", reshade::api::pipeline_subobject_type::compute_shader});
#if DEVELOPMENT
      native_shaders_definitions.emplace("SS2 MV Warp Test CS"_h, ShaderDefinition{"Luma_SS2_MVWarpTest", reshade::api::pipeline_subobject_type::compute_shader});
#endif
      // The display composition: Luma's (included unchanged) plus the HDR10 encoding and the output dithering ("Luma_SS2_DisplayComposition.hlsl")
      // Its HDR10 variant (PQ, reading the mod's float scene) is swapped in once the swapchain is known to be HDR10 (see "RedirectSwapchainDrawForHDR10()"):
      // the shaders compile at boot, before the display (and so the swapchain format) is known.
      native_shaders_definitions.erase(CompileTimeStringHash("Display Composition"));
      native_shaders_definitions.emplace(CompileTimeStringHash("Display Composition"), ShaderDefinition{"Luma_SS2_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"SS2_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("SS2 Display Composition HDR10"), ShaderDefinition{"Luma_SS2_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"SS2_HDR10_OUTPUT", "1"}}});
      native_shaders_definitions.emplace("SS2 Lightmap Reconstruct CS"_h, ShaderDefinition{"Luma_SS2_LightmapReconstruct", reshade::api::pipeline_subobject_type::compute_shader});
      // XeGTAO over the game's ASSAO (compute passes out of one file; the two denoise variants differ only by XE_GTAO_FINAL_APPLY)
      native_shaders_definitions.emplace("SS2 XeGTAO Prefilter Depths CS"_h, ShaderDefinition{"Luma_SS2_XeGTAO", reshade::api::pipeline_subobject_type::compute_shader, nullptr, "prefilter_depths16x16_cs"});
      native_shaders_definitions.emplace("SS2 XeGTAO Main Pass CS"_h, ShaderDefinition{"Luma_SS2_XeGTAO", reshade::api::pipeline_subobject_type::compute_shader, nullptr, "main_pass_cs"});
      native_shaders_definitions.emplace("SS2 XeGTAO Denoise Pass 1 CS"_h, ShaderDefinition{"Luma_SS2_XeGTAO", reshade::api::pipeline_subobject_type::compute_shader, nullptr, "denoise_pass_cs", {{"XE_GTAO_FINAL_APPLY", "0"}}});
      native_shaders_definitions.emplace("SS2 XeGTAO Denoise Pass 2 CS"_h, ShaderDefinition{"Luma_SS2_XeGTAO", reshade::api::pipeline_subobject_type::compute_shader, nullptr, "denoise_pass_cs", {{"XE_GTAO_FINAL_APPLY", "1"}}});

      // CPU hook on the game's model renderers' upload, for the objects' motion vectors (see "object_identity.h"). It touches no D3D object.
      SS2ObjectIdentity::Install();
      // CPU hooks on the game's sprite / particle batcher, for the sprites' motion vectors (see "sprite_history.h"). They touch no D3D object.
      SS2SpriteHistory::Install();
      // The camera's constant buffer shadow (see "motion_history.h"), in all builds
      SS2MotionHistory::RegisterEvents();
      SS2MotionVectors::RegisterEvents();
      SS2SpriteMotionVectors::RegisterEvents();
      // The fill runs right before the mid frame depth clear (the world depth is destroyed by it), see "motion_fill.h"
      SS2MotionVectors::g_before_pass_one_clear = [](reshade::api::command_list* cmd_list, reshade::api::resource_view dsv)
      {
         reshade::api::device* device = cmd_list->get_device();
         DeviceData& device_data = *device->get_private_data<DeviceData>();
         auto& game_device_data = GetGameDeviceData(device_data);
         // The world depth is saved for the scene depth composite (see "scene_depth.h")
         SS2SceneDepth::SaveWorldDepth(reinterpret_cast<ID3D11Device*>(device->get_native()), reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()), game_device_data.scene_depth, reinterpret_cast<ID3D11DepthStencilView*>(dsv.handle));
         const auto fill_cs = device_data.native_compute_shaders.find("SS2 MV Fill CS"_h);
         if (fill_cs == device_data.native_compute_shaders.end())
            return;
         SS2MotionFill::Run(reinterpret_cast<ID3D11Device*>(device->get_native()), reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()), game_device_data.motion_history, game_device_data.motion_vectors, game_device_data.motion_fill, fill_cs->second.get(), reinterpret_cast<ID3D11DepthStencilView*>(dsv.handle), device_data.uav_max_count, true);
      };
#if DEVELOPMENT
      Mcp::RegisterToggles({{"Scene Depth Composite", &SS2SceneDepth::g_toggle}});
      Mcp::RegisterToggles({{"SR Jitter Flip X", &SS2SR::g_flip_jitter_x}, {"SR Jitter Flip Y", &SS2SR::g_flip_jitter_y}, {"SR MV Flip X", &SS2SR::g_flip_mv_x}, {"SR MV Flip Y", &SS2SR::g_flip_mv_y}});
      Mcp::RegisterCounters({{"sr.draws", &SS2SR::g_draws}, {"sr.resets", &SS2SR::g_resets}, {"sr.failures", &SS2SR::g_failures}});
      Mcp::RegisterCounters({{"depth.saved", &SS2SceneDepth::g_saved_last_frame}, {"depth.composited", &SS2SceneDepth::g_composited_last_frame}});
      Mcp::RegisterTextures({{"ss2.world_depth", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).scene_depth.world_depth.get(); }}, {"ss2.scene_depth", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).scene_depth.scene_depth.get(); }}});
      Mcp::RegisterToggles({{"MV Draws", &SS2MotionVectors::g_enable}, {"MV Fill", &SS2MotionFill::g_enable}});
      Mcp::RegisterCounters({{"mv.fill_runs", &SS2MotionFill::g_runs_last_frame}, {"mv.fill_at_clear", &SS2MotionFill::g_at_clear_last_frame}, {"mv.fill_at_prefilter", &SS2MotionFill::g_at_prefilter_last_frame}});
      Mcp::RegisterCounters({{"mv.drawn", &SS2MotionVectors::g_drawn_last_frame}, {"mv.no_object_history", &SS2MotionVectors::g_no_object_history_last_frame}, {"mv.refused_target", &SS2MotionVectors::g_refused_target_last_frame}, {"mv.refused_depth", &SS2MotionVectors::g_refused_depth_last_frame}, {"mv.drawn_blended", &SS2MotionVectors::g_drawn_blended_last_frame}, {"mv.blend_clones", &SS2MotionVectors::g_blend_clones}, {"mv.passes", &SS2MotionVectors::g_passes_last_frame}, {"mv.pass1_drawn", &SS2MotionVectors::g_pass1_drawn_last_frame}, {"mv.refused_not_custom", &SS2MotionVectors::g_refused_not_custom_last_frame}});
      Mcp::RegisterTextures({{"ss2.mv", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).motion_vectors.texture.get(); }}});
      Mcp::RegisterToggles({{"MV Warp Test", &SS2MVWarpTest::g_enable}, {"MV Jitter", &SS2Jitter::g_toggle}});
      Mcp::RegisterCounters({{"jitter.patched_writes", &SS2Jitter::g_patched_writes_last_frame}, {"jitter.skipped_ortho", &SS2Jitter::g_skipped_ortho_last_frame}, {"jitter.index", &SS2Jitter::g_index_last_frame}});
      Mcp::RegisterToggles({{"Sprite MV", &SS2SpriteMotionVectors::g_enable}, {"Sprite MV Force", &SS2SpriteMotionVectors::g_force}, {"Sprite MV Strict Coverage", &SS2SpriteMotionVectors::g_strict_coverage}});
      Mcp::RegisterCounters({{"mv.sprite_eligible", &SS2SpriteMotionVectors::g_eligible_last_frame}, {"mv.sprite_drawn", &SS2SpriteMotionVectors::g_drawn_last_frame}, {"mv.sprite_no_history", &SS2SpriteMotionVectors::g_no_history_last_frame}, {"mv.sprite_refused_depth", &SS2SpriteMotionVectors::g_refused_depth_last_frame}});
      Mcp::RegisterCounters({{"mv.warp_runs", &SS2MVWarpTest::g_runs}});
      Mcp::RegisterTextures({{"ss2.mv_object_motion", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).motion_fill.object_motion.get(); }}});
      Mcp::RegisterTextures({{"ss2.mv_warp", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).mv_warp_test.output.get(); }}});
#endif
#if DEVELOPMENT
      Mcp::RegisterCounters({{"mv.prev_valid_md", &SS2MotionHistory::g_prev_valid_last_frame[0]}, {"mv.prev_valid_mm", &SS2MotionHistory::g_prev_valid_last_frame[1]}, {"mv.remap_valid_md", &SS2MotionHistory::g_remap_valid_last_frame[0]}, {"mv.remap_valid_mm", &SS2MotionHistory::g_remap_valid_last_frame[1]}, {"mv.resized", &SS2MotionHistory::g_resized_last_frame}, {"mv.buffer_mismatch", &SS2MotionHistory::g_buffer_mismatch_last_frame}, {"mv.camera_valid", &SS2MotionHistory::g_camera_valid_last_frame}, {"mv.camera_moved", &SS2MotionHistory::g_camera_moved_last_frame}, {"mv.cb_shadows", &SS2MotionHistory::g_cb_shadows_last_frame}});
#endif
#if DEVELOPMENT
      Mcp::RegisterCounters({{"mv.hook_installed", &SS2ObjectIdentity::g_hook_installed}, {"mv.uploads_md", &SS2ObjectIdentity::g_uploads_last_frame[0]}, {"mv.uploads_mm", &SS2ObjectIdentity::g_uploads_last_frame[1]}, {"mv.objects_md", &SS2ObjectIdentity::g_objects_last_frame[0]}, {"mv.objects_mm", &SS2ObjectIdentity::g_objects_last_frame[1]}, {"mv.matched", &SS2ObjectIdentity::g_matched_last_frame}, {"mv.no_history", &SS2ObjectIdentity::g_no_history_last_frame}, {"mv.dupes", &SS2ObjectIdentity::g_dupes_last_frame}, {"mv.invalid", &SS2ObjectIdentity::g_invalid_last_frame}, {"mv.unknown_this", &SS2ObjectIdentity::g_unknown_this_last_frame}});
      Mcp::RegisterCounters({{"mv.sprite_vertices", &SS2SpriteHistory::g_vertices_last_frame}, {"mv.sprite_bitmaps", &SS2SpriteHistory::g_bitmaps_last_frame}, {"mv.sprite_bitmaps_history", &SS2SpriteHistory::g_bitmaps_history_last_frame}, {"mv.sprite_groups", &SS2SpriteHistory::g_groups_last_frame}, {"mv.sprite_particles", &SS2SpriteHistory::g_particles_last_frame}, {"mv.sprite_relaunched", &SS2SpriteHistory::g_relaunched_last_frame}, {"mv.sprite_fit_bad", &SS2SpriteHistory::g_fit_bad_last_frame}, {"mv.sprite_outliers", &SS2SpriteHistory::g_outliers_last_frame}, {"mv.sprite_gt_samples", &SS2SpriteHistory::g_gt_samples_last_frame}, {"mv.sprite_gt_mean_milli", &SS2SpriteHistory::g_gt_mean_milli_last_frame}, {"mv.sprite_gt_max_milli", &SS2SpriteHistory::g_gt_max_milli_last_frame}, {"mv.sprite_hooks", &SS2SpriteHistory::g_hooks_installed}});
#endif
   }

   // Before the game creates its swapchain: pick its format (the first device decides, the swapchain can't change format later)
   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      static bool swapchain_format_decided = false;
      if (swapchain_format_decided)
         return;
      swapchain_format_decided = true;
      g_output_hdr10_active = IsAdapterOutputInHDR(native_device);
      swapchain_upgrade_type = g_output_hdr10_active ? SwapchainUpgradeType::HDR10 : SwapchainUpgradeType::scRGB;
   }

   // The HDR10 handling follows the format the swapchain really got (in case it was created before "OnInitDevice()" picked it, or the upgrade failed)
   void OnInitSwapchain(reshade::api::swapchain* swapchain) override
   {
      reshade::api::device* const device = swapchain->get_device();
      const reshade::api::resource_desc desc = device->get_resource_desc(swapchain->get_current_back_buffer());
      g_output_hdr10_active = desc.texture.format == reshade::api::format::r10g10b10a2_unorm;
   }

   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new SS2GameDeviceData;
   }

   // "GameDeviceData" has no virtual destructor, so the base delete doesn't run ours: release the mod's D3D objects of the motion history explicitly
   void OnDestroyDeviceData(DeviceData& device_data) override
   {
      if (device_data.game)
      {
         GetGameDeviceData(device_data).motion_history.Release();
         GetGameDeviceData(device_data).motion_vectors.Release();
         GetGameDeviceData(device_data).sprite_motion_vectors.Release();
         GetGameDeviceData(device_data).motion_fill.Release();
         GetGameDeviceData(device_data).scene_depth.Release();
         GetGameDeviceData(device_data).super_resolution.Release();
      }
      Game::OnDestroyDeviceData(device_data);
   }

   // Whether the highlight boosts follow the display's peak and paper white ("UpdateAppliedHighlightBoosts()"), always in release builds
   static bool ScaleHighlightBoostsToDisplay()
   {
#if DEVELOPMENT
      return (cb_luma_global_settings.GameSettings.DevBypassFlags & dev_bypass_highlight_boosts_peak_scaling) == 0;
#else
      return true;
#endif
   }

   // The boosts above SDR white the Dark material shaders apply (with the Luma tonemap type, in HDR). Mirrored by "SceneBoostsActive()" in DarkMaterial.hlsl.
   static bool SceneBoostsActive(bool luma_tonemap)
   {
      const auto& settings = cb_luma_global_settings.GameSettings;
      return luma_tonemap && cb_luma_global_settings.DisplayMode == DisplayModeType::HDR && (settings.AppliedLightPoolBoost > 0.f || settings.AppliedReflectionBoost > 0.f || settings.AppliedEmissiveBrightness > 1.f || settings.AppliedEmissiveHighlights > 1.f);
   }

   // The boost mask for a world or objects draw: only when it draws to the scene (the world's render target this frame), cleared on the first one
   // of the frame. Returns null when the draw goes elsewhere (e.g. an object preview) or the mask couldn't be created.
   static ID3D11UnorderedAccessView* GetBoostMask(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, ID3D11Resource* render_target)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      const std::lock_guard lock(game_device_data.resources_mutex);
      if (!render_target || render_target != game_device_data.scene_render_target)
         return nullptr;
      ComPtr<ID3D11Texture2D> rt_texture;
      if (FAILED(render_target->QueryInterface(rt_texture.put())))
         return nullptr;
      D3D11_TEXTURE2D_DESC rt_desc = {};
      rt_texture->GetDesc(&rt_desc);

      D3D11_TEXTURE2D_DESC mask_desc = {};
      if (game_device_data.boost_mask_texture)
         game_device_data.boost_mask_texture->GetDesc(&mask_desc);
      if (!game_device_data.boost_mask_texture || mask_desc.Width != rt_desc.Width || mask_desc.Height != rt_desc.Height)
      {
         game_device_data.boost_mask_texture.reset();
         game_device_data.boost_mask_uav.reset();
         game_device_data.boost_mask_srv.reset();
         game_device_data.boost_mask_frame = UINT64_MAX;
         D3D11_TEXTURE2D_DESC desc = {};
         desc.Width = rt_desc.Width;
         desc.Height = rt_desc.Height;
         desc.MipLevels = 1;
         desc.ArraySize = 1;
         desc.Format = DXGI_FORMAT_R16_FLOAT;
         desc.SampleDesc.Count = 1;
         desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         if (FAILED(native_device->CreateTexture2D(&desc, nullptr, game_device_data.boost_mask_texture.put())) || FAILED(native_device->CreateUnorderedAccessView(game_device_data.boost_mask_texture.get(), nullptr, game_device_data.boost_mask_uav.put())) || FAILED(native_device->CreateShaderResourceView(game_device_data.boost_mask_texture.get(), nullptr, game_device_data.boost_mask_srv.put())))
         {
            game_device_data.boost_mask_texture.reset();
            game_device_data.boost_mask_uav.reset();
            game_device_data.boost_mask_srv.reset();
            return nullptr;
         }
      }
      if (game_device_data.boost_mask_frame != game_device_data.frame)
      {
         game_device_data.boost_mask_frame = game_device_data.frame;
         const float clear_value[4] = {0.f, 0.f, 0.f, 0.f};
         native_device_context->ClearUnorderedAccessViewFloat(game_device_data.boost_mask_uav.get(), clear_value);
      }
      return game_device_data.boost_mask_uav.get();
   }

   static bool ContainsAnyPixelShader(const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, const uint32_t* hashes, size_t count)
   {
      for (size_t i = 0; i < count; i++)
      {
         if (original_shader_hashes.Contains(hashes[i], reshade::api::shader_stage::pixel))
            return true;
      }
      return false;
   }

   // HDR10 output: the swapchain is 10 bit UNORM, which clips at 1 (SDR white), while the game composes its scene on it before the display composition
   // (which encodes the output) runs: everything brighter than paper white would be lost. Its draws on the swapchain (the final composite, the videos,
   // menus without a scene) go to a float texture of the same size instead, which the display composition reads in place of the swapchain copy.
   // The UI isn't affected: the core already moves its draws to the UI texture before this runs. The float scene is cleared after every present,
   // as a frame without any of these draws would have shown the game's clear.
   // Set while "OnDrawOrDispatch()" runs the draws it redirected to the float scene (they target the swapchain): the final composite check counts them as the swapchain
   static inline thread_local bool s_redirected_from_swapchain = false;

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      // Before anything else: the first draw of each model renderer and of the world records the state the motion vectors need (see "motion_history.h")
      if ((stages & reshade::api::shader_stage::all_graphics) != 0)
      {
         SS2MotionHistory::OnDraw(native_device, native_device_context, GetGameDeviceData(device_data).motion_history, original_shader_hashes);
         SS2MotionVectors::OnDraw(native_device, native_device_context, GetGameDeviceData(device_data).motion_vectors, original_shader_hashes);
      }

      if (!g_output_hdr10_active || !original_draw_dispatch_func || (stages & reshade::api::shader_stage::all_graphics) == 0)
         return OnDrawOrDispatchSS2(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

      ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* dsv = nullptr;
      native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
      bool targeting_swapchain = false;
      ComPtr<ID3D11Texture2D> back_buffer;
      if (rtvs[0])
      {
         ComPtr<ID3D11Resource> render_target;
         rtvs[0]->GetResource(render_target.put());
         {
            const std::shared_lock lock(device_data.mutex);
            targeting_swapchain = render_target && device_data.back_buffers.contains((uint64_t)render_target.get());
         }
         if (targeting_swapchain)
            render_target->QueryInterface(IID_PPV_ARGS(back_buffer.put()));
      }

      DrawOrDispatchOverrideType result;
      ID3D11RenderTargetView* const scene_rtv = targeting_swapchain && back_buffer ? GetHDR10SceneRTV(native_device, device_data, back_buffer.get()) : nullptr;
      if (!scene_rtv)
      {
         result = OnDrawOrDispatchSS2(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);
      }
      else
      {
         // The float scene can't be bound as a resource while it's drawn on
         ID3D11ShaderResourceView* const null_srv = nullptr;
         native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &null_srv);
         ID3D11RenderTargetView* redirected_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
         std::copy(std::begin(rtvs), std::end(rtvs), redirected_rtvs);
         redirected_rtvs[0] = scene_rtv;
         native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, redirected_rtvs, dsv);

         s_redirected_from_swapchain = true;
         result = OnDrawOrDispatchSS2(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);
         s_redirected_from_swapchain = false;
         if (result == DrawOrDispatchOverrideType::None)
         {
            // What the core does before the draws it lets through (see "OnDraw_Custom()")
            if (is_custom_pass && !updated_cbuffers)
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
               updated_cbuffers = true;
            }
            (*original_draw_dispatch_func)();
            result = DrawOrDispatchOverrideType::Replaced;
         }

         // Back to the game's render targets (the core's UI separation recognizes the swapchain), and the float scene to the composition
         native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
         ID3D11ShaderResourceView* const scene_srv = GetGameDeviceData(device_data).hdr10_scene_srv.get();
         native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &scene_srv);

         // The display composition's HDR10 variant (compiled at boot like the default one, re-applied after shader reloads)
         auto& native_pixel_shaders = device_data.native_pixel_shaders;
         const std::unique_lock lock(s_mutex_shader_objects);
         const auto hdr10_composition = native_pixel_shaders.find(CompileTimeStringHash("SS2 Display Composition HDR10"));
         const auto composition = native_pixel_shaders.find(CompileTimeStringHash("Display Composition"));
         if (hdr10_composition != native_pixel_shaders.end() && hdr10_composition->second && composition != native_pixel_shaders.end() && composition->second.get() != hdr10_composition->second.get())
         {
            composition->second = hdr10_composition->second;
         }
      }

      for (ID3D11RenderTargetView* rtv : rtvs)
      {
         if (rtv)
            rtv->Release();
      }
      if (dsv)
         dsv->Release();
      return result;
   }

   // The float scene for the HDR10 output (see "OnDrawOrDispatch()"), (re)created at the swapchain's size
   ID3D11RenderTargetView* GetHDR10SceneRTV(ID3D11Device* native_device, DeviceData& device_data, ID3D11Texture2D* back_buffer)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      const std::lock_guard lock(game_device_data.resources_mutex);
      D3D11_TEXTURE2D_DESC back_buffer_desc;
      back_buffer->GetDesc(&back_buffer_desc);
      if (game_device_data.hdr10_scene_texture)
      {
         D3D11_TEXTURE2D_DESC desc;
         game_device_data.hdr10_scene_texture->GetDesc(&desc);
         if (desc.Width == back_buffer_desc.Width && desc.Height == back_buffer_desc.Height)
            return game_device_data.hdr10_scene_rtv.get();
         game_device_data.hdr10_scene_rtv.reset();
         game_device_data.hdr10_scene_srv.reset();
         game_device_data.hdr10_scene_texture.reset();
      }
      D3D11_TEXTURE2D_DESC desc = {};
      desc.Width = back_buffer_desc.Width;
      desc.Height = back_buffer_desc.Height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; // As the scRGB swapchain
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(native_device->CreateTexture2D(&desc, nullptr, game_device_data.hdr10_scene_texture.put())) || FAILED(native_device->CreateRenderTargetView(game_device_data.hdr10_scene_texture.get(), nullptr, game_device_data.hdr10_scene_rtv.put())) || FAILED(native_device->CreateShaderResourceView(game_device_data.hdr10_scene_texture.get(), nullptr, game_device_data.hdr10_scene_srv.put())))
      {
         game_device_data.hdr10_scene_rtv.reset();
         game_device_data.hdr10_scene_srv.reset();
         game_device_data.hdr10_scene_texture.reset();
         return nullptr;
      }
      return game_device_data.hdr10_scene_rtv.get();
   }

   DrawOrDispatchOverrideType OnDrawOrDispatchSS2(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func)
   {
      // "UI_DRAW_TYPE" 3: the core redirects the UI draws (the ones after the final composite) to its UI texture, by binding it as the render target,
      // and leaves it bound. The game's UI is the last thing drawn in a frame, so it was still bound when the display composition bound the UI texture
      // as a shader resource, and D3D forces that to null (a resource can't be read while bound as an output): the UI never showed. Draw it here and
      // put the game's render target back after each draw (the next UI draw is redirected again). Needs "ENABLE_POST_DRAW_DISPATCH_CALLBACK".
      if (enable_ui_separation && device_data.has_drawn_main_post_processing && original_draw_dispatch_func && device_data.ui_texture_rtv && device_data.ui_latest_original_rtv)
      {
         ComPtr<ID3D11RenderTargetView> rtv;
         native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
         if (rtv.get() == device_data.ui_texture_rtv.get())
         {
            (*original_draw_dispatch_func)();
            ID3D11RenderTargetView* const original_rtv = device_data.ui_latest_original_rtv.get();
            native_device_context->OMSetRenderTargets(1, &original_rtv, nullptr);
            return DrawOrDispatchOverrideType::Replaced;
         }
      }

      auto& game_device_data = GetGameDeviceData(device_data);
      const bool luma_tonemap = GetShaderDefineCompiledNumericalValue(tonemap_type_hash) >= 1; // The mod's own passes are only read by the Luma HDR tonemap type's shaders

      // The final scene composite variants (bloom on/off, in game gamma default/custom), the last scene pass before the UI
      static const uint32_t final_composite_hashes[] = {
         Shader::Hash_StrToNum("93E05B4E"), // Scene + bloom
         Shader::Hash_StrToNum("1F1F3F87"), // Scene + bloom, gamma
         Shader::Hash_StrToNum("D6D950D3"), // Scene, gamma
         Shader::Hash_StrToNum("63BCDC30"), // Scene copy
      };
      bool is_final_composite = false;
      for (uint32_t hash : final_composite_hashes)
         is_final_composite |= original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel);
      // The plain copy variant only counts when it writes the swapchain (the composites do): it might also be a generic copy
      if (is_final_composite && original_shader_hashes.Contains(final_composite_hashes[3], reshade::api::shader_stage::pixel))
      {
         ComPtr<ID3D11RenderTargetView> rtv;
         native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
         ComPtr<ID3D11Resource> render_target;
         if (rtv)
            rtv->GetResource(render_target.put());
         // The redirected draws (see "OnDrawOrDispatch()") target the float scene instead of the swapchain
         const std::shared_lock lock(device_data.mutex);
         is_final_composite = s_redirected_from_swapchain || (render_target && device_data.back_buffers.contains((uint64_t)render_target.get()));
      }

      if (is_final_composite)
         device_data.has_drawn_main_post_processing = true;

      const bool scene_boosts = SceneBoostsActive(luma_tonemap);
      const bool is_world = ContainsAnyPixelShader(original_shader_hashes, world_pixel_shader_hashes, std::size(world_pixel_shader_hashes));
      const bool is_objects = !is_world && ContainsAnyPixelShader(original_shader_hashes, objects_pixel_shader_hashes, std::size(objects_pixel_shader_hashes));
      if (is_world || is_objects)
      {
         ComPtr<ID3D11RenderTargetView> rtv;
         native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
         ComPtr<ID3D11Resource> render_target;
         if (rtv)
            rtv->GetResource(render_target.put());

         if (is_world)
         {
            game_device_data.scene_render_target = render_target.get();

            // HDR lighting: bind the clipped distance of the lightmap atlas (null when off, the shader then skips it).
            // The shader only reads it in HDR with the Luma tonemap type, so it's only computed then.
            const bool hdr_lighting = luma_tonemap && cb_luma_global_settings.DisplayMode == DisplayModeType::HDR && cb_luma_global_settings.GameSettings.AppliedLightPoolBoost > 0.f;
            ID3D11ShaderResourceView* const srv_distance = hdr_lighting ? GetLightmapClippedDistance(native_device, native_device_context, device_data) : nullptr;
            native_device_context->PSSetShaderResources(lightmap_clipped_distance_slot, 1, &srv_distance);
         }

         // Boost mask: opaque draws (no blending on the render target) replace what's behind them (u1), blended ones only add their boosts (u2)
         ID3D11UnorderedAccessView* const uav_mask = scene_boosts ? GetBoostMask(native_device, native_device_context, device_data, render_target.get()) : nullptr;
         if (uav_mask)
         {
            ComPtr<ID3D11BlendState> blend_state;
            FLOAT blend_factor[4];
            UINT sample_mask;
            native_device_context->OMGetBlendState(blend_state.put(), blend_factor, &sample_mask);
            bool blended = false;
            if (blend_state)
            {
               D3D11_BLEND_DESC blend_desc;
               blend_state->GetDesc(&blend_desc);
               blended = blend_desc.RenderTarget[0].BlendEnable;
            }
            ID3D11UnorderedAccessView* const uavs[2] = {blended ? nullptr : uav_mask, blended ? uav_mask : nullptr};
            native_device_context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, boost_mask_uav_slot, 2, uavs, nullptr);
         }
      }
      const bool boost_mask_written = scene_boosts && game_device_data.boost_mask_frame == game_device_data.frame;
      if (is_final_composite)
      {
         // Always bound, null included (then nothing is taken out of the correction). The UAVs are unbound first, or the SRV wouldn't bind.
         if (boost_mask_written)
         {
            ID3D11UnorderedAccessView* const null_uavs[2] = {nullptr, nullptr};
            native_device_context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, boost_mask_uav_slot, 2, null_uavs, nullptr);
         }
         ID3D11ShaderResourceView* const srv_mask = boost_mask_written ? game_device_data.boost_mask_srv.get() : nullptr;
         native_device_context->PSSetShaderResources(boost_mask_composite_slot, 1, &srv_mask);
      }

      // Luma Bloom replaces the game's bloom, which the final composite then never samples: skip its prefilter and its blurs (they only feed it).
      // The blurs ("PostProcess_DarkGaussian") are only skipped between a skipped prefilter and the final composite, in case they're used elsewhere.
      static const uint32_t bloom_prefilter_hashes[] = {Shader::Hash_StrToNum("4BE50809"), Shader::Hash_StrToNum("24B72854")};
      static const uint32_t bloom_blur_hash = Shader::Hash_StrToNum("E9016EBC");
      // Motion vector fill, if the mid frame depth clear didn't already run it this frame (before the acceptance test, which reads the vectors)
      if (SS2MotionFill::g_enable && !SS2MotionFill::g_ran_this_frame.load() && original_shader_hashes.Contains(bloom_prefilter_hashes[0], reshade::api::shader_stage::pixel))
      {
         const auto fill_cs = device_data.native_compute_shaders.find("SS2 MV Fill CS"_h);
         ComPtr<ID3D11DepthStencilView> fill_dsv;
         {
            const std::lock_guard lock(game_device_data.motion_vectors.mutex);
            fill_dsv = game_device_data.motion_vectors.scene_dsv;
         }
         if (fill_cs != device_data.native_compute_shaders.end() && fill_dsv)
            SS2MotionFill::Run(native_device, native_device_context, game_device_data.motion_history, game_device_data.motion_vectors, game_device_data.motion_fill, fill_cs->second.get(), fill_dsv.get(), device_data.uav_max_count, false);
      }
      // Scene depth composite (view model depth converted to the world's, over the depth saved before the mid frame clear), once per frame
      if (SS2SceneDepth::IsEnabled() && !SS2SceneDepth::g_composited_this_frame.load() && original_shader_hashes.Contains(bloom_prefilter_hashes[0], reshade::api::shader_stage::pixel))
      {
         const auto depth_cs = device_data.native_compute_shaders.find("SS2 Scene Depth CS"_h);
         ComPtr<ID3D11DepthStencilView> depth_dsv;
         {
            const std::lock_guard lock(game_device_data.motion_vectors.mutex);
            depth_dsv = game_device_data.motion_vectors.scene_dsv;
         }
         if (depth_cs != device_data.native_compute_shaders.end() && depth_dsv)
            SS2SceneDepth::Composite(native_device, native_device_context, game_device_data.motion_history, game_device_data.scene_depth, depth_cs->second.get(), depth_dsv.get(), device_data.uav_max_count);
      }
      // Super resolution, once per frame right before the prefilter (after the depth composite and the motion vector fill above). The scene it leaves is anti aliased.
      if (!SS2SR::g_ran_this_frame.load() && game_device_data.scene_render_target && original_shader_hashes.Contains(bloom_prefilter_hashes[0], reshade::api::shader_stage::pixel))
      {
         ComPtr<ID3D11ShaderResourceView> mv_srv;
         ComPtr<ID3D11Texture2D> mv_texture;
         {
            const std::lock_guard lock(game_device_data.motion_vectors.mutex);
            mv_texture = game_device_data.motion_vectors.texture;
         }
         const SS2MotionHistory::Camera camera = SS2MotionHistory::GetCurrentCamera(game_device_data.motion_history);
         const SS2MotionHistory::Camera previous_camera = SS2MotionHistory::GetPreviousCamera(game_device_data.motion_history);
         SS2SR::Run(native_device, native_device_context, device_data, game_device_data.super_resolution, game_device_data.scene_render_target, SS2SceneDepth::GetSceneDepthSRV(game_device_data.scene_depth), mv_texture.get(), camera, previous_camera, game_device_data.frame, device_data.uav_max_count);
      }
      // The game's SMAA is skipped when super resolution ran (its blend becomes a copy, see its shader): edge detection and blend weights only feed the blend
      static const uint32_t smaa_edge_hash = Shader::Hash_StrToNum("F86F9178");
      static const uint32_t smaa_weights_hash = Shader::Hash_StrToNum("574B67AC");
      static const uint32_t smaa_blend_hash = Shader::Hash_StrToNum("0247DB4D");
      if (SS2SR::g_ran_this_frame.load() && (original_shader_hashes.Contains(smaa_edge_hash, reshade::api::shader_stage::pixel) || original_shader_hashes.Contains(smaa_weights_hash, reshade::api::shader_stage::pixel)))
         return DrawOrDispatchOverrideType::Skip;
      if (original_shader_hashes.Contains(smaa_blend_hash, reshade::api::shader_stage::pixel))
      {
         const float sr_active = SS2SR::g_ran_this_frame.load() ? 1.f : 0.f;
         if (cb_luma_global_settings.GameSettings.SuperResolutionActive != sr_active)
         {
            cb_luma_global_settings.GameSettings.SuperResolutionActive = sr_active;
            device_data.cb_luma_global_settings_dirty = true;
         }
      }
#if DEVELOPMENT
      // Motion vector acceptance test, once per frame before the bloom prefilter (also when Luma Bloom then skips it)
      if (SS2MVWarpTest::g_enable && game_device_data.scene_render_target && game_device_data.frame != game_device_data.mv_warp_test_frame && original_shader_hashes.Contains(bloom_prefilter_hashes[0], reshade::api::shader_stage::pixel))
      {
         game_device_data.mv_warp_test_frame = game_device_data.frame;
         const auto warp_cs = device_data.native_compute_shaders.find("SS2 MV Warp Test CS"_h);
         ComPtr<ID3D11ShaderResourceView> mv_srv;
         {
            const std::lock_guard lock(game_device_data.motion_vectors.mutex);
            mv_srv = game_device_data.motion_vectors.srv;
         }
         if (warp_cs != device_data.native_compute_shaders.end())
            SS2MVWarpTest::Run(native_device, native_device_context, game_device_data.mv_warp_test, game_device_data.scene_render_target, mv_srv.get(), game_device_data.motion_fill.object_motion_srv.get(), warp_cs->second.get(), device_data.sampler_state_linear.get());
      }
#endif
      if (is_final_composite)
         game_device_data.skipping_game_bloom = false;
      else if (luma_tonemap && cb_luma_global_settings.GameSettings.LumaBloom > 0.f)
      {
         if (original_shader_hashes.Contains(bloom_prefilter_hashes[0], reshade::api::shader_stage::pixel) || original_shader_hashes.Contains(bloom_prefilter_hashes[1], reshade::api::shader_stage::pixel))
         {
            game_device_data.skipping_game_bloom = true;
            return DrawOrDispatchOverrideType::Skip;
         }
         if (game_device_data.skipping_game_bloom && original_shader_hashes.Contains(bloom_blur_hash, reshade::api::shader_stage::pixel))
            return DrawOrDispatchOverrideType::Skip;
      }

      // Luma Bloom: only the composites that add the game's bloom use it (the game's bloom setting turned off means no bloom either way),
      // and only with the Luma tonemap type (the vanilla composites never sample it)
      const bool is_bloom_composite = original_shader_hashes.Contains(final_composite_hashes[0], reshade::api::shader_stage::pixel) || original_shader_hashes.Contains(final_composite_hashes[1], reshade::api::shader_stage::pixel);
      if (is_bloom_composite)
      {
         const bool luma_bloom = luma_tonemap && cb_luma_global_settings.GameSettings.LumaBloom > 0.f;
         if (luma_bloom && !game_device_data.has_drawn_luma_bloom)
         {
            game_device_data.has_drawn_luma_bloom = true;
            DrawLumaBloom(native_device, native_device_context, cmd_list_data, device_data, boost_mask_written);
         }
         // Bound every time, null included (the shader only samples it with Luma Bloom on): a stale slot would sample garbage
         ID3D11ShaderResourceView* const srv_bloom = luma_bloom ? game_device_data.srv_luma_bloom.get() : nullptr;
         native_device_context->PSSetShaderResources(luma_bloom_slot, 1, &srv_bloom);
      }

      // Ambient occlusion: XeGTAO replaces the game's ASSAO. The first pass (it writes the full resolution normals) still runs, and decides
      // whether we take over this frame; the rest of ASSAO is then skipped and our chain runs right before its apply.
      if (original_shader_hashes.Contains(ao_prepare_hash, reshade::api::shader_stage::pixel))
      {
         game_device_data.ao_taken_over = false;
         if (luma_tonemap && user_settings.AmbientOcclusion > 0.f)
            PrepareXeGTAO(native_device, native_device_context, device_data);
         return DrawOrDispatchOverrideType::None;
      }
      if (game_device_data.ao_taken_over && (original_shader_hashes.Contains(ao_depth_mips_hash, reshade::api::shader_stage::pixel) || original_shader_hashes.Contains(ao_generate_hash, reshade::api::shader_stage::pixel) || original_shader_hashes.Contains(ao_blur_hash, reshade::api::shader_stage::pixel)))
      {
         return DrawOrDispatchOverrideType::Skip;
      }
      if (original_shader_hashes.Contains(ao_apply_hash, reshade::api::shader_stage::pixel))
      {
         const bool xegtao = game_device_data.ao_taken_over;
         if (xegtao)
            DrawXeGTAO(native_device_context, device_data);
         // The apply reads it (see its shader) instead of the ASSAO layers; uploaded with this draw's cbuffers
         const float xegtao_active = xegtao ? 1.f : 0.f;
         if (cb_luma_global_settings.GameSettings.AmbientOcclusionActive != xegtao_active)
         {
            cb_luma_global_settings.GameSettings.AmbientOcclusionActive = xegtao_active;
            device_data.cb_luma_global_settings_dirty = true;
         }

         // Always bound, null included: a stale slot would be read as the AO or the scene
         ID3D11ShaderResourceView* const srv_xegtao = xegtao ? game_device_data.ao_final_srv.get() : nullptr;
         ID3D11ShaderResourceView* srv_scene = nullptr;
         if (luma_tonemap && (cb_luma_global_settings.DisplayMode == DisplayModeType::HDR || cb_luma_global_settings.GameSettings.SDRTonemap > 0.f)) // The SDR Tonemap keeps light above white too
            srv_scene = CopySceneForAOApply(native_device, native_device_context, device_data);
         native_device_context->PSSetShaderResources(ao_apply_xegtao_slot, 1, &srv_xegtao);
         native_device_context->PSSetShaderResources(ao_apply_scene_slot, 1, &srv_scene);
      }

      // Opaque model draws also write the motion vectors (a replaced draw skips the core's per draw setup, so it is repeated right before the draw)
      if (original_draw_dispatch_func && (stages & reshade::api::shader_stage::all_graphics) != 0)
      {
         // Depth writing sprites and particles too (the game's DarkWS draws, see "sprite_motion_vectors.h")
         if (SS2SpriteMotionVectors::TryDraw(native_device, native_device_context, device_data, game_device_data.motion_history, game_device_data.motion_vectors, game_device_data.sprite_motion_vectors, original_shader_hashes, *original_draw_dispatch_func) == DrawOrDispatchOverrideType::Replaced)
            return DrawOrDispatchOverrideType::Replaced;
         const auto before_draw = [&]()
         {
            if (is_custom_pass && !updated_cbuffers)
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
               updated_cbuffers = true;
            }
         };
         return SS2MotionVectors::TryDraw(native_device, native_device_context, game_device_data.motion_history, game_device_data.motion_vectors, cmd_list_data, original_shader_hashes, *original_draw_dispatch_func, before_draw);
      }

      return DrawOrDispatchOverrideType::None; // Don't cancel the original draw call
   }
   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      SS2ObjectIdentity::OnFramePresented();
      auto& game_device_data = GetGameDeviceData(device_data);
      SS2SpriteHistory::OnFramePresented(&game_device_data.motion_history);
      SS2MotionHistory::OnPresent(native_device, game_device_data.motion_history);
      SS2MotionVectors::OnPresent(game_device_data.motion_vectors);
      SS2SpriteMotionVectors::OnPresent(game_device_data.sprite_motion_vectors);
      SS2MotionFill::OnPresent();
      const bool sr_active = SS2SR::OnPresent(device_data); // Before the jitter: it asks for the next frame's jitter and scene depth
      SS2Jitter::OnPresent(float(device_data.output_resolution.x), float(device_data.output_resolution.y));
      SS2SceneDepth::OnPresent();

      // Release visible summary of the motion vector system (all builds), once every 600 frames, last finished frame's values
      {
         static uint32_t summary_frame = 0;
         if (++summary_frame % 600 == 0)
         {
            const std::string summary = std::format(
               "[SS2 MV] identity hook {}, objects matched {} no history {}, model MV draws {} (blended {}, no object history {}) refused {} (target {}, depth {}, not custom {}), fill runs {} (at clear {}, at prefilter {}), camera valid {}, jitter {} (phases {}, patched writes {}), sprite hooks {}/7, sprite draws {}/{} eligible (no history {}), scene depth composites {}, super resolution {} (ran {}, draws {}, resets {}, failures {})",
               SS2ObjectIdentity::g_hook_installed, SS2ObjectIdentity::g_matched_last_frame, SS2ObjectIdentity::g_no_history_last_frame,
               SS2MotionVectors::g_drawn_last_frame, SS2MotionVectors::g_drawn_blended_last_frame, SS2MotionVectors::g_no_object_history_last_frame,
               SS2MotionVectors::g_refused_target_last_frame + SS2MotionVectors::g_refused_depth_last_frame + SS2MotionVectors::g_refused_not_custom_last_frame,
               SS2MotionVectors::g_refused_target_last_frame, SS2MotionVectors::g_refused_depth_last_frame, SS2MotionVectors::g_refused_not_custom_last_frame,
               SS2MotionFill::g_runs_last_frame, SS2MotionFill::g_at_clear_last_frame, SS2MotionFill::g_at_prefilter_last_frame,
               SS2MotionHistory::g_camera_valid_last_frame, SS2Jitter::IsActive(), SS2Jitter::GetJitterPhases(), SS2Jitter::g_patched_writes_last_frame, SS2SpriteHistory::g_hooks_installed,
               SS2SpriteMotionVectors::g_drawn_last_frame, SS2SpriteMotionVectors::g_eligible_last_frame, SS2SpriteMotionVectors::g_no_history_last_frame,
               SS2SceneDepth::g_composited_last_frame, sr_active, SS2SR::g_ran_last_frame, SS2SR::g_draws, SS2SR::g_resets, SS2SR::g_failures);
            reshade::log::message(reshade::log::level::info, summary.c_str());
         }
      }

      device_data.has_drawn_main_post_processing = false;
      game_device_data.has_drawn_luma_bloom = false;
      game_device_data.skipping_game_bloom = false;
      game_device_data.scene_render_target = nullptr;
      // Release the lightmap entries of atlases not drawn for ~5 seconds (levels change atlases, and each entry keeps its atlas alive)
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         std::erase_if(game_device_data.lightmap_clipped_distances, [&](const auto& item)
            { return game_device_data.frame - item.second.last_used_frame > 300; });
      }
      game_device_data.frame++;
      game_device_data.srv_luma_bloom.reset();
      game_device_data.ao_taken_over = false;
      game_device_data.ao_depth_srv.reset();
      game_device_data.ao_assao_cb.reset();

      // HDR10 output: the float scene starts the next frame black, as the swapchain would have been cleared (see "OnDrawOrDispatch()")
      if (game_device_data.hdr10_scene_rtv)
      {
         ComPtr<ID3D11DeviceContext> native_device_context;
         native_device->GetImmediateContext(native_device_context.put());
         const FLOAT black[4] = {0.f, 0.f, 0.f, 0.f};
         native_device_context->ClearRenderTargetView(game_device_data.hdr10_scene_rtv.get(), black);
      }

      // The highlight boosts follow the peak and paper white (uploaded with the next frame's settings)
      if (UpdateAppliedHighlightBoosts(user_settings, cb_luma_global_settings.GameSettings, cb_luma_global_settings.ScenePeakWhite, cb_luma_global_settings.ScenePaperWhite, ScaleHighlightBoostsToDisplay()))
         device_data.cb_luma_global_settings_dirty = true;
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      // ReShade.ini is ready here, so load its values.
      reshade::get_config_value(runtime, NAME, "VideoAutoHDR", cb_luma_global_settings.GameSettings.VideoAutoHDR);
      reshade::get_config_value(runtime, NAME, "HDRLighting", user_settings.HDRLighting);
      reshade::get_config_value(runtime, NAME, "HDRReflections", user_settings.HDRReflections);
      reshade::get_config_value(runtime, NAME, "EmissiveBrightness", user_settings.EmissiveBrightness);
      reshade::get_config_value(runtime, NAME, "EmissiveHighlights", user_settings.EmissiveHighlights);
      reshade::get_config_value(runtime, NAME, "HueCorrection", cb_luma_global_settings.GameSettings.HueCorrection);
      reshade::get_config_value(runtime, NAME, "ChrominanceCorrection", cb_luma_global_settings.GameSettings.ChrominanceCorrection);
      reshade::get_config_value(runtime, NAME, "ShoulderStrength", cb_luma_global_settings.GameSettings.ShoulderStrength);
#if DEVELOPMENT // Always on in release builds (no setting)
      reshade::get_config_value(runtime, NAME, "VideoDeband", cb_luma_global_settings.GameSettings.VideoDeband);
      reshade::get_config_value(runtime, NAME, "VideoBicubicChroma", cb_luma_global_settings.GameSettings.VideoBicubicChroma);
#endif
      reshade::get_config_value(runtime, NAME, "LumaBloom", cb_luma_global_settings.GameSettings.LumaBloom);
      reshade::get_config_value(runtime, NAME, "LumaBloomIntensity", cb_luma_global_settings.GameSettings.LumaBloomIntensity);
      reshade::get_config_value(runtime, NAME, "LumaBloomThreshold", cb_luma_global_settings.GameSettings.LumaBloomThreshold);
      reshade::get_config_value(runtime, NAME, "AmbientOcclusion", user_settings.AmbientOcclusion);
      reshade::get_config_value(runtime, NAME, "HighlightBoosts", g_highlight_boosts);
      reshade::get_config_value(runtime, NAME, "AutoHighlightBoosts", g_auto_highlight_boosts);
      reshade::get_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
      reshade::get_config_value(runtime, NAME, "SDRTonemap", cb_luma_global_settings.GameSettings.SDRTonemap);
      reshade::get_config_value(runtime, NAME, "Dithering", cb_luma_global_settings.GameSettings.Dithering);

      // Older configs: the video Auto HDR and deband were sliders, the ambient occlusion was a choice of 3 (any of ours is now XeGTAO)
      auto& game_settings = cb_luma_global_settings.GameSettings;
      user_settings.AmbientOcclusion = user_settings.AmbientOcclusion > 0.f ? 1.f : 0.f;
      game_settings.VideoAutoHDR = game_settings.VideoAutoHDR > 0.f ? video_auto_hdr_on : 0.f;
      game_settings.VideoDeband = game_settings.VideoDeband > 0.f ? video_deband_on : 0.f;
      UpdateAppliedHighlightBoosts(user_settings, game_settings, cb_luma_global_settings.ScenePeakWhite, cb_luma_global_settings.ScenePaperWhite, ScaleHighlightBoostsToDisplay());
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      auto& settings = cb_luma_global_settings.GameSettings;
      const auto& defaults = default_luma_global_game_settings;
      const bool luma_tonemap = GetShaderDefineCompiledNumericalValue(tonemap_type_hash) >= 1;
      const bool hdr = cb_luma_global_settings.DisplayMode == DisplayModeType::HDR;

      // A titled section, greyed out (with the reason) when its settings can't apply. Close it with "ImGui::EndDisabled()".
      auto begin_section = [](const char* title, bool available, const char* unavailable_reason)
      {
         ImGui::SeparatorText(title);
         if (!available)
            ImGui::TextDisabled("%s", unavailable_reason);
         ImGui::BeginDisabled(!available);
      };
      const char* const needs_luma_tonemap = "Off: needs the Luma HDR (Vanilla+) tonemap type (Advanced Settings).";
      const char* const needs_hdr = luma_tonemap ? "Off: needs HDR output." : needs_luma_tonemap;
      auto float_setting_changed = [&](float& value, const char* name)
      {
         reshade::set_config_value(runtime, NAME, name, value);
         device_data.cb_luma_global_settings_dirty = true;
      };
      // The plain tooltip, or the technical one with "Enthusiast Tooltips" on
      auto tooltip = [](const char* text, const char* enthusiast_text)
      {
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", g_enthusiast_tooltips ? enthusiast_text : text);
      };
      auto reset_button = [&](float& value, float default_value, const char* name)
      {
         if (DrawResetButton(value, default_value, name, runtime))
            device_data.cb_luma_global_settings_dirty = true;
      };
      auto bool_setting_changed = [&](bool value, const char* name)
      {
         reshade::set_config_value(runtime, NAME, name, value);
         device_data.cb_luma_global_settings_dirty = true;
      };

      ImGui::TextDisabled("Hover over a setting to see what it does. Changes apply immediately.");

      // Highlights: the boosts above SDR white
      begin_section("Highlights", luma_tonemap && hdr, needs_hdr);
      if (ImGui::Checkbox("Asset Highlight Boost##HighlightBoosts", &g_highlight_boosts))
         bool_setting_changed(g_highlight_boosts, "HighlightBoosts");
      tooltip("Lets lamps, screens, shiny reflections and the brightest patches of light on walls shine brighter than a white wall, as light sources do in HDR.\n"
              "The original game's textures and lighting couldn't go brighter than white, so its lights looked no brighter than paper.\n"
              "Off shows them as in the original game.",
         "The game's assets stop at SDR white: 8-bit emissive textures, 8-bit (or BC7) cube map reflections and a lightmap baked clipped.\n"
         "This extends each one above paper white where it clipped, hue preserving and in linear light: the lightmap from the shape of its clipped discs,\n"
         "the reflections at the top of their range, and emissives by texel brightness and by how deep the texel sits in the texture's bright area.\n"
         "The boosted share of each pixel is tracked, so the hue and saturation correction and the bloom treat it separately. Off is vanilla.");
      if (g_highlight_boosts)
      {
         if (ImGui::Checkbox("Auto Boost##AutoHighlightBoosts", &g_auto_highlight_boosts))
            bool_setting_changed(g_auto_highlight_boosts, "AutoHighlightBoosts");
         tooltip("Uses tuned amounts and adapts them to your display's peak brightness, so highlights look equally strong on dimmer and brighter HDR displays.\n"
                 "Turn it off to set each boost yourself.",
            "Uses the tuned defaults (lamp highlights 4x, reflections and light pools 0.5) and carries them over to your peak and paper white:\n"
            "each boost's brightest highlight keeps the perceptual (PQ) position between paper white and peak it has on the reference display\n"
            "(1060 nits peak, 203 nits paper white), found through the inverse of the highlight rolloff. Manual values are carried over the same way.\n"
            "Light pools are only ever reduced, lamps only change above paper white.");
      }
      if (g_highlight_boosts && !g_auto_highlight_boosts)
      {
         // The boosts on this display (the sliders are their values on the reference display), for the readouts: what the brightest parts reach on it, after the highlight rolloff
         CB::LumaGameSettings applied = settings;
         UpdateAppliedHighlightBoosts(user_settings, applied, cb_luma_global_settings.ScenePeakWhite, cb_luma_global_settings.ScenePaperWhite, ScaleHighlightBoostsToDisplay());
         const double paper_white_nits = cb_luma_global_settings.ScenePaperWhite;
         auto displayed_nits = [&](double scale)
         { return HighlightRolloff(scale, cb_luma_global_settings.ScenePeakWhite / paper_white_nits) * paper_white_nits; };
         {
            // Readout: a white wall at the deepest clipped discs ("DeepestLightPoolScale()", in the scene's gamma space)
            std::string format = "Off";
            if (user_settings.HDRLighting > 0.f)
               format = std::format("%.2f (largest up to ~{:.0f} nits)", displayed_nits(DecodeSceneHighlight(DeepestLightPoolScale(applied.AppliedLightPoolBoost), SceneHighlightsAreSRGB())));
            if (ImGui::SliderFloat("Light Pools##HDRLighting", &user_settings.HDRLighting, 0.f, 1.f, format.c_str()))
               float_setting_changed(user_settings.HDRLighting, "HDRLighting");
            tooltip("The brightest patches of light that lamps cast on walls and floors were cut off flat in the original game's lighting.\n"
                    "This rebuilds them as smooth highlights that rise towards their center.\n"
                    "The number in brackets is how bright the largest ones get on a white wall. 0 turns it off.",
               "The lightmap atlas is 8-bit and was baked clipped: about 7% of the lit texels sit at 255, in flat discs at the centers of the light pools.\n"
               "A compute pass measures each texel's distance to the real falloff edge, and the lightmap is scaled by a dome that leaves the edge\n"
               "at the typical falloff slope and tends to 1 + 2x this value, all channels together. The distance is capped at 12 texels,\n"
               "so the largest discs set the readout. Reduced on displays dimmer than the reference, never raised.");
            reset_button(user_settings.HDRLighting, default_user_settings.HDRLighting, "HDRLighting");
         }
         {
            // Readout: "ExpandCubeMapReflection()" reaches 1 + the boost at the whitest texels (gamma space)
            std::string format = "Off";
            if (user_settings.HDRReflections > 0.f)
               format = std::format("%.2f (brightest ~{:.0f} nits)", displayed_nits(DecodeSceneHighlight(1.0 + applied.AppliedReflectionBoost, SceneHighlightsAreSRGB())));
            if (ImGui::SliderFloat("Reflections##HDRReflections", &user_settings.HDRReflections, 0.f, 1.f, format.c_str()))
               float_setting_changed(user_settings.HDRReflections, "HDRReflections");
            tooltip("Shiny surfaces reflect a stored picture of their surroundings that can't go brighter than white.\n"
                    "This lets the brightest parts of those reflections, mostly reflected lamps, shine brighter, while the rest stays as it was.\n"
                    "The number in brackets is how bright they get. 0 turns it off.",
               "The cube maps are 8-bit (or BC7), so reflected lights stop at 1 times the surface lighting. Their top quarter (max channel above 0.75,\n"
               "gamma space) is expanded by a C1 quadratic that reaches 1 + 2x this value at white, hue preserving; the rest is unchanged.\n"
               "Capped at 2x on bright displays, as steeper curves turn the 8-bit steps of the cube maps into visible bands.");
            reset_button(user_settings.HDRReflections, default_user_settings.HDRReflections, "HDRReflections");
         }
         if (ImGui::SliderFloat("Lamps & Screens Brightness##EmissiveBrightness", &user_settings.EmissiveBrightness, 1.f, 4.f, "%.2fx"))
            float_setting_changed(user_settings.EmissiveBrightness, "EmissiveBrightness");
         tooltip("Overall brightness of lamps, screens and indicator lights, darker parts included. 1 matches the original game.",
            "Linear scale of the emissive term only (texture x Illumination x Color of self-illuminated materials); the lit part of the surface is untouched.\n"
            "Below paper white it applies as set on every display, the part above it is carried over to the display with the highlights.");
         reset_button(user_settings.EmissiveBrightness, default_user_settings.EmissiveBrightness, "EmissiveBrightness");
         {
            // Readout: what the whitest parts reach on this display (brightness times highlights, their excess remapped, after the highlight rolloff)
            const double emissive_top_excess = (std::max)(user_settings.EmissiveBrightness, 1.f) * user_settings.EmissiveHighlights - 1.0;
            const std::string format = std::format("%.1fx (whitest parts ~{:.0f} nits)", displayed_nits(1.0 + RemapEmissiveExcess(emissive_top_excess, applied.AppliedEmissiveExcessCurve, emissive_top_excess)));
            if (ImGui::SliderFloat("Lamps & Screens Highlights##EmissiveHighlights", &user_settings.EmissiveHighlights, 1.f, 10.f, format.c_str()))
               float_setting_changed(user_settings.EmissiveHighlights, "EmissiveHighlights");
            tooltip("How bright the brightest parts of lamps and screens get (light panels, bulbs, screen text), while frames and darker areas stay as they are.\n"
                    "The centers of bright areas rise the most, so lamps get a natural hot spot with a hint of their color instead of a flat white shape.\n"
                    "The number in brackets is how bright the whitest parts get on your display. 1 matches the original game.",
               "Emissive boost weighted by the 4th power of the texel's linear brightness and by how deep it sits inside the texture's bright area,\n"
               "read from a ~8x8 mip (plateau edges keep 35%), since the art draws lamp cores as flat white. The excess above paper white takes on\n"
               "half of the chroma of its surroundings in the texture, and is carried over to the display by a remap with slope 1 at paper white,\n"
               "so nothing below it changes. Added to the pixel as linear light. The readout is the whitest texel, after the highlight rolloff.");
            reset_button(user_settings.EmissiveHighlights, default_user_settings.EmissiveHighlights, "EmissiveHighlights");
         }
      }
      ImGui::EndDisabled();

      begin_section("Color", luma_tonemap && hdr, needs_hdr);
      if (ImGui::SliderFloat("Shoulder Strength##ShoulderStrength", &settings.ShoulderStrength, 0.5f, 3.f, "%.2f"))
         float_setting_changed(settings.ShoulderStrength, "ShoulderStrength");
      tooltip("How gradually highlights roll off toward your display's peak brightness.\n"
              "Lower: highlights reach peak brightness more gradually, a softer look. Higher: they stay brighter longer and compress harder near the peak.",
         "The compression strength of the C-infinity max-channel rolloff (BT.2020, anchored at paper white) in the final HDR display map. The Luma Bloom input uses the same value.");
      reset_button(settings.ShoulderStrength, defaults.ShoulderStrength, "ShoulderStrength");
      if (ImGui::SliderFloat("Hue Correction##HueCorrection", &settings.HueCorrection, 0.f, 1.f, settings.HueCorrection > 0.f ? "%.2f" : "Off"))
         float_setting_changed(settings.HueCorrection, "HueCorrection");
      tooltip("The original game shifted very bright colors towards other colors (an orange glow could turn yellow, for example).\n"
              "HDR shows their true color, which can differ from what the artists saw. This brings back the original game's colors at HDR brightness.\n"
              "0 shows the true HDR colors. Highlights boosted by this mod keep their own colors either way.",
         "The game's 8-bit buffers clipped every channel at 1, often after each draw, which shifted the hue of anything brighter.\n"
         "This takes the hue (in MacLeod-Boynton cone space, whose hue lines follow the dominant wavelength) from a soft version of that clip\n"
         "(per channel Reinhard, identity up to SDR white, ceiling 5x), keeping the HDR brightness: far brighter colors keep turning towards\n"
         "the primaries instead of collapsing to white. The mod's own boosts are excluded from the reference: it only corrects what the game clipped.");
      reset_button(settings.HueCorrection, defaults.HueCorrection, "HueCorrection");
      if (ImGui::SliderFloat("Saturation Correction##ChrominanceCorrection", &settings.ChrominanceCorrection, 0.f, 1.f, settings.ChrominanceCorrection > 0.f ? "%.2f" : "Off"))
         float_setting_changed(settings.ChrominanceCorrection, "ChrominanceCorrection");
      tooltip("The same for how colorful very bright areas are: the original game showed them paler, often close to white\n"
              "(a brightly lit green robot looked white, for example). This brings back that look. Lower values keep them more colorful.",
         "Takes the MacLeod-Boynton purity of the soft clipped reference (see Hue Correction), at the HDR brightness.");
      reset_button(settings.ChrominanceCorrection, defaults.ChrominanceCorrection, "ChrominanceCorrection");
      ImGui::EndDisabled();

      begin_section("Ambient Occlusion", luma_tonemap, needs_luma_tonemap);
      bool xegtao = user_settings.AmbientOcclusion > 0.f;
      if (ImGui::Checkbox("XeGTAO##AmbientOcclusion", &xegtao))
      {
         user_settings.AmbientOcclusion = xegtao ? 1.f : 0.f;
         float_setting_changed(user_settings.AmbientOcclusion, "AmbientOcclusion");
      }
      tooltip("The soft shadowing in corners, creases and where objects meet.\n"
              "On: a cleaner, more accurate version that follows the shape of the scene more closely. Off: the original effect.\n"
              "In HDR, it doesn't darken lights or bright highlights.",
         "On: Intel's XeGTAO (ground truth AO) at full resolution, replacing the remaster's half resolution Intel ASSAO, with the game's own depth,\n"
         "normals and radius, and both denoise passes. Off: the game's ASSAO. Either way it's applied so that light above paper white isn't occluded.");
      reset_button(user_settings.AmbientOcclusion, default_user_settings.AmbientOcclusion, "AmbientOcclusion");
      ImGui::EndDisabled();

      begin_section("Bloom", luma_tonemap, needs_luma_tonemap);
      bool luma_bloom = settings.LumaBloom > 0.f;
      if (ImGui::Checkbox("Luma Bloom##LumaBloom", &luma_bloom))
      {
         settings.LumaBloom = luma_bloom ? 1.f : 0.f;
         float_setting_changed(settings.LumaBloom, "LumaBloom");
      }
      tooltip("Replaces the game's bloom with a smoother, wider glow around lights. Off uses the game's own bloom.",
         "Replaces the game's bloom with a Gaussian mip pyramid computed in linear HDR, its input rolled off to the display peak.\n"
         "Its source leaves out the mod's highlight boosts, so lights glow as much as in the original game rather than more.");
      reset_button(settings.LumaBloom, defaults.LumaBloom, "LumaBloom");
      if (luma_bloom)
      {
         if (ImGui::SliderFloat("Intensity##LumaBloomIntensity", &settings.LumaBloomIntensity, 0.f, 2.f, "%.2f"))
            float_setting_changed(settings.LumaBloomIntensity, "LumaBloomIntensity");
         tooltip("How strong the glow is. At 1 it's about as strong as the game's own bloom.",
            "Multiplier of the bloom added to the scene, in linear. At 1 it adds about as much light as the game's bloom did.");
         reset_button(settings.LumaBloomIntensity, defaults.LumaBloomIntensity, "LumaBloomIntensity");
         if (ImGui::SliderFloat("Threshold##LumaBloomThreshold", &settings.LumaBloomThreshold, 0.05f, 2.f, "%.2f"))
            float_setting_changed(settings.LumaBloomThreshold, "LumaBloomThreshold");
         tooltip("How bright something has to be before it glows. Lower values make more of the scene glow.",
            "Soft threshold on linear brightness, where 1 is paper white. The default (0.45) is the game's bloom threshold (0.7 in gamma space).");
         reset_button(settings.LumaBloomThreshold, defaults.LumaBloomThreshold, "LumaBloomThreshold");
      }
      ImGui::EndDisabled();

      begin_section("Cutscene Videos", luma_tonemap, needs_luma_tonemap);
      ImGui::BeginDisabled(!hdr);
      bool video_auto_hdr = settings.VideoAutoHDR > 0.f;
      if (ImGui::Checkbox("Auto HDR##VideoAutoHDR", &video_auto_hdr))
      {
         settings.VideoAutoHDR = video_auto_hdr ? video_auto_hdr_on : 0.f;
         float_setting_changed(settings.VideoAutoHDR, "VideoAutoHDR");
      }
      tooltip("HDR only. Lets the brightest parts of the cutscenes (explosions, lights, bright skies) reach your display's peak brightness.\n"
              "Off shows them as they were made, in SDR.",
         "PumboAutoHDR: expands the top of the SDR range towards the peak white, leaving shadows and midtones at their SDR level.\n"
         "Independently of it, the videos are always debanded and their chroma (stored at a quarter of the resolution) is upscaled bicubically,\n"
         "and they're decoded as BT.709 above 576 lines and BT.601 below.");
      reset_button(settings.VideoAutoHDR, defaults.VideoAutoHDR, "VideoAutoHDR");
      ImGui::EndDisabled();
      ImGui::EndDisabled();

      // SDR only (hidden in HDR)
      if (!hdr)
      {
         begin_section("SDR", luma_tonemap, needs_luma_tonemap);
         bool sdr_tonemap = settings.SDRTonemap > 0.f;
         if (ImGui::Checkbox("SDR Tonemap##SDRTonemap", &sdr_tonemap))
         {
            settings.SDRTonemap = sdr_tonemap ? 1.f : 0.f;
            float_setting_changed(settings.SDRTonemap, "SDRTonemap");
         }
         tooltip("The original game cut everything brighter than white off flat, so bright lights and glows lost their detail.\n"
                 "This fades them gently into white instead, keeping some of that detail. Whites look slightly softer.\n"
                 "Off shows the original game's look.",
            "Per channel C-infinity rolloff to SDR white: identity up to 0.8, white lands at about 0.93, as in the Thief: The Dark Project\n"
            "Remastered Luma mod. Per channel like the original clip, so bright colors turn and whiten the same way. With it on, the lighting\n"
            "shaders no longer clip each draw at white and the ambient occlusion leaves light above white alone, as in HDR.");
         reset_button(settings.SDRTonemap, defaults.SDRTonemap, "SDRTonemap");
         bool dithering = settings.Dithering > 0.f;
         if (ImGui::Checkbox("Dithering##Dithering", &dithering))
         {
            settings.Dithering = dithering ? 1.f : 0.f;
            float_setting_changed(settings.Dithering, "Dithering");
         }
         tooltip("Adds a very fine, invisible noise that hides the visible color steps (banding) in dark, smooth gradients.",
            "Triangular noise of one 8 bit sRGB step on the final output, which the OS stores at 8 bits in SDR, varying every frame.\n"
            "The mod renders at 16 bits internally, so this removes the banding added by the last quantization.");
         reset_button(settings.Dithering, defaults.Dithering, "Dithering");
         ImGui::EndDisabled();
      }

      ImGui::NewLine();
      ImGui::Separator();
      if (ImGui::Checkbox("Enthusiast Tooltips##EnthusiastTooltips", &g_enthusiast_tooltips))
         reshade::set_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
      tooltip("Shows technical descriptions of how each option works instead of these short ones.",
         "Technical descriptions of how each option works. Off shows short, plain ones.");

#if DEVELOPMENT
      ImGui::NewLine();
      ImGui::Text("Development A/B (not saved, applies immediately)");
      struct DevBypass
      {
         const char* label;
         uint32_t bit;
         const char* tooltip;
      };
      static const DevBypass dev_bypasses[] = {
         {"Bypass Highlight Rolloff", 1u << 1, "Turns the highlight rolloff to the peak brightness off: highlights above the peak clip on the display."},
         {"Bypass Bloom Clamp", 1u << 2, "Lets the bloom see the scene above the SDR range again (the bloom gets stronger than vanilla)."},
         {"Bypass SMAA HDR Handling", 1u << 4, "Runs the game's anti-aliasing on the raw HDR scene again: brightness above the SDR range is no longer compressed while it detects and blends edges."},
         {"Show Boosted Surfaces", 1u << 5, "Paints the scene magenta by how much of each pixel the boosts above SDR white make up (HDR Lighting, HDR Reflections, emissives),\nwhich the hue and saturation correction and the Luma Bloom leave alone."},
         {"Bypass Bloom Unboosted Source", dev_bypass_bloom_unboosted_source, "Luma Bloom sees the boosts above SDR white again: boosted lamps and light pools glow more than in the game."},
         {"Fixed Highlight Boosts", dev_bypass_highlight_boosts_peak_scaling, "The highlight boosts use the sliders' values on every display again, instead of being scaled to the peak and paper white (the sliders are tuned for 1060 nits)."},
         {"Bypass Lamp Core Shaping", 1u << 8, "Lamps and screens rise by each texel's own brightness only again: the flat white cores of the lamp textures stay flat (no brighter center)."},
         {"Bypass Lamp Core Tint", 1u << 9, "Lamp highlights keep their own texel's color as they rise above SDR white, instead of taking on half of the color of their surroundings in the texture."},
         {"Bypass MacLeod-Boynton Hue Correction", 1u << 11, "Hue and saturation correction in Oklab towards the hard clipped color again (instead of MacLeod-Boynton towards the soft clipped one)."},
         {"Bypass HDR10 Dithering", 1u << 12, "No 10 bit dithering of the HDR10 output (only with the HDR10 output format)."},
         {"Bypass Lamp Linear Add", 1u << 10, "Adds the boosted lamp light to the lit part of the lamp in gamma space again (as before): lit lamps overshoot the sliders and their readout."},
      };
      {
         // Always on in release builds (no setting)
         bool video_deband = settings.VideoDeband > 0.f;
         if (ImGui::Checkbox("Video Deband##VideoDeband", &video_deband))
         {
            settings.VideoDeband = video_deband ? video_deband_on : 0.f;
            float_setting_changed(settings.VideoDeband, "VideoDeband");
         }
         bool video_bicubic_chroma = settings.VideoBicubicChroma > 0.f;
         if (ImGui::Checkbox("Video Sharper Colors##VideoBicubicChroma", &video_bicubic_chroma))
         {
            settings.VideoBicubicChroma = video_bicubic_chroma ? 1.f : 0.f;
            float_setting_changed(settings.VideoBicubicChroma, "VideoBicubicChroma");
         }
      }
      ImGui::SliderFloat("XeGTAO Final Value Power", &g_xegtao_final_value_power, 0.3f, 4.5f, "%.2f");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("How dark the XeGTAO shadowing is (1 is its raw value, higher is darker). Applies from the next frame.");
      for (const DevBypass& dev_bypass : dev_bypasses)
      {
         bool bypassed = (cb_luma_global_settings.GameSettings.DevBypassFlags & dev_bypass.bit) != 0;
         if (ImGui::Checkbox(dev_bypass.label, &bypassed))
         {
            if (bypassed)
               cb_luma_global_settings.GameSettings.DevBypassFlags |= dev_bypass.bit;
            else
               cb_luma_global_settings.GameSettings.DevBypassFlags &= ~dev_bypass.bit;
            device_data.cb_luma_global_settings_dirty = true;
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", dev_bypass.tooltip);
      }
#endif

      // Credits and links, at the bottom of the menu
      ImGui::NewLine();
      ImGui::Separator();
      ImGui::TextUnformatted("Luma For System Shock 2: 25th Anniversary Remaster Made By Ostad");
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 94, 91, 255)); // Ko-fi red
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(255, 116, 113, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(255, 138, 135, 255));
      ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
      if (ImGui::Button("Support me on Ko-fi"))
         ShellExecuteA(nullptr, "open", "https://ko-fi.com/ostadgaming", nullptr, nullptr, SW_SHOWNORMAL);
      ImGui::PopStyleColor(4);
      ImGui::SameLine();
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(88, 101, 242, 255)); // Discord blurple
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(110, 121, 245, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(132, 141, 247, 255));
      ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
      if (ImGui::Button("Join the HDR Den Discord"))
      {
         // Unique link for Luma's HDR Den (tracks the origin of people joining); do not share for other purposes.
         static const std::string discord_link = std::string("https://discord.gg/J9fM") + std::string("3EVuEZ");
         ShellExecuteA(nullptr, "open", discord_link.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      }
      ImGui::PopStyleColor(4);
   }

   void PrintImGuiAbout() override
   {
      ImGui::Text("System Shock 2: 25th Anniversary Remaster Luma mod");
      ImGui::Text("Video Auto HDR: PumboAutoHDR (github.com/Filoppi/PumboAutoHDR).");
      ImGui::Text("Luma Bloom: Luma framework pyramid bloom.");
      ImGui::Text("XeGTAO ambient occlusion by Intel (MIT, github.com/GameTechDev/XeGTAO).");
   }
};

// This is where everything starts from, the very first call to the dll.
BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      const char* project_name = PROJECT_NAME;
      const char* cleared_project_name = (project_name[0] == '_') ? (project_name + 1) : project_name;

      uint32_t mod_version = 1; // Increase this to reset the game settings and shader binaries after making large changes to your mod
      Globals::SetGlobals(cleared_project_name, "System Shock 2: 25th Anniversary Remaster Luma mod", "" /*E.g. Nexus link*/, mod_version);

      // The following can be toggled in the dev settings (it generally only fully applies after changing the game's resolution).
      // Upgrades are on (HDR needs them), the swapchain format is picked in "OnInitDevice()".
      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
      swapchain_upgrade_type = SwapchainUpgradeType::scRGB;
      texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
      // Texture upgrades (8 bit unorm and 11 bit float etc to 16 bit float)
      texture_upgrade_formats = {
         reshade::api::format::r8g8b8a8_unorm,
         reshade::api::format::r8g8b8a8_unorm_srgb,
         reshade::api::format::r8g8b8a8_typeless,
         reshade::api::format::r8g8b8x8_unorm,
         reshade::api::format::r8g8b8x8_unorm_srgb,
         reshade::api::format::b8g8r8a8_unorm,
         reshade::api::format::b8g8r8a8_unorm_srgb,
         reshade::api::format::b8g8r8a8_typeless,
         reshade::api::format::b8g8r8x8_unorm,
         reshade::api::format::b8g8r8x8_unorm_srgb,
         reshade::api::format::b8g8r8x8_typeless,

         reshade::api::format::r10g10b10a2_unorm,
         reshade::api::format::r10g10b10a2_typeless,

         reshade::api::format::r11g11b10_float,
      };
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio | (uint32_t)TextureFormatUpgrades2DSizeFilters::No1Px;

      // Update samples to override the bias, based on the rendering resolution etc
      enable_samplers_upgrade = false;

#if DEVELOPMENT
      forced_shader_names.emplace(Shader::Hash_StrToNum("93E05B4E"), "Final Composite (Scene + Bloom)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("1F1F3F87"), "Final Composite (Scene + Bloom, Gamma)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("D6D950D3"), "Final Composite (Scene, Gamma)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("63BCDC30"), "Final Composite (Scene Copy)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("4BE50809"), "Dark Bloom Prefilter");
      forced_shader_names.emplace(Shader::Hash_StrToNum("80336E8B"), "World (Lightmapped)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("A6CC80BC"), "World (Lightmapped, Bicubic)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("F9570072"), "Objects");
      forced_shader_names.emplace(Shader::Hash_StrToNum("B93962EF"), "Objects (Alpha Test)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("24B72854"), "Bloom Prefilter");
      forced_shader_names.emplace(Shader::Hash_StrToNum("23763395"), "Video (YUV 3 planes)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("B7DA5C77"), "Video (YUV 2 planes)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("925ED8E7"), "ASSAO Prepare Depths + Normals");
      forced_shader_names.emplace(Shader::Hash_StrToNum("45375040"), "ASSAO Depth Mips");
      forced_shader_names.emplace(Shader::Hash_StrToNum("B500D766"), "ASSAO Generate AO");
      forced_shader_names.emplace(Shader::Hash_StrToNum("AD6F8CF2"), "ASSAO Smart Blur");
      forced_shader_names.emplace(Shader::Hash_StrToNum("DC1397E9"), "ASSAO Apply");
#endif

      game = new SS2Game();
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
