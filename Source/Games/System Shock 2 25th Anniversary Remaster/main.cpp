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
#include "motion_blur.h"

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
   // The per object motion blur's textures (see "motion_blur.h")
   SS2MotionBlur::State motion_blur;
#if DEVELOPMENT
   // The motion vector acceptance test (see "mv_warp_test.h")
   SS2MVWarpTest::State mv_warp_test;
   uint64_t mv_warp_test_frame = UINT64_MAX; // The frame it last ran in
#endif

   // Guards the lazily created textures and "lightmap_clipped_distances" (never held across draws)
   std::mutex resources_mutex;

   // Luma Bloom
   ComPtr<ID3D11SamplerState> bloom_linear_sampler; // Linear clamp, bound at PS s2 for the final composites ("SS2_BLOOM_LINEAR_SAMPLER" in HDR.hlsl), created once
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
   // which the display composition reads (see the HDR10 redirect in "OnDrawOrDispatch()")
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
   // emissives, see "WriteBoostMask()" in Includes/DarkMaterial.hlsl), so the Luma Bloom source leaves the boosts alone.
   // Same size as the scene.
   ComPtr<ID3D11Texture2D> boost_mask_texture;
   ComPtr<ID3D11UnorderedAccessView> boost_mask_uav;
   ComPtr<ID3D11ShaderResourceView> boost_mask_srv;
   uint64_t boost_mask_frame = UINT64_MAX;        // The frame it was cleared and written in
   ComPtr<ID3D11Resource> scene_render_target; // The world shader's render target this frame (held: super resolution, motion blur and the warp test use it later in the frame), reset in "OnPresent()"
};

namespace
{
   // Free texture slot of the final composites that add the bloom (they declare t0 scene and t1 bloom)
   constexpr UINT luma_bloom_slot = 2;
   // Free sampler slot of the same composites (see "SS2_BLOOM_LINEAR_SAMPLER" in HDR.hlsl)
   constexpr UINT bloom_linear_sampler_slot = 2;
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
   // Boost mask: written by the world and objects shaders (u3 for opaque draws, u4 for blended ones, after the objects' three render targets: the scene,
   // the motion vectors and the character mask, which a UAV can't share a slot with), read by the final composites (t3, after t0-t2) and the Luma Bloom source (CS t1)
   constexpr UINT boost_mask_uav_slot = 3;
   constexpr UINT boost_mask_composite_slot = 3;
   // HDR10 output: the float scene, read by the display composition (its HLSL hardcodes t64, see "Luma_SS2_DisplayComposition.hlsl").
   // A slot neither the game nor the core's composition (t0-t4) uses, so the binding from the frame's last swapchain draw lasts until "Present()".
   constexpr UINT hdr10_scene_slot = 64;
   constexpr uint32_t dev_bypass_bloom_unboosted_source = 1u << 6; // "SS2_BYPASS_BLOOM_UNBOOSTED_SOURCE" in Includes/DevFlags.hlsl
   constexpr uint32_t dev_debug_show_boosts = 1u << 5;             // "SS2_DEBUG_SHOW_BOOSTS" in Includes/DevFlags.hlsl (also makes the boost mask be read)

   // The Dark material shaders (all replaced): world, lightmapped or unlit (bilinear and bicubic lightmap variants), and objects (plain and alpha tested)
   constexpr uint32_t world_pixel_shader_hashes[] = {0x80336E8B, 0xA6CC80BC}; // shader_hash::world_lightmapped, world_lightmapped_bicubic
   constexpr uint32_t objects_pixel_shader_hashes[] = {0xF9570072, 0xB93962EF}; // shader_hash::objects, objects_alpha_test

   // The game's shaders the draw logic and the dev shader names refer to, spelled once
   namespace shader_hash
   {
      constexpr uint32_t final_scene_bloom = 0x93E05B4E;       // Final composite: scene + bloom
      constexpr uint32_t final_scene_bloom_gamma = 0x1F1F3F87; // Scene + bloom, in game gamma
      constexpr uint32_t final_scene_gamma = 0xD6D950D3;       // Scene, in game gamma
      constexpr uint32_t final_scene_copy = 0x63BCDC30;        // Scene copy (only the final composite when it writes the swapchain)
      constexpr uint32_t bloom_prefilter_dark = 0x4BE50809;    // Dark bloom prefilter
      constexpr uint32_t bloom_prefilter = 0x24B72854;
      constexpr uint32_t bloom_blur_dark_gaussian = 0xE9016EBC; // "PostProcess_DarkGaussian" (no replacement file, identified by this name only)
      constexpr uint32_t smaa_edge = 0xF86F9178;
      constexpr uint32_t smaa_weights = 0x574B67AC; // No replacement file, identified by this name only
      constexpr uint32_t smaa_blend = 0x0247DB4D;
      constexpr uint32_t world_lightmapped = 0x80336E8B;
      constexpr uint32_t world_lightmapped_bicubic = 0xA6CC80BC;
      constexpr uint32_t objects = 0xF9570072;
      constexpr uint32_t objects_alpha_test = 0xB93962EF;
      constexpr uint32_t video_yuv_3_planes = 0x23763395;
      constexpr uint32_t video_yuv_2_planes = 0xB7DA5C77;
   } // namespace shader_hash
   // DEVELOPMENT slider: XeGTAO's darkness dial (visibility ^ power), to calibrate against the game's ASSAO live
   float g_xegtao_final_value_power = 1.f;
   // "Asset Highlight Boost": the boosts above SDR white (light pools, reflections, lamps and screens); off is vanilla
   constexpr bool kDefaultHighlightBoosts = true;
   bool g_highlight_boosts = kDefaultHighlightBoosts;
   // "Auto Boost": the tuned defaults instead of the sliders (both carried over to the display, see "UpdateAppliedHighlightBoosts()")
   constexpr bool kDefaultAutoHighlightBoosts = true;
   bool g_auto_highlight_boosts = kDefaultAutoHighlightBoosts;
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

   // The settings the game's shaders don't read: plain C++ state, saved in ReShade.ini like the others. The Applied* boosts carry the light pool,
   // reflection and emissive ones over to the shaders (see "UpdateAppliedHighlightBoosts()"), and "AmbientOcclusion" picks the AO the apply reads.
   struct SS2UserSettings
   {
      float HDRLighting;        // 0-1: clipped lightmap reconstruction, boost 0-2 (the dome tends to 1 + boost; the 12 texel distance cap stops it at ~1.51x at 0.5, ~1.60x at 1)
      float HDRReflections;     // 0-1: cube map reflection expansion, max boost 0-2
      float EmissiveBrightness; // 1-4: linear scale of the self-illuminated objects' own light (1 = vanilla)
      float EmissiveHighlights; // 1-10: linear brightness their whitest texels reach (1 = vanilla), see "GetEmissiveBoost()" in the shader includes
      float AmbientOcclusion;   // 0 = the game's ASSAO, 1 = XeGTAO (the user's toggle)
   };
   SS2UserSettings default_user_settings = {};
   SS2UserSettings user_settings = {};

   // Sets the boosts the shaders apply ("Applied*"), scene referred (the Prism tone mapper maps them to the display): none with the Asset Highlight Boost off,
   // the tuned defaults with Auto Boost on, the sliders otherwise.
   void UpdateAppliedHighlightBoostsValues(const SS2UserSettings& user, CB::LumaGameSettings& settings)
   {
      const SS2UserSettings& source = g_auto_highlight_boosts ? default_user_settings : user;
      settings.AppliedLightPoolBoost = g_highlight_boosts ? source.HDRLighting * 2.f : 0.f;
      settings.AppliedReflectionBoost = g_highlight_boosts ? source.HDRReflections * 2.f : 0.f;
      settings.AppliedEmissiveBrightness = g_highlight_boosts ? (std::max)(source.EmissiveBrightness, 1.f) : 1.f;
      settings.AppliedEmissiveHighlights = g_highlight_boosts ? (std::max)(source.EmissiveHighlights, 1.f) : 1.f;
   }

   // Carries the boosts over to "settings" (see "UpdateAppliedHighlightBoostsValues()"). Returns whether any Applied* value changed (the cbuffer then needs an upload).
   bool UpdateAppliedHighlightBoosts(const SS2UserSettings& user, CB::LumaGameSettings& settings)
   {
      const CB::LumaGameSettings previous = settings;
      UpdateAppliedHighlightBoostsValues(user, settings);
      return std::memcmp(&previous, &settings, sizeof(settings)) != 0;
   }
} // namespace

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

      // The mutex is never held across the D3D11 creates (they raise ReShade resource events that could re-enter mod handlers): look up, create unlocked, publish
      SS2GameDeviceData::LightmapClippedDistance* entry_ptr = nullptr;
      {
         const std::lock_guard resources_lock(game_device_data.resources_mutex);
         const auto it = game_device_data.lightmap_clipped_distances.find(atlas_resource.get());
         if (it != game_device_data.lightmap_clipped_distances.end() && it->second.texture && it->second.width == atlas_desc.Width && it->second.height == atlas_desc.Height)
         {
            it->second.last_used_frame = game_device_data.frame;
            entry_ptr = &it->second;
         }
      }
      if (!entry_ptr)
      {
         SS2GameDeviceData::LightmapClippedDistance created;
         D3D11_TEXTURE2D_DESC desc = {};
         desc.Width = atlas_desc.Width;
         desc.Height = atlas_desc.Height;
         desc.MipLevels = 1;
         desc.ArraySize = 1;
         desc.Format = DXGI_FORMAT_R16_FLOAT;
         desc.SampleDesc.Count = 1;
         desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         const bool created_ok = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, created.texture.put())) && SUCCEEDED(native_device->CreateUnorderedAccessView(created.texture.get(), nullptr, created.uav.put())) && SUCCEEDED(native_device->CreateShaderResourceView(created.texture.get(), nullptr, created.srv.put()));
         const std::lock_guard resources_lock(game_device_data.resources_mutex);
         if (!created_ok)
         {
            game_device_data.lightmap_clipped_distances.erase(atlas_resource.get());
            return nullptr;
         }
         created.atlas = atlas_resource;
         created.width = atlas_desc.Width;
         created.height = atlas_desc.Height;
         created.last_used_frame = game_device_data.frame;
         entry_ptr = &(game_device_data.lightmap_clipped_distances[atlas_resource.get()] = std::move(created)); // Replaces any stale entry (the old textures are released here)
      }
      SS2GameDeviceData::LightmapClippedDistance& entry = *entry_ptr; // Only the render thread adds or removes entries (the draws below run without the lock)

      // An immutable atlas can't change, so it's computed once. Any other is computed once per frame, so lightmap updates are picked up
      // (it's ~1M texels with an early out on the not clipped ones).
      const bool atlas_immutable = atlas_desc.Usage == D3D11_USAGE_IMMUTABLE;
      static bool logged_atlas_usage = false;
      if (!logged_atlas_usage)
      {
         // To confirm whether the clipped distance pass runs once or every frame (a non immutable atlas is recomputed each frame)
         logged_atlas_usage = true;
         const std::string message = std::format("SS2: lightmap atlas {}x{} usage {} ({})", atlas_desc.Width, atlas_desc.Height, (int)atlas_desc.Usage, atlas_immutable ? "computed once" : "recomputed every frame");
         reshade::log::message(reshade::log::level::info, message.c_str());
      }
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

   // The linear clamp sampler the final composites' bloom upscale reads through (4 bilinear fetches instead of 16 loads, see "SS2_BLOOM_LINEAR_SAMPLER" in HDR.hlsl).
   // Created once, without the mutex held across the create.
   static ID3D11SamplerState* GetBloomLinearSampler(ID3D11Device* native_device, SS2GameDeviceData& game_device_data)
   {
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (game_device_data.bloom_linear_sampler)
            return game_device_data.bloom_linear_sampler.get();
      }
      D3D11_SAMPLER_DESC desc = {};
      desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
      desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      desc.MipLODBias = 0.f;
      desc.MaxAnisotropy = 1;
      desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
      desc.MinLOD = 0.f;
      desc.MaxLOD = D3D11_FLOAT32_MAX;
      ComPtr<ID3D11SamplerState> sampler;
      if (FAILED(native_device->CreateSamplerState(&desc, sampler.put())))
      {
         static bool logged = false;
         if (!logged)
         {
            logged = true;
            reshade::log::message(reshade::log::level::warning, "SS2: couldn't create the bloom linear sampler, the Luma Bloom upscale will sample nothing");
         }
         return nullptr;
      }
      const std::lock_guard lock(game_device_data.resources_mutex);
      if (!game_device_data.bloom_linear_sampler)
         game_device_data.bloom_linear_sampler = sampler;
      return game_device_data.bloom_linear_sampler.get();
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
      default_luma_global_game_settings.PrismHighlights = cb_luma_global_settings.GameSettings.PrismHighlights = 1.f;
      default_luma_global_game_settings.PrismShadows = cb_luma_global_settings.GameSettings.PrismShadows = 0.72f;
      default_luma_global_game_settings.PrismShadowSoftness = cb_luma_global_settings.GameSettings.PrismShadowSoftness = 0.56f;
      default_luma_global_game_settings.PrismContrast = cb_luma_global_settings.GameSettings.PrismContrast = 1.075f;
      default_luma_global_game_settings.PrismSaturation = cb_luma_global_settings.GameSettings.PrismSaturation = 1.f;
      default_luma_global_game_settings.PrismHighlightSaturation = cb_luma_global_settings.GameSettings.PrismHighlightSaturation = 1.f;
      default_luma_global_game_settings.PrismHighlightDefinition = cb_luma_global_settings.GameSettings.PrismHighlightDefinition = 1.f;
      default_luma_global_game_settings.PrismBlowout = cb_luma_global_settings.GameSettings.PrismBlowout = 0.f;
      default_luma_global_game_settings.PrismFlare = cb_luma_global_settings.GameSettings.PrismFlare = 0.f;
      default_luma_global_game_settings.PrismWhiteClip = cb_luma_global_settings.GameSettings.PrismWhiteClip = 12.f; // Paper whites
      default_luma_global_game_settings.PrismGamutGuard = cb_luma_global_settings.GameSettings.PrismGamutGuard = 1.f;
      default_luma_global_game_settings.PrismPrimaries = cb_luma_global_settings.GameSettings.PrismPrimaries = 0.f;   // SS2 (authored)
      default_user_settings.EmissiveBrightness = user_settings.EmissiveBrightness = 1.f; // Vanilla
      default_user_settings.EmissiveHighlights = user_settings.EmissiveHighlights = 4.f; // Measured with a shader test: corridor lamp panels ~690 nits median, ~1300 at the 90th percentile (203 nits paper white, no correction)
      // Set from the sliders every frame ("UpdateAppliedHighlightBoosts()"), scene referred (Prism maps them to the display)
      default_luma_global_game_settings.AppliedLightPoolBoost = cb_luma_global_settings.GameSettings.AppliedLightPoolBoost = 1.f;
      default_luma_global_game_settings.AppliedReflectionBoost = cb_luma_global_settings.GameSettings.AppliedReflectionBoost = 1.f;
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
      // The motion blur, a port of Kino/Motion (compute passes out of one file, picked by MB_PASS, see "motion_blur.h")
      native_shaders_definitions.emplace("SS2 Motion Blur Velocity CS"_h, ShaderDefinition{"Luma_SS2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "0"}}});
      native_shaders_definitions.emplace("SS2 Motion Blur TileMax CS"_h, ShaderDefinition{"Luma_SS2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "1"}}});
      native_shaders_definitions.emplace("SS2 Motion Blur NeighborMax CS"_h, ShaderDefinition{"Luma_SS2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "2"}}});
      native_shaders_definitions.emplace("SS2 Motion Blur Reconstruction CS"_h, ShaderDefinition{"Luma_SS2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "3"}, {"MB_RECONSTRUCTION", "1"}}});
      native_shaders_definitions.emplace("SS2 Motion Blur Reconstruction Kino CS"_h, ShaderDefinition{"Luma_SS2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "3"}, {"MB_RECONSTRUCTION", "0"}}});
#if DEVELOPMENT
      native_shaders_definitions.emplace("SS2 MV Warp Test CS"_h, ShaderDefinition{"Luma_SS2_MVWarpTest", reshade::api::pipeline_subobject_type::compute_shader});
#endif
      // The display composition: Luma's (included unchanged) plus the HDR10 encoding and the output dithering ("Luma_SS2_DisplayComposition.hlsl")
      // Its HDR10 variant (PQ, reading the mod's float scene) is swapped in once the swapchain is known to be HDR10 (see the HDR10 redirect in "OnDrawOrDispatch()"):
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
      Mcp::RegisterToggles({{"Motion Blur Debug", &SS2MotionBlur::g_debug}});
      Mcp::RegisterCounters({{"mb.runs", &SS2MotionBlur::g_runs_last_frame}, {"mb.fps_factor_x100", &SS2MotionBlur::g_fps_factor_x100}});
      Mcp::RegisterTextures({{"ss2.mb_velocity", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).motion_blur.velocity.get(); }}});
      Mcp::RegisterTextures({{"ss2.mv_character_mask", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).motion_vectors.character_mask.get(); }}});
      Mcp::RegisterToggles({{"SR Jitter Flip X", &SS2SR::g_flip_jitter_x}, {"SR Jitter Flip Y", &SS2SR::g_flip_jitter_y}, {"SR MV Flip X", &SS2SR::g_flip_mv_x}, {"SR MV Flip Y", &SS2SR::g_flip_mv_y}, {"SR Auto Exposure", &SS2SR::g_auto_exposure}});
      Mcp::RegisterCounters({{"sr.draws", &SS2SR::g_draws}, {"sr.resets", &SS2SR::g_resets}, {"sr.failures", &SS2SR::g_failures}});
      Mcp::RegisterCounters({{"depth.saved", &SS2SceneDepth::g_saved_last_frame}, {"depth.composited", &SS2SceneDepth::g_composited_last_frame}});
      Mcp::RegisterTextures({{"ss2.scene_depth", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).scene_depth.world_depth.get(); }}}); // The pass composites in place on the world depth
      Mcp::RegisterToggles({{"MV Draws", &SS2MotionVectors::g_enable}, {"MV Fill", &SS2MotionFill::g_enable}, {"MV Force", &SS2MotionVectors::g_dev_force}, {"Sprite Diagnostics", &SS2SpriteHistory::g_diagnostics}});
      Mcp::RegisterCounters({{"mv.fill_runs", &SS2MotionFill::g_runs_last_frame}, {"mv.fill_at_clear", &SS2MotionFill::g_at_clear_last_frame}, {"mv.fill_at_prefilter", &SS2MotionFill::g_at_prefilter_last_frame}});
      Mcp::RegisterCounters({{"mv.drawn", &SS2MotionVectors::g_drawn_last_frame}, {"mv.no_object_history", &SS2MotionVectors::g_no_object_history_last_frame}, {"mv.refused_target", &SS2MotionVectors::g_refused_target_last_frame}, {"mv.refused_depth", &SS2MotionVectors::g_refused_depth_last_frame}, {"mv.drawn_blended", &SS2MotionVectors::g_drawn_blended_last_frame}, {"mv.blend_clones", &SS2MotionVectors::g_blend_clones}, {"mv.passes", &SS2MotionVectors::g_passes_last_frame}, {"mv.pass1_drawn", &SS2MotionVectors::g_pass1_drawn_last_frame}, {"mv.refused_not_custom", &SS2MotionVectors::g_refused_not_custom_last_frame}, {"mv.refused_mismatch", &SS2MotionVectors::g_refused_mismatch_last_frame}});
      Mcp::RegisterTextures({{"ss2.mv", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).motion_vectors.texture.get(); }}});
      Mcp::RegisterToggles({{"MV Warp Test", &SS2MVWarpTest::g_enable}, {"MV Jitter", &SS2Jitter::g_toggle}});
      Mcp::RegisterCounters({{"jitter.patched_writes", &SS2Jitter::g_patched_writes_last_frame}, {"jitter.skipped_ortho", &SS2Jitter::g_skipped_ortho_last_frame}, {"jitter.index", &SS2Jitter::g_index_last_frame}});
      Mcp::RegisterToggles({{"Sprite MV", &SS2SpriteMotionVectors::g_enable}, {"Sprite MV Force", &SS2SpriteMotionVectors::g_force}, {"Sprite MV Strict Coverage", &SS2SpriteMotionVectors::g_strict_coverage}});
      Mcp::RegisterCounters({{"mv.sprite_eligible", &SS2SpriteMotionVectors::g_eligible_last_frame}, {"mv.sprite_drawn", &SS2SpriteMotionVectors::g_drawn_last_frame}, {"mv.sprite_no_history", &SS2SpriteMotionVectors::g_no_history_last_frame}, {"mv.sprite_refused_depth", &SS2SpriteMotionVectors::g_refused_depth_last_frame}});
      Mcp::RegisterCounters({{"mv.warp_runs", &SS2MVWarpTest::g_runs}});
      Mcp::RegisterTextures({{"ss2.mv_object_motion", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).motion_fill.object_motion.get(); }}});
      Mcp::RegisterTextures({{"ss2.mv_warp", [](DeviceData& device_data) -> ID3D11DeviceChild* { return GetGameDeviceData(device_data).mv_warp_test.output.get(); }}});
      Mcp::RegisterCounters({{"mv.prev_valid_md", &SS2MotionHistory::g_prev_valid_last_frame[0]}, {"mv.prev_valid_mm", &SS2MotionHistory::g_prev_valid_last_frame[1]}, {"mv.remap_valid_md", &SS2MotionHistory::g_remap_valid_last_frame[0]}, {"mv.remap_valid_mm", &SS2MotionHistory::g_remap_valid_last_frame[1]}, {"mv.resized", &SS2MotionHistory::g_resized_last_frame}, {"mv.buffer_mismatch", &SS2MotionHistory::g_buffer_mismatch_last_frame}, {"mv.camera_valid", &SS2MotionHistory::g_camera_valid_last_frame}, {"mv.camera_moved", &SS2MotionHistory::g_camera_moved_last_frame}, {"mv.cb_shadows", &SS2MotionHistory::g_cb_shadows_last_frame}});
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

   // "GameDeviceData" has no virtual destructor, so the base delete wouldn't run ours (undefined behavior, and the mod's D3D members would leak):
   // release the sub states, then delete through the real type here and hand the base a null pointer.
   void OnDestroyDeviceData(DeviceData& device_data) override
   {
      if (device_data.game)
      {
         auto& game_device_data = GetGameDeviceData(device_data);
         game_device_data.motion_history.Release();
         game_device_data.motion_vectors.Release();
         game_device_data.sprite_motion_vectors.Release();
         game_device_data.motion_fill.Release();
         game_device_data.scene_depth.Release();
         game_device_data.super_resolution.Release();
         game_device_data.motion_blur.Release();
         delete &game_device_data;
         device_data.game = nullptr;
      }
      Game::OnDestroyDeviceData(device_data);
   }

   // The boosts above SDR white the Dark material shaders apply (with the Luma tonemap type, in HDR). Mirrored by "SceneBoostsActive()" in DarkMaterial.hlsl.
   // The mask's only readers: the Luma Bloom source and the development "Show Boosted Surfaces" view
   static bool MaskIsRead()
   {
      bool read = cb_luma_global_settings.GameSettings.LumaBloom > 0.f;
#if DEVELOPMENT
      read |= (cb_luma_global_settings.GameSettings.DevBypassFlags & dev_debug_show_boosts) != 0;
#endif
      return read;
   }

   static bool SceneBoostsActive(bool luma_tonemap)
   {
      const auto& settings = cb_luma_global_settings.GameSettings;
      return luma_tonemap && cb_luma_global_settings.DisplayMode == DisplayModeType::HDR && (settings.AppliedLightPoolBoost > 0.f || settings.AppliedReflectionBoost > 0.f || settings.AppliedEmissiveBrightness > 1.f || settings.AppliedEmissiveHighlights > 1.f) && MaskIsRead();
   }

   // The boost mask for a world or objects draw: only when it draws to the scene (the world's render target this frame), cleared on the first one
   // of the frame. Returns null when the draw goes elsewhere (e.g. an object preview) or the mask couldn't be created.
   static ID3D11UnorderedAccessView* GetBoostMask(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, ID3D11Resource* render_target)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      // The mutex is never held across the D3D11 creates (see "GetLightmapClippedDistance()"): check under it, create unlocked, publish under it
      D3D11_TEXTURE2D_DESC mask_desc = {};
      bool has_mask = false;
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (!render_target || render_target != game_device_data.scene_render_target.get())
            return nullptr;
         has_mask = game_device_data.boost_mask_texture != nullptr;
         if (has_mask)
            game_device_data.boost_mask_texture->GetDesc(&mask_desc);
      }
      ComPtr<ID3D11Texture2D> rt_texture;
      if (FAILED(render_target->QueryInterface(rt_texture.put())))
         return nullptr;
      D3D11_TEXTURE2D_DESC rt_desc = {};
      rt_texture->GetDesc(&rt_desc);

      if (!has_mask || mask_desc.Width != rt_desc.Width || mask_desc.Height != rt_desc.Height)
      {
         D3D11_TEXTURE2D_DESC desc = {};
         desc.Width = rt_desc.Width;
         desc.Height = rt_desc.Height;
         desc.MipLevels = 1;
         desc.ArraySize = 1;
         desc.Format = DXGI_FORMAT_R16_FLOAT;
         desc.SampleDesc.Count = 1;
         desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         ComPtr<ID3D11Texture2D> texture;
         ComPtr<ID3D11UnorderedAccessView> uav;
         ComPtr<ID3D11ShaderResourceView> srv;
         const bool created_ok = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, texture.put())) && SUCCEEDED(native_device->CreateUnorderedAccessView(texture.get(), nullptr, uav.put())) && SUCCEEDED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv.put()));
         const std::lock_guard lock(game_device_data.resources_mutex);
         game_device_data.boost_mask_frame = UINT64_MAX;
         if (!created_ok)
         {
            game_device_data.boost_mask_texture.reset();
            game_device_data.boost_mask_uav.reset();
            game_device_data.boost_mask_srv.reset();
            return nullptr;
         }
         game_device_data.boost_mask_texture = texture;
         game_device_data.boost_mask_uav = uav;
         game_device_data.boost_mask_srv = srv;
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

   // Set while "OnDrawOrDispatch()" runs the draws it redirected to the float scene (they target the swapchain): the final composite check counts them as the swapchain
   static inline thread_local bool s_redirected_from_swapchain = false;

   // HDR10 output: the swapchain is 10 bit UNORM, which clips at 1 (SDR white), while the game composes its scene on it before the display composition
   // (which encodes the output) runs: everything brighter than paper white would be lost. Its draws on the swapchain (the final composite, the videos,
   // menus without a scene) go to a float texture of the same size instead, which the display composition reads in place of the swapchain copy.
   // The UI isn't affected: the core already moves its draws to the UI texture before this runs. The float scene is cleared after every present,
   // as a frame without any of these draws would have shown the game's clear.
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

      // Only RTV 0 is fetched first (one AddRef): the other 7 and the depth view only for the draws that really go to the swapchain
      bool targeting_swapchain = false;
      ComPtr<ID3D11Texture2D> back_buffer;
      {
         ComPtr<ID3D11RenderTargetView> rtv0;
         native_device_context->OMGetRenderTargets(1, rtv0.put(), nullptr);
         if (rtv0)
         {
            ComPtr<ID3D11Resource> render_target;
            rtv0->GetResource(render_target.put());
            {
               const std::shared_lock lock(device_data.mutex);
               targeting_swapchain = render_target && device_data.back_buffers.contains((uint64_t)render_target.get());
            }
            if (targeting_swapchain)
               render_target->QueryInterface(IID_PPV_ARGS(back_buffer.put()));
         }
      }

      ID3D11RenderTargetView* const scene_rtv = targeting_swapchain && back_buffer ? GetHDR10SceneRTV(native_device, device_data, back_buffer.get()) : nullptr;
      if (!scene_rtv)
         return OnDrawOrDispatchSS2(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

      ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* dsv = nullptr;
      native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
      DrawOrDispatchOverrideType result;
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
         const auto hdr10_composition = native_pixel_shaders.find("SS2 Display Composition HDR10"_h);
         const auto composition = native_pixel_shaders.find("Display Composition"_h);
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
      D3D11_TEXTURE2D_DESC back_buffer_desc;
      back_buffer->GetDesc(&back_buffer_desc);
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (game_device_data.hdr10_scene_texture)
         {
            D3D11_TEXTURE2D_DESC desc;
            game_device_data.hdr10_scene_texture->GetDesc(&desc);
            if (desc.Width == back_buffer_desc.Width && desc.Height == back_buffer_desc.Height)
               return game_device_data.hdr10_scene_rtv.get();
         }
      }
      // Created without the mutex held (see "GetLightmapClippedDistance()")
      D3D11_TEXTURE2D_DESC desc = {};
      desc.Width = back_buffer_desc.Width;
      desc.Height = back_buffer_desc.Height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; // As the scRGB swapchain
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11RenderTargetView> rtv;
      ComPtr<ID3D11ShaderResourceView> srv;
      const bool created_ok = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, texture.put())) && SUCCEEDED(native_device->CreateRenderTargetView(texture.get(), nullptr, rtv.put())) && SUCCEEDED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv.put()));
      const std::lock_guard lock(game_device_data.resources_mutex);
      if (!created_ok)
      {
         game_device_data.hdr10_scene_rtv.reset();
         game_device_data.hdr10_scene_srv.reset();
         game_device_data.hdr10_scene_texture.reset();
         return nullptr;
      }
      game_device_data.hdr10_scene_texture = texture;
      game_device_data.hdr10_scene_rtv = rtv;
      game_device_data.hdr10_scene_srv = srv;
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
      static constexpr uint32_t final_composite_hashes[] = {shader_hash::final_scene_bloom, shader_hash::final_scene_bloom_gamma, shader_hash::final_scene_gamma, shader_hash::final_scene_copy};
      bool is_final_composite = false;
      for (uint32_t hash : final_composite_hashes)
         is_final_composite |= original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel);
      // The plain copy variant only counts when it writes the swapchain (the composites do): it might also be a generic copy
      if (is_final_composite && original_shader_hashes.Contains(shader_hash::final_scene_copy, reshade::api::shader_stage::pixel))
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
            {
               // The first world draw's target (the one the motion vectors and the scene depth view belong to), reset at present
               const std::lock_guard lock(game_device_data.resources_mutex);
               if (!game_device_data.scene_render_target)
                  game_device_data.scene_render_target = render_target;
            }

            // HDR lighting: bind the clipped distance of the lightmap atlas (null when off, the shader then skips it).
            // The shader only reads it in HDR with the Luma tonemap type, so it's only computed then.
            const bool hdr_lighting = luma_tonemap && cb_luma_global_settings.DisplayMode == DisplayModeType::HDR && cb_luma_global_settings.GameSettings.AppliedLightPoolBoost > 0.f;
            ID3D11ShaderResourceView* const srv_distance = hdr_lighting ? GetLightmapClippedDistance(native_device, native_device_context, device_data) : nullptr;
            native_device_context->PSSetShaderResources(lightmap_clipped_distance_slot, 1, &srv_distance);
         }

         // Boost mask: opaque draws (no blending on the render target) replace what's behind them (u2), blended ones only add their boosts (u3)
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
      static constexpr uint32_t bloom_prefilter_hashes[] = {shader_hash::bloom_prefilter_dark, shader_hash::bloom_prefilter};
      static constexpr uint32_t bloom_blur_hash = shader_hash::bloom_blur_dark_gaussian;
      // The game's SMAA is skipped when super resolution ran (its blend becomes a copy, see its shader): edge detection and blend weights only feed the blend
      static constexpr uint32_t smaa_edge_hash = shader_hash::smaa_edge;
      static constexpr uint32_t smaa_weights_hash = shader_hash::smaa_weights;
      static constexpr uint32_t smaa_blend_hash = shader_hash::smaa_blend;
      // Once per frame passes (motion vector fill, depth composite, super resolution, motion blur) run at the first of these draws, the earliest points after the scene is complete:
      // either bloom prefilter (frames with bloom), the SMAA edge pass, or a final composite (frames without bloom or SMAA). Whichever comes first wins, the per pass guards make the others no-ops.
      uint32_t post_trigger_hash = 0;
      for (uint32_t hash : {bloom_prefilter_hashes[0], bloom_prefilter_hashes[1], smaa_edge_hash})
      {
         if (original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel))
            post_trigger_hash = hash;
      }
      if (post_trigger_hash == 0 && is_final_composite)
      {
         for (uint32_t hash : final_composite_hashes)
         {
            if (original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel))
               post_trigger_hash = hash;
         }
      }
      const bool post_trigger = post_trigger_hash != 0;
      if (post_trigger && post_trigger_hash != shader_hash::bloom_prefilter_dark && !SS2MotionFill::g_ran_this_frame.load() && !SS2SR::g_ran_this_frame.load() && !SS2SceneDepth::g_composited_this_frame.load())
      {
         static bool logged_alt_trigger = false;
         if (!logged_alt_trigger)
         {
            logged_alt_trigger = true;
            const std::string message = std::format("SS2: once per frame passes triggered by shader 0x{:08X} (not the Dark bloom prefilter 0x4BE50809)", post_trigger_hash);
            reshade::log::message(reshade::log::level::info, message.c_str());
         }
      }
      // The four passes below (motion vector fill, scene depth composite, super resolution, motion blur) all empty the output merger and bind compute resources:
      // the state is cached once before the first one that will actually run and restored once after the last, instead of one full cycle each. "pending" means the
      // pass can run now (its consumer is on, its inputs are ready or being made by an earlier pass of this same draw): a draw where none can costs nothing.
      ID3D11ComputeShader* fill_cs = nullptr;
      ID3D11ComputeShader* depth_cs = nullptr;
      ComPtr<ID3D11DepthStencilView> scene_dsv;
      ComPtr<ID3D11Resource> scene_target; // The scene colour (the motion vector state's), read once under its lock
      bool fill_pending = false, depth_pending = false, sr_pending = false, blur_pending = false;
      if (post_trigger)
      {
         const auto fill_it = device_data.native_compute_shaders.find("SS2 MV Fill CS"_h);
         const auto depth_it = device_data.native_compute_shaders.find("SS2 Scene Depth CS"_h);
         fill_cs = fill_it != device_data.native_compute_shaders.end() ? fill_it->second.get() : nullptr;
         depth_cs = depth_it != device_data.native_compute_shaders.end() ? depth_it->second.get() : nullptr;
         {
            const std::lock_guard lock(game_device_data.motion_vectors.mutex);
            scene_dsv = game_device_data.motion_vectors.scene_dsv;
            scene_target = game_device_data.motion_vectors.scene_resource; // The first world draw's target, the one the vectors and the depth view belong to
         }
         // The vectors hold this frame's sentinel (nothing may read them otherwise), and the fill is done or about to run (it fills every pixel no model or sprite drew)
         const bool mv_active = SS2MotionVectors::IsActive() && game_device_data.motion_vectors.sentinel_cleared.load(std::memory_order_relaxed);
         fill_pending = mv_active && SS2MotionFill::g_enable && !SS2MotionFill::g_ran_this_frame.load() && fill_cs && scene_dsv;
         const bool mv_ready = mv_active && (SS2MotionFill::g_ran_this_frame.load() || fill_pending);
         depth_pending = SS2SceneDepth::IsEnabled() && !SS2SceneDepth::g_composited_this_frame.load() && depth_cs && scene_dsv;
         const bool depth_ready = SS2SceneDepth::g_composited_this_frame.load() || depth_pending;
         sr_pending = !SS2SR::g_ran_this_frame.load() && scene_target && mv_ready && depth_ready && SS2SR::GetActiveInstance(device_data);
         blur_pending = SS2MotionBlur::IsActive() && !SS2MotionBlur::g_ran_this_frame.load() && scene_target && mv_active && depth_ready;
      }
      const bool passes_pending = fill_pending || depth_pending || sr_pending || blur_pending;
      DrawStateStack<DrawStateStackType::FullGraphics> passes_graphics_state;
      DrawStateStack<DrawStateStackType::Compute> passes_compute_state;
      if (passes_pending)
      {
         passes_graphics_state.Cache(native_device_context, device_data.uav_max_count);
         passes_compute_state.Cache(native_device_context, device_data.uav_max_count);
      }
      // Motion vector fill, if the mid frame depth clear didn't already run it this frame (before the acceptance test, which reads the vectors)
      if (fill_pending)
         SS2MotionFill::Run(native_device, native_device_context, game_device_data.motion_history, game_device_data.motion_vectors, game_device_data.motion_fill, fill_cs, scene_dsv.get(), device_data.uav_max_count, false, true);
      // Scene depth composite (view model depth converted to the world's, over the depth saved before the mid frame clear), once per frame
      if (depth_pending)
         SS2SceneDepth::Composite(native_device, native_device_context, game_device_data.motion_history, game_device_data.scene_depth, depth_cs, scene_dsv.get());
      // Super resolution, once per frame right before the prefilter (after the depth composite and the motion vector fill above). The scene it leaves is anti aliased.
      // With the motion blur coming next, its output is handed over to it (no copy into the scene first).
      if (sr_pending && !SS2SR::g_ran_this_frame.load())
      {
         ComPtr<ID3D11Texture2D> mv_texture;
         {
            const std::lock_guard lock(game_device_data.motion_vectors.mutex);
            mv_texture = game_device_data.motion_vectors.texture;
         }
         const bool mv_valid = game_device_data.motion_vectors.sentinel_cleared.load(std::memory_order_relaxed) && SS2MotionFill::g_ran_this_frame.load();
         const SS2MotionHistory::Camera camera = SS2MotionHistory::GetCurrentCamera(game_device_data.motion_history);
         const SS2MotionHistory::Camera previous_camera = SS2MotionHistory::GetPreviousCamera(game_device_data.motion_history);
         SS2SR::Run(native_device, native_device_context, device_data, game_device_data.super_resolution, scene_target.get(), SS2SceneDepth::GetSceneDepthSRV(game_device_data.scene_depth), mv_texture.get(), mv_valid, camera, previous_camera, game_device_data.frame, &game_device_data.motion_history, blur_pending);
      }
      // Motion blur, once per frame right after the super resolution (so it blurs the anti aliased image), before the prefilter. The scene it leaves is blurred.
      if (blur_pending && !SS2MotionBlur::g_ran_this_frame.load())
      {
         ID3D11ComputeShader* blur_cs[4] = {};
         static const uint32_t blur_cs_hashes[4] = {"SS2 Motion Blur Velocity CS"_h, "SS2 Motion Blur TileMax CS"_h, "SS2 Motion Blur NeighborMax CS"_h, "SS2 Motion Blur Reconstruction CS"_h};
         for (int i = 0; i < 4; i++)
         {
            const auto it = device_data.native_compute_shaders.find(blur_cs_hashes[i]);
            if (it != device_data.native_compute_shaders.end())
               blur_cs[i] = it->second.get();
         }
         // The reconstruction is the chosen algorithm's shader, or the other one if it did not compile
         {
            const auto jimenez = device_data.native_compute_shaders.find("SS2 Motion Blur Reconstruction CS"_h);
            const auto kino = device_data.native_compute_shaders.find("SS2 Motion Blur Reconstruction Kino CS"_h);
            const bool has_jimenez = jimenez != device_data.native_compute_shaders.end();
            const bool has_kino = kino != device_data.native_compute_shaders.end();
            if (has_kino && (SS2MotionBlur::g_algorithm == 1 || !has_jimenez))
               blur_cs[3] = kino->second.get();
            else if (has_jimenez)
               blur_cs[3] = jimenez->second.get();
         }
         SS2MotionBlur::Run(native_device, native_device_context, game_device_data.motion_history, game_device_data.motion_vectors, game_device_data.scene_depth, game_device_data.motion_blur, scene_target.get(), SS2SR::GetPendingOutputSRV(game_device_data.super_resolution), blur_cs, game_device_data.frame);
      }
      if (passes_pending)
      {
         // The upscaler's output goes into the scene unless the blur took it as its source and wrote the scene itself
         SS2SR::FlushOutput(native_device_context, game_device_data.super_resolution, scene_target.get(), blur_pending && SS2MotionBlur::g_ran_this_frame.load());
         passes_compute_state.Restore(native_device_context);
         passes_graphics_state.Restore(native_device_context);
      }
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
      if (SS2MVWarpTest::g_enable && game_device_data.scene_render_target.get() && game_device_data.frame != game_device_data.mv_warp_test_frame && post_trigger)
      {
         game_device_data.mv_warp_test_frame = game_device_data.frame;
         const auto warp_cs = device_data.native_compute_shaders.find("SS2 MV Warp Test CS"_h);
         ComPtr<ID3D11ShaderResourceView> mv_srv;
         {
            const std::lock_guard lock(game_device_data.motion_vectors.mutex);
            mv_srv = game_device_data.motion_vectors.srv;
         }
         if (warp_cs != device_data.native_compute_shaders.end())
            SS2MVWarpTest::Run(native_device, native_device_context, game_device_data.mv_warp_test, game_device_data.scene_render_target.get(), mv_srv.get(), game_device_data.motion_fill.object_motion_srv.get(), warp_cs->second.get(), device_data.sampler_state_linear.get(), &game_device_data.motion_vectors);
      }
#endif
      if (is_final_composite)
         game_device_data.skipping_game_bloom = false;
      else if (luma_tonemap && cb_luma_global_settings.GameSettings.LumaBloom > 0.f)
      {
         if (original_shader_hashes.Contains(shader_hash::bloom_prefilter_dark, reshade::api::shader_stage::pixel) || original_shader_hashes.Contains(shader_hash::bloom_prefilter, reshade::api::shader_stage::pixel))
         {
            game_device_data.skipping_game_bloom = true;
            return DrawOrDispatchOverrideType::Skip;
         }
         if (game_device_data.skipping_game_bloom && original_shader_hashes.Contains(bloom_blur_hash, reshade::api::shader_stage::pixel))
            return DrawOrDispatchOverrideType::Skip;
      }

      // Luma Bloom: only the composites that add the game's bloom use it (the game's bloom setting turned off means no bloom either way),
      // and only with the Luma tonemap type (the vanilla composites never sample it)
      const bool is_bloom_composite = original_shader_hashes.Contains(shader_hash::final_scene_bloom, reshade::api::shader_stage::pixel) || original_shader_hashes.Contains(shader_hash::final_scene_bloom_gamma, reshade::api::shader_stage::pixel);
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

         // The upscale reads the bloom (Luma's or the game's) through a linear clamp sampler at s2 whenever the Luma tonemap type is on (see "SS2_BLOOM_LINEAR_SAMPLER" in HDR.hlsl):
         // bound for this draw only, the game's s2 is put back after it
         ID3D11SamplerState* const bloom_sampler = luma_tonemap && original_draw_dispatch_func ? GetBloomLinearSampler(native_device, game_device_data) : nullptr;
         if (bloom_sampler)
         {
            ComPtr<ID3D11SamplerState> previous_sampler;
            native_device_context->PSGetSamplers(bloom_linear_sampler_slot, 1, previous_sampler.put());
            native_device_context->PSSetSamplers(bloom_linear_sampler_slot, 1, &bloom_sampler);
            // What the core does before the draws it lets through (see "OnDraw_Custom()")
            if (is_custom_pass && !updated_cbuffers)
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
               updated_cbuffers = true;
            }
            (*original_draw_dispatch_func)();
            ID3D11SamplerState* const restored_sampler = previous_sampler.get();
            native_device_context->PSSetSamplers(bloom_linear_sampler_slot, 1, &restored_sampler);
            return DrawOrDispatchOverrideType::Replaced;
         }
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
         const auto before_draw_setup = [&]()
         {
            if (is_custom_pass && !updated_cbuffers)
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
               updated_cbuffers = true;
            }
         };
         // One pointer captured: the std::function stays in its small buffer, instead of a heap allocation per draw for the seven references of the lambda above
         // Empty (nothing to do) unless this draw still has to upload the Luma buffers: the model draw path only calls it when set
         const std::function<void()> before_draw = (is_custom_pass && !updated_cbuffers) ? std::function<void()>([setup = &before_draw_setup]()
                                                                                                                   { (*setup)(); })
                                                                                         : std::function<void()>();
         return SS2MotionVectors::TryDraw(native_device, native_device_context, game_device_data.motion_history, game_device_data.motion_vectors, cmd_list_data, original_shader_hashes, *original_draw_dispatch_func, before_draw);
      }

      return DrawOrDispatchOverrideType::None; // Don't cancel the original draw call
   }
   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      SS2ObjectIdentity::OnFramePresented();
      auto& game_device_data = GetGameDeviceData(device_data);
      const bool world_seen = SS2MotionVectors::g_world_seen.load(); // A scene was drawn this frame (read before its present resets it)
      SS2SpriteHistory::OnFramePresented(&game_device_data.motion_history);
      SS2MotionHistory::OnPresent(native_device, game_device_data.motion_history);
      SS2MotionVectors::OnPresent(game_device_data.motion_vectors);
      SS2SpriteMotionVectors::OnPresent(game_device_data.sprite_motion_vectors);
      SS2MotionFill::OnPresent();
      const bool sr_active = SS2SR::OnPresent(device_data, world_seen);
      // What the consumers need next frame, assigned once here: the motion vectors and the scene depth for either consumer, the jitter while the upscaler runs, the view model mask for the blur
      const bool blur_active = SS2MotionBlur::IsActive();
      SS2Jitter::g_requested = SS2SR::g_jitter_wanted;
      SS2SceneDepth::g_requested = sr_active || blur_active;
      SS2SceneDepth::g_mask_requested = blur_active;
      SS2MotionVectors::g_requested = sr_active || blur_active || SS2SceneDepth::g_toggle; // The depth composite needs the vectors' "scene_dsv" (also for its DEVELOPMENT toggle alone)
      SS2Jitter::OnPresent(float(device_data.output_resolution.x), float(device_data.output_resolution.y));
      SS2SceneDepth::OnPresent(game_device_data.scene_depth);
      SS2MotionBlur::OnPresent(game_device_data.motion_blur);

      // Release visible summary of the motion vector system (all builds), once every 600 frames, last finished frame's values
      {
         static uint32_t summary_frame = 0;
         if (++summary_frame % 600 == 0)
         {
            const std::string summary = std::format(
               "[SS2 MV] identity hook {}, objects matched {} no history {}, model MV draws {} (blended {}, no object history {}) refused {} (target {}, depth {}, not custom {}, mismatch {}), fill runs {} (at clear {}, at prefilter {}), camera valid {} (differs from the pass record {}), jitter {} (phases {}, patched writes {}), sprite hooks {}/7, sprite draws {}/{} eligible (no history {}), scene depth composites {}, super resolution {} (ran {}, draws {}, resets {}, failures {})",
               SS2ObjectIdentity::g_hook_installed, SS2ObjectIdentity::g_matched_last_frame, SS2ObjectIdentity::g_no_history_last_frame,
               SS2MotionVectors::g_drawn_last_frame, SS2MotionVectors::g_drawn_blended_last_frame, SS2MotionVectors::g_no_object_history_last_frame,
               SS2MotionVectors::g_refused_target_last_frame + SS2MotionVectors::g_refused_depth_last_frame + SS2MotionVectors::g_refused_not_custom_last_frame + SS2MotionVectors::g_refused_mismatch_last_frame,
               SS2MotionVectors::g_refused_target_last_frame, SS2MotionVectors::g_refused_depth_last_frame, SS2MotionVectors::g_refused_not_custom_last_frame, SS2MotionVectors::g_refused_mismatch_last_frame,
               SS2MotionFill::g_runs_last_frame, SS2MotionFill::g_at_clear_last_frame, SS2MotionFill::g_at_prefilter_last_frame,
               SS2MotionHistory::g_camera_valid_last_frame, SS2MotionVectors::g_camera_differs_last_frame, SS2Jitter::IsActive(), SS2Jitter::GetJitterPhases(), SS2Jitter::g_patched_writes_last_frame, SS2SpriteHistory::g_hooks_installed,
               SS2SpriteMotionVectors::g_drawn_last_frame, SS2SpriteMotionVectors::g_eligible_last_frame, SS2SpriteMotionVectors::g_no_history_last_frame,
               SS2SceneDepth::g_composited_last_frame, sr_active, SS2SR::g_ran_last_frame, SS2SR::g_draws, SS2SR::g_resets, SS2SR::g_failures);
            reshade::log::message(reshade::log::level::info, summary.c_str());
         }
      }

      device_data.has_drawn_main_post_processing = false;
      game_device_data.has_drawn_luma_bloom = false;
      game_device_data.skipping_game_bloom = false;
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         game_device_data.scene_render_target.reset();
      }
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

      // The highlight boosts follow the sliders (uploaded with the next frame's settings)
      if (UpdateAppliedHighlightBoosts(user_settings, cb_luma_global_settings.GameSettings))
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
      reshade::get_config_value(runtime, NAME, "PrismHighlights", cb_luma_global_settings.GameSettings.PrismHighlights);
      reshade::get_config_value(runtime, NAME, "PrismShadows", cb_luma_global_settings.GameSettings.PrismShadows);
      reshade::get_config_value(runtime, NAME, "PrismShadowSoftness", cb_luma_global_settings.GameSettings.PrismShadowSoftness);
      reshade::get_config_value(runtime, NAME, "PrismContrast", cb_luma_global_settings.GameSettings.PrismContrast);
      reshade::get_config_value(runtime, NAME, "PrismSaturation", cb_luma_global_settings.GameSettings.PrismSaturation);
      reshade::get_config_value(runtime, NAME, "PrismHighlightSaturation", cb_luma_global_settings.GameSettings.PrismHighlightSaturation);
      reshade::get_config_value(runtime, NAME, "PrismHighlightDefinition", cb_luma_global_settings.GameSettings.PrismHighlightDefinition);
      reshade::get_config_value(runtime, NAME, "PrismBlowout", cb_luma_global_settings.GameSettings.PrismBlowout);
      reshade::get_config_value(runtime, NAME, "PrismFlare", cb_luma_global_settings.GameSettings.PrismFlare);
      reshade::get_config_value(runtime, NAME, "PrismWhiteClip", cb_luma_global_settings.GameSettings.PrismWhiteClip);
      reshade::get_config_value(runtime, NAME, "PrismGamutGuard", cb_luma_global_settings.GameSettings.PrismGamutGuard);
      reshade::get_config_value(runtime, NAME, "PrismPrimaries", cb_luma_global_settings.GameSettings.PrismPrimaries);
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
      reshade::get_config_value(runtime, NAME, "MotionBlur", SS2MotionBlur::g_mode);
      reshade::get_config_value(runtime, NAME, "MotionBlurShutter", SS2MotionBlur::g_shutter);
      reshade::get_config_value(runtime, NAME, "MotionBlurQuality", SS2MotionBlur::g_quality);
      reshade::get_config_value(runtime, NAME, "MotionBlurFrameRateIndependent", SS2MotionBlur::g_frame_rate_independent);
      reshade::get_config_value(runtime, NAME, "MotionBlurObjectStrength", SS2MotionBlur::g_object_strength);
      reshade::get_config_value(runtime, NAME, "MotionBlurEnemyStrength", SS2MotionBlur::g_enemy_strength);
      reshade::get_config_value(runtime, NAME, "MotionBlurCameraStrength", SS2MotionBlur::g_camera_strength);
      reshade::get_config_value(runtime, NAME, "MotionBlurMaxRadius", SS2MotionBlur::g_max_radius);
      reshade::get_config_value(runtime, NAME, "MotionBlurAlgorithm", SS2MotionBlur::g_algorithm);
      SS2MotionBlur::g_algorithm = std::clamp(SS2MotionBlur::g_algorithm, 0, 1);
      SS2MotionBlur::g_object_strength = std::clamp(SS2MotionBlur::g_object_strength, 0.f, 4.f);
      SS2MotionBlur::g_enemy_strength = std::clamp(SS2MotionBlur::g_enemy_strength, 0.f, 4.f);
      SS2MotionBlur::g_camera_strength = std::clamp(SS2MotionBlur::g_camera_strength, 0.f, 2.f);
      SS2MotionBlur::g_max_radius = std::clamp(SS2MotionBlur::g_max_radius, 2.f, 10.f);
      SS2MotionBlur::g_mode = std::clamp(SS2MotionBlur::g_mode, 0, 2);
      SS2MotionBlur::g_camera_blur = SS2MotionBlur::g_mode == 2 ? true : (SS2MotionBlur::g_mode == 1 ? false : SS2MotionBlur::kDefaultCameraBlur);
      SS2MotionBlur::g_shutter = std::clamp(SS2MotionBlur::g_shutter, 0.f, 360.f);
      SS2MotionBlur::g_quality = std::clamp(SS2MotionBlur::g_quality, 0, SS2MotionBlur::kQualityCount - 1);

      // Older configs: the video Auto HDR and deband were sliders, the ambient occlusion was a choice of 3 (any of ours is now XeGTAO)
      auto& game_settings = cb_luma_global_settings.GameSettings;
      user_settings.AmbientOcclusion = user_settings.AmbientOcclusion > 0.f ? 1.f : 0.f;
      game_settings.VideoAutoHDR = game_settings.VideoAutoHDR > 0.f ? video_auto_hdr_on : 0.f;
      game_settings.VideoDeband = game_settings.VideoDeband > 0.f ? video_deband_on : 0.f;
      UpdateAppliedHighlightBoosts(user_settings, game_settings);
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      auto& settings = cb_luma_global_settings.GameSettings;
      const auto& defaults = default_luma_global_game_settings;
      const bool luma_tonemap = GetShaderDefineCompiledNumericalValue(tonemap_type_hash) >= 1;
      const bool hdr = cb_luma_global_settings.DisplayMode == DisplayModeType::HDR;

      // A titled section with a short description, greyed out (with the reason) when its settings can't apply. Close it with "ImGui::EndDisabled()".
      auto begin_section = [](const char* title, bool available, const char* unavailable_reason, const char* description, bool first = false)
      {
         if (!first)
         {
            ImGui::Spacing();
            ImGui::Spacing();
         }
         ImGui::SeparatorText(title);
         if (!available)
            ImGui::TextDisabled("%s", unavailable_reason);
         ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
         ImGui::TextWrapped("%s", description);
         ImGui::PopStyleColor();
         ImGui::BeginDisabled(!available);
      };

      // Two column rows (label | control), with the label column as wide as the widest label of the whole menu so all sections line up
      static const char* const row_labels[] = {
         "Asset Highlight Boost", "Light Pools", "Reflections", "Lamps & Screens Brightness", "Lamps & Screens Highlights",
         "Gamut Guard", "Highlights", "Highlight Definition", "Shadows", "Shadow Softness", "Contrast", "Saturation", "Highlight Saturation",
         "Blowout", "Flare", "White Clip", "Primaries", "XeGTAO", "Luma Bloom", "Intensity", "Threshold", "Motion Blur", "Jimenez Filter",
         "Frame Rate Independent", "Shutter Angle", "Object Strength", "Enemy Strength", "Camera Strength", "Max Blur Length", "Quality",
         "Auto HDR", "SDR Tonemap", "Dithering", "Enthusiast Tooltips"};
      static const char* const indented_row_labels[] = {"Auto Boost", "Camera Blur"};
      const auto& imgui_style = ImGui::GetStyle();
      float label_column_width = 0.f;
      for (const char* label : row_labels)
         label_column_width = (std::max)(label_column_width, ImGui::CalcTextSize(label).x);
      for (const char* label : indented_row_labels)
         label_column_width = (std::max)(label_column_width, ImGui::CalcTextSize(label).x + imgui_style.IndentSpacing);
      label_column_width += imgui_style.ItemSpacing.x * 2.f;
      const float reset_button_width = ImGui::CalcTextSize(ICON_FK_UNDO).x + imgui_style.FramePadding.x * 2.f + imgui_style.ItemSpacing.x;
      bool table_open = false;
      bool label_hovered = false;
      auto begin_rows = [&](const char* id)
      {
         table_open = ImGui::BeginTable(id, 2, ImGuiTableFlags_None);
         if (table_open)
         {
            ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, label_column_width);
            ImGui::TableSetupColumn("##control", ImGuiTableColumnFlags_WidthStretch);
         }
      };
      auto end_rows = [&]()
      {
         if (table_open)
            ImGui::EndTable();
         table_open = false;
      };
      // Starts a row: the label in the left column, leaves the cursor in the right one for the control
      auto row = [&](const char* label, bool indented = false)
      {
         if (table_open)
         {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
         }
         if (indented)
            ImGui::Indent();
         ImGui::AlignTextToFramePadding();
         ImGui::TextUnformatted(label);
         label_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
         if (indented)
            ImGui::Unindent();
         if (table_open)
            ImGui::TableSetColumnIndex(1);
         else
            ImGui::SameLine();
      };
      // Sliders fill the control column, leaving room for the reset button at its right edge
      auto slider_width = [&]() { ImGui::SetNextItemWidth(-reset_button_width); };
      const char* const needs_luma_tonemap = "Off: needs the Luma HDR (Vanilla+) tonemap type (Advanced Settings).";
      const char* const needs_hdr = luma_tonemap ? "Off: needs HDR output." : needs_luma_tonemap;
      auto float_setting_changed = [&](float& value, const char* name)
      {
         reshade::set_config_value(runtime, NAME, name, value);
         device_data.cb_luma_global_settings_dirty = true;
      };
      // The plain tooltip, or the technical one with "Enthusiast Tooltips" on
      auto tooltip = [&](const char* text, const char* enthusiast_text)
      {
         if (label_hovered || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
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
      // Reset buttons for the non float settings (saved like the others)
      auto reset_toggle = [&](bool& value, bool default_value, const char* name)
      {
         return DrawResetButton(value, default_value, name, runtime);
      };
      auto reset_int = [&](int& value, int default_value, const char* name)
      {
         return DrawResetButton(value, default_value, name, runtime);
      };

      ImGui::TextDisabled("Hover over a setting to see what it does. Changes apply immediately.");

      // Highlights: the boosts above SDR white
      begin_section("Highlights", luma_tonemap && hdr, needs_hdr, "Extra HDR brightness for lights, screens and reflections.", true);
      begin_rows("##HighlightsRows");
      row("Asset Highlight Boost");
      if (ImGui::Checkbox("##HighlightBoosts", &g_highlight_boosts))
         bool_setting_changed(g_highlight_boosts, "HighlightBoosts");
      tooltip("Lets lamps, screens, shiny reflections and the brightest patches of light on walls shine brighter than a white wall, as light sources do in HDR.\n"
              "The original game's textures and lighting couldn't go brighter than white, so its lights looked no brighter than paper.\n"
              "Off shows them as in the original game.",
         "The game's assets stop at SDR white: 8-bit emissive textures, 8-bit (or BC7) cube map reflections and a lightmap baked clipped.\n"
         "This extends each one above paper white where it clipped, hue preserving and in linear light: the lightmap from the shape of its clipped discs,\n"
         "the reflections at the top of their range, and emissives by texel brightness and by how deep the texel sits in the texture's bright area.\n"
         "The boosted share of each pixel is tracked, so the bloom treats it separately. Off is vanilla.");
      if (reset_toggle(g_highlight_boosts, kDefaultHighlightBoosts, "HighlightBoosts"))
         device_data.cb_luma_global_settings_dirty = true;
      {
         ImGui::BeginDisabled(!g_highlight_boosts);
         row("Auto Boost", true);
         if (ImGui::Checkbox("##AutoHighlightBoosts", &g_auto_highlight_boosts))
            bool_setting_changed(g_auto_highlight_boosts, "AutoHighlightBoosts");
         tooltip("Uses tuned amounts for the boosts instead of the sliders in Options.\n"
                 "Turn it off to set each boost yourself.",
            "Uses the tuned defaults (lamp highlights 4x, reflections and light pools 0.5), scene referred: the Prism tone mapper maps them to your display.\n"
            "Turn it off to use the sliders in Options.");
         if (reset_toggle(g_auto_highlight_boosts, kDefaultAutoHighlightBoosts, "AutoHighlightBoosts"))
            device_data.cb_luma_global_settings_dirty = true;
         ImGui::EndDisabled();
      }
      end_rows();
      if (g_highlight_boosts && ImGui::TreeNodeEx("Options##Highlights", ImGuiTreeNodeFlags_SpanAvailWidth))
      {
         begin_rows("##HighlightsOptionsRows");
         // The sliders stay visible but greyed out while Auto Boost drives the amounts
         ImGui::BeginDisabled(g_auto_highlight_boosts);
         auto boost_tooltip = [&](const char* text, const char* enthusiast_text)
         {
            if (label_hovered || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
               ImGui::SetTooltip("%s%s", g_enthusiast_tooltips ? enthusiast_text : text, g_auto_highlight_boosts ? "\n\nTurn off Auto Boost to adjust." : "");
         };
         row("Light Pools");
         slider_width();
         if (ImGui::SliderFloat("##HDRLighting", &user_settings.HDRLighting, 0.f, 1.f, user_settings.HDRLighting > 0.f ? "%.2f" : "Off"))
            float_setting_changed(user_settings.HDRLighting, "HDRLighting");
         boost_tooltip("The brightest patches of light that lamps cast on walls and floors were cut off flat in the original game's lighting.\n"
                 "This rebuilds them as smooth highlights that rise towards their center. 0 turns it off.",
            "The lightmap atlas is 8-bit and was baked clipped: about 7% of the lit texels sit at 255, in flat discs at the centers of the light pools.\n"
            "A compute pass measures each texel's distance to the real falloff edge, and the lightmap is scaled by a dome that leaves the edge\n"
            "at the typical falloff slope and tends to 1 + 2x this value, all channels together. The distance is capped at 12 texels,\n"
            "so the largest discs set the peak.");
         reset_button(user_settings.HDRLighting, default_user_settings.HDRLighting, "HDRLighting");
         row("Reflections");
         slider_width();
         if (ImGui::SliderFloat("##HDRReflections",&user_settings.HDRReflections, 0.f, 1.f, user_settings.HDRReflections > 0.f ? "%.2f" : "Off"))
            float_setting_changed(user_settings.HDRReflections, "HDRReflections");
         boost_tooltip("Shiny surfaces reflect a stored picture of their surroundings that can't go brighter than white.\n"
                 "This lets the brightest parts of those reflections, mostly reflected lamps, shine brighter, while the rest stays as it was. 0 turns it off.",
            "The cube maps are 8-bit (or BC7), so reflected lights stop at 1 times the surface lighting. Their top quarter (max channel above 0.75,\n"
            "gamma space) is expanded by a C1 quadratic that reaches 1 + 2x this value at white, hue preserving; the rest is unchanged.\n"
            "Capped at 2x, as steeper curves turn the 8-bit steps of the cube maps into visible bands.");
         reset_button(user_settings.HDRReflections, default_user_settings.HDRReflections, "HDRReflections");
         row("Lamps & Screens Brightness");
         slider_width();
         if (ImGui::SliderFloat("##EmissiveBrightness",&user_settings.EmissiveBrightness, 1.f, 4.f, "%.2fx"))
            float_setting_changed(user_settings.EmissiveBrightness, "EmissiveBrightness");
         boost_tooltip("Overall brightness of lamps, screens and indicator lights, darker parts included. 1 matches the original game.",
            "Linear scale of the emissive term only (texture x Illumination x Color of self-illuminated materials); the lit part of the surface is untouched.");
         reset_button(user_settings.EmissiveBrightness, default_user_settings.EmissiveBrightness, "EmissiveBrightness");
         row("Lamps & Screens Highlights");
         slider_width();
         if (ImGui::SliderFloat("##EmissiveHighlights",&user_settings.EmissiveHighlights, 1.f, 10.f, "%.1fx"))
            float_setting_changed(user_settings.EmissiveHighlights, "EmissiveHighlights");
         boost_tooltip("How bright the brightest parts of lamps and screens get (light panels, bulbs, screen text), while frames and darker areas stay as they are.\n"
                 "The centers of bright areas rise the most, so lamps get a natural hot spot with a hint of their color instead of a flat white shape.\n"
                 "1 matches the original game.",
            "Emissive boost weighted by the 4th power of the texel's linear brightness and by how deep it sits inside the texture's bright area,\n"
            "read from a ~8x8 mip (plateau edges keep 35%), since the art draws lamp cores as flat white. The excess above paper white takes on\n"
            "half of the chroma of its surroundings in the texture. Added to the pixel as linear light.");
         reset_button(user_settings.EmissiveHighlights, default_user_settings.EmissiveHighlights, "EmissiveHighlights");
         ImGui::EndDisabled();
         end_rows();
         ImGui::TreePop();
      }
      ImGui::Spacing();
      ImGui::EndDisabled();

      begin_section("Tone Mapping (Prism)", luma_tonemap && hdr, needs_hdr, "How the scene is mapped to your display's brightness.");
      begin_rows("##PrismRows");
      {
         bool gamut_guard = settings.PrismGamutGuard > 0.5f;
         row("Gamut Guard");
         if (ImGui::Checkbox("##PrismGamutGuard", &gamut_guard))
         {
            settings.PrismGamutGuard = gamut_guard ? 1.f : 0.f;
            float_setting_changed(settings.PrismGamutGuard, "PrismGamutGuard");
         }
         tooltip("Keeps strongly saturated colors from being pushed out of gamut by the grading. Off is faster (about a quarter of the HDR final pass) but can shift very saturated lights.",
            "Prism gamut_expansion_guard.");
         reset_button(settings.PrismGamutGuard, defaults.PrismGamutGuard, "PrismGamutGuard");
      }
      end_rows();
      if (ImGui::TreeNodeEx("Options##Prism", ImGuiTreeNodeFlags_SpanAvailWidth))
      {
      begin_rows("##PrismOptionsRows");
      auto prism_slider = [&](const char* label, const char* id, float& value, float default_value, float min, float max, const char* name, const char* text, const char* enthusiast_text)
      {
         row(label);
         slider_width();
         if (ImGui::SliderFloat(id, &value, min, max, "%.2f"))
            float_setting_changed(value, name);
         tooltip(text, enthusiast_text);
         reset_button(value, default_value, name);
      };
      prism_slider("Highlights", "##PrismHighlights", settings.PrismHighlights, defaults.PrismHighlights, 0.f, 2.f, "PrismHighlights",
         "Strength of the highlights.", "Prism highlight_intensity.");
      prism_slider("Highlight Definition", "##PrismHighlightDefinition", settings.PrismHighlightDefinition, defaults.PrismHighlightDefinition, 0.f, 2.f, "PrismHighlightDefinition",
         "How much detail is kept in the bright areas.", "Prism highlight_definition.");
      prism_slider("Shadows", "##PrismShadows", settings.PrismShadows, defaults.PrismShadows, 0.f, 2.f, "PrismShadows",
         "Brightness of the shadows.", "Prism shadow_brightness.");
      prism_slider("Shadow Softness", "##PrismShadowSoftness", settings.PrismShadowSoftness, defaults.PrismShadowSoftness, 0.f, 2.f, "PrismShadowSoftness",
         "How smoothly the shadows roll off into the blacks.", "Prism shadow_softness.");
      prism_slider("Contrast", "##PrismContrast", settings.PrismContrast, defaults.PrismContrast, 0.5f, 1.5f, "PrismContrast",
         "Overall contrast.", "Prism contrast.");
      prism_slider("Saturation", "##PrismSaturation", settings.PrismSaturation, defaults.PrismSaturation, 0.f, 2.f, "PrismSaturation",
         "Overall color strength.", "Prism saturation.");
      prism_slider("Highlight Saturation", "##PrismHighlightSaturation", settings.PrismHighlightSaturation, defaults.PrismHighlightSaturation, 0.f, 2.f, "PrismHighlightSaturation",
         "Color strength of the bright areas.", "Prism highlight_saturation.");
      prism_slider("Blowout", "##PrismBlowout", settings.PrismBlowout, defaults.PrismBlowout, 0.f, 1.f, "PrismBlowout",
         "How much very bright colors wash out towards white.", "Prism blowout.");
      prism_slider("Flare", "##PrismFlare", settings.PrismFlare, defaults.PrismFlare, 0.f, 1.f, "PrismFlare",
         "Adds a veil of light lifting the darkest areas.", "The slider times 0.1 is passed to Prism as deep_shadow (flare).");
      prism_slider("White Clip", "##PrismWhiteClip", settings.PrismWhiteClip, defaults.PrismWhiteClip, 10.f, 100.f, "PrismWhiteClip",
         "The scene brightness (in paper whites) that reaches the display peak. Lower values make highlights brighter, higher values keep more detail in very bright areas.", "Prism tone_map_white_clip, in paper whites.");
      {
         static const char* const primaries_names[] ={"SS2 (authored)", "Prism Default", "High Integration (wide colors)", "Low Integration"};
         int primaries = std::clamp(int(settings.PrismPrimaries + 0.5f), 0, 3);
         row("Primaries");
         slider_width();
         if (ImGui::SliderInt("##PrismPrimaries",&primaries, 0, 3, primaries_names[primaries], ImGuiSliderFlags_NoInput))
         {
            settings.PrismPrimaries = float(primaries);
            float_setting_changed(settings.PrismPrimaries, "PrismPrimaries");
         }
         tooltip("How far colors are allowed to spread into your display's wide color gamut.",
            "Prism primaries mode: SS2 (authored) is the Prism Primary Tool preset for this game, Prism Default is the stock Prism set, High Integration spreads colors into the wide gamut, Low Integration does so less.");
         reset_button(settings.PrismPrimaries, defaults.PrismPrimaries, "PrismPrimaries");
      }
      end_rows();
      ImGui::TreePop();
      }
      ImGui::Spacing();
      ImGui::EndDisabled();

      begin_section("Ambient Occlusion", luma_tonemap, needs_luma_tonemap, "Soft contact shadows in corners and under objects.");
      begin_rows("##AmbientOcclusionRows");
      bool xegtao = user_settings.AmbientOcclusion > 0.f;
      row("XeGTAO");
      if (ImGui::Checkbox("##AmbientOcclusion", &xegtao))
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
      end_rows();
      ImGui::EndDisabled();

      begin_section("Bloom", luma_tonemap, needs_luma_tonemap, "Glow around bright lights.");
      begin_rows("##BloomRows");
      bool luma_bloom = settings.LumaBloom > 0.f;
      row("Luma Bloom");
      if (ImGui::Checkbox("##LumaBloom", &luma_bloom))
      {
         settings.LumaBloom = luma_bloom ? 1.f : 0.f;
         float_setting_changed(settings.LumaBloom, "LumaBloom");
      }
      tooltip("Replaces the game's bloom with a smoother, wider glow around lights. Off uses the game's own bloom.",
         "Replaces the game's bloom with a Gaussian mip pyramid computed in linear HDR, its input rolled off to the display peak.\n"
         "Its source leaves out the mod's highlight boosts, so lights glow as much as in the original game rather than more.");
      reset_button(settings.LumaBloom, defaults.LumaBloom, "LumaBloom");
      end_rows();
      if (luma_bloom && ImGui::TreeNodeEx("Options##Bloom", ImGuiTreeNodeFlags_SpanAvailWidth))
      {
         begin_rows("##BloomOptionsRows");
         row("Intensity");
         slider_width();
         if (ImGui::SliderFloat("##LumaBloomIntensity",&settings.LumaBloomIntensity, 0.f, 2.f, "%.2f"))
            float_setting_changed(settings.LumaBloomIntensity, "LumaBloomIntensity");
         tooltip("How strong the glow is. At 1 it's about as strong as the game's own bloom.",
            "Multiplier of the bloom added to the scene, in linear. At 1 it adds about as much light as the game's bloom did.");
         reset_button(settings.LumaBloomIntensity, defaults.LumaBloomIntensity, "LumaBloomIntensity");
         row("Threshold");
         slider_width();
         if (ImGui::SliderFloat("##LumaBloomThreshold",&settings.LumaBloomThreshold, 0.05f, 2.f, "%.2f"))
            float_setting_changed(settings.LumaBloomThreshold, "LumaBloomThreshold");
         tooltip("How bright something has to be before it glows. Lower values make more of the scene glow.",
            "Soft threshold on linear brightness, where 1 is paper white. The default (0.45) is the game's bloom threshold (0.7 in gamma space).");
         reset_button(settings.LumaBloomThreshold, defaults.LumaBloomThreshold, "LumaBloomThreshold");
         end_rows();
         ImGui::TreePop();
      }
      ImGui::Spacing();
      ImGui::EndDisabled();

      begin_section("Motion Blur", true, "", "Blur on moving objects and, optionally, on camera turns.");
      {
         namespace MB = SS2MotionBlur;
         begin_rows("##MotionBlurRows");
         const auto save_mode = [&]() { reshade::set_config_value(runtime, NAME, "MotionBlur", MB::g_mode); };
         bool motion_blur = MB::g_mode != 0;
         row("Motion Blur");
         if (ImGui::Checkbox("##MotionBlur", &motion_blur))
         {
            MB::g_mode = motion_blur ? (MB::g_camera_blur ? 2 : 1) : 0;
            save_mode();
         }
         tooltip("Blurs things that move: enemies, doors, projectiles and particles.\n"
                 "Off draws every frame sharp.",
            "Kino/Motion (MIT, Keijiro Takahashi), a port of McGuire's reconstruction filter for plausible motion blur, driven by the game's per pixel motion vectors.\n"
            "With Camera Blur off, the camera's own motion (reprojected from the depth) is removed from the vectors; the first person weapon keeps its own.");
         if (reset_int(MB::g_mode, MB::kDefaultMode, "MotionBlur"))
            MB::g_camera_blur = MB::g_mode == 2;
         ImGui::BeginDisabled(MB::g_mode == 0);
         bool camera_blur = MB::g_camera_blur;
         row("Camera Blur", true);
         if (ImGui::Checkbox("##MotionBlurCamera", &camera_blur))
         {
            MB::g_camera_blur = camera_blur;
            if (MB::g_mode != 0)
            {
               MB::g_mode = camera_blur ? 2 : 1;
               save_mode();
            }
         }
         tooltip("Also blurs the whole view when you turn or move.", "Mode 2 of \"MotionBlur\": the vectors as they are, with the camera's own motion kept.");
         if (DrawResetButton<bool, false>(MB::g_camera_blur, MB::kDefaultCameraBlur, "MotionBlurCamera", runtime) && MB::g_mode != 0)
         {
            MB::g_mode = MB::g_camera_blur ? 2 : 1;
            save_mode();
         }
         ImGui::EndDisabled();
         end_rows();
         if (ImGui::TreeNodeEx("Options##MotionBlur", ImGuiTreeNodeFlags_SpanAvailWidth))
         {
            begin_rows("##MotionBlurOptionsRows");
            ImGui::BeginDisabled(MB::g_mode == 0);
            bool jimenez = MB::g_algorithm == 0;
            row("Jimenez Filter");
            if (ImGui::Checkbox("##MotionBlurAlgorithm", &jimenez))
            {
               MB::g_algorithm = jimenez ? 0 : 1;
               reshade::set_config_value(runtime, NAME, "MotionBlurAlgorithm", MB::g_algorithm);
            }
            tooltip("On: Call of Duty: Advanced Warfare's reconstruction, cleaner edges on moving objects. Off: Kino/Motion (McGuire).",
               "Only the final reconstruction pass differs; the velocity setup and the tile passes are shared.");
            reset_int(MB::g_algorithm, MB::kDefaultAlgorithm, "MotionBlurAlgorithm");
            row("Frame Rate Independent");
            if (ImGui::Checkbox("##MotionBlurFrameRateIndependent",&MB::g_frame_rate_independent))
               reshade::set_config_value(runtime, NAME, "MotionBlurFrameRateIndependent", MB::g_frame_rate_independent);
            tooltip("Keeps the blur the same at any frame rate, as if the game ran at 60 fps. Off blurs only by the motion of a single frame, which is tiny at high frame rates.",
               "Scales the velocity by 1/60 s over the smoothed real frame time (clamped to 0.25x-8x).");
            reset_toggle(MB::g_frame_rate_independent, MB::kDefaultFrameRateIndependent, "MotionBlurFrameRateIndependent");
            row("Shutter Angle");
            slider_width();
            if (ImGui::SliderFloat("##MotionBlurShutter",&MB::g_shutter, 0.f, 360.f, "%.0f deg"))
               reshade::set_config_value(runtime, NAME, "MotionBlurShutter", MB::g_shutter);
            tooltip("How long the virtual camera shutter stays open: longer streaks at higher values. 180 is the look of film.",
               "Kino's shutter angle: the blur length is the motion over the frame time times angle / 360, capped at 5% of the screen height.");
            reset_button(MB::g_shutter, MB::kDefaultShutter, "MotionBlurShutter");
            row("Object Strength");
            slider_width();
            if (ImGui::SliderFloat("##MotionBlurObjectStrength",&MB::g_object_strength, 0.f, 4.f, "%.2fx"))
               reshade::set_config_value(runtime, NAME, "MotionBlurObjectStrength", MB::g_object_strength);
            tooltip("How strongly characters, enemies and other moving things are blurred.",
               "Multiplier of the objects' own motion (the motion vector minus the camera's reprojected motion).");
            reset_button(MB::g_object_strength, MB::kDefaultObjectStrength, "MotionBlurObjectStrength");
            row("Enemy Strength");
            slider_width();
            if (ImGui::SliderFloat("##MotionBlurEnemyStrength",&MB::g_enemy_strength, 0.f, 4.f, "%.2fx"))
               reshade::set_config_value(runtime, NAME, "MotionBlurEnemyStrength", MB::g_enemy_strength);
            tooltip("Motion blur of creatures (skinned characters). Turrets, cameras and other rigid objects follow Object Strength.",
               "Multiplier of the objects' own motion on the pixels the character mask marks (renderer MM draws of the world pass).");
            reset_button(MB::g_enemy_strength, MB::kDefaultEnemyStrength, "MotionBlurEnemyStrength");
            if (MB::g_mode == 2)
            {
               row("Camera Strength");
               slider_width();
               if (ImGui::SliderFloat("##MotionBlurCameraStrength",&MB::g_camera_strength, 0.f, 2.f, "%.2fx"))
                  reshade::set_config_value(runtime, NAME, "MotionBlurCameraStrength", MB::g_camera_strength);
               tooltip("How strongly the whole view is blurred when you turn or move.", "Multiplier of the camera's own motion (reprojected from the depth).");
               reset_button(MB::g_camera_strength, MB::kDefaultCameraStrength, "MotionBlurCameraStrength");
            }
            row("Max Blur Length");
            slider_width();
            if (ImGui::SliderFloat("##MotionBlurMaxRadius",&MB::g_max_radius, 2.f, 10.f, "%.1f%%"))
               reshade::set_config_value(runtime, NAME, "MotionBlurMaxRadius", MB::g_max_radius);
            tooltip("The longest blur streak, as a share of the screen height.", "Kino's maximum blur radius (5% there); also sizes the TileMax tiles.");
            reset_button(MB::g_max_radius, MB::kDefaultMaxRadius, "MotionBlurMaxRadius");
            static const char* const quality_names[] = {"Low", "Medium", "High", "Ultra"};
            MB::g_quality = std::clamp(MB::g_quality, 0, MB::kQualityCount - 1);
            row("Quality");
            slider_width();
            if (ImGui::SliderInt("##MotionBlurQuality",&MB::g_quality, 0, MB::kQualityCount - 1, quality_names[MB::g_quality], ImGuiSliderFlags_NoInput))
               reshade::set_config_value(runtime, NAME, "MotionBlurQuality", MB::g_quality);
            tooltip("How many samples smooth the blur: higher is smoother and costs more.",
               "Kino's sample count: 8 / 16 / 32 / 64 (its loop runs half of that along each direction).");
            reset_int(MB::g_quality, MB::kDefaultQuality, "MotionBlurQuality");
            ImGui::EndDisabled();
            end_rows();
            ImGui::TreePop();
         }
         ImGui::Spacing();
      }
      ImGui::EndDisabled();

      begin_section("Cutscene Videos", luma_tonemap, needs_luma_tonemap, "HDR for the game's pre-rendered videos.");
      begin_rows("##CutsceneVideosRows");
      ImGui::BeginDisabled(!hdr);
      bool video_auto_hdr = settings.VideoAutoHDR > 0.f;
      row("Auto HDR");
      if (ImGui::Checkbox("##VideoAutoHDR", &video_auto_hdr))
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
      end_rows();
      ImGui::EndDisabled();

      // SDR only (hidden in HDR)
      if (!hdr)
      {
         begin_section("SDR", luma_tonemap, needs_luma_tonemap, "Options for SDR displays.");
         begin_rows("##SDRRows");
         bool sdr_tonemap = settings.SDRTonemap > 0.f;
         row("SDR Tonemap");
         if (ImGui::Checkbox("##SDRTonemap", &sdr_tonemap))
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
         row("Dithering");
         if (ImGui::Checkbox("##Dithering", &dithering))
         {
            settings.Dithering = dithering ? 1.f : 0.f;
            float_setting_changed(settings.Dithering, "Dithering");
         }
         tooltip("Adds a very fine, invisible noise that hides the visible color steps (banding) in dark, smooth gradients.",
            "Triangular noise of one 8 bit sRGB step on the final output, which the OS stores at 8 bits in SDR, varying every frame.\n"
            "The mod renders at 16 bits internally, so this removes the banding added by the last quantization.");
         reset_button(settings.Dithering, defaults.Dithering, "Dithering");
         end_rows();
         ImGui::EndDisabled();
      }

      ImGui::Spacing();
      ImGui::Spacing();
      ImGui::SeparatorText("Interface");
      begin_rows("##InterfaceRows");
      row("Enthusiast Tooltips");
      if (ImGui::Checkbox("##EnthusiastTooltips", &g_enthusiast_tooltips))
         reshade::set_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
      tooltip("Shows technical descriptions of how each option works instead of these short ones.",
         "Technical descriptions of how each option works. Off shows short, plain ones.");
      end_rows();

   }

#if DEVELOPMENT
   void DrawImGuiDevSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      auto& settings = cb_luma_global_settings.GameSettings;
      auto float_setting_changed = [&](float& value, const char* name)
      {
         reshade::set_config_value(runtime, NAME, name, value);
         device_data.cb_luma_global_settings_dirty = true;
      };

      ImGui::NewLine();
      ImGui::Text("Development A/B (not saved, applies immediately)");
      struct DevBypass
      {
         const char* label;
         uint32_t bit;
         const char* tooltip;
      };
      static const DevBypass dev_bypasses[] = {
         {"Bypass Bloom Clamp", 1u << 2, "Lets the bloom see the scene above the SDR range again (the bloom gets stronger than vanilla)."},
         {"Bypass SMAA HDR Handling", 1u << 4, "Runs the game's anti-aliasing on the raw HDR scene again: brightness above the SDR range is no longer compressed while it detects and blends edges."},
         {"Show Boosted Surfaces", dev_debug_show_boosts, "Paints the scene magenta by how much of each pixel the boosts above SDR white make up (HDR Lighting, HDR Reflections, emissives),\nwhich the Luma Bloom leaves alone."},
         {"Bypass Bloom Unboosted Source", dev_bypass_bloom_unboosted_source, "Luma Bloom sees the boosts above SDR white again: boosted lamps and light pools glow more than in the game."},
         {"Bypass Lamp Core Shaping", 1u << 8, "Lamps and screens rise by each texel's own brightness only again: the flat white cores of the lamp textures stay flat (no brighter center)."},
         {"Bypass Lamp Core Tint", 1u << 9, "Lamp highlights keep their own texel's color as they rise above SDR white, instead of taking on half of the color of their surroundings in the texture."},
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
      ImGui::Checkbox("Motion Blur Debug", &SS2MotionBlur::g_debug);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("Shows the motion blur's velocity (left half) and NeighborMax tiles (right half) as colors instead of the blurred scene.");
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
   }
#endif

   void PrintImGuiAbout() override
   {
      ImGui::TextWrapped("Luma for System Shock 2: 25th Anniversary Remaster, made by Ostad. Free and open source; consider supporting.");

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

      ImGui::NewLine();
      ImGui::TextUnformatted("Credits:");
      ImGui::TextWrapped("Luma framework: Pumbo (Filoppi)");
      ImGui::TextWrapped("ReShade: crosire");
      ImGui::TextWrapped("Prism tone mapper: OopyDoopy (MIT)");
      ImGui::TextWrapped("XeGTAO: Intel (MIT)");
      ImGui::TextWrapped("PumboAutoHDR: Filoppi");
      ImGui::TextWrapped("Motion blur: Jorge Jimenez (Call of Duty: Advanced Warfare, SIGGRAPH 2014), Kino/Motion by Keijiro Takahashi (MIT), McGuire et al. 2012, Wicked Engine reference (MIT)");
      ImGui::TextWrapped("NVIDIA DLSS and AMD FSR 3");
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
      forced_shader_names.emplace(shader_hash::final_scene_bloom, "Final Composite (Scene + Bloom)");
      forced_shader_names.emplace(shader_hash::final_scene_bloom_gamma, "Final Composite (Scene + Bloom, Gamma)");
      forced_shader_names.emplace(shader_hash::final_scene_gamma, "Final Composite (Scene, Gamma)");
      forced_shader_names.emplace(shader_hash::final_scene_copy, "Final Composite (Scene Copy)");
      forced_shader_names.emplace(shader_hash::bloom_prefilter_dark, "Dark Bloom Prefilter");
      forced_shader_names.emplace(shader_hash::world_lightmapped, "World (Lightmapped)");
      forced_shader_names.emplace(shader_hash::world_lightmapped_bicubic, "World (Lightmapped, Bicubic)");
      forced_shader_names.emplace(shader_hash::objects, "Objects");
      forced_shader_names.emplace(shader_hash::objects_alpha_test, "Objects (Alpha Test)");
      forced_shader_names.emplace(shader_hash::bloom_prefilter, "Bloom Prefilter");
      forced_shader_names.emplace(shader_hash::video_yuv_3_planes, "Video (YUV 3 planes)");
      forced_shader_names.emplace(shader_hash::video_yuv_2_planes, "Video (YUV 2 planes)");
      forced_shader_names.emplace(ao_prepare_hash, "ASSAO Prepare Depths + Normals");
      forced_shader_names.emplace(ao_depth_mips_hash, "ASSAO Depth Mips");
      forced_shader_names.emplace(ao_generate_hash, "ASSAO Generate AO");
      forced_shader_names.emplace(ao_blur_hash, "ASSAO Smart Blur");
      forced_shader_names.emplace(ao_apply_hash, "ASSAO Apply");
#endif

      game = new SS2Game();
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
