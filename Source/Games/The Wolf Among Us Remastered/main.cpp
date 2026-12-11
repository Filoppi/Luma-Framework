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

   // DLSS: the resolved (non MSAA) scene, and the output copy DLSS writes to (the game's output is only a render target)
   ComPtr<ID3D11Texture2D> dlss_resolved_texture;
   ComPtr<ID3D11Texture2D> dlss_output_texture;
   // The next DLSS draw resets its history: first use, output size or SR type change, or a failed draw
   bool dlss_reset = true;
   unsigned int dlss_output_width = 0;
   unsigned int dlss_output_height = 0;
   SR::Type dlss_sr_type = SR::Type::None;
   // The render size DLSS last drew at (a change resets its history)
   unsigned int dlss_render_width = 0;
   unsigned int dlss_render_height = 0;

   // DLSS render scale: the motion vectors after the fix-up pass (output size), and the scene's linear depth (R32G32) and depth (R32G8X24) that the
   // 0x641C591E draw writes, remembered for the depth upscale (see "DrawDepthUpscale()")
   ComPtr<ID3D11Texture2D> mvs_fixed_texture;
   ComPtr<ID3D11RenderTargetView> mvs_fixed_rtv;
   ComPtr<ID3D11ShaderResourceView> mvs_fixed_srv;
   ComPtr<ID3D11Resource> scene_linear_depth_resource;
   ComPtr<ID3D11Resource> scene_depth_resource;
   // SRV-bindable copies of the above (made each upscale, recreated on a size change)
   ComPtr<ID3D11Texture2D> depth_upscale_linear_texture;
   ComPtr<ID3D11ShaderResourceView> depth_upscale_linear_srv;
   ComPtr<ID3D11Texture2D> depth_upscale_depth_texture;
   ComPtr<ID3D11ShaderResourceView> depth_upscale_depth_srv;
   // Views on the scene's real resources, cached on the resource they were made from
   ComPtr<ID3D11Resource> depth_upscale_rtv_source;
   ComPtr<ID3D11RenderTargetView> depth_upscale_rtv;
   ComPtr<ID3D11Resource> depth_upscale_dsv_source;
   ComPtr<ID3D11DepthStencilView> depth_upscale_dsv;
   ComPtr<ID3D11DepthStencilState> depth_upscale_dss;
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
// DLSS draws of this frame, and of the last finished frame (exposed to the MCP as a counter)
uint32_t g_dlss_draws_frame = 0;
uint32_t g_dlss_draws_last_frame = 0;
// DLSS render scale (the "Render Scale (%)" setting, 100 = off): while SR (DLSS/FSR/XeSS) draws, the scene renders in the top left g_render_width x g_render_height
// of the output size textures, which the upscaler takes to the output size. Set for the frame in "OnPresent()".
constexpr int min_render_scale_percent = 50;
constexpr int default_render_scale_percent = 100;
int g_render_scale_percent = default_render_scale_percent;
bool g_render_scale_active = false;
// True between the linear depth pass (0x641C591E) and the AA resolve: draws testing against the scene depth then (e.g. the glow mask 0xAC6F9501) are scene draws too
bool g_scene_depth_phase = false;
UINT g_render_width = 0;
UINT g_render_height = 0;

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
#if DEVELOPMENT
      // For the MCP "luma_dev_values" tool
      Mcp::RegisterToggles({{"DLSS MV Flip X", &g_dlss_mv_flip_x}, {"DLSS MV Flip Y", &g_dlss_mv_flip_y}});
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
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('0'); // What space are the colors in? Was the swapchain linear (sRGB texture format)? Did we change post processing to store in linear space? Vanilla post processing is gamma space (UNORM textures sampled raw, final pow exponent 1).
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0'); // Whether we do gamma correction and paper white scaling during post processing or we delay them until the final display composition pass
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('0'); // What SDR transfer curve was the game using? Most modern games used sRGB in SDR
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1'); // What SDR transfer curve to we want to emulate? This is relevant even if we work in linear space, as there can be a gamma mismatch on it
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('2'); // How does the UI draw in? 2: Tonemap_0x588F0A7D pre-scales the scene by GamePaperWhite/UIPaperWhite, the UI draws raw on top, Final_0x60C4D3EE scales everything by UIPaperWhite

      // Customize the cbuffers indexes here. They should be between 0 and 13 ("D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT - 1"),
      // set them to invalid values (e.g. -1) to not set them (they won't be uploaded to the GPU, and thus not usable in shaders). All their values need to be different if they are valid.
      // These will be automatically sent to the GPU for every shader pass the mod overrides.
      // Lets the render scale mip bias reach the game's (anisotropic) material samplers (see "OnPresent()"); shadow comparisons keep theirs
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
      default_luma_global_game_settings.HighlightsRolloffMode = cb_luma_global_settings.GameSettings.HighlightsRolloffMode = 0;
      default_luma_global_game_settings.BloomMatchVanilla = cb_luma_global_settings.GameSettings.BloomMatchVanilla = 0;
      default_luma_global_game_settings.SDRTonemap = cb_luma_global_settings.GameSettings.SDRTonemap = 0.f;
      default_luma_global_game_settings.Dithering = cb_luma_global_settings.GameSettings.Dithering = 1.f;
      default_luma_global_game_settings.RenderScaleX = cb_luma_global_settings.GameSettings.RenderScaleX = 1.f;
      default_luma_global_game_settings.RenderScaleY = cb_luma_global_settings.GameSettings.RenderScaleY = 1.f;
      default_luma_global_game_settings.RenderUVMaxX = cb_luma_global_settings.GameSettings.RenderUVMaxX = 1.f;
      default_luma_global_game_settings.RenderUVMaxY = cb_luma_global_settings.GameSettings.RenderUVMaxY = 1.f;

      // The display composition: Luma's (included unchanged) plus the HDR10 encoding ("Luma_TWAU_DisplayComposition.hlsl")
      // Its HDR10 variant (PQ, reading the mod's float scene) is swapped in once the swapchain is known to be HDR10 (see "OnDrawOrDispatch()"):
      // the shaders compile at boot, before the display (and so the swapchain format) is known.
      native_shaders_definitions.erase(CompileTimeStringHash("Display Composition"));
      native_shaders_definitions.emplace(CompileTimeStringHash("Display Composition"), ShaderDefinition{"Luma_TWAU_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"TWAU_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("TWAU Display Composition HDR10"), ShaderDefinition{"Luma_TWAU_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"TWAU_HDR10_OUTPUT", "1"}}});
      // DLSS render scale: the motion vectors fix-up and the depth upscale (see "TryDrawDLSS()")
      native_shaders_definitions.emplace(CompileTimeStringHash("TWAU MV Fixup"), ShaderDefinition{"Luma_TWAU_MVFixup", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {}});
      native_shaders_definitions.emplace(CompileTimeStringHash("TWAU Depth Upscale"), ShaderDefinition{"Luma_TWAU_DepthUpscale", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {}});
   }

   // A cached SRV-bindable copy of "source" (same size and format, recreated when those change), for the depth upscale. "srv_format" is the copy's SRV format.
   static bool EnsureSRVCopy(ID3D11Device* native_device, ID3D11Texture2D* source, DXGI_FORMAT srv_format, ComPtr<ID3D11Texture2D>& copy, ComPtr<ID3D11ShaderResourceView>& copy_srv)
   {
      D3D11_TEXTURE2D_DESC source_desc = {};
      source->GetDesc(&source_desc);
      if (copy && copy_srv)
      {
         D3D11_TEXTURE2D_DESC copy_desc = {};
         copy->GetDesc(&copy_desc);
         if (copy_desc.Width == source_desc.Width && copy_desc.Height == source_desc.Height && copy_desc.Format == source_desc.Format && copy_desc.MipLevels == source_desc.MipLevels && copy_desc.ArraySize == source_desc.ArraySize)
            return true;
      }
      copy_srv.reset();
      copy.reset();
      D3D11_TEXTURE2D_DESC desc = source_desc;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = 0;
      desc.CPUAccessFlags = 0;
      desc.Usage = D3D11_USAGE_DEFAULT;
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
      srv_desc.Format = srv_format;
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv_desc.Texture2D.MostDetailedMip = 0;
      srv_desc.Texture2D.MipLevels = 1;
      if (FAILED(native_device->CreateTexture2D(&desc, nullptr, copy.put())) || FAILED(native_device->CreateShaderResourceView(copy.get(), &srv_desc, copy_srv.put())))
      {
         copy_srv.reset();
         copy.reset();
         return false;
      }
      return true;
   }

   // DLSS render scale: the scene's linear depth and depth, upscaled from the render size to the output size. The render size's depth is copied to
   // SRV-bindable temp copies, then a full screen pass writes the output size depth (linear depth RTV0, scene depth DSV) with the depth comparison "always".
   // Only with the render scale active. Returns without drawing if the scene's depth wasn't remembered (see "OnDrawOrDispatchTWAU()").
   void DrawDepthUpscale(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, TemplateGameDeviceData& game_device_data, UINT width, UINT height)
   {
      ID3D11Resource* const linear_resource = game_device_data.scene_linear_depth_resource.get();
      ID3D11Resource* const depth_resource = game_device_data.scene_depth_resource.get();
      if (!linear_resource || !depth_resource)
         return;
      ComPtr<ID3D11Texture2D> linear_texture;
      ComPtr<ID3D11Texture2D> depth_texture;
      linear_resource->QueryInterface(IID_PPV_ARGS(linear_texture.put()));
      depth_resource->QueryInterface(IID_PPV_ARGS(depth_texture.put()));
      if (!linear_texture || !depth_texture)
         return;
      D3D11_TEXTURE2D_DESC linear_desc = {};
      D3D11_TEXTURE2D_DESC depth_desc = {};
      linear_texture->GetDesc(&linear_desc);
      depth_texture->GetDesc(&depth_desc);
      if (linear_desc.SampleDesc.Count != 1 || depth_desc.SampleDesc.Count != 1 || linear_desc.Width != width || linear_desc.Height != height || depth_desc.Width != width || depth_desc.Height != height)
         return;

      ID3D11VertexShader* const copy_vs = device_data.native_vertex_shaders[CompileTimeStringHash("Copy VS")].get();
      ID3D11PixelShader* const upscale_ps = device_data.native_pixel_shaders[CompileTimeStringHash("TWAU Depth Upscale")].get();
      if (!copy_vs || !upscale_ps)
         return;

      // The temp copies of the render size's depth (the scene's real depth is also a depth buffer, so it can't be read while drawn on)
      if (!EnsureSRVCopy(native_device, linear_texture.get(), DXGI_FORMAT_R32G32_FLOAT, game_device_data.depth_upscale_linear_texture, game_device_data.depth_upscale_linear_srv) ||
          !EnsureSRVCopy(native_device, depth_texture.get(), DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, game_device_data.depth_upscale_depth_texture, game_device_data.depth_upscale_depth_srv))
         return;
      native_device_context->CopyResource(game_device_data.depth_upscale_linear_texture.get(), linear_resource);
      native_device_context->CopyResource(game_device_data.depth_upscale_depth_texture.get(), depth_resource);

      // The scene's real resources' views (cached on the resources they were made from)
      if (!game_device_data.depth_upscale_rtv || game_device_data.depth_upscale_rtv_source.get() != linear_resource)
      {
         game_device_data.depth_upscale_rtv.reset();
         game_device_data.depth_upscale_rtv_source = game_device_data.scene_linear_depth_resource;
         if (FAILED(native_device->CreateRenderTargetView(linear_resource, nullptr, game_device_data.depth_upscale_rtv.put())))
         {
            game_device_data.depth_upscale_rtv.reset();
            return;
         }
      }
      if (!game_device_data.depth_upscale_dsv || game_device_data.depth_upscale_dsv_source.get() != depth_resource)
      {
         game_device_data.depth_upscale_dsv.reset();
         game_device_data.depth_upscale_dsv_source = game_device_data.scene_depth_resource;
         D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
         dsv_desc.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
         dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
         if (FAILED(native_device->CreateDepthStencilView(depth_resource, &dsv_desc, game_device_data.depth_upscale_dsv.put())))
         {
            game_device_data.depth_upscale_dsv.reset();
            return;
         }
      }
      if (!game_device_data.depth_upscale_dss)
      {
         D3D11_DEPTH_STENCIL_DESC dss_desc = {};
         dss_desc.DepthEnable = TRUE;
         dss_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
         dss_desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
         dss_desc.StencilEnable = FALSE;
         if (FAILED(native_device->CreateDepthStencilState(&dss_desc, game_device_data.depth_upscale_dss.put())))
         {
            game_device_data.depth_upscale_dss.reset();
            return;
         }
      }

      DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
      draw_state_stack.Cache(native_device_context, device_data.uav_max_count);
      SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);

      D3D11_VIEWPORT viewport = {};
      viewport.TopLeftX = 0.f;
      viewport.TopLeftY = 0.f;
      viewport.Width = float(width);
      viewport.Height = float(height);
      viewport.MinDepth = 0.f;
      viewport.MaxDepth = 1.f;
      native_device_context->RSSetViewports(1, &viewport);
      native_device_context->RSSetScissorRects(0, nullptr);
      native_device_context->RSSetState(nullptr);
      native_device_context->IASetInputLayout(nullptr);
      native_device_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      const FLOAT blend_factor[4] = {1.f, 1.f, 1.f, 1.f};
      native_device_context->OMSetBlendState(device_data.default_blend_state.get(), blend_factor, 0xFFFFFFFF);
      ID3D11ShaderResourceView* const srvs[2] = {game_device_data.depth_upscale_linear_srv.get(), game_device_data.depth_upscale_depth_srv.get()};
      native_device_context->PSSetShaderResources(0, 2, srvs);
      native_device_context->OMSetDepthStencilState(game_device_data.depth_upscale_dss.get(), 0);
      ID3D11RenderTargetView* const rtv = game_device_data.depth_upscale_rtv.get();
      native_device_context->OMSetRenderTargets(1, &rtv, game_device_data.depth_upscale_dsv.get());
      native_device_context->VSSetShader(copy_vs, nullptr, 0);
      native_device_context->PSSetShader(upscale_ps, nullptr, 0);
      native_device_context->Draw(4, 0);

      draw_state_stack.Restore(native_device_context, device_data.uav_max_count);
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

   // DLSS in place of the game's anti-aliasing resolve (0x32DF26B3): the MSAA scene (t0) is resolved, then DLSS takes it with the motion vectors (t1),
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

      // The scene's size: the render size while the render scale is active (see "OnPresent()"), else the output size
      const bool render_scale_active = g_render_scale_active;
      const UINT render_width = render_scale_active ? g_render_width : output_desc.Width;
      const UINT render_height = render_scale_active ? g_render_height : output_desc.Height;

      const bool reset = game_device_data.dlss_reset || game_device_data.dlss_output_width != output_desc.Width || game_device_data.dlss_output_height != output_desc.Height || game_device_data.dlss_sr_type != device_data.sr_type || game_device_data.dlss_render_width != render_width || game_device_data.dlss_render_height != render_height;

      SR::SettingsData settings_data;
      settings_data.output_width = output_desc.Width;
      settings_data.output_height = output_desc.Height;
      settings_data.render_width = render_width;
      settings_data.render_height = render_height;
      settings_data.hdr = true;
      settings_data.inverted_depth = false;
      settings_data.mvs_jittered = false;
      settings_data.auto_exposure = device_data.sr_type == SR::Type::DLSS; // FSR's auto exposure dimmed its output by ~13% (measured); the game has no exposure, so FSR uses exposure 1
      // MVs in UV space, so they are scaled to pixels (negative like Just Cause 3, unless the dev toggles flip them)
      settings_data.mvs_x_scale = g_dlss_mv_flip_x ? float(render_width) : -float(render_width);
      settings_data.mvs_y_scale = g_dlss_mv_flip_y ? float(render_height) : -float(render_height);
      settings_data.render_preset = dlss_render_preset;
      sr_implementation->UpdateSettings(sr_instance_data, native_device_context, settings_data);

      ID3D11Resource* const motion_vectors = mvs_resource.get();

      DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
      DrawStateStack<DrawStateStackType::Compute> compute_state_stack;
      draw_state_stack.Cache(native_device_context, device_data.uav_max_count);
      compute_state_stack.Cache(native_device_context, device_data.uav_max_count);

      native_device_context->ResolveSubresource(game_device_data.dlss_resolved_texture.get(), 0, scene_texture.get(), 0, DXGI_FORMAT_R16G16B16A16_FLOAT);

      // DLSS render scale: the motion vectors are fixed up to the render size (into a cached output size temp, see "TWAU MV Fixup")
      // FSR 4's DX12 path can't read the game's R16G16_SNORM motion vectors (ffxDispatch error 6), so it always gets the R16G16_FLOAT copy (at 100% the shader adds 0)
      ID3D11Resource* dlss_motion_vectors = motion_vectors;
      ID3D11VertexShader* const copy_vs = device_data.native_vertex_shaders[CompileTimeStringHash("Copy VS")].get();
      ID3D11PixelShader* const mvs_fixup_ps = device_data.native_pixel_shaders[CompileTimeStringHash("TWAU MV Fixup")].get();
      if ((render_scale_active || device_data.sr_type == SR::Type::FSR_4) && copy_vs && mvs_fixup_ps)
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
            DrawCustomPixelShader(native_device_context, device_data.default_depth_stencil_state.get(), device_data.default_blend_state.get(), nullptr, copy_vs, mvs_fixup_ps, srv_mvs.get(), game_device_data.mvs_fixed_rtv.get(), output_desc.Width, output_desc.Height, false, "TWAU MV Fixup");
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

      // The scene's depth at the output size, from the render size (only with the render scale; the game's depth isn't upscaled otherwise)
      if (render_scale_active)
         DrawDepthUpscale(native_device, native_device_context, cmd_list_data, device_data, game_device_data, output_desc.Width, output_desc.Height);

      game_device_data.dlss_reset = false;
      game_device_data.dlss_output_width = output_desc.Width;
      game_device_data.dlss_output_height = output_desc.Height;
      game_device_data.dlss_render_width = render_width;
      game_device_data.dlss_render_height = render_height;
      game_device_data.dlss_sr_type = device_data.sr_type;
      device_data.has_drawn_sr = true;
      g_dlss_draws_frame++;
      return true;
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

      // The linear depth pass: its RTV0 is the scene's linear depth and its DSV the scene's depth, remembered for the DLSS depth upscale (see "DrawDepthUpscale()")
      static uint32_t pixel_shader_hash_linear_depth = Shader::Hash_StrToNum("641C591E");
      static uint32_t pixel_shader_hashes_render_scale[] = { Shader::Hash_StrToNum("641C591E"), Shader::Hash_StrToNum("2AB852C9"), Shader::Hash_StrToNum("5ED4EA0B"), Shader::Hash_StrToNum("D3A79CD1") };
      const bool is_linear_depth_pass = original_draw_dispatch_func && original_shader_hashes.Contains(pixel_shader_hash_linear_depth, reshade::api::shader_stage::pixel);
      if (is_linear_depth_pass)
      {
         ComPtr<ID3D11RenderTargetView> rtv;
         ComPtr<ID3D11DepthStencilView> dsv;
         native_device_context->OMGetRenderTargets(1, rtv.put(), dsv.put());
         game_device_data.scene_linear_depth_resource.reset();
         game_device_data.scene_depth_resource.reset();
         if (rtv)
            rtv->GetResource(game_device_data.scene_linear_depth_resource.put());
         if (dsv)
            dsv->GetResource(game_device_data.scene_depth_resource.put());
         g_scene_depth_phase = true;
      }

      // DLSS jitter (the scene draws, the ones with the MSAA depth of the output size, are shifted by this frame's sub-pixel jitter, see "OnPresent()")
      // and DLSS render scale (the scene draws and the passes below render in the top left render size, see "OnPresent()")
      const bool jitter_active = g_dlss_jitter_x != 0.f || g_dlss_jitter_y != 0.f;
      const bool render_scale_active = g_render_scale_active;
      if (original_draw_dispatch_func && (jitter_active || render_scale_active))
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
         bool apply_render_scale = false;
         if (render_scale_active)
         {
            apply_render_scale = scene_draw;
            for (const uint32_t hash : pixel_shader_hashes_render_scale)
            {
               if (apply_render_scale)
                  break;
               apply_render_scale = original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel);
            }
         }
         if (apply_jitter || apply_render_scale)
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
                  if (apply_render_scale)
                  {
                     modified_viewports[i].TopLeftX = 0.f;
                     modified_viewports[i].TopLeftY = 0.f;
                     modified_viewports[i].Width = float(g_render_width);
                     modified_viewports[i].Height = float(g_render_height);
                  }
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
      static uint32_t pixel_shader_hash_aa_resolve = Shader::Hash_StrToNum("32DF26B3");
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

      game_device_data.has_drawn_tonemap = false;

      // DLSS: this frame's sub-pixel jitter for the scene draws of the next frame (picked once per frame, only if DLSS drew this frame)
      g_dlss_jitter_x = 0.f;
      g_dlss_jitter_y = 0.f;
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
      // DLSS render scale (for the next frame's draws, like the jitter): the scene renders in the top left render size, upscaled by DLSS/FSR/XeSS
      const float output_width = device_data.output_resolution.x;
      const float output_height = device_data.output_resolution.y;
      const bool render_scale_active = sr_drawn && (sr_type == SR::Type::DLSS || sr_type == SR::Type::FSR || sr_type == SR::Type::FSR_4 || sr_type == SR::Type::XeSS) && g_render_scale_percent < 100 && output_width >= 1.f && output_height >= 1.f;
      UINT render_width = output_width >= 1.f ? UINT(output_width + 0.5f) : 1u;
      UINT render_height = output_height >= 1.f ? UINT(output_height + 0.5f) : 1u;
      if (render_scale_active)
      {
         const float scale = float(g_render_scale_percent) / 100.f;
         render_width = (std::max)(1u, UINT(std::round(output_width * scale)));
         render_height = (std::max)(1u, UINT(std::round(output_height * scale)));
      }
      g_render_scale_active = render_scale_active;
      g_render_width = render_width;
      g_render_height = render_height;
      device_data.render_resolution.x = float(render_width);
      device_data.render_resolution.y = float(render_height);

      const float render_scale_x = render_scale_active ? float(render_width) / output_width : 1.f;
      const float render_scale_y = render_scale_active ? float(render_height) / output_height : 1.f;
      const float render_uv_max_x = render_scale_active ? (float(render_width) - 0.5f) / output_width : 1.f;
      const float render_uv_max_y = render_scale_active ? (float(render_height) - 0.5f) / output_height : 1.f;
      auto& game_settings = cb_luma_global_settings.GameSettings;
      if (game_settings.RenderScaleX != render_scale_x || game_settings.RenderScaleY != render_scale_y || game_settings.RenderUVMaxX != render_uv_max_x || game_settings.RenderUVMaxY != render_uv_max_y)
      {
         game_settings.RenderScaleX = render_scale_x;
         game_settings.RenderScaleY = render_scale_y;
         game_settings.RenderUVMaxX = render_uv_max_x;
         game_settings.RenderUVMaxY = render_uv_max_y;
         device_data.cb_luma_global_settings_dirty = true;
      }

      // Mip bias for the lower render resolution, picked up by the samplers as the game binds them (like Mass Effect Andromeda)
      const float mip_lod_bias = render_scale_active ? SR::GetMipLODBias(sr_type, float(render_height), output_height) : 0.f;
      if (device_data.texture_mip_lod_bias_offset != mip_lod_bias)
      {
         const std::unique_lock lock(s_mutex_samplers);
         device_data.texture_mip_lod_bias_offset = mip_lod_bias;
      }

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
      reshade::get_config_value(runtime, NAME, "HighlightsRolloffMode", cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
      if (cb_luma_global_settings.GameSettings.HighlightsRolloffMode > 1) cb_luma_global_settings.GameSettings.HighlightsRolloffMode = 1;
      reshade::get_config_value(runtime, NAME, "BloomMatchVanilla", cb_luma_global_settings.GameSettings.BloomMatchVanilla);
      reshade::get_config_value(runtime, NAME, "SDRTonemap", cb_luma_global_settings.GameSettings.SDRTonemap);
      reshade::get_config_value(runtime, NAME, "Dithering", cb_luma_global_settings.GameSettings.Dithering);
      reshade::get_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
      reshade::get_config_value(runtime, NAME, "RenderScale", g_render_scale_percent);
      g_render_scale_percent = std::clamp(g_render_scale_percent, min_render_scale_percent, default_render_scale_percent);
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
      if (ImGui::SliderFloat("Rolloff Strength##HighlightsRolloffStrength", &cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, 0.6f, 4.f, "%.2f"))
      {
         reshade::set_config_value(runtime, NAME, "HighlightsRolloffStrength", cb_luma_global_settings.GameSettings.HighlightsRolloffStrength);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("How gently highlights above your display's peak brightness are compressed. Lower keeps more contrast near the peak but can overshoot it below about 0.65. Higher compresses them earlier.",
         "C-infinity rolloff of highlights above the display peak. Default 1. Lower keeps more contrast near the peak but can overshoot it below about 0.65, higher compresses earlier.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, default_luma_global_game_settings.HighlightsRolloffStrength, "HighlightsRolloffStrength", runtime))
         device_data.cb_luma_global_settings_dirty = true;

      const char* highlights_rolloff_mode_items[] = { "Max Channel (keeps hue)", "Per Channel (vanilla-like)" };
      int highlights_rolloff_mode = static_cast<int>(cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
      if (ImGui::Combo("Rolloff Mode##HighlightsRolloffMode", &highlights_rolloff_mode, highlights_rolloff_mode_items, IM_ARRAYSIZE(highlights_rolloff_mode_items)))
      {
         cb_luma_global_settings.GameSettings.HighlightsRolloffMode = static_cast<uint32_t>(highlights_rolloff_mode);
         reshade::set_config_value(runtime, NAME, "HighlightsRolloffMode", cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("Max Channel keeps the hue and saturation of bright colors. Per Channel desaturates very bright colors toward white, like film.",
         "Max Channel rolls off the largest RGB channel, keeping hue and saturation. Per Channel rolls off each channel on its own, desaturating very bright colors toward white like film.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.HighlightsRolloffMode, default_luma_global_game_settings.HighlightsRolloffMode, "HighlightsRolloffMode", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();

      // SDR: only applies when Windows HDR is off
      begin_section("SDR", !hdr, "Off: only applies in SDR (Windows HDR off).");
      bool sdr_tonemap = cb_luma_global_settings.GameSettings.SDRTonemap > 0.f;
      if (ImGui::Checkbox("SDR Tonemap##SDRTonemap", &sdr_tonemap))
      {
         cb_luma_global_settings.GameSettings.SDRTonemap = sdr_tonemap ? 1.f : 0.f;
         reshade::set_config_value(runtime, NAME, "SDRTonemap", cb_luma_global_settings.GameSettings.SDRTonemap);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("Fades bright lights gently into white instead of cutting them off flat, keeping some of their detail. Off shows them clipped like the original game.",
         "A per channel C-infinity rolloff to SDR white (identity up to 0.8, white lands at ~0.93) on the scene, before the UI, instead of the original's hard clip at 1. As in the System Shock 2 and Thief Luma mods.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.SDRTonemap, default_luma_global_game_settings.SDRTonemap, "SDRTonemap", runtime))
         device_data.cb_luma_global_settings_dirty = true;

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
      ImGui::EndDisabled();

      // Bloom
      ImGui::SeparatorText("Bloom");
      // SDR always matches the vanilla bloom range, so this only applies in HDR
      if (!hdr)
         ImGui::TextDisabled("%s", "Off: SDR always uses the original bloom range.");
      ImGui::BeginDisabled(!hdr);
      bool bloom_match_vanilla = cb_luma_global_settings.GameSettings.BloomMatchVanilla != 0;
      if (ImGui::Checkbox("Match Vanilla Intensity##BloomMatchVanilla", &bloom_match_vanilla))
      {
         cb_luma_global_settings.GameSettings.BloomMatchVanilla = bloom_match_vanilla ? 1u : 0u;
         reshade::set_config_value(runtime, NAME, "BloomMatchVanilla", cb_luma_global_settings.GameSettings.BloomMatchVanilla);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("Limits bloom to what the original 8-bit game produced. Off lets bright HDR highlights bloom more.",
         "Limits the bloom source to the range the original 8 bit game produced. Off feeds unclamped HDR highlights into bloom.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.BloomMatchVanilla, default_luma_global_game_settings.BloomMatchVanilla, "BloomMatchVanilla", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();

      // Upscaling & Sharpening
      ImGui::SeparatorText("Upscaling & Sharpening");
      // Render scale only applies with DLSS/FSR/XeSS: the scene renders at this percentage of the output size, the upscaler takes it to the output size
      const bool sr_available = device_data.sr_type == SR::Type::DLSS || device_data.sr_type == SR::Type::FSR || device_data.sr_type == SR::Type::FSR_4 || device_data.sr_type == SR::Type::XeSS;
      if (!sr_available)
         ImGui::TextDisabled("%s", "Off: select DLSS, FSR or XeSS in Super Resolution (above).");
      ImGui::BeginDisabled(!sr_available);
      if (ImGui::SliderInt("Render Scale (%)", &g_render_scale_percent, min_render_scale_percent, default_render_scale_percent, "%d%%", ImGuiSliderFlags_AlwaysClamp))
         reshade::set_config_value(runtime, NAME, "RenderScale", g_render_scale_percent);
      tooltip("Renders the 3D scene at this percentage of your resolution, then DLSS, FSR or XeSS upscales it. Post-processing, bloom and UI stay at full resolution. 100% is native (DLAA / native AA), 67% is about Quality, 50% is about Performance.",
         "Renders the scene at this percentage of the output size before DLSS/FSR/XeSS upscaling. Post-processing, bloom and UI stay at full resolution. 100% is native (DLAA / native AA), 67% about Quality, 50% about Performance. Below 100% adds a negative texture mip bias.");
      DrawResetButton(g_render_scale_percent, default_render_scale_percent, "RenderScale", runtime);
      ImGui::EndDisabled();

      if (ImGui::SliderFloat("Sharpening (RCAS)", &g_rcas_sharpness, 0.f, 1.f, "%.2f"))
         reshade::set_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
      tooltip("AMD FidelityFX RCAS sharpening after anti-aliasing and upscaling. 0 is off.",
         "AMD FidelityFX RCAS, applied after the anti-aliasing / upscaling. 0 = off.");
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
      ImGui::TextUnformatted("Luma For The Wolf Among Us Remastered Made By Ostad");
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
      ImGui::Text("The Wolf Among Us Remastered Luma mod");
      ImGui::Text("Upscaling: NVIDIA DLSS and AMD FidelityFX Super Resolution 3.");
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
