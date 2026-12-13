///////////////////////////////////////////////////////////////////////
// Of course, before any of this, create a new project for your game!
// - Copy "Templates\VisualStudio\Luma-Template.zip" into "%USERPROFILE%\Documents\Visual Studio [current version]\Templates\ProjectTemplates" (and restart Visual Studio).
// - Right click "Games" in the solution explorer, Add -> New Project... -> Template (Luma Template Project for new games)
// - Make sure the location is "Source\Games"!
///////////////////////////////////////////////////////////////////////

// Specify a define with the name of the game here (GAME_*).
// This is optional but can be used to hardcode custom (per game) behaviours in the core library,
// or other reasons. We can't automate it through the project define system (based on the project name) because
// we need these defines to be upper case and space free.
#define GAME_THE_WALKING_DEAD_DEFINITIVE_SERIES 1

//// Define all the global "core" defines before including its files: ////

// Enable support for Geometry Shaders (GS), rather rare.
#define GEOMETRY_SHADER_SUPPORT 0

// Enable to stop "You can now attach the debugger" popup.
#define DISABLE_AUTO_DEBUGGER 0

// DLSS/FSR/XeSS are toggled via the "Luma Properties" page in the project properties (UseLumaNGX/UseLumaFSR/UseLumaXeSS/UseLumaFSR4).

// Instead of "manually" including the "core" library, we simply include its main code file (which is a header).
// The library in itself is standalone, as in, it compiles fine and could directly be used as a template addon etc if built as dll but,
// there's a major limitation in how libraries dependencies work by nature, and that is that you can only make
// one version of them for all other projects to use. For performance and tidiness reasons, we are interested in
// having global defines that can be turned on and off per game, as opposed to runtime (static) parameters.
// Hence why we specify the global defines before including the core Luma file (where near all of the generic Luma implementation is).
// If we wanted to use a library, we'd also need to add a core "main" definition in a cpp file, to link it properly.
// All externs that are currently defined in core would also need to be manually defined in each game's implementation (e.g. see "RESHADE_EXTERNS" above).
// The only disadvantage of not actually including the core as a library, is that we'll have to add the same include/library dependencies in our
// game project (e.g. add ReShade, DLSS, etc), and manually add all cpp files too.
//
// To compile in different modes (e.g. "DEVELOPMENT", "TEST" etc see "global_defines.h").
// Gives "OnDrawOrDispatch()" the original draw in all builds (by default only DEVELOPMENT ones get it): the HDR10 output redirects the game's swapchain draws through it
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1
// XeSS (outside of Intel GPUs) can go through a DX11->DX12 interop device, which Core has to ignore
#define CHECK_GRAPHICS_API_COMPATIBILITY 1
// AMD RCAS sharpening
#define ENABLE_RCAS 1

#include "..\..\Core\core.hpp"
#include <mutex>
#include <unordered_map>

struct TemplateGameDeviceData final : public GameDeviceData
{
   // Guards the lazily created textures (never held across draws)
   std::mutex resources_mutex;

   // HDR10 output: the game's draws on the swapchain go to this float texture instead (a 10 bit UNORM swapchain would clip the scene at SDR white),
   // which the display composition reads (see "OnDrawOrDispatch()")
   ComPtr<ID3D11Texture2D> hdr10_scene_texture;
   ComPtr<ID3D11RenderTargetView> hdr10_scene_rtv;
   ComPtr<ID3D11ShaderResourceView> hdr10_scene_srv;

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

   // The motion vectors after the FSR 4 copy fix-up pass (output size), and the scene's depth that the 0xE73685B0 draw writes (for the scene depth draws)
   ComPtr<ID3D11Texture2D> mvs_fixed_texture;
   ComPtr<ID3D11RenderTargetView> mvs_fixed_rtv;
   ComPtr<ID3D11ShaderResourceView> mvs_fixed_srv;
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
      bool sets_blend_factor = false; // The patched state reads the blend factor (alpha), which is then set to one
   };
   std::unordered_map<ID3D11BlendState*, UIBlendState> ui_blend_states;
};

// HDR10 output: the float scene, read by the display composition (its HLSL hardcodes t64, see "Luma_TWD_DisplayComposition.hlsl").
// A slot the game and the core's composition don't use, so the binding from the frame's last swapchain draw lasts until "Present()".
constexpr UINT hdr10_scene_slot = 64;
// HDR output is always HDR10 (PQ BT.2020, 10 bit). The swapchain gets it when a display is in HDR at device creation ("OnInitDevice()"): with Windows
// HDR off, a PQ swapchain would show a washed out picture, so SDR keeps a 16 bit float (scRGB) one, which Windows shows as SDR.
bool g_output_hdr10_active = false; // What the swapchain was created with

// RCAS sharpening strength applied after the game's anti-aliasing (0 = off), see "OnDrawOrDispatchTWD()"
float g_rcas_sharpness = 0.f;
constexpr float default_rcas_sharpness = 0.f;

// Settings menu: show technical tooltips instead of the short ones
bool g_enthusiast_tooltips = false;
constexpr uint32_t tonemap_type_hash = char_ptr_crc32("TONEMAP_TYPE");

// DLSS (Super Resolution "DLSS" in Luma's settings) replaces the game's anti-aliasing resolve, see "TryDrawDLSS()".
// The scene draws are shifted by this frame's sub-pixel jitter (in pixels, picked once per frame in "OnPresent()", only if DLSS drew last frame).
float g_dlss_jitter_x = 0.f;
float g_dlss_jitter_y = 0.f;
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
// True between the linear depth pass (0xE73685B0) and the AA resolve: draws testing against the scene depth then (e.g. the glow mask 0xAC6F9501) are scene draws too
bool g_scene_depth_phase = false;

#if LUMA_HAS_RECIPE_PROVIDERS
// Safety net for the depth-of-field tonemap permutations without a HLSL replacement (see the recipe for details)
static constexpr const char* kTonemapClipHDRRecipe = "PS/TWD_TonemapClipHDR.recipe.yml";
static constexpr const char* kSurfaceCapHDRRecipe = "PS/TWD_SurfaceCapHDR.recipe.yml";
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

class TemplateGame final : public Game // Go view "Source/Core/includes/game.h" for all the overridable virtual functions
{
   // Optional helper to hide ugly casts
   static TemplateGameDeviceData& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<TemplateGameDeviceData*>(device_data.game);
   }

public:
   // You can define any data to initialize once here
   void OnInit(bool async) override
   {
#if LUMA_HAS_RECIPE_PROVIDERS
      Patch::RegisterRecipe({
         .identity = kTonemapClipHDRRecipe,
         .display_name = "Tonemap clip removal (HDR, unknown variants)",
         .description = "Removes the white clip of the depth of field tonemaps that have no HLSL replacement (HDR only).",
         .default_enabled = true,
         .visibility = Patch::RecipeVisibility::Always,
      });
      Patch::RegisterRecipe({
         .identity = kSurfaceCapHDRRecipe,
         .display_name = "Surface brightness cap raise (HDR)",
         .description = "Raises the brightness cap of the game's material surfaces (HDR only).",
         .default_enabled = true,
         .visibility = Patch::RecipeVisibility::Always,
      });
#endif
#if DEVELOPMENT
      // For the MCP "luma_dev_values" tool
      Mcp::RegisterToggles({{"DLSS MV Flip X", &g_dlss_mv_flip_x}, {"DLSS MV Flip Y", &g_dlss_mv_flip_y}, {"DLSS MVs Jittered", &g_dlss_mvs_jittered}, {"DLSS MV Jitter Removal", &g_dlss_mv_jitter_removal},{"DLSS Hardware Depth", &g_dlss_hardware_depth}});
      Mcp::RegisterCounters({{"dlss.draws", &g_dlss_draws_last_frame}});
#endif

      // You can add shader defines that will end up in the advanced settings for users to modify here.
      // These will be defined in the shaders, so they can be used to do static branches in them.
      // Ideally they should also be defined in the game's Settings.hlsl file.
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", /*default value*/ '1', true, false, /*tooltip*/ "0 - Vanilla SDR\n1 - Luma HDR (Vanilla+)", /*max value*/ 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      assert(shader_defines_data.size() < MAX_SHADER_DEFINES); // Make sure there's room for at least one extra custom define to add for development (this isn't really relevant outside of development)

      // Define these according to the game's original technical details and the mod's implementation (see their declarations for more).
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('1'); // Linear: the game lights in linear and the vanilla swapchain is written through an sRGB view (hardware encode), so the post chain values are linear.
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0'); // Whether we do gamma correction and paper white scaling during post processing or we delay them until the final display composition pass
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('0'); // What SDR transfer curve was the game using? Most modern games used sRGB in SDR
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1'); // What SDR transfer curve to we want to emulate? This is relevant even if we work in linear space, as there can be a gamma mismatch on it
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('3'); // Separate: the mod draws the UI into Luma's UI texture (see OnDrawOrDispatch), for an independent UI paper white

      // Customize the cbuffers indexes here. They should be between 0 and 13 ("D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT - 1"),
      // set them to invalid values (e.g. -1) to not set them (they won't be uploaded to the GPU, and thus not usable in shaders). All their values need to be different if they are valid.
      // These will be automatically sent to the GPU for every shader pass the mod overrides.
      // Lets the upscaler's texture mip bias reach the game's (anisotropic) material samplers (see "OnPresent()"); shadow comparisons keep theirs
      enable_samplers_upgrade = true;
      upgrade_comparison_samplers = false;
      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12; // Needed for debugging textures and having custom per pass data (including handling the final pass properly).
      luma_ui_cbuffer_index = -1; // Optional, see "UI_DRAW_TYPE" (this is for type 1)

      // Init the game settings here, you could also load them from ini in "LoadConfigs()".
      // These can be defined in a header shared between shaders and c++, and are sent to the GPU every time they change.
      //
      // It should be in "Shaders/Game/Includes/GameCBuffers.hlsl".
      //
      // To include it, the easiest way is adding as Forced Include within the Project Properties.
      // C/C++ -> All Options -> Forced Include File --> "../../../Shaders/$(ProjectName)/Includes/GameCBuffers.hlsl;" (w/o quotation marks)
      //
      // Otherwise, manually add it to the project files and include that at the top (before anything else, as the game cb settings struct needs to be defined),
      // or make a copy of it in c++ (making sure it's mirrored to hlsl), and define "LUMA_GAME_CB_STRUCTS" to avoid it being re-defined.
      //
      // Set "device_data.cb_luma_global_settings_dirty" to true if you changed values and need a re-upload to the GPU before OnPresent() (i.e. during OnDrawOrDispatch()).
      default_luma_global_game_settings.HighlightsRolloffStrength = cb_luma_global_settings.GameSettings.HighlightsRolloffStrength = 1.f;
      default_luma_global_game_settings.VanillaHueRestore = cb_luma_global_settings.GameSettings.VanillaHueRestore = 1.f;
      default_luma_global_game_settings.BloomMatchVanilla = cb_luma_global_settings.GameSettings.BloomMatchVanilla = 1;
      default_luma_global_game_settings.Dithering = cb_luma_global_settings.GameSettings.Dithering = 1.f;
      default_luma_global_game_settings.SDRTonemap = cb_luma_global_settings.GameSettings.SDRTonemap = 0.f;

      // The display composition: Luma's (included unchanged) plus the HDR10 encoding ("Luma_TWD_DisplayComposition.hlsl")
      // Its HDR10 variant (PQ, reading the mod's float scene) is swapped in once the swapchain is known to be HDR10 (see "OnDrawOrDispatch()"):
      // the shaders compile at boot, before the display (and so the swapchain format) is known.
      native_shaders_definitions.erase(CompileTimeStringHash("Display Composition"));
      native_shaders_definitions.emplace(CompileTimeStringHash("Display Composition"), ShaderDefinition{"Luma_TWD_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"TWD_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("TWD Display Composition HDR10"), ShaderDefinition{"Luma_TWD_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"TWD_HDR10_OUTPUT", "1"}}});
      // FSR 4 motion vectors copy (see "TryDrawDLSS()")
      native_shaders_definitions.emplace(CompileTimeStringHash("TWD MV Fixup"), ShaderDefinition{"Luma_TWD_MVFixup", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {}});
   }

   // This needs to be overridden with your own "GameDeviceData" sub-class (destruction is automatically handled)
   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new TemplateGameDeviceData;
   }

   // Before the game creates its swapchain: pick its format (the first device decides, the swapchain can't change format later)
   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
#if LUMA_HAS_RECIPE_PROVIDERS
      // DisplayMode is at byte 32 of the settings (cb13[2].x), the recipe reads it from that element
      constexpr size_t display_mode_offset = offsetof(CB::LumaGlobalSettings, DisplayMode);
      static_assert(display_mode_offset % sizeof(float4) == 0); // Recipe selects the x component.
      dxp::PatchOptions options;
      options.SetEnv("display_mode_element", uint32_t(display_mode_offset / sizeof(float4)));
      Patch::SetOptions(device_data, CompileTimeStringHash(kTonemapClipHDRRecipe), std::move(options));
      dxp::PatchOptions surface_options;
      surface_options.SetEnv("display_mode_element", uint32_t(display_mode_offset / sizeof(float4)));
      Patch::SetOptions(device_data, CompileTimeStringHash(kSurfaceCapHDRRecipe), std::move(surface_options));
#endif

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
      static const uint32_t ui_phase_start_pixel_shader_hashes[] = {0x70F2E90E, 0xF0D113B3, 0xB4511668, 0x0855D3C9, 0xF3B2850E, 0x588F0A7D, 0x71E80209, 0x1AF00D20, 0x2A9397C5, 0xF51A688D, 0x0A252228, 0x50D40DD5};
      if (original_shader_hashes.Contains(0xD502A098, reshade::api::shader_stage::pixel))
      {
         game_device_data.mask_composite_drawn = true;
      }
      // A Luma replaced draw that isn't one of the other replaced passes (bloom, final) is a tonemap patched by the DXP recipe "TWD_TonemapClipHDR" (an unlisted variant).
      // Keep this exclusion list in sync with the mod's non tonemap shader replacements.
      // The DXP recipes also patch material and UI shaders, so only a patched draw right after the mask composite (the tonemap slot) counts; patched material/UI draws don't.
      const bool is_patched_tonemap = is_custom_pass && game_device_data.mask_composite_drawn && !game_device_data.ui_phase && !original_shader_hashes.Contains(0x0B62302E, reshade::api::shader_stage::pixel) && !original_shader_hashes.Contains(0x377DA97D, reshade::api::shader_stage::pixel) && !original_shader_hashes.Contains(0x60C4D3EE, reshade::api::shader_stage::pixel);
      for (const uint32_t hash : ui_phase_start_pixel_shader_hashes)
      {
         if (is_patched_tonemap || original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel))
         {
            game_device_data.ui_scene_resource.reset();
            ComPtr<ID3D11RenderTargetView> rtv;
            native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
            if (rtv)
               rtv->GetResource(game_device_data.ui_scene_resource.put());
            game_device_data.ui_phase = true;
            return false; // The grade itself isn't redirected
         }
      }

      // The final pass (copies the scene to the swapchain) isn't UI
      if (!game_device_data.ui_phase || !original_draw_dispatch_func || !device_data.ui_texture_rtv || GetShaderDefineCompiledNumericalValue(UI_DRAW_TYPE_HASH) < 3 || original_shader_hashes.Contains(0x60C4D3EE, reshade::api::shader_stage::pixel))
         return false;

      // The targets, released on every exit
      struct RenderTargetsState
      {
         ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
         ID3D11DepthStencilView* dsv = nullptr;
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
      } targets;
      native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets.rtvs, &targets.dsv);
      if (!targets.rtvs[0])
         return false;

      // UI draws target the scene (the grade's target, or the float HDR10 scene) or the swapchain
      ComPtr<ID3D11Resource> target_resource;
      targets.rtvs[0]->GetResource(target_resource.put());
      if (!target_resource)
         return false;
      bool is_ui_target = target_resource.get() == game_device_data.ui_scene_resource.get();
      if (!is_ui_target && game_device_data.hdr10_scene_texture)
         is_ui_target = target_resource.get() == static_cast<ID3D11Resource*>(game_device_data.hdr10_scene_texture.get());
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

         D3D11_RENDER_TARGET_BLEND_DESC& rt = desc.RenderTarget[0];
         TemplateGameDeviceData::UIBlendState entry;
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
         else
         {
            // Opaque UI: the alpha is written as one (from the blend factor, which is set to one for these draws)
            rt.BlendEnable = TRUE;
            rt.SrcBlend = D3D11_BLEND_ONE;
            rt.DestBlend = D3D11_BLEND_ZERO;
            rt.BlendOp = D3D11_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
            rt.DestBlendAlpha = D3D11_BLEND_ZERO;
            rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            rt.RenderTargetWriteMask = static_cast<UINT8>(rt.RenderTargetWriteMask | D3D11_COLOR_WRITE_ENABLE_ALPHA);
            entry.sets_blend_factor = true;
         }
         if (FAILED(native_device->CreateBlendState(&desc, entry.patched.put())))
            return false;
         blend_it = game_device_data.ui_blend_states.emplace(blend_state.get(), std::move(entry)).first;
      }
      const TemplateGameDeviceData::UIBlendState& ui_blend = blend_it->second;
      const FLOAT ui_blend_factor[4] = {1.f, 1.f, 1.f, 1.f};

      // Redirect RT0 to the UI texture (the other targets and the depth are kept as the game set them)
      ID3D11RenderTargetView* ui_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
      std::copy(std::begin(targets.rtvs), std::end(targets.rtvs), ui_rtvs);
      ui_rtvs[0] = device_data.ui_texture_rtv.get();
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, ui_rtvs, targets.dsv);
      native_device_context->OMSetBlendState(ui_blend.patched.get(), ui_blend.sets_blend_factor ? ui_blend_factor : blend_factor, sample_mask);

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

      if (!g_output_hdr10_active || !original_draw_dispatch_func || (stages & reshade::api::shader_stage::all_graphics) == 0)
         return OnDrawOrDispatchTWD(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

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
         result = OnDrawOrDispatchTWD(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);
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

         result = OnDrawOrDispatchTWD(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);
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
         native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
         ID3D11ShaderResourceView* const scene_srv = GetGameDeviceData(device_data).hdr10_scene_srv.get();
         native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &scene_srv);

         // The display composition's HDR10 variant (compiled at boot like the default one, re-applied after shader reloads)
         auto& native_pixel_shaders = device_data.native_pixel_shaders;
         const std::unique_lock lock(s_mutex_shader_objects);
         const auto hdr10_composition = native_pixel_shaders.find(CompileTimeStringHash("TWD Display Composition HDR10"));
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

   // DLSS in place of the game's anti-aliasing resolve (0x1019BA56): the MSAA scene (t0) is resolved, then DLSS takes it with the motion vectors (t1),
   // the linear depth (t2) and this frame's jitter, and writes the output (RTV0). Render size = output size. Returns false, with the game's resolve left
   // to run, if SR isn't on, isn't ready, or didn't draw.
   bool TryDrawDLSS(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, TemplateGameDeviceData& game_device_data)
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
      auto fail = [&game_device_data]() { game_device_data.dlss_reset = true; return false; };

      // The resolved scene, same size as the output
      if (game_device_data.dlss_resolved_texture)
      {
         D3D11_TEXTURE2D_DESC resolved_desc = {};
         game_device_data.dlss_resolved_texture->GetDesc(&resolved_desc);
         if (resolved_desc.Width != output_desc.Width || resolved_desc.Height != output_desc.Height)
            game_device_data.dlss_resolved_texture.reset();
      }
      if (!game_device_data.dlss_resolved_texture)
      {
         D3D11_TEXTURE2D_DESC resolved_desc = {};
         resolved_desc.Width = output_desc.Width;
         resolved_desc.Height = output_desc.Height;
         resolved_desc.MipLevels = 1;
         resolved_desc.ArraySize = 1;
         resolved_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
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

      ID3D11Resource* const motion_vectors = mvs_resource.get();

      DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
      DrawStateStack<DrawStateStackType::Compute> compute_state_stack;
      draw_state_stack.Cache(native_device_context, device_data.uav_max_count);
      compute_state_stack.Cache(native_device_context, device_data.uav_max_count);

      native_device_context->ResolveSubresource(game_device_data.dlss_resolved_texture.get(), 0, scene_texture.get(), 0, DXGI_FORMAT_R16G16B16A16_FLOAT);

      // FSR 4's DX12 path can't read the game's R16G16_SNORM motion vectors (ffxDispatch error 6), so it always gets the R16G16_FLOAT copy (the shader adds 0)
      ID3D11Resource* dlss_motion_vectors = motion_vectors;
      ID3D11VertexShader* const copy_vs = device_data.native_vertex_shaders[CompileTimeStringHash("Copy VS")].get();
      ID3D11PixelShader* const mvs_fixup_ps = device_data.native_pixel_shaders[CompileTimeStringHash("TWD MV Fixup")].get();
      if ((g_dlss_mv_jitter_removal || device_data.sr_type == SR::Type::FSR_4) && copy_vs && mvs_fixup_ps)
      {
         D3D11_TEXTURE2D_DESC mvs_desc = {};
         if (game_device_data.mvs_fixed_texture)
            game_device_data.mvs_fixed_texture->GetDesc(&mvs_desc);
         if (!game_device_data.mvs_fixed_texture || !game_device_data.mvs_fixed_rtv || !game_device_data.mvs_fixed_srv || mvs_desc.Width != output_desc.Width || mvs_desc.Height != output_desc.Height)
         {
            game_device_data.mvs_fixed_srv.reset();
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
            if (FAILED(native_device->CreateTexture2D(&fixed_desc, nullptr, game_device_data.mvs_fixed_texture.put())) || FAILED(native_device->CreateRenderTargetView(game_device_data.mvs_fixed_texture.get(), nullptr, game_device_data.mvs_fixed_rtv.put())) || FAILED(native_device->CreateShaderResourceView(game_device_data.mvs_fixed_texture.get(), nullptr, game_device_data.mvs_fixed_srv.put())))
            {
               // Falls back to the raw motion vectors below
               game_device_data.mvs_fixed_srv.reset();
               game_device_data.mvs_fixed_rtv.reset();
               game_device_data.mvs_fixed_texture.reset();
            }
         }
         if (game_device_data.mvs_fixed_rtv)
         {
            // Inside the state cache, so the game's state is restored after
            SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);
            DrawCustomPixelShader(native_device_context, device_data.default_depth_stencil_state.get(), device_data.default_blend_state.get(), nullptr, copy_vs, mvs_fixup_ps, srv_mvs.get(), game_device_data.mvs_fixed_rtv.get(), output_desc.Width, output_desc.Height, false, "TWD MV Fixup");
            dlss_motion_vectors = game_device_data.mvs_fixed_texture.get();
         }
      }

      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.source_color = game_device_data.dlss_resolved_texture.get();
      draw_data.output_color = game_device_data.dlss_output_texture.get();
      draw_data.motion_vectors = dlss_motion_vectors;
      draw_data.depth_buffer = depth_resource.get();
      draw_data.pre_exposure = 0.f;
      draw_data.jitter_x = g_dlss_jitter_x;
      draw_data.jitter_y = g_dlss_jitter_y;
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
            native_device->CreateTexture2D(&exposure_desc, &exposure_data, &device_data.sr_exposure);
         }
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
      g_dlss_draws_frame++;
      return true;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatchTWD(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func)
   {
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
         g_scene_depth_phase = true;
      }

      // DLSS jitter (the scene draws, the ones with the MSAA depth of the output size, are shifted by this frame's sub-pixel jitter, see "OnPresent()")
      const bool jitter_active = g_dlss_jitter_x != 0.f || g_dlss_jitter_y != 0.f;
      if (original_draw_dispatch_func && jitter_active)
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
         const bool scene_depth_draw = g_scene_depth_phase && !is_linear_depth_pass && dsv_resource && dsv_resource.get() == game_device_data.scene_depth_resource.get();
         const bool scene_draw = scene_msaa_draw || scene_depth_draw;
         const bool apply_jitter = jitter_active && scene_draw;
         if (apply_jitter)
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
                  if (apply_jitter)
                  {
                     modified_viewports[i].TopLeftX += g_dlss_jitter_x;
                     modified_viewports[i].TopLeftY += g_dlss_jitter_y;
                  }
               }
               native_device_context->RSSetViewports(viewport_count, modified_viewports);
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
         g_scene_depth_phase = false;
      if (is_aa_resolve)
         device_data.taa_detected = true; // The overlay's SR tick: the game's AA resolve that DLSS replaces runs
      const bool dlss_drawn = is_aa_resolve && TryDrawDLSS(native_device, native_device_context, cmd_list_data, device_data, game_device_data);
      DrawOrDispatchOverrideType result = dlss_drawn ? DrawOrDispatchOverrideType::Replaced : DrawOrDispatchOverrideType::None;
      if (g_rcas_sharpness > 0.f && is_aa_resolve && PrepareRCAS(native_device, device_data))
      {
         ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
         ID3D11DepthStencilView* dsv = nullptr;
         native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);

         ComPtr<ID3D11Texture2D> scene_texture;
         if (rtvs[0])
         {
            ComPtr<ID3D11Resource> scene_resource;
            rtvs[0]->GetResource(scene_resource.put());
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
               DrawRCAS(native_device_context, device_data, game_device_data.rcas_source_srv.get(), rtvs[0], g_rcas_sharpness);
            }
            // Back to the game's render targets (DrawRCAS restores its own state)
            native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
         }

         for (ID3D11RenderTargetView* rtv : rtvs)
         {
            if (rtv)
               rtv->Release();
         }
         if (dsv)
            dsv->Release();
      }

      return result; // Don't cancel the original draw call unless it was replaced above
   }
   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      g_scene_depth_phase = false;
      game_device_data.ui_phase = false;
      game_device_data.mask_composite_drawn = false;
      game_device_data.ui_scene_resource.reset();

      // DLSS: this frame's sub-pixel jitter for the scene draws of the next frame (picked once per frame, only if DLSS drew this frame)
      g_dlss_jitter_x = 0.f;
      g_dlss_jitter_y = 0.f;
      cb_luma_global_settings.GameSettings.SRJitterX = 0.f;
      cb_luma_global_settings.GameSettings.SRJitterY = 0.f;
      const SR::Type sr_type = device_data.sr_type;
      const bool sr_drawn = device_data.has_drawn_sr && sr_type != SR::Type::None && !device_data.sr_suppressed;
      if (sr_drawn)
      {
         const auto sr_implementation_it = sr_implementations.find(sr_type);
         auto* sr_instance_data = device_data.GetSRInstanceData();
         if (sr_implementation_it != sr_implementations.end() && sr_implementation_it->second && sr_instance_data)
         {
            const unsigned int phase = cb_luma_global_settings.FrameIndex % unsigned int((std::max)(sr_implementation_it->second->GetJitterPhases(sr_instance_data), 1));
            g_dlss_jitter_x = SR::HaltonSequence(phase, 2);
            g_dlss_jitter_y = SR::HaltonSequence(phase, 3);
         }
      }
      cb_luma_global_settings.GameSettings.SRJitterX = g_dlss_jitter_x;
      cb_luma_global_settings.GameSettings.SRJitterY = g_dlss_jitter_y;
      device_data.render_resolution.x = device_data.output_resolution.x;
      device_data.render_resolution.y = device_data.output_resolution.y;

      // Lets the shaders know SR engaged this frame (like Just Cause 3)
      cb_luma_global_settings.SRType = sr_drawn ? static_cast<uint32_t>(sr_type) + 1 : 0;
      device_data.cb_luma_global_settings_dirty = true;

      g_dlss_draws_last_frame = g_dlss_draws_frame;
      g_dlss_draws_frame = 0;
      device_data.has_drawn_sr = false;

      // HDR10 output: the float scene starts the next frame black, as the swapchain would have been cleared (see "OnDrawOrDispatch()")
      if (game_device_data.hdr10_scene_rtv)
      {
         ComPtr<ID3D11DeviceContext> native_device_context;
         native_device->GetImmediateContext(native_device_context.put());
         const FLOAT black[4] = {0.f, 0.f, 0.f, 0.f};
         native_device_context->ClearRenderTargetView(game_device_data.hdr10_scene_rtv.get(), black);
      }
      device_data.has_drawn_main_post_processing = true;
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      // ReShade.ini is ready here, so load its values.
      reshade::get_config_value(runtime, NAME, "HighlightsRolloffStrength", cb_luma_global_settings.GameSettings.HighlightsRolloffStrength);
      reshade::get_config_value(runtime, NAME, "VanillaHueRestore", cb_luma_global_settings.GameSettings.VanillaHueRestore);
      reshade::get_config_value(runtime, NAME, "BloomMatchVanilla", cb_luma_global_settings.GameSettings.BloomMatchVanilla);
      reshade::get_config_value(runtime, NAME, "Dithering", cb_luma_global_settings.GameSettings.Dithering);
      reshade::get_config_value(runtime, NAME, "SDRTonemap", cb_luma_global_settings.GameSettings.SDRTonemap);
      reshade::get_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
      reshade::get_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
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
      if (ImGui::SliderFloat("Highlight Rolloff##HighlightsRolloffStrength", &cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, 0.6f, 4.f, "%.2f"))
      {
         reshade::set_config_value(runtime, NAME, "HighlightsRolloffStrength", cb_luma_global_settings.GameSettings.HighlightsRolloffStrength);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("How gently the brightest highlights are eased into your display's peak brightness. Higher is softer and starts earlier, lower keeps more punch near the peak. Default 1.",
         "Per channel C-infinity rolloff in the final HDR10 encode, anchored at 80% of the display peak (relative to paper white). Below about 0.65 it can overshoot the peak. Default 1.");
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

      // SDR Output: HDR output is already dithered
      begin_section("SDR Output", !hdr, "Off: HDR output is already dithered.");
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
      // Remember to credit Luma developers, the game mod creators, and all third party code that is used (plus, optionally, testers too)
      ImGui::Text("The Walking Dead Definitive Series Luma mod");
      ImGui::Text("Mod made by Ostad.");
      ImGui::Text("Upscaling: NVIDIA DLSS, AMD FidelityFX Super Resolution 3 and 4, and Intel XeSS.");
      ImGui::Text("Sharpening: AMD FidelityFX RCAS.");
      ImGui::Text("Built on the Luma framework by Pumbo (github.com/Filoppi/Luma-Framework).");
   }
};

// This is where everything starts from, the very first call to the dll.
BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      // Setup the globals (e.g. name etc). It's good to do this stuff before registering the ReShade addon, to make sure the names are up to date.
      const char* project_name = PROJECT_NAME;
      const char* cleared_project_name = (project_name[0] == '_') ? (project_name + 1) : project_name; // Remove the potential "_" at the beginning. This can include spaces!

      uint32_t mod_version = 1; // Increase this to reset the game settings and shader binaries after making large changes to your mod
      Globals::SetGlobals(cleared_project_name, "The Walking Dead Definitive Series Luma mod", "" /*E.g. Nexus link*/, mod_version);

      // The following can be toggled in the dev settings (it generally only fully applies after changing the game's resolution).
      // Default these to "false" for the mod to not do "anything" that might cause issues with the game by default.
      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
      force_vanilla_swapchain_linear = true; // The game writes the swapchain through an sRGB view: vanilla output was sRGB encoded by the hardware.
      use_os_reference_white_level = false; // Explicit Scene and UI Paper White sliders (the OS reference white mode only shows one), as the UI is separated
      // UI separation: the UI draws are redirected by the mod itself (see "TryDrawUIOnUITexture()"), so "shader_hashes_UI" stays empty, which keeps Core from redirecting anything.
      enable_ui_separation = true;
      ui_separation_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      ui_separation_use_ui_hashes_only = true;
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

            //reshade::api::format::r16g16b16a16_unorm,

            reshade::api::format::r11g11b10_float,
      };
      // Set this to the size and type of the main color grading LUT you might want to upgrade (optional)
      texture_format_upgrades_lut_size = 32;
      texture_format_upgrades_lut_dimensions = LUTDimensions::_2D;
		// In case the textures failed to upgrade, tweak the filtering conditions to be more lenient (e.g. aspect ratio checks etc).
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;

      // Update samplers to override the mip bias
      enable_samplers_upgrade = false;

#if DEVELOPMENT // If you want to track any shader names over time, you can hardcode them here by hash (they can be a useful reference in the pipeline)
      forced_shader_names.emplace(std::stoul("FD2925B4", nullptr, 16), "Tracked Shader Name");
#endif

#if !DEVELOPMENT // Put shaders that a previous version of the mod used but has ever since been deleted here, so that users updating the mod from an older version won't accidentally load them
      old_shader_file_names.emplace("Bloom_0xDC9373A8.ps_5_0.hlsl");
#endif

      // Create your game sub-class instance (it will be automatically destroyed on exit).
      // You do not need to do this if you have no custom data to store.
      game = new TemplateGame();
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
