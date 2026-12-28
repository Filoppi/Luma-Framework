#define GAME_THE_WALKING_DEAD_DEFINITIVE_SERIES 1

#define GEOMETRY_SHADER_SUPPORT 0
#define DISABLE_AUTO_DEBUGGER 0

// Gives "OnDrawOrDispatch()" the original draw in all builds (by default only DEVELOPMENT ones get it): the HDR10 output redirects the game's swapchain draws through it
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1
// XeSS (outside of Intel GPUs) can go through a DX11->DX12 interop device, which Core has to ignore
#define CHECK_GRAPHICS_API_COMPATIBILITY 1
// AMD RCAS sharpening
#define ENABLE_RCAS 1
// Lifts the game's 4.0 per-material light clamp in the pixel shader bytecode as they are created (see "light_cap_patch.h")
#define LUMA_PATCH_BYTECODE_SYNC 1

#include "..\..\Core\core.hpp"
#include "light_cap_patch.h"
#include <mutex>
#include <unordered_map>

struct TheWalkingDeadDefinitiveSeriesGameDeviceData final : public GameDeviceData
{
   // Guards hdr10_scene_* creation and teardown (never held across draws or D3D creates)
   std::mutex resources_mutex;

   // HDR10 output: the game's draws on the swapchain go to this float texture instead (a 10 bit UNORM swapchain would clip the scene at SDR white),
   // which the display composition reads (see "OnDrawOrDispatch()")
   ComPtr<ID3D11Texture2D> hdr10_scene_texture;
   ComPtr<ID3D11RenderTargetView> hdr10_scene_rtv;
   ComPtr<ID3D11ShaderResourceView> hdr10_scene_srv;
   // Saved SDR "Display Composition" shader so HDR10/SDR swaps stay reversible across reloads
   com_ptr<ID3D11PixelShader> sdr_display_composition_ps;
   // HDR output is always HDR10 (PQ BT.2020, 10 bit) when a display is in HDR; SDR keeps a 16 bit float (scRGB) swapchain
   bool output_hdr10_active = false;

   // RCAS's SRV-bindable copy of the scene (the AA output), recreated on a size or format change
   ComPtr<ID3D11Texture2D> rcas_source_texture;
   ComPtr<ID3D11ShaderResourceView> rcas_source_srv;

   // DLSS: the resolved (non MSAA) scene, and the output copy DLSS writes to (the game's output is only a render target)
   ComPtr<ID3D11Texture2D> dlss_resolved_texture;
   ComPtr<ID3D11Texture2D> dlss_output_texture;
   // The next DLSS draw resets its history: first use, output size or SR type change, or a failed draw
   bool dlss_reset = true;
   unsigned int dlss_output_width = 0;
   unsigned int dlss_output_height = 0;
   SR::Type dlss_sr_type = SR::Type::None;
   // This frame's sub-pixel jitter (in pixels, picked once per frame in "OnPresent()", only if SR drew last frame)
   float dlss_jitter_x = 0.f;
   float dlss_jitter_y = 0.f;
   // True between the linear depth pass (0xE73685B0) and the AA resolve: draws testing against the scene depth then (e.g. the glow mask 0xAC6F9501) are scene draws too
   bool scene_depth_phase = false;

   // The motion vectors after the FSR 4 copy fix-up pass (output size), and the scene's depth that the 0xE73685B0 draw writes (for the scene depth draws)
   ComPtr<ID3D11Texture2D> mvs_fixed_texture;
   ComPtr<ID3D11RenderTargetView> mvs_fixed_rtv;
   ComPtr<ID3D11Resource> scene_depth_resource;

   // UI separation (see "TryDrawUIOnUITexture()"): the game's scene grade ran this frame, so the draws to its scene or swapchain after it are UI.
   // "ui_scene_resource" is the target of that grade.
   bool ui_phase = false;
   // The post mask composite (0xD502A098) ran this frame: the tonemap follows it
   bool mask_composite_drawn = false;
   ComPtr<ID3D11Resource> ui_scene_resource;
   // Patched blend states for the UI draws, by the original blend state (null = the default one). The original is kept alive so its address can't be reused.
   struct UIBlendState
   {
      ComPtr<ID3D11BlendState> original;
      ComPtr<ID3D11BlendState> patched;
   };
   std::unordered_map<ID3D11BlendState*, UIBlendState> ui_blend_states;
};

// HDR10 output: the float scene, read by the display composition (its HLSL hardcodes t64, see "Luma_TWD_DisplayComposition.hlsl").
// A slot the game and the core's composition don't use, so the binding from the frame's last swapchain draw lasts until "Present()".
constexpr UINT hdr10_scene_slot = 64;

// RCAS sharpening strength applied after the game's anti-aliasing (0 = off), see "OnDrawOrDispatchTWD()"
float g_rcas_sharpness = 0.f;
constexpr float default_rcas_sharpness = 0.f;

// Settings menu: show technical tooltips instead of the short ones
bool g_enthusiast_tooltips = false;
constexpr uint32_t tonemap_type_hash = char_ptr_crc32("TONEMAP_TYPE");

// DLSS (Super Resolution "DLSS" in Luma's settings) replaces the game's anti-aliasing resolve, see "TryDrawDLSS()".
#if DEVELOPMENT
// Dev toggles flipping the sign of the motion vectors scale (off = negative, as in Just Cause 3)
bool g_dlss_mv_flip_x = false;
bool g_dlss_mv_flip_y = false;
// The game's motion vectors are computed from the (jittered) rasterized position: on a static camera they equal minus this frame's jitter
bool g_dlss_mvs_jittered = false;
// Subtract this frame's SR jitter from the motion vectors before SR (any SR type)
bool g_dlss_mv_jitter_removal = true;
// Give DLSS the hardware depth (reversed Z) instead of the game's linear depth
bool g_dlss_hardware_depth = true;
// DLSS draws of this frame, and of the last finished frame (exposed to the MCP as a counter)
uint32_t g_dlss_draws_frame = 0;
uint32_t g_dlss_draws_last_frame = 0;
#else
constexpr bool g_dlss_mv_flip_x = false;
constexpr bool g_dlss_mv_flip_y = false;
constexpr bool g_dlss_mvs_jittered = false;
constexpr bool g_dlss_mv_jitter_removal = true;
constexpr bool g_dlss_hardware_depth = true;
#endif

#if LUMA_HAS_RECIPE_PROVIDERS
// Safety net for the depth-of-field tonemap permutations without a HLSL replacement (see the recipe for details)
static constexpr const char* kTonemapClipHDRRecipe = "PS/TWD_TonemapClipHDR.recipe.yml";
#endif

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

class TheWalkingDeadDefinitiveSeries final : public Game
{
   struct RenderTargetsState
   {
      ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* dsv = nullptr;

      RenderTargetsState() = default;
      RenderTargetsState(const RenderTargetsState&) = delete;
      RenderTargetsState& operator=(const RenderTargetsState&) = delete;

      ~RenderTargetsState()
      {
         for (ID3D11RenderTargetView* rtv : rtvs)
         {
            if (rtv)
               rtv->Release();
         }
         if (dsv)
            dsv->Release();
      }

      void Capture(ID3D11DeviceContext* context)
      {
         context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
      }
   };

   static TheWalkingDeadDefinitiveSeriesGameDeviceData& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<TheWalkingDeadDefinitiveSeriesGameDeviceData*>(device_data.game);
   }

   // Expects "s_mutex_shader_objects" held exclusively
   static void SyncDisplayCompositionShaderLocked(DeviceData& device_data)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      auto& native_pixel_shaders = device_data.native_pixel_shaders;
      const auto composition = native_pixel_shaders.find(CompileTimeStringHash("Display Composition"));
      if (composition == native_pixel_shaders.end())
         return;
      const auto hdr10 = native_pixel_shaders.find(CompileTimeStringHash("TWD Display Composition HDR10"));
      const bool has_hdr10 = hdr10 != native_pixel_shaders.end() && hdr10->second;
      if (!game_device_data.sdr_display_composition_ps && composition->second && (!has_hdr10 || composition->second.get() != hdr10->second.get()))
         game_device_data.sdr_display_composition_ps = composition->second;
      if (game_device_data.output_hdr10_active && has_hdr10)
         composition->second = hdr10->second;
      else if (game_device_data.sdr_display_composition_ps)
         composition->second = game_device_data.sdr_display_composition_ps;
   }

public:
   // Lifts the game's 4.0 light clamp when the pixel shader is created (see "light_cap_patch.h"). The 12 bytes of three 4.0f are a cheap
   // reject first: most shaders don't have them, so nothing is copied for them.
   std::unique_ptr<std::byte[]> PatchShaderBytecodeSync(const std::byte* code, size_t& size, reshade::api::pipeline_subobject_type type, uint64_t shader_hash, const std::byte* shader_object, size_t shader_object_size) override
   {
      if (type != reshade::api::pipeline_subobject_type::pixel_shader || !code || size < 12 || size % sizeof(uint32_t) != 0)
         return nullptr;
      constexpr uint32_t four_bits = std::bit_cast<uint32_t>(TelltaleLightCap::kVanillaCap);
      constexpr std::array<uint8_t, 12> four_x3 = {uint8_t(four_bits), uint8_t(four_bits >> 8), uint8_t(four_bits >> 16), uint8_t(four_bits >> 24), uint8_t(four_bits), uint8_t(four_bits >> 8), uint8_t(four_bits >> 16), uint8_t(four_bits >> 24), uint8_t(four_bits), uint8_t(four_bits >> 8), uint8_t(four_bits >> 16), uint8_t(four_bits >> 24)};
      const auto* const code_bytes = reinterpret_cast<const uint8_t*>(code);
      if (std::search(code_bytes, code_bytes + size, four_x3.begin(), four_x3.end()) == code_bytes + size)
         return nullptr;
      // "code" starts after the SHEX/SHDR version and length tokens, which "Lift" needs, so prepend them (length = total token count).
      std::vector<uint8_t> program(size + 8);
      const uint32_t program_header[2] = {0u, uint32_t((size + 8) / sizeof(uint32_t))};
      std::memcpy(program.data(), program_header, 8);
      std::memcpy(program.data() + 8, code, size);
      if (TelltaleLightCap::Lift(program.data(), program.size()) == 0)
         return nullptr;
      auto patched = std::make_unique<std::byte[]>(size);
      std::memcpy(patched.get(), program.data() + 8, size);
#if DEVELOPMENT
      std::atomic_ref<uint32_t>(TelltaleLightCap::g_patched_shaders).fetch_add(1, std::memory_order_relaxed);
#endif
      return patched;
   }

   void OnInit(bool async) override
   {
#if LUMA_HAS_RECIPE_PROVIDERS
      Patch::RegisterRecipe({
         .identity = kTonemapClipHDRRecipe,
         .display_name = "Tonemap clip removal (HDR / SDR Tonemap, unreplaced variants)",
         .description = "Removes the white clip of unreplaced tonemap variants (DOF and two-segment curve families) in HDR or SDR Tonemap mode.",
         .default_enabled = true,
         .visibility = Patch::RecipeVisibility::Always,
      });
#endif
#if DEVELOPMENT
      // For the MCP "luma_dev_values" tool
      Mcp::RegisterToggles({{"DLSS MV Flip X", &g_dlss_mv_flip_x}, {"DLSS MV Flip Y", &g_dlss_mv_flip_y}, {"DLSS MVs Jittered", &g_dlss_mvs_jittered}, {"DLSS MV Jitter Removal", &g_dlss_mv_jitter_removal}, { "DLSS Hardware Depth",
                               &g_dlss_hardware_depth }});
      Mcp::RegisterCounters({{ "dlss.draws",
         &g_dlss_draws_last_frame }});
      // Pixel shaders whose 4.0 light clamp was lifted at creation (see "light_cap_patch.h")
      Mcp::RegisterCounters({{ "lightcap.patched_shaders",
         &TelltaleLightCap::g_patched_shaders }});
#endif

      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", /*default value*/ '1', true, false, /*tooltip*/ "0 - Vanilla SDR\n1 - Luma HDR (Vanilla+)", /*max value*/ 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      assert(shader_defines_data.size() < MAX_SHADER_DEFINES);

      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('1'); // Linear: the game lights in linear and writes the vanilla swapchain through an sRGB view.
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0');  // Delay gamma correction and paper white scaling until display composition.
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('0');   // Vanilla SDR used sRGB encoding.
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');   // Emulate gamma 2.2 display response.
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('3');            // Separate: UI is redirected into Luma's UI texture for independent UI paper white.

      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12;
      luma_ui_cbuffer_index = -1;

      default_luma_global_game_settings.HighlightsRolloffStrength = cb_luma_global_settings.GameSettings.HighlightsRolloffStrength = 1.f;
      default_luma_global_game_settings.VanillaHueRestore = cb_luma_global_settings.GameSettings.VanillaHueRestore = 1.f;
      default_luma_global_game_settings.BloomMatchVanilla = cb_luma_global_settings.GameSettings.BloomMatchVanilla = 1;
      default_luma_global_game_settings.Dithering = cb_luma_global_settings.GameSettings.Dithering = 1.f;
      default_luma_global_game_settings.SDRTonemap = cb_luma_global_settings.GameSettings.SDRTonemap = 0.f;

      // The display composition: Luma's (included unchanged) plus the HDR10 encoding ("Luma_TWD_DisplayComposition.hlsl").
      // Its HDR10 variant (PQ, reading the mod's float scene) is swapped in by "OnInitSwapchain()" / "OnNativeShadersRecreated()".
      native_shaders_definitions.erase(CompileTimeStringHash("Display Composition"));
      native_shaders_definitions.emplace(CompileTimeStringHash("Display Composition"), ShaderDefinition{"Luma_TWD_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"TWD_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("TWD Display Composition HDR10"), ShaderDefinition{"Luma_TWD_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"TWD_HDR10_OUTPUT", "1"}}});
      // FSR 4 motion vectors copy (see "TryDrawDLSS()")
      native_shaders_definitions.emplace(CompileTimeStringHash("TWD MV Fixup"), ShaderDefinition{"Luma_TWD_MVFixup", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {}});
   }

   void OnNativeShadersRecreated(DeviceData& device_data, const std::vector<NativeShaderReplacementData>& replacements) override
   {
      if (!device_data.game)
         return;
      auto& game_device_data = GetGameDeviceData(device_data);
      for (const NativeShaderReplacementData& replacement : replacements)
      {
         if (replacement.type == reshade::api::pipeline_subobject_type::pixel_shader && replacement.key == CompileTimeStringHash("Display Composition"))
            game_device_data.sdr_display_composition_ps = static_cast<ID3D11PixelShader*>(replacement.new_shader);
      }
      SyncDisplayCompositionShaderLocked(device_data);
   }

   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new TheWalkingDeadDefinitiveSeriesGameDeviceData;
   }

   // Before the game creates its swapchain: pick its format (the swapchain can't change format later)
   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
#if LUMA_HAS_RECIPE_PROVIDERS
      constexpr uint32_t kRecipeSettingsElements = 8; // Matches "elements: 8" in TWD_TonemapClipHDR.recipe.yml
      // DisplayMode is at cb13[2].x (byte offset 32); SDRTonemap is at .z of its row (byte offset % 16 == 8)
      constexpr size_t display_mode_offset = offsetof(CB::LumaGlobalSettings, DisplayMode);
      static_assert(display_mode_offset % sizeof(float4) == 0);
      static_assert(display_mode_offset / sizeof(float4) < kRecipeSettingsElements);
      constexpr size_t sdr_tonemap_offset = offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, SDRTonemap);
      static_assert(sdr_tonemap_offset % sizeof(float4) == 8);
      static_assert(sdr_tonemap_offset / sizeof(float4) < kRecipeSettingsElements);
      dxp::PatchOptions options;
      options.SetEnv("display_mode_element", uint32_t(display_mode_offset / sizeof(float4)));
      options.SetEnv("sdr_tonemap_element", uint32_t(sdr_tonemap_offset / sizeof(float4)));
      Patch::SetOptions(device_data, CompileTimeStringHash(kTonemapClipHDRRecipe), std::move(options));
#endif

      auto& game_device_data = GetGameDeviceData(device_data);
      game_device_data.output_hdr10_active = IsAdapterOutputInHDR(native_device);
      swapchain_upgrade_type = game_device_data.output_hdr10_active ? SwapchainUpgradeType::HDR10 : SwapchainUpgradeType::scRGB;
   }

   // The HDR10 handling follows the format the swapchain really got (in case it was created before "OnInitDevice()" picked it, or the upgrade failed)
   void OnInitSwapchain(reshade::api::swapchain* swapchain) override
   {
      reshade::api::device* const device = swapchain->get_device();
      if (!device)
         return;
      DeviceData* const device_data = device->get_private_data<DeviceData>();
      if (!device_data || !device_data->game)
         return;
      const reshade::api::resource_desc desc = device->get_resource_desc(swapchain->get_current_back_buffer());
      GetGameDeviceData(*device_data).output_hdr10_active = desc.texture.format == reshade::api::format::r10g10b10a2_unorm;
      const std::unique_lock lock(s_mutex_shader_objects);
      SyncDisplayCompositionShaderLocked(*device_data);
   }

   // HDR10 output: the swapchain is 10 bit UNORM, which clips at 1 (SDR white), while the game composes its scene on it before the display composition
   // (which encodes the output) runs. Its draws on the swapchain go to a float texture of the same size instead, which the display composition reads
   // (bound at "hdr10_scene_slot"). The UI isn't affected by this. The float scene is cleared after every present.
   // UI separation: the game's grade (tonemap, grade or passthrough) marks the start of its UI, whose draws (to the scene or the swapchain) are then drawn on Luma's UI texture,
   // which the display composition blends with its own paper white. Returns true if the draw was replaced (by the redirect).
   bool TryDrawUIOnUITexture(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, std::function<void()>* original_draw_dispatch_func)
   {
      // Note: "is_custom_pass" is true for any draw whose shader Luma replaced (e.g. our tonemap), so it can't be used to skip draws here
      if ((stages & reshade::api::shader_stage::all_graphics) == 0)
         return false;
      auto& game_device_data = GetGameDeviceData(device_data);

      // The scene grade's pixel shaders: the UI draws after them
      static const uint32_t ui_phase_start_pixel_shader_hashes[] = {0x70F2E90E, 0xF0D113B3, 0xB4511668, 0x0855D3C9, 0xF3B2850E, 0x588F0A7D, 0x71E80209, 0x1AF00D20, 0x2A9397C5, 0xF51A688D, 0x0A252228, 0x50D40DD5, 0x70170639, 0xE5BFCF53, 0xF29AB300};
      if (original_shader_hashes.Contains(0xD502A098, reshade::api::shader_stage::pixel))
      {
         game_device_data.mask_composite_drawn = true;
      }
      // A Luma replaced draw that isn't one of the other replaced passes (bloom, final) is a tonemap patched by the DXP recipe "TWD_TonemapClipHDR" (an unlisted variant).
      // Keep this exclusion list in sync with the mod's non tonemap shader replacements.
      // Only a patched draw right after the mask composite (the tonemap slot) counts, in case the recipe ever matches a non tonemap shader.
      const bool is_patched_tonemap = is_custom_pass && game_device_data.mask_composite_drawn && !game_device_data.ui_phase && !original_shader_hashes.Contains(0x0B62302E, reshade::api::shader_stage::pixel) && !original_shader_hashes.Contains(0x377DA97D, reshade::api::shader_stage::pixel) && !original_shader_hashes.Contains(0x60C4D3EE, reshade::api::shader_stage::pixel);
      bool is_ui_phase_start = is_patched_tonemap;
      if (!is_ui_phase_start)
      {
         for (const uint32_t hash : ui_phase_start_pixel_shader_hashes)
         {
            if (original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel))
            {
               is_ui_phase_start = true;
               break;
            }
         }
      }
      if (is_ui_phase_start)
      {
         game_device_data.ui_scene_resource.reset();
         ComPtr<ID3D11RenderTargetView> rtv;
         native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
         if (rtv)
            rtv->GetResource(game_device_data.ui_scene_resource.put());
         game_device_data.ui_phase = true;
         return false; // The grade itself isn't redirected
      }

      // The final pass (copies the scene to the swapchain) isn't UI
      if (!game_device_data.ui_phase || !original_draw_dispatch_func || !device_data.ui_texture_rtv || GetShaderDefineCompiledNumericalValue(UI_DRAW_TYPE_HASH) < 3 || original_shader_hashes.Contains(0x60C4D3EE, reshade::api::shader_stage::pixel))
         return false;

      RenderTargetsState targets;
      targets.Capture(native_device_context);
      if (!targets.rtvs[0])
         return false;

      // UI draws target the scene (the grade's target, or the float HDR10 scene) or the swapchain
      ComPtr<ID3D11Resource> target_resource;
      targets.rtvs[0]->GetResource(target_resource.put());
      if (!target_resource)
         return false;
      bool is_ui_target = target_resource.get() == game_device_data.ui_scene_resource.get();
      if (!is_ui_target)
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         is_ui_target = game_device_data.hdr10_scene_texture && target_resource.get() == static_cast<ID3D11Resource*>(game_device_data.hdr10_scene_texture.get());
      }
      if (!is_ui_target)
      {
         const std::shared_lock lock(device_data.mutex);
         is_ui_target = device_data.back_buffers.contains((uint64_t)target_resource.get());
      }
      if (!is_ui_target)
         return false;

      // Patched blend state (RT0 only): the UI texture gets its alpha from the blend, so it keeps the coverage of the UI
      ComPtr<ID3D11BlendState> blend_state;
      FLOAT blend_factor[4] = {};
      UINT sample_mask = 0;
      native_device_context->OMGetBlendState(blend_state.put(), blend_factor, &sample_mask);
      auto blend_it = game_device_data.ui_blend_states.find(blend_state.get());
      if (blend_it == game_device_data.ui_blend_states.end())
      {
         D3D11_BLEND_DESC desc = {};
         if (blend_state)
         {
            blend_state->GetDesc(&desc);
         }
         else
         {
            // The default blend state: no blending, all the channels written
            for (D3D11_RENDER_TARGET_BLEND_DESC& rt_desc : desc.RenderTarget)
               rt_desc.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
         }

         // Without independent blending D3D11 applies RT0's blend to every target, so the patch below would leak onto the other targets
         if (!desc.IndependentBlendEnable)
         {
            for (UINT i = 1; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++)
               desc.RenderTarget[i] = desc.RenderTarget[0];
            desc.IndependentBlendEnable = TRUE;
         }

         D3D11_RENDER_TARGET_BLEND_DESC& rt = desc.RenderTarget[0];
         TheWalkingDeadDefinitiveSeriesGameDeviceData::UIBlendState entry;
         entry.original = blend_state;
         if (rt.BlendEnable)
         {
            // Additive UI keeps its alpha (so it doesn't leak into the coverage), the other blends write their alpha with the usual over operator
            if (rt.DestBlend == D3D11_BLEND_ONE)
            {
               rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
               rt.DestBlendAlpha = D3D11_BLEND_ONE;
            }
            else
            {
               rt.SrcBlendAlpha = D3D11_BLEND_ONE;
               rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
            }
            rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            if (rt.RenderTargetWriteMask & (D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE))
               rt.RenderTargetWriteMask = static_cast<UINT8>(rt.RenderTargetWriteMask | D3D11_COLOR_WRITE_ENABLE_ALPHA);
         }
         else if (rt.RenderTargetWriteMask & (D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE))
         {
            // Opaque UI with color writes: write alpha too so depth/stencil-only UI draws don't stamp opaque alpha
            rt.RenderTargetWriteMask = static_cast<UINT8>(rt.RenderTargetWriteMask | D3D11_COLOR_WRITE_ENABLE_ALPHA);
         }
         if (FAILED(native_device->CreateBlendState(&desc, entry.patched.put())))
            return false;
         blend_it = game_device_data.ui_blend_states.emplace(blend_state.get(), std::move(entry)).first;
      }
      const TheWalkingDeadDefinitiveSeriesGameDeviceData::UIBlendState& ui_blend = blend_it->second;

      // Redirect RT0 to the UI texture (the other targets and the depth are kept as the game set them)
      ID3D11RenderTargetView* ui_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
      std::copy(std::begin(targets.rtvs), std::end(targets.rtvs), ui_rtvs);
      ui_rtvs[0] = device_data.ui_texture_rtv.get();
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, ui_rtvs, targets.dsv);
      native_device_context->OMSetBlendState(ui_blend.patched.get(), blend_factor, sample_mask);

      (*original_draw_dispatch_func)();

      // Back to the game's state
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets.rtvs, targets.dsv);
      native_device_context->OMSetBlendState(blend_state.get(), blend_factor, sample_mask);
      return true;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      if (TryDrawUIOnUITexture(native_device, native_device_context, device_data, stages, original_shader_hashes, is_custom_pass, original_draw_dispatch_func))
         return DrawOrDispatchOverrideType::Replaced;

      if (!GetGameDeviceData(device_data).output_hdr10_active || !original_draw_dispatch_func || (stages & reshade::api::shader_stage::all_graphics) == 0)
         return OnDrawOrDispatchTWD(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

      RenderTargetsState targets;
      targets.Capture(native_device_context);
      bool targeting_swapchain = false;
      ComPtr<ID3D11Texture2D> back_buffer;
      if (targets.rtvs[0])
      {
         ComPtr<ID3D11Resource> render_target;
         targets.rtvs[0]->GetResource(render_target.put());
         {
            const std::shared_lock lock(device_data.mutex);
            targeting_swapchain = render_target && device_data.back_buffers.contains((uint64_t)render_target.get());
         }
         if (targeting_swapchain)
            render_target->QueryInterface(IID_PPV_ARGS(back_buffer.put()));
      }

      ComPtr<ID3D11RenderTargetView> scene_rtv;
      ComPtr<ID3D11ShaderResourceView> scene_srv;
      if (!targeting_swapchain || !back_buffer || !GetHDR10SceneViews(native_device, device_data, back_buffer.get(), scene_rtv, scene_srv))
         return OnDrawOrDispatchTWD(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

      // The float scene can't be bound as a resource while it's drawn on
      ID3D11ShaderResourceView* const null_srv = nullptr;
      native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &null_srv);
      ID3D11RenderTargetView* redirected_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
      std::copy(std::begin(targets.rtvs), std::end(targets.rtvs), redirected_rtvs);
      redirected_rtvs[0] = scene_rtv.get();
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, redirected_rtvs, targets.dsv);

      DrawOrDispatchOverrideType result = OnDrawOrDispatchTWD(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);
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

      // Back to the game's render targets, and the float scene to the composition
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets.rtvs, targets.dsv);
      ID3D11ShaderResourceView* const bound_scene_srv = scene_srv.get();
      native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &bound_scene_srv);
      return result;
   }

   // The float scene for the HDR10 output (see "OnDrawOrDispatch()"), (re)created at the swapchain's size.
   // D3D creation and destruction of replaced views happen outside "resources_mutex".
   bool GetHDR10SceneViews(ID3D11Device* native_device, DeviceData& device_data, ID3D11Texture2D* back_buffer, ComPtr<ID3D11RenderTargetView>& out_rtv, ComPtr<ID3D11ShaderResourceView>& out_srv)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      D3D11_TEXTURE2D_DESC back_buffer_desc;
      back_buffer->GetDesc(&back_buffer_desc);
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (game_device_data.hdr10_scene_texture && game_device_data.hdr10_scene_rtv && game_device_data.hdr10_scene_srv)
         {
            D3D11_TEXTURE2D_DESC desc;
            game_device_data.hdr10_scene_texture->GetDesc(&desc);
            if (desc.Width == back_buffer_desc.Width && desc.Height == back_buffer_desc.Height)
            {
               out_rtv = game_device_data.hdr10_scene_rtv;
               out_srv = game_device_data.hdr10_scene_srv;
               return true;
            }
         }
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
      ComPtr<ID3D11Texture2D> new_texture;
      ComPtr<ID3D11RenderTargetView> new_rtv;
      ComPtr<ID3D11ShaderResourceView> new_srv;
      if (FAILED(native_device->CreateTexture2D(&desc, nullptr, new_texture.put())) || FAILED(native_device->CreateRenderTargetView(new_texture.get(), nullptr, new_rtv.put())) || FAILED(native_device->CreateShaderResourceView(new_texture.get(), nullptr, new_srv.put())))
         return false;
      ComPtr<ID3D11Texture2D> old_texture;
      ComPtr<ID3D11RenderTargetView> old_rtv;
      ComPtr<ID3D11ShaderResourceView> old_srv;
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         old_texture = std::move(game_device_data.hdr10_scene_texture);
         old_rtv = std::move(game_device_data.hdr10_scene_rtv);
         old_srv = std::move(game_device_data.hdr10_scene_srv);
         game_device_data.hdr10_scene_texture = std::move(new_texture);
         game_device_data.hdr10_scene_rtv = new_rtv;
         game_device_data.hdr10_scene_srv = new_srv;
         out_rtv = std::move(new_rtv);
         out_srv = std::move(new_srv);
      }
      return true;
   }

   // DLSS in place of the game's anti-aliasing resolve (0x1019BA56): the MSAA scene (t0) is resolved, then DLSS takes it with the motion vectors (t1),
   // the linear depth (t2) and this frame's jitter, and writes the output (RTV0). Render size = output size. Returns false, with the game's resolve left
   // to run, if SR isn't on, isn't ready, or didn't draw.
   bool TryDrawDLSS(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, TheWalkingDeadDefinitiveSeriesGameDeviceData& game_device_data)
   {
      if (device_data.sr_type == SR::Type::None || device_data.sr_suppressed)
         return false;
      const auto sr_implementation_it = sr_implementations.find(device_data.sr_type);
      if (sr_implementation_it == sr_implementations.end() || !sr_implementation_it->second)
         return false;
      SR::SuperResolutionImpl* sr_implementation = sr_implementation_it->second.get();
      auto* sr_instance_data = device_data.GetSRInstanceData();
      if (!sr_instance_data || !sr_implementation->IsReady(sr_instance_data))
         return false;

      // Inputs of the resolve: 0 = the MSAA scene, 1 = motion vectors, 2 = linear depth. Output = RTV0.
      ComPtr<ID3D11ShaderResourceView> srv_scene;
      ComPtr<ID3D11ShaderResourceView> srv_mvs;
      ComPtr<ID3D11ShaderResourceView> srv_depth;
      native_device_context->PSGetShaderResources(0, 1, srv_scene.put());
      native_device_context->PSGetShaderResources(1, 1, srv_mvs.put());
      native_device_context->PSGetShaderResources(2, 1, srv_depth.put());
      ComPtr<ID3D11RenderTargetView> rtv_output;
      native_device_context->OMGetRenderTargets(1, rtv_output.put(), nullptr);
      if (!srv_scene || !srv_mvs || !srv_depth || !rtv_output)
         return false;

      ComPtr<ID3D11Resource> scene_resource;
      ComPtr<ID3D11Resource> mvs_resource;
      ComPtr<ID3D11Resource> depth_resource;
      ComPtr<ID3D11Resource> output_resource;
      srv_scene->GetResource(scene_resource.put());
      srv_mvs->GetResource(mvs_resource.put());
      srv_depth->GetResource(depth_resource.put());
      // The linear depth pass (0xE73685B0) also resolves the hardware depth (reversed Z, max of the MSAA samples) into its non MSAA DSV: DLSS wants that, not the linear depth
      const bool use_hardware_depth = g_dlss_hardware_depth && game_device_data.scene_depth_resource;
      if (use_hardware_depth)
         depth_resource = game_device_data.scene_depth_resource;
      rtv_output->GetResource(output_resource.put());
      ComPtr<ID3D11Texture2D> scene_texture;
      ComPtr<ID3D11Texture2D> output_texture;
      if (scene_resource)
         scene_resource->QueryInterface(IID_PPV_ARGS(scene_texture.put()));
      if (output_resource)
         output_resource->QueryInterface(IID_PPV_ARGS(output_texture.put()));
      if (!scene_texture || !output_texture || !mvs_resource || !depth_resource)
         return false;

      D3D11_TEXTURE2D_DESC scene_desc = {};
      scene_texture->GetDesc(&scene_desc);
      D3D11_TEXTURE2D_DESC output_desc = {};
      output_texture->GetDesc(&output_desc);
      // The scene is 8x MSAA, the output of the resolve is single sampled
      if (scene_desc.SampleDesc.Count <= 1 || output_desc.SampleDesc.Count != 1)
         return false;
      if (output_desc.Width < sr_instance_data->min_resolution || output_desc.Height < sr_instance_data->min_resolution)
         return false;

      // Failed draws reset the history of the next one
      auto fail = [&game_device_data]()
      { game_device_data.dlss_reset = true; return false; };

      // The resolved scene, same size as the output
      const DXGI_FORMAT resolved_format = (scene_desc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS) ? DXGI_FORMAT_R16G16B16A16_FLOAT : scene_desc.Format;
      if (game_device_data.dlss_resolved_texture)
      {
         D3D11_TEXTURE2D_DESC resolved_desc = {};
         game_device_data.dlss_resolved_texture->GetDesc(&resolved_desc);
         if (resolved_desc.Width != output_desc.Width || resolved_desc.Height != output_desc.Height || resolved_desc.Format != resolved_format)
            game_device_data.dlss_resolved_texture.reset();
      }
      if (!game_device_data.dlss_resolved_texture)
      {
         D3D11_TEXTURE2D_DESC resolved_desc = {};
         resolved_desc.Width = output_desc.Width;
         resolved_desc.Height = output_desc.Height;
         resolved_desc.MipLevels = 1;
         resolved_desc.ArraySize = 1;
         resolved_desc.Format = resolved_format;
         resolved_desc.SampleDesc.Count = 1;
         resolved_desc.Usage = D3D11_USAGE_DEFAULT;
         resolved_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
         if (FAILED(native_device->CreateTexture2D(&resolved_desc, nullptr, game_device_data.dlss_resolved_texture.put())))
            return fail();
      }

      // DLSS writes to a copy with UAV support (the game's output is only a render target), copied back to RTV0 after
      bool recreate_output = !game_device_data.dlss_output_texture;
      if (!recreate_output)
      {
         D3D11_TEXTURE2D_DESC copy_desc = {};
         game_device_data.dlss_output_texture->GetDesc(&copy_desc);
         recreate_output = copy_desc.Width != output_desc.Width || copy_desc.Height != output_desc.Height || copy_desc.Format != output_desc.Format;
      }
      if (recreate_output)
      {
         game_device_data.dlss_output_texture.reset();
         D3D11_TEXTURE2D_DESC copy_desc = output_desc;
         copy_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
         copy_desc.MiscFlags = 0;
         copy_desc.CPUAccessFlags = 0;
         copy_desc.Usage = D3D11_USAGE_DEFAULT;
         if (FAILED(native_device->CreateTexture2D(&copy_desc, nullptr, game_device_data.dlss_output_texture.put())))
            return fail();
      }

      const bool reset = game_device_data.dlss_reset || game_device_data.dlss_output_width != output_desc.Width || game_device_data.dlss_output_height != output_desc.Height || game_device_data.dlss_sr_type != device_data.sr_type;

      SR::SettingsData settings_data;
      settings_data.output_width = output_desc.Width;
      settings_data.output_height = output_desc.Height;
      settings_data.render_width = output_desc.Width;
      settings_data.render_height = output_desc.Height;
      settings_data.hdr = true;
      settings_data.inverted_depth = use_hardware_depth;
      settings_data.mvs_jittered = g_dlss_mvs_jittered;
      settings_data.auto_exposure = device_data.sr_type == SR::Type::DLSS; // FSR's auto exposure dimmed its output by ~13% (measured); the game has no exposure, so FSR uses exposure 1
      // MVs in UV space, so they are scaled to pixels (negative like Just Cause 3, unless the dev toggles flip them)
      settings_data.mvs_x_scale = g_dlss_mv_flip_x ? float(output_desc.Width) : -float(output_desc.Width);
      settings_data.mvs_y_scale = g_dlss_mv_flip_y ? float(output_desc.Height) : -float(output_desc.Height);
      settings_data.render_preset = dlss_render_preset;
      sr_implementation->UpdateSettings(sr_instance_data, native_device_context, settings_data);

      DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
      DrawStateStack<DrawStateStackType::Compute> compute_state_stack;
      draw_state_stack.Cache(native_device_context, device_data.uav_max_count);
      compute_state_stack.Cache(native_device_context, device_data.uav_max_count);

      native_device_context->ResolveSubresource(game_device_data.dlss_resolved_texture.get(), 0, scene_texture.get(), 0, resolved_format);

      // FSR 4's DX12 path can't read the game's R16G16_SNORM motion vectors (ffxDispatch error 6), so it always gets the R16G16_FLOAT copy (the shader adds 0)
      ID3D11Resource* dlss_motion_vectors = mvs_resource.get();
      com_ptr<ID3D11VertexShader> copy_vs;
      com_ptr<ID3D11PixelShader> mvs_fixup_ps;
      {
         const std::shared_lock lock(s_mutex_shader_objects);
         if (const auto it = device_data.native_vertex_shaders.find(CompileTimeStringHash("Copy VS")); it != device_data.native_vertex_shaders.end())
            copy_vs = it->second;
         if (const auto it = device_data.native_pixel_shaders.find(CompileTimeStringHash("TWD MV Fixup")); it != device_data.native_pixel_shaders.end())
            mvs_fixup_ps = it->second;
      }
      if ((g_dlss_mv_jitter_removal || device_data.sr_type == SR::Type::FSR_4) && copy_vs && mvs_fixup_ps)
      {
         D3D11_TEXTURE2D_DESC mvs_desc = {};
         if (game_device_data.mvs_fixed_texture)
            game_device_data.mvs_fixed_texture->GetDesc(&mvs_desc);
         if (!game_device_data.mvs_fixed_texture || !game_device_data.mvs_fixed_rtv || mvs_desc.Width != output_desc.Width || mvs_desc.Height != output_desc.Height)
         {
            game_device_data.mvs_fixed_rtv.reset();
            game_device_data.mvs_fixed_texture.reset();
            D3D11_TEXTURE2D_DESC fixed_desc = {};
            fixed_desc.Width = output_desc.Width;
            fixed_desc.Height = output_desc.Height;
            fixed_desc.MipLevels = 1;
            fixed_desc.ArraySize = 1;
            fixed_desc.Format = DXGI_FORMAT_R16G16_FLOAT;
            fixed_desc.SampleDesc.Count = 1;
            fixed_desc.Usage = D3D11_USAGE_DEFAULT;
            fixed_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(native_device->CreateTexture2D(&fixed_desc, nullptr, game_device_data.mvs_fixed_texture.put())) || FAILED(native_device->CreateRenderTargetView(game_device_data.mvs_fixed_texture.get(), nullptr, game_device_data.mvs_fixed_rtv.put())))
            {
               // Falls back to the raw motion vectors below
               game_device_data.mvs_fixed_rtv.reset();
               game_device_data.mvs_fixed_texture.reset();
            }
         }
         if (game_device_data.mvs_fixed_rtv)
         {
            // Inside the state cache, so the game's state is restored after
            SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);
            DrawCustomPixelShader(native_device_context, device_data.default_depth_stencil_state.get(), device_data.default_blend_state.get(), nullptr, copy_vs.get(), mvs_fixup_ps.get(), srv_mvs.get(), game_device_data.mvs_fixed_rtv.get(), output_desc.Width, output_desc.Height, false, "TWD MV Fixup");
            dlss_motion_vectors = game_device_data.mvs_fixed_texture.get();
         }
      }

      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.source_color = game_device_data.dlss_resolved_texture.get();
      draw_data.output_color = game_device_data.dlss_output_texture.get();
      draw_data.motion_vectors = dlss_motion_vectors;
      draw_data.depth_buffer = depth_resource.get();
      draw_data.pre_exposure = 0.f;
      draw_data.jitter_x = game_device_data.dlss_jitter_x;
      draw_data.jitter_y = game_device_data.dlss_jitter_y;
      draw_data.reset = reset;
      draw_data.near_plane = 0.1; // Same as Just Cause 3 (not from the game's CPU projection)
      draw_data.far_plane = 40000.0;
      draw_data.vert_fov = 0.60894538;
      draw_data.frame_index = cb_luma_global_settings.FrameIndex;
      draw_data.time_delta = 1.0 / 60.0;
      // Without auto exposure, FSR 4 refuses a dispatch that has no exposure texture (FFX_API_RETURN_ERROR_PARAMETER)
      if (device_data.sr_type == SR::Type::FSR_4)
      {
         if (!device_data.sr_exposure)
         {
            const D3D11_TEXTURE2D_DESC exposure_desc = {
               .Width = 1,
               .Height = 1,
               .MipLevels = 1,
               .ArraySize = 1,
               .Format = DXGI_FORMAT_R32_FLOAT,
               .SampleDesc = {.Count = 1},
               .Usage = D3D11_USAGE_IMMUTABLE,
               .BindFlags = D3D11_BIND_SHADER_RESOURCE,
            };
            const D3D11_SUBRESOURCE_DATA exposure_data = {.pSysMem = &device_data.sr_exposure_texture_value, .SysMemPitch = sizeof(float)};
            if (FAILED(native_device->CreateTexture2D(&exposure_desc, &exposure_data, &device_data.sr_exposure)))
               device_data.sr_exposure.reset();
         }
         if (device_data.sr_exposure)
            draw_data.exposure = device_data.sr_exposure.get();
      }

      const bool dlss_succeeded = sr_implementation->Draw(sr_instance_data, native_device_context, draw_data);

      draw_state_stack.Restore(native_device_context, device_data.uav_max_count);
      compute_state_stack.Restore(native_device_context, device_data.uav_max_count);

      if (!dlss_succeeded)
         return fail();

      native_device_context->CopyResource(output_texture.get(), game_device_data.dlss_output_texture.get());

      game_device_data.dlss_reset = false;
      game_device_data.dlss_output_width = output_desc.Width;
      game_device_data.dlss_output_height = output_desc.Height;
      game_device_data.dlss_sr_type = device_data.sr_type;
      device_data.has_drawn_sr = true;
#if DEVELOPMENT
      g_dlss_draws_frame++;
#endif
      return true;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatchTWD(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func)
   {
      if ((stages & reshade::api::shader_stage::all_graphics) == 0)
         return DrawOrDispatchOverrideType::None;
      auto& game_device_data = GetGameDeviceData(device_data);

      // The linear depth pass: its DSV is the scene's depth, remembered for the scene depth draws (see "OnDrawOrDispatchTWD()" jitter)
      static uint32_t pixel_shader_hash_linear_depth = Shader::Hash_StrToNum("E73685B0");
      const bool is_linear_depth_pass = original_draw_dispatch_func && original_shader_hashes.Contains(pixel_shader_hash_linear_depth, reshade::api::shader_stage::pixel);
      if (is_linear_depth_pass)
      {
         ComPtr<ID3D11RenderTargetView> rtv;
         ComPtr<ID3D11DepthStencilView> dsv;
         native_device_context->OMGetRenderTargets(1, rtv.put(), dsv.put());
         game_device_data.scene_depth_resource.reset();
         if (dsv)
            dsv->GetResource(game_device_data.scene_depth_resource.put());
         game_device_data.scene_depth_phase = true;
      }

      // DLSS jitter (the scene draws, the ones with the MSAA depth of the output size, are shifted by this frame's sub-pixel jitter, see "OnPresent()")
      if (original_draw_dispatch_func && (game_device_data.dlss_jitter_x != 0.f || game_device_data.dlss_jitter_y != 0.f))
      {
         ComPtr<ID3D11DepthStencilView> dsv;
         native_device_context->OMGetRenderTargets(0, nullptr, dsv.put());
         ComPtr<ID3D11Resource> dsv_resource;
         if (dsv)
            dsv->GetResource(dsv_resource.put());
         ComPtr<ID3D11Texture2D> dsv_texture;
         if (dsv_resource)
            dsv_resource->QueryInterface(IID_PPV_ARGS(dsv_texture.put()));
         D3D11_TEXTURE2D_DESC dsv_desc = {};
         if (dsv_texture)
            dsv_texture->GetDesc(&dsv_desc);
         const bool scene_msaa_draw = dsv_texture && dsv_desc.SampleDesc.Count > 1 && dsv_desc.Width == (UINT)(device_data.output_resolution.x + 0.5f) && dsv_desc.Height == (UINT)(device_data.output_resolution.y + 0.5f);
         const bool scene_depth_draw = game_device_data.scene_depth_phase && !is_linear_depth_pass && dsv_resource && dsv_resource.get() == game_device_data.scene_depth_resource.get();
         if (scene_msaa_draw || scene_depth_draw)
         {
            D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
            UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            native_device_context->RSGetViewports(&viewport_count, viewports);
            if (viewport_count > 0)
            {
               D3D11_VIEWPORT modified_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
               for (UINT i = 0; i < viewport_count; i++)
               {
                  modified_viewports[i] = viewports[i];
                  modified_viewports[i].TopLeftX += game_device_data.dlss_jitter_x;
                  modified_viewports[i].TopLeftY += game_device_data.dlss_jitter_y;
               }
               native_device_context->RSSetViewports(viewport_count, modified_viewports);
               if (is_custom_pass && !updated_cbuffers)
               {
                  SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
                  SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
                  updated_cbuffers = true;
               }
               (*original_draw_dispatch_func)();
               native_device_context->RSSetViewports(viewport_count, viewports);
               return DrawOrDispatchOverrideType::Replaced;
            }
         }
      }

      // RCAS after the game's AA resolve, which writes RTV0 (the scene) and RTV1 (history). Only RTV0 gets sharpened, from a copy of it.
      static uint32_t pixel_shader_hash_aa_resolve = Shader::Hash_StrToNum("1019BA56");
      const bool is_aa_resolve = original_draw_dispatch_func && original_shader_hashes.Contains(pixel_shader_hash_aa_resolve, reshade::api::shader_stage::pixel);
      // DLSS replaces the resolve when it can (see "TryDrawDLSS()"); RCAS then sharpens RTV0 without drawing the resolve again
      if (is_aa_resolve)
         game_device_data.scene_depth_phase = false;
      if (is_aa_resolve)
         device_data.taa_detected = true; // The overlay's SR tick: the game's AA resolve that DLSS replaces runs
      const bool dlss_drawn = is_aa_resolve && TryDrawDLSS(native_device, native_device_context, cmd_list_data, device_data, game_device_data);
      DrawOrDispatchOverrideType result = dlss_drawn ? DrawOrDispatchOverrideType::Replaced : DrawOrDispatchOverrideType::None;
      if (g_rcas_sharpness > 0.f && is_aa_resolve && PrepareRCAS(native_device, device_data))
      {
         RenderTargetsState targets;
         targets.Capture(native_device_context);

         ComPtr<ID3D11Texture2D> scene_texture;
         if (targets.rtvs[0])
         {
            ComPtr<ID3D11Resource> scene_resource;
            targets.rtvs[0]->GetResource(scene_resource.put());
            if (scene_resource)
               scene_resource->QueryInterface(IID_PPV_ARGS(scene_texture.put()));
         }
         D3D11_TEXTURE2D_DESC scene_desc = {};
         if (scene_texture)
            scene_texture->GetDesc(&scene_desc);

         // Only single sampled scenes (the resolve's target is)
         if (scene_texture && scene_desc.SampleDesc.Count == 1)
         {
            if (!dlss_drawn)
            {
               (*original_draw_dispatch_func)();
               result = DrawOrDispatchOverrideType::Replaced;
            }

            bool recreate = !game_device_data.rcas_source_texture || !game_device_data.rcas_source_srv;
            if (!recreate)
            {
               D3D11_TEXTURE2D_DESC copy_desc = {};
               game_device_data.rcas_source_texture->GetDesc(&copy_desc);
               recreate = copy_desc.Width != scene_desc.Width || copy_desc.Height != scene_desc.Height || copy_desc.Format != scene_desc.Format;
            }
            if (recreate)
            {
               game_device_data.rcas_source_srv.reset();
               game_device_data.rcas_source_texture.reset();
               D3D11_TEXTURE2D_DESC copy_desc = scene_desc;
               copy_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
               copy_desc.MiscFlags = 0;
               copy_desc.CPUAccessFlags = 0;
               copy_desc.Usage = D3D11_USAGE_DEFAULT;
               if (FAILED(native_device->CreateTexture2D(&copy_desc, nullptr, game_device_data.rcas_source_texture.put())) || FAILED(native_device->CreateShaderResourceView(game_device_data.rcas_source_texture.get(), nullptr, game_device_data.rcas_source_srv.put())))
               {
                  game_device_data.rcas_source_srv.reset();
                  game_device_data.rcas_source_texture.reset();
               }
            }

            if (game_device_data.rcas_source_srv)
            {
               native_device_context->CopyResource(game_device_data.rcas_source_texture.get(), scene_texture.get());
               DrawRCAS(native_device_context, device_data, game_device_data.rcas_source_srv.get(), targets.rtvs[0], g_rcas_sharpness);
            }
            // Back to the game's render targets (DrawRCAS restores its own state)
            native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets.rtvs, targets.dsv);
         }
      }

      return result; // Don't cancel the original draw call unless it was replaced above
   }
   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      game_device_data.scene_depth_phase = false;
      game_device_data.ui_phase = false;
      game_device_data.mask_composite_drawn = false;
      game_device_data.ui_scene_resource.reset();

      // DLSS: this frame's sub-pixel jitter for the scene draws of the next frame (picked once per frame, only if DLSS drew this frame)
      game_device_data.dlss_jitter_x = 0.f;
      game_device_data.dlss_jitter_y = 0.f;
      const SR::Type sr_type = device_data.sr_type;
      const bool sr_drawn = device_data.has_drawn_sr && sr_type != SR::Type::None && !device_data.sr_suppressed;
      if (sr_drawn)
      {
         const auto sr_implementation_it = sr_implementations.find(sr_type);
         auto* sr_instance_data = device_data.GetSRInstanceData();
         if (sr_implementation_it != sr_implementations.end() && sr_implementation_it->second && sr_instance_data)
         {
            const unsigned int phase = cb_luma_global_settings.FrameIndex % static_cast<unsigned int>((std::max)(sr_implementation_it->second->GetJitterPhases(sr_instance_data), 1));
            game_device_data.dlss_jitter_x = SR::HaltonSequence(phase, 2);
            game_device_data.dlss_jitter_y = SR::HaltonSequence(phase, 3);
         }
      }
      cb_luma_global_settings.GameSettings.SRJitterX = game_device_data.dlss_jitter_x;
      cb_luma_global_settings.GameSettings.SRJitterY = game_device_data.dlss_jitter_y;
      device_data.render_resolution.x = device_data.output_resolution.x;
      device_data.render_resolution.y = device_data.output_resolution.y;

      // Lets the shaders know SR engaged this frame (like Just Cause 3)
      cb_luma_global_settings.SRType = sr_drawn ? static_cast<uint32_t>(sr_type) + 1 : 0;
      device_data.cb_luma_global_settings_dirty = true;

#if DEVELOPMENT
      g_dlss_draws_last_frame = g_dlss_draws_frame;
      g_dlss_draws_frame = 0;
#endif
      device_data.has_drawn_sr = false;

      // HDR10 output: the float scene starts the next frame black, as the swapchain would have been cleared (see "OnDrawOrDispatch()")
      ComPtr<ID3D11RenderTargetView> hdr10_rtv;
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         hdr10_rtv = game_device_data.hdr10_scene_rtv;
      }
      if (hdr10_rtv)
      {
         ComPtr<ID3D11DeviceContext> native_device_context;
         native_device->GetImmediateContext(native_device_context.put());
         const FLOAT black[4] = {0.f, 0.f, 0.f, 0.f};
         native_device_context->ClearRenderTargetView(hdr10_rtv.get(), black);
      }
      device_data.has_drawn_main_post_processing = true;
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      reshade::get_config_value(runtime, NAME, "HighlightsRolloffStrength", cb_luma_global_settings.GameSettings.HighlightsRolloffStrength);
      reshade::get_config_value(runtime, NAME, "VanillaHueRestore", cb_luma_global_settings.GameSettings.VanillaHueRestore);
      reshade::get_config_value(runtime, NAME, "BloomMatchVanilla", cb_luma_global_settings.GameSettings.BloomMatchVanilla);
      reshade::get_config_value(runtime, NAME, "Dithering", cb_luma_global_settings.GameSettings.Dithering);
      reshade::get_config_value(runtime, NAME, "SDRTonemap", cb_luma_global_settings.GameSettings.SDRTonemap);
      reshade::get_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
      reshade::get_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);

      cb_luma_global_settings.GameSettings.HighlightsRolloffStrength = std::clamp(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, 0.7f, 4.f);
      cb_luma_global_settings.GameSettings.VanillaHueRestore = std::clamp(cb_luma_global_settings.GameSettings.VanillaHueRestore, 0.f, 1.f);
      g_rcas_sharpness = std::clamp(g_rcas_sharpness, 0.f, 1.f);
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;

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
      // The plain tooltip, or the technical one with "Enthusiast Tooltips" on
      auto tooltip = [](const char* text, const char* enthusiast_text)
      {
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", g_enthusiast_tooltips ? enthusiast_text : text);
      };

      ImGui::TextDisabled("Hover over a setting to see what it does. Changes apply immediately.");

      // HDR Highlights: the boosts above SDR white
      begin_section("HDR Highlights", luma_tonemap && hdr, needs_hdr);
      if (ImGui::SliderFloat("Vanilla Hue Restore##VanillaHueRestore", &cb_luma_global_settings.GameSettings.VanillaHueRestore, 0.f, 1.f, "%.2f"))
      {
         reshade::set_config_value(runtime, NAME, "VanillaHueRestore", cb_luma_global_settings.GameSettings.VanillaHueRestore);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("How closely bright highlights keep the colors of the original game. 1 matches the vanilla hues, 0 shows the raw HDR colors. Default 1.",
         "Restores hue (75%) and chroma toward the vanilla SDR tonemap of the same pixel. 1 = vanilla hues, 0 = raw HDR colors. Default 1.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.VanillaHueRestore, default_luma_global_game_settings.VanillaHueRestore, "VanillaHueRestore", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      if (ImGui::SliderFloat("Highlight Rolloff##HighlightsRolloffStrength", &cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, 0.7f, 4.f, "%.2f"))
      {
         reshade::set_config_value(runtime, NAME, "HighlightsRolloffStrength", cb_luma_global_settings.GameSettings.HighlightsRolloffStrength);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("How gently the brightest highlights are eased into your display's peak brightness. Higher is softer and starts earlier, lower keeps more punch near the peak. Default 1.",
         "Per channel C-infinity rolloff in the final HDR10 encode, anchored at paper white (or 80% of the display peak when peak < 1.25x paper white). Default 1.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, default_luma_global_game_settings.HighlightsRolloffStrength, "HighlightsRolloffStrength", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();

      // Bloom: SDR always matches the vanilla bloom range, so this only applies in HDR (with the Luma tonemap)
      begin_section("Bloom", hdr && luma_tonemap, hdr ? needs_luma_tonemap : "Off: SDR always uses the original bloom.");
      bool bloom_match_vanilla = cb_luma_global_settings.GameSettings.BloomMatchVanilla != 0;
      if (ImGui::Checkbox("Match Vanilla Intensity##BloomMatchVanilla", &bloom_match_vanilla))
      {
         cb_luma_global_settings.GameSettings.BloomMatchVanilla = bloom_match_vanilla ? 1u : 0u;
         reshade::set_config_value(runtime, NAME, "BloomMatchVanilla", cb_luma_global_settings.GameSettings.BloomMatchVanilla);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("On: bloom looks like the original game. Off: very bright lights and highlights bloom more strongly in HDR. Default on.",
         "Clamps the bloom source to 1 and the bloom result to 2, like the original 8 bit buffers. Off feeds unclamped HDR values into the bloom chain. Default on.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.BloomMatchVanilla, default_luma_global_game_settings.BloomMatchVanilla, "BloomMatchVanilla", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();

      // SDR Output: only applies in SDR with the Luma tonemap
      begin_section("SDR Output", !hdr && luma_tonemap, hdr ? "Off: SDR output only." : needs_luma_tonemap);
      bool dithering = cb_luma_global_settings.GameSettings.Dithering > 0.f;
      if (ImGui::Checkbox("Dithering##Dithering", &dithering))
      {
         cb_luma_global_settings.GameSettings.Dithering = dithering ? 1.f : 0.f;
         reshade::set_config_value(runtime, NAME, "Dithering", cb_luma_global_settings.GameSettings.Dithering);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("Hides color banding in dark gradients.",
         "Triangular noise of one 8 bit sRGB step on the final output, which the OS stores at 8 bits in SDR, varying every frame. The mod renders at 16 bits internally, so this removes the banding added by the last quantization.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.Dithering, default_luma_global_game_settings.Dithering, "Dithering", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      bool sdr_tonemap = cb_luma_global_settings.GameSettings.SDRTonemap > 0.f;
      if (ImGui::Checkbox("SDR Tonemap##SDRTonemap", &sdr_tonemap))
      {
         cb_luma_global_settings.GameSettings.SDRTonemap = sdr_tonemap ? 1.f : 0.f;
         reshade::set_config_value(runtime, NAME, "SDRTonemap", cb_luma_global_settings.GameSettings.SDRTonemap);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("Keeps detail in bright highlights by easing them into white instead of clipping them like the original game. Default off (vanilla).",
         "SDR only. Runs the unclipped HDR tonemap path, then a per channel C-infinity rolloff to SDR white in the final pass (identity up to 0.8). Off = the original hard clip. Default off.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.SDRTonemap, default_luma_global_game_settings.SDRTonemap, "SDRTonemap", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();

      // Sharpening
      ImGui::SeparatorText("Sharpening");
      if (ImGui::SliderFloat("Sharpening##RCASSharpness", &g_rcas_sharpness, 0.f, 1.f, "%.2f"))
         reshade::set_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
      tooltip("Sharpens the image after anti-aliasing and upscaling. 0 is off.",
         "AMD FidelityFX RCAS after DLSS / FSR / TAA. 0 = off.");
      DrawResetButton(g_rcas_sharpness, default_rcas_sharpness, "RCASSharpness", runtime);

      ImGui::NewLine();
      ImGui::Separator();
      if (ImGui::Checkbox("Enthusiast Tooltips##EnthusiastTooltips", &g_enthusiast_tooltips))
         reshade::set_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
      tooltip("Shows technical descriptions of how each option works instead of these short ones.",
         "Technical descriptions of how each option works. Off shows short, plain ones.");

      // Credits and links, at the bottom of the menu
      ImGui::NewLine();
      ImGui::Separator();
      ImGui::TextUnformatted("Luma For The Walking Dead Definitive Series Made By Ostad");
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
      ImGui::Text("The Walking Dead Definitive Series Luma mod");
      ImGui::Text("Mod made by Ostad.");
      ImGui::Text("Upscaling: NVIDIA DLSS, AMD FidelityFX Super Resolution 3 and 4, and Intel XeSS.");
      ImGui::Text("Sharpening: AMD FidelityFX RCAS.");
      ImGui::Text("Built on the Luma framework by Pumbo (github.com/Filoppi/Luma-Framework).");
   }
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      const char* project_name = PROJECT_NAME;
      const char* cleared_project_name = (project_name[0] == '_') ? (project_name + 1) : project_name;

      uint32_t mod_version = 1;
      Globals::SetGlobals(cleared_project_name, "The Walking Dead Definitive Series Luma mod", "", mod_version);

      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
      force_vanilla_swapchain_linear = true; // The game writes the swapchain through an sRGB view: vanilla output was sRGB encoded by the hardware.
      use_os_reference_white_level = false;  // Explicit Scene and UI Paper White sliders (the OS reference white mode only shows one), as the UI is separated
      // UI separation: the UI draws are redirected by the mod itself (see "TryDrawUIOnUITexture()"), so "shader_hashes_UI" stays empty, which keeps Core from redirecting anything.
      enable_ui_separation = true;
      ui_separation_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      ui_separation_use_ui_hashes_only = true;
      texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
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

         // reshade::api::format::r16g16b16a16_unorm,

         reshade::api::format::r11g11b10_float,
      };
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;

      // Lets the upscaler's texture mip bias reach the game's (anisotropic) material samplers (see "OnPresent()"); shadow comparisons keep theirs
      enable_samplers_upgrade = true;
      upgrade_comparison_samplers = false;

#if !DEVELOPMENT
      old_shader_file_names.emplace("Bloom_0xDC9373A8.ps_5_0.hlsl");
      old_shader_file_names.emplace("Tonemap_0x70F2E90E_0xF0D113B3_0xB4511668_0x0855D3C9_0xF3B2850E_0x588F0A7D_0x71E80209_0x1AF00D20_0x2A9397C5_0x0A252228.ps_5_0.hlsl");
#endif

      // The grade/tonemap permutations share "Tonemap_0x########.ps_5_0.hlsl" (a full hash list in the file name would pass the 260 character path limit)
      redirected_shader_hashes["Tonemap"] = {"70F2E90E", "F0D113B3", "B4511668", "0855D3C9", "F3B2850E", "588F0A7D", "71E80209", "1AF00D20", "2A9397C5", "0A252228", "70170639", "E5BFCF53", "F29AB300"};

      game = new TheWalkingDeadDefinitiveSeries();
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
