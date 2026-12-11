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
#define GAME_THE_WOLF_AMONG_US_REMASTERED 1

//// Define all the global "core" defines before including its files: ////

// Enable support for Geometry Shaders (GS), rather rare.
#define GEOMETRY_SHADER_SUPPORT 0

// Enable to stop "You can now attach the debugger" popup.
#define DISABLE_AUTO_DEBUGGER 0

// DLSS/FSR are toggled via the "Luma Properties" page in the project properties (UseLumaNGX/UseLumaFSR).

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
// Luma bloom (see "DrawBloom()", which needs "Luma_Bloom_impl.hlsl" in the mod's shaders folder) and AMD RCAS sharpening
#define ENABLE_BLOOM 1
#define ENABLE_RCAS 1

#include "..\..\Core\core.hpp"
#include <mutex>

struct TemplateGameDeviceData final : public GameDeviceData
{
   // Guards the lazily created textures (never held across draws)
   std::mutex resources_mutex;

   bool has_drawn_tonemap = false;

   // HDR10 output: the game's draws on the swapchain go to this float texture instead (a 10 bit UNORM swapchain would clip the scene at SDR white),
   // which the display composition reads (see "OnDrawOrDispatch()")
   ComPtr<ID3D11Texture2D> hdr10_scene_texture;
   ComPtr<ID3D11RenderTargetView> hdr10_scene_rtv;
   ComPtr<ID3D11ShaderResourceView> hdr10_scene_srv;

   // RCAS's SRV-bindable copy of the scene (the AA output), recreated on a size or format change
   ComPtr<ID3D11Texture2D> rcas_source_texture;
   ComPtr<ID3D11ShaderResourceView> rcas_source_srv;
};

// HDR10 output: the float scene, read by the display composition (its HLSL hardcodes t64, see "Luma_TWAU_DisplayComposition.hlsl").
// A slot the game and the core's composition don't use, so the binding from the frame's last swapchain draw lasts until "Present()".
constexpr UINT hdr10_scene_slot = 64;
// HDR output is always HDR10 (PQ BT.2020, 10 bit). The swapchain gets it when a display is in HDR at device creation ("OnInitDevice()"): with Windows
// HDR off, a PQ swapchain would show a washed out picture, so SDR keeps a 16 bit float (scRGB) one, which Windows shows as SDR.
bool g_output_hdr10_active = false; // What the swapchain was created with

// RCAS sharpening strength applied after the game's anti-aliasing (0 = off), see "OnDrawOrDispatchTWAU()"
float g_rcas_sharpness = 0.f;
constexpr float default_rcas_sharpness = 0.f;
// Luma bloom's mip chain (see "DrawBloom()")
constexpr int g_bloom_nmips = 4;
constexpr float g_bloom_sigmas[g_bloom_nmips] = { 2.f, 2.f, 2.f, 2.f };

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
      // You can add shader defines that will end up in the advanced settings for users to modify here.
      // These will be defined in the shaders, so they can be used to do static branches in them.
      // Ideally they should also be defined in the game's Settings.hlsl file.
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", /*default value*/ '1', true, false, /*tooltip*/ "0 - Vanilla SDR\n1 - Luma HDR (Vanilla+)", /*max value*/ 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      assert(shader_defines_data.size() < MAX_SHADER_DEFINES); // Make sure there's room for at least one extra custom define to add for development (this isn't really relevant outside of development)

      // Define these according to the game's original technical details and the mod's implementation (see their declarations for more).
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('0'); // What space are the colors in? Was the swapchain linear (sRGB texture format)? Did we change post processing to store in linear space? Vanilla post processing is gamma space (UNORM textures sampled raw, final pow exponent 1).
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0'); // Whether we do gamma correction and paper white scaling during post processing or we delay them until the final display composition pass
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('0'); // What SDR transfer curve was the game using? Most modern games used sRGB in SDR
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1'); // What SDR transfer curve to we want to emulate? This is relevant even if we work in linear space, as there can be a gamma mismatch on it
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('2'); // How does the UI draw in? 2: Tonemap_0x588F0A7D pre-scales the scene by GamePaperWhite/UIPaperWhite, the UI draws raw on top, Final_0x60C4D3EE scales everything by UIPaperWhite

      // Customize the cbuffers indexes here. They should be between 0 and 13 ("D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT - 1"),
      // set them to invalid values (e.g. -1) to not set them (they won't be uploaded to the GPU, and thus not usable in shaders). All their values need to be different if they are valid.
      // These will be automatically sent to the GPU for every shader pass the mod overrides.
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
      default_luma_global_game_settings.HighlightsRolloffStrength = cb_luma_global_settings.GameSettings.HighlightsRolloffStrength = 1.5f;
      default_luma_global_game_settings.HighlightsRolloffMode = cb_luma_global_settings.GameSettings.HighlightsRolloffMode = 0;
      default_luma_global_game_settings.BloomType = cb_luma_global_settings.GameSettings.BloomType = 0;
      default_luma_global_game_settings.BloomMatchVanilla = cb_luma_global_settings.GameSettings.BloomMatchVanilla = 1;
      default_luma_global_game_settings.LumaBloomIntensity = cb_luma_global_settings.GameSettings.LumaBloomIntensity = 1.f;

      // The display composition: Luma's (included unchanged) plus the HDR10 encoding ("Luma_TWAU_DisplayComposition.hlsl")
      // Its HDR10 variant (PQ, reading the mod's float scene) is swapped in once the swapchain is known to be HDR10 (see "OnDrawOrDispatch()"):
      // the shaders compile at boot, before the display (and so the swapchain format) is known.
      native_shaders_definitions.erase(CompileTimeStringHash("Display Composition"));
      native_shaders_definitions.emplace(CompileTimeStringHash("Display Composition"), ShaderDefinition{"Luma_TWAU_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"TWAU_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("TWAU Display Composition HDR10"), ShaderDefinition{"Luma_TWAU_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"TWAU_HDR10_OUTPUT", "1"}}});
   }

   // This needs to be overridden with your own "GameDeviceData" sub-class (destruction is automatically handled)
   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new TemplateGameDeviceData;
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

   // HDR10 output: the swapchain is 10 bit UNORM, which clips at 1 (SDR white), while the game composes its scene on it before the display composition
   // (which encodes the output) runs. Its draws on the swapchain go to a float texture of the same size instead, which the display composition reads
   // (bound at "hdr10_scene_slot"). The UI isn't affected by this. The float scene is cleared after every present.
   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      if (!g_output_hdr10_active || !original_draw_dispatch_func || (stages & reshade::api::shader_stage::all_graphics) == 0)
         return OnDrawOrDispatchTWAU(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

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
         result = OnDrawOrDispatchTWAU(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);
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

         result = OnDrawOrDispatchTWAU(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);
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
         const auto hdr10_composition = native_pixel_shaders.find(CompileTimeStringHash("TWAU Display Composition HDR10"));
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

   DrawOrDispatchOverrideType OnDrawOrDispatchTWAU(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func)
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      // Random pixel shader hash as an example
      static uint32_t pixel_shader_hash_tonemap = Shader::Hash_StrToNum("8B2321A2");

      // Here you can track and customize shader passes by hash, you can do whatever you want in it
      if (!game_device_data.has_drawn_tonemap && original_shader_hashes.Contains(pixel_shader_hash_tonemap, reshade::api::shader_stage::pixel))
      {
         game_device_data.has_drawn_tonemap = true;

         device_data.has_drawn_main_post_processing = true;
      }

      // Luma bloom: the game's bloom pass is drawn here with the Luma bloom of its scene (see "DrawBloom()"), bound at t8 only for that draw
      static uint32_t pixel_shader_hash_bloom = Shader::Hash_StrToNum("377DA97D");
      if (cb_luma_global_settings.GameSettings.BloomType == 1 && original_draw_dispatch_func && original_shader_hashes.Contains(pixel_shader_hash_bloom, reshade::api::shader_stage::pixel))
      {
         ComPtr<ID3D11ShaderResourceView> srv_scene;
         native_device_context->PSGetShaderResources(0, 1, srv_scene.put());
         if (srv_scene)
         {
            ComPtr<ID3D11ShaderResourceView> srv_bloom;
            DrawBloom(native_device, native_device_context, device_data, srv_scene.get(), g_bloom_nmips, g_bloom_sigmas, srv_bloom.put());

            ID3D11ShaderResourceView* const bloom_srv = srv_bloom.get();
            native_device_context->PSSetShaderResources(8, 1, &bloom_srv);
            (*original_draw_dispatch_func)();
            ID3D11ShaderResourceView* const null_srv = nullptr;
            native_device_context->PSSetShaderResources(8, 1, &null_srv);
            return DrawOrDispatchOverrideType::Replaced;
         }
      }

      // RCAS after the game's AA resolve, which writes RTV0 (the scene) and RTV1 (history). Only RTV0 gets sharpened, from a copy of it.
      static uint32_t pixel_shader_hash_aa_resolve = Shader::Hash_StrToNum("32DF26B3");
      DrawOrDispatchOverrideType result = DrawOrDispatchOverrideType::None;
      if (g_rcas_sharpness > 0.f && original_draw_dispatch_func && original_shader_hashes.Contains(pixel_shader_hash_aa_resolve, reshade::api::shader_stage::pixel) && PrepareRCAS(native_device, device_data))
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
            (*original_draw_dispatch_func)();
            result = DrawOrDispatchOverrideType::Replaced;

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

      game_device_data.has_drawn_tonemap = false;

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
      reshade::get_config_value(runtime, NAME, "HighlightsRolloffMode", cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
      if (cb_luma_global_settings.GameSettings.HighlightsRolloffMode > 1) cb_luma_global_settings.GameSettings.HighlightsRolloffMode = 1;
      reshade::get_config_value(runtime, NAME, "BloomType", cb_luma_global_settings.GameSettings.BloomType);
      if (cb_luma_global_settings.GameSettings.BloomType > 1) cb_luma_global_settings.GameSettings.BloomType = 1;
      reshade::get_config_value(runtime, NAME, "BloomMatchVanilla", cb_luma_global_settings.GameSettings.BloomMatchVanilla);
      reshade::get_config_value(runtime, NAME, "LumaBloomIntensity", cb_luma_global_settings.GameSettings.LumaBloomIntensity);
      reshade::get_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      
      // Draw whatever ImGui to let users modify settings.
      if (ImGui::SliderFloat("Highlights Rolloff Strength", &cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, 1.f, 4.f, "%.2f"))
         reshade::set_config_value(runtime, NAME, "HighlightsRolloffStrength", cb_luma_global_settings.GameSettings.HighlightsRolloffStrength);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("How strongly highlights above SDR white are compressed toward your peak brightness. Higher = softer, earlier rolloff.");
      DrawResetButton(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, default_luma_global_game_settings.HighlightsRolloffStrength, "HighlightsRolloffStrength", runtime);

      const char* highlights_rolloff_mode_items[] = { "Max Channel (keeps hue)", "Per Channel (vanilla-like)" };
      int highlights_rolloff_mode = static_cast<int>(cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
      if (ImGui::Combo("Highlights Rolloff Mode", &highlights_rolloff_mode, highlights_rolloff_mode_items, IM_ARRAYSIZE(highlights_rolloff_mode_items)))
      {
         cb_luma_global_settings.GameSettings.HighlightsRolloffMode = static_cast<uint32_t>(highlights_rolloff_mode);
         reshade::set_config_value(runtime, NAME, "HighlightsRolloffMode", cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("Max Channel keeps colors' hue and saturation. Per Channel lets very bright colors shift toward yellow/white like the original game's clipping.");
      DrawResetButton(cb_luma_global_settings.GameSettings.HighlightsRolloffMode, default_luma_global_game_settings.HighlightsRolloffMode, "HighlightsRolloffMode", runtime);

      const char* bloom_type_items[] = { "Game", "Luma" };
      int bloom_type = static_cast<int>(cb_luma_global_settings.GameSettings.BloomType);
      if (ImGui::Combo("Bloom", &bloom_type, bloom_type_items, IM_ARRAYSIZE(bloom_type_items)))
      {
         cb_luma_global_settings.GameSettings.BloomType = static_cast<uint32_t>(bloom_type);
         reshade::set_config_value(runtime, NAME, "BloomType", cb_luma_global_settings.GameSettings.BloomType);
      }
      DrawResetButton(cb_luma_global_settings.GameSettings.BloomType, default_luma_global_game_settings.BloomType, "BloomType", runtime);

      bool bloom_match_vanilla = cb_luma_global_settings.GameSettings.BloomMatchVanilla != 0;
      if (ImGui::Checkbox("Bloom: Match Vanilla Intensity", &bloom_match_vanilla))
      {
         cb_luma_global_settings.GameSettings.BloomMatchVanilla = bloom_match_vanilla ? 1u : 0u;
         reshade::set_config_value(runtime, NAME, "BloomMatchVanilla", cb_luma_global_settings.GameSettings.BloomMatchVanilla);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("Limits bloom to what the original 8-bit game produced. Off lets bright HDR highlights bloom more.");
      DrawResetButton(cb_luma_global_settings.GameSettings.BloomMatchVanilla, default_luma_global_game_settings.BloomMatchVanilla, "BloomMatchVanilla", runtime);

      if (cb_luma_global_settings.GameSettings.BloomType == 1)
      {
         if (ImGui::SliderFloat("Luma Bloom Intensity", &cb_luma_global_settings.GameSettings.LumaBloomIntensity, 0.f, 2.f, "%.2f"))
            reshade::set_config_value(runtime, NAME, "LumaBloomIntensity", cb_luma_global_settings.GameSettings.LumaBloomIntensity);
         DrawResetButton(cb_luma_global_settings.GameSettings.LumaBloomIntensity, default_luma_global_game_settings.LumaBloomIntensity, "LumaBloomIntensity", runtime);
      }

      if (ImGui::SliderFloat("Sharpening (RCAS)", &g_rcas_sharpness, 0.f, 1.f, "%.2f"))
         reshade::set_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("AMD RCAS sharpening after the game's anti-aliasing. 0 = off.");
      DrawResetButton(g_rcas_sharpness, default_rcas_sharpness, "RCASSharpness", runtime);
   }

   void PrintImGuiAbout() override
   {
      // Remember to credit Luma developers, the game mod creators, and all third party code that is used (plus, optionally, testers too)
      ImGui::Text("The Wolf Among Us Remastered Luma mod - about and credits section", "");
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
      Globals::SetGlobals(cleared_project_name, "The Wolf Among Us Remastered Luma mod", "" /*E.g. Nexus link*/, mod_version);

      // The following can be toggled in the dev settings (it generally only fully applies after changing the game's resolution).
      // Default these to "false" for the mod to not do "anything" that might cause issues with the game by default.
      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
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

      // Update samples to override the bias, based on the rendering resolution etc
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
