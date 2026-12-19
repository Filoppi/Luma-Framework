#define GAME_STRIDER 1

#include "..\..\Core\core.hpp"

namespace
{
   std::vector<System::BytePattern> ParsePattern(std::string_view text)
   {
      std::vector<System::BytePattern> pattern;
      for (size_t i = 0; i < text.size(); i += 3)
      {
         pattern.push_back(text[i] == '?' ? System::ANY : System::BytePattern(unsigned(std::stoul(std::string(text.substr(i, 2)), nullptr, 16))));
      }
      return pattern;
   }

   // The game (StriderX64_r.exe, packed on disk, so this has to run on the unpacked image in memory) forces a 16:9 rendering resolution:
   // its resolution change function sets the render width to the output width and the render height to "width * 9 / 16",
   // and then fits that 16:9 image into the output with black bars (pillarboxed on wider outputs, letterboxed on taller ones).
   // We make the render height match the output height instead, so the game renders at the native aspect ratio.
   // The camera projection aspect ratio is derived from the render resolution, so it follows automatically (Hor+). The UI would stretch to fullscreen, "OnDrawOrDispatch()" keeps it 16:9.
   // Note: in ReShade the addon is loaded when the game creates its device, after the game's code was unpacked, but after the game already picked its (16:9) rendering resolution, see "UnlockAspectRatio()".
   void UnlockAspectRatio()
   {
      // mov r8,[rip+?] / xor ecx,ecx / mov [output_width],edi / mov [output_height],ebx / mov [render_width],edi / mov [?],sil /
      // lea eax,[rdi+rdi*8] / mov [?],ecx / shr eax,4 / mov [render_height],eax
      const std::vector<std::byte*> matches = System::ScanModuleForPattern(ParsePattern("4C 8B 05 ?? ?? ?? ?? 33 C9 89 3D ?? ?? ?? ?? 89 1D ?? ?? ?? ?? 89 3D ?? ?? ?? ?? 40 88 35 ?? ?? ?? ?? 8D 04 FF 89 0D ?? ?? ?? ?? C1 E8 04 89 05"));
      if (matches.size() != 1)
      {
         reshade::log::message(reshade::log::level::warning, ("Strider Luma: the aspect ratio unlock pattern matched " + std::to_string(matches.size()) + " times, the game will stay 16:9").c_str());
         return;
      }
      constexpr uint8_t render_height_from_output_height[] = {0x8B, 0xC3, 0x90}; // "lea eax,[rdi+rdi*8]" -> "mov eax,ebx" (the output height) + nop
      constexpr uint8_t nop3[] = {0x0F, 0x1F, 0x00}; // "shr eax,4" -> nop
      System::PatchMemory(matches[0] + 0x22, render_height_from_output_height, sizeof(render_height_from_output_height));
      System::PatchMemory(matches[0] + 0x2B, nop3, sizeof(nop3));

      // The game already ran the resolution change function once on boot, before the addon was loaded, so the render height is already stored as 16:9.
      // The startup window code doesn't apply any 16:9 logic (it sets the render resolution to the output one), and the render targets seemingly get created later, from these values,
      // so fix up the stored render height to what the patched function would have set. The resolution globals are found through the rip relative displacements of the matched instructions.
      const auto resolve_rip_target = [](std::byte* displacement_address, size_t instruction_end_offset) -> uint32_t*
      {
         int32_t displacement;
         std::memcpy(&displacement, displacement_address, sizeof(displacement));
         return reinterpret_cast<uint32_t*>(displacement_address + instruction_end_offset + displacement);
      };
      uint32_t* output_height = resolve_rip_target(matches[0] + 0x11, 4); // "mov [output_height],ebx"
      uint32_t* render_width = resolve_rip_target(matches[0] + 0x17, 4); // "mov [render_width],edi"
      uint32_t* render_height = resolve_rip_target(matches[0] + 0x30, 4); // "mov [render_height],eax"
      const uint32_t vanilla_render_height = (*render_width * 9) >> 4;
      const bool fixed_render_height = *output_height != 0 && *render_height == vanilla_render_height && *render_height != *output_height;
      reshade::log::message(reshade::log::level::info, ("Strider Luma: unlocked the aspect ratio (resolution on load: render " + std::to_string(*render_width) + "x" + std::to_string(*render_height) + ", output height " + std::to_string(*output_height) + (fixed_render_height ? ", fixed the render height" : "") + ")").c_str());
      if (fixed_render_height)
      {
         *render_height = *output_height;
      }
   }

   // The game caps itself to 60 FPS: its settings init sets an integer FPS limit of 60, and the frame limiter sleeps until "1000 / limit - 0.01" milliseconds have passed since the last frame.
   // The main delta time is measured with QPC, so gameplay should scale with the frame rate, though some sub systems step at a fixed 1/60 rate (they shouldn't speed up, but might look 60Hz).
   // We raise the limit to 1000 (a limit of 0 would divide by zero), which makes the limiter wait less than a millisecond (VSync still applies).
   // Disabled: beyond 60 FPS the whole game runs sped up, so (most of) the game logic seemingly advances by a fixed 1/60 per frame instead of the measured delta time.
   void UncapFrameRate()
   {
      // mov rax,[rip+settings] / mov [rip+?],sil / mov dword ptr [rax+0xFC],60 (the FPS limit) / mov rax,[rip+settings] / mov dword ptr [rax+0xF8],1/60 (left as it is)
      const std::vector<std::byte*> matches = System::ScanModuleForPattern(ParsePattern("48 8B 05 ?? ?? ?? ?? 40 88 35 ?? ?? ?? ?? C7 80 FC 00 00 00 3C 00 00 00 48 8B 05 ?? ?? ?? ?? C7 80 F8 00 00 00 89 88 88 3C"));
      if (matches.size() != 1)
      {
         reshade::log::message(reshade::log::level::warning, ("Strider Luma: the frame rate uncap pattern matched " + std::to_string(matches.size()) + " times, the game will stay capped to 60 FPS").c_str());
         return;
      }
      constexpr int32_t fps_limit = 1000;
      System::PatchMemory(matches[0] + 0x14, &fps_limit, sizeof(fps_limit));

      // The settings might have already been initialized before the addon was loaded, so also patch the stored limit
      int32_t displacement;
      std::memcpy(&displacement, matches[0] + 0x3, sizeof(displacement));
      std::byte* const settings = *reinterpret_cast<std::byte**>(matches[0] + 0x7 + displacement);
      const bool patched_settings = settings != nullptr && *reinterpret_cast<int32_t*>(settings + 0xFC) == 60;
      if (patched_settings)
      {
         *reinterpret_cast<int32_t*>(settings + 0xFC) = fps_limit;
      }
      reshade::log::message(reshade::log::level::info, (std::string("Strider Luma: uncapped the frame rate") + (patched_settings ? " (patched the already initialized limit)" : "")).c_str());
   }

   ShaderHashesList shader_hashes_Tonemap; // The last scene pass before the UI
   ShaderHashesList shader_hashes_FXAA; // Fullscreen post process after tonemapping (before the UI)
   ShaderHashesList shader_hashes_ScreenOverlay; // Fullscreen scanlines/tint overlay on the scene, drawn after FXAA and before the UI
   ShaderHashesList shader_hashes_Copy; // Generic copy. When the game rendered at 16:9, it also drew the final image (with UI) to the swapchain with black bars
   ShaderHashesList shader_hashes_BlackBars;

   bool drew_tonemap = false; // Only one DX11 context/thread in the game
   bool drew_pause_black_bars = false;

   // User settings:

   // Cutscenes have horizontal black bars, especially weird in ultrawide
   bool remove_cutscenes_black_bars = true;
   // Prevents the game being rendered on the sides of the pause menu, looking weird.
   // It also helps make sure the swapchain texture won't have garbage on the sides give nothing draws on it.
   bool add_pause_black_bars = true;

   // Returns the 16:9 rect centered within the given fullscreen viewport (the original UI aspect ratio)
   D3D11_VIEWPORT Get16By9Viewport(const D3D11_VIEWPORT& fullscreen_viewport)
   {
      constexpr float target_aspect_ratio = 16.f / 9.f;
      D3D11_VIEWPORT viewport = fullscreen_viewport;
      const float aspect_ratio = fullscreen_viewport.Width / fullscreen_viewport.Height;
      if (aspect_ratio > target_aspect_ratio) // Wider (e.g. 21:9, 32:9), pillarbox
      {
         viewport.Width = fullscreen_viewport.Height * target_aspect_ratio;
         viewport.TopLeftX += (fullscreen_viewport.Width - viewport.Width) * 0.5f;
      }
      else // Taller (e.g. 16:10, 4:3), letterbox
      {
         viewport.Height = fullscreen_viewport.Width / target_aspect_ratio;
         viewport.TopLeftY += (fullscreen_viewport.Height - viewport.Height) * 0.5f;
      }
      return viewport;
   }
} // namespace

class Strider final : public Game
{
public:
   void OnInit(bool async) override
   {
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('1'); // Game was all linear, rendering is R16G16B16A16_FLOAT and post processing + UI is R8G8B8A8_UNORM_SRGB or B8G8R8A8_UNORM_SRGB.
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('0'); // Game seemengly looks better (less crush, less unnaturally dark shadow) in sRGB than 2.2. See "ENABLE_BLACKS_CRUSH_FIX" too.
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('2');
      GetShaderDefineData(TEST_SDR_HDR_SPLIT_VIEW_MODE_NATIVE_IMPL_HASH).SetDefaultValue('1');

      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"ENABLE_LUMA", '1', true, false, "Allows disabling the mod's improvements to the game's look", 1},
         {"ENABLE_COLOR_GRADING", '1', true, false, "Allows disabling the color grading LUT (some other color filters might still get applied)", 1},
#if DEVELOPMENT || TEST // Doesn't really look better, it forms weird hues on highlights, though in a way it's more conservative of SDR
         {"ENABLE_LUT_EXTRAPOLATION", '0', true, false, "Extrapolates the color grading LUT beyond its range, instead of remapping it from SDR to HDR", 1},
#endif
         {"ENABLE_VIGNETTE", '1', true, false, "Allows disabling the vignette", 1},
         {"ENABLE_SCANLINES", '1', true, false, "Allows disabling the screen scanlines overlay", 1},
         {"ENABLE_BLACKS_CRUSH_FIX", '1', true, false, "Fixes the crushes blacks at the default brightness setting", 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);

      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12;

      shader_hashes_Tonemap.pixel_shaders.emplace(Shader::Hash_StrToNum("2ED09EA8"));
      shader_hashes_Tonemap.pixel_shaders.emplace(Shader::Hash_StrToNum("5ED15C55"));
      shader_hashes_Tonemap.pixel_shaders.emplace(Shader::Hash_StrToNum("349D47EE"));
      shader_hashes_FXAA.pixel_shaders.emplace(Shader::Hash_StrToNum("6DFE9E8C"));
      shader_hashes_ScreenOverlay.pixel_shaders.emplace(Shader::Hash_StrToNum("7E6F55A4"));
      shader_hashes_Copy.pixel_shaders.emplace(Shader::Hash_StrToNum("54CBE0CA"));
      shader_hashes_BlackBars.pixel_shaders.emplace(Shader::Hash_StrToNum("5473908C"));

      native_shaders_definitions.emplace(CompileTimeStringHash("Draw Black PS"), ShaderDefinition{ "Luma_DrawColor_PS", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, { { "COLOR", "float4(0.0, 0.0, 0.0, 1.0)" } } });
   }

   // Fills the sides of the screen outside of the given (centered) viewport with black
   void DrawBlackBars(ID3D11DeviceContext* native_device_context, DeviceData& device_data, const D3D11_VIEWPORT& fullscreen_viewport, const D3D11_VIEWPORT& viewport)
   {
      const auto vs = device_data.native_vertex_shaders.find(CompileTimeStringHash("Copy VS"));
      const auto ps = device_data.native_pixel_shaders.find(CompileTimeStringHash("Draw Black PS"));
      if (vs == device_data.native_vertex_shaders.end() || ps == device_data.native_pixel_shaders.end() || !vs->second || !ps->second)
         return;

      DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
      draw_state_stack.Cache(native_device_context, device_data.uav_max_count);

      // Keep the game's render target bound
      native_device_context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
      native_device_context->OMSetDepthStencilState(device_data.default_depth_stencil_state.get(), 0);
      native_device_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      native_device_context->IASetInputLayout(nullptr);
      native_device_context->RSSetState(nullptr);
      native_device_context->VSSetShader(vs->second.get(), nullptr, 0);
      native_device_context->PSSetShader(ps->second.get(), nullptr, 0);

      // Two bars, on the left and right or on the top and bottom
      const bool pillarbox = viewport.Width < fullscreen_viewport.Width;
      D3D11_VIEWPORT bars[2] = { fullscreen_viewport, fullscreen_viewport };
      if (pillarbox)
      {
         bars[0].Width = viewport.TopLeftX - fullscreen_viewport.TopLeftX;
         bars[1].TopLeftX = viewport.TopLeftX + viewport.Width;
         bars[1].Width = bars[0].Width;
      }
      else
      {
         bars[0].Height = viewport.TopLeftY - fullscreen_viewport.TopLeftY;
         bars[1].TopLeftY = viewport.TopLeftY + viewport.Height;
         bars[1].Height = bars[0].Height;
      }
      for (const D3D11_VIEWPORT& bar : bars)
      {
         if (bar.Width <= 0.f || bar.Height <= 0.f)
            continue;
         native_device_context->RSSetViewports(1, &bar);
         native_device_context->Draw(4, 0);
      }

      draw_state_stack.Restore(native_device_context);
   }

   // With the aspect ratio unlocked, the UI (drawn after tonemapping, on the render resolution image) would stretch to the full screen,
   // so we restrict its fullscreen viewports to the 16:9 rect centered in the screen, as it was originally designed for.
   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      if (original_shader_hashes.Contains(shader_hashes_Tonemap) || original_shader_hashes.Contains(shader_hashes_FXAA) || original_shader_hashes.Contains(shader_hashes_ScreenOverlay))
      {
         drew_tonemap = true;
#if DEVELOPMENT
         // From now on the backbuffer holds linear colors.
         cmd_list_data.display_encoding = DisplayEncodingType::Linear;
#endif
         return DrawOrDispatchOverrideType::None;
      }

      if (drew_tonemap && !original_shader_hashes.Contains(shader_hashes_Copy) && test_index != 17)
      {
         UINT viewports_num = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
         D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
         native_device_context->RSGetViewports(&viewports_num, viewports);
         // Likely will never happen here, useless check but whatever
         if (viewports_num != 1)
            return DrawOrDispatchOverrideType::None;

         const D3D11_VIEWPORT original_viewport = viewports[0];
         const bool is_fullscreen = original_viewport.TopLeftX == 0.f && original_viewport.TopLeftY == 0.f && original_viewport.Width == device_data.output_resolution.x && original_viewport.Height == device_data.output_resolution.y;

         if (original_shader_hashes.Contains(shader_hashes_BlackBars))
         {
            if (remove_cutscenes_black_bars)
            {
               Trace::Marker(native_device_context, "Skipped Cutscenes Black Bars", nullptr, true);

               if (is_custom_pass)
               {
                  // Skipped from the shader, based on whether the vertex color is black. We make sure that we don't skip it for any other alternative usages (unexpected given we are already in the UI phase now, and we checked the whole game)!
                  SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);
                  SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaData, 1);
                  updated_cbuffers = true;
                  (*original_draw_dispatch_func)();
               }
               
               return is_custom_pass ? DrawOrDispatchOverrideType::Replaced : DrawOrDispatchOverrideType::Skip;
            }
            else if (is_fullscreen)
            {
               if (test_index != 19)
               {
                  Trace::Marker(native_device_context, "Cutscenes Black Bars", nullptr, true);

                  const D3D11_VIEWPORT viewport = Get16By9Viewport(original_viewport);
                  DrawBlackBars(native_device_context, device_data, original_viewport, viewport); // TODO: theoretically we should change vignette to draw within 16:9 too, but whaever (also it'd snap when we remove the black bars)
               }
               drew_pause_black_bars = true;
            }

            return DrawOrDispatchOverrideType::None;
         }

         // Only touch fullscreen viewports, the game already places the smaller ones
         if (!is_fullscreen)
            return DrawOrDispatchOverrideType::None;

         const D3D11_VIEWPORT viewport = Get16By9Viewport(original_viewport);
         if (viewport.Width == original_viewport.Width && viewport.Height == original_viewport.Height) // Already 16:9
            return DrawOrDispatchOverrideType::None;

         if (add_pause_black_bars && !drew_pause_black_bars)
         {
            // This is decided once per frame, on the first fullscreen UI draw (that we squeeze to 16:9).
            // The gameplay pause menu starts by darkening the scene with a fullscreen draw of a tiny 8x8 texture: squeezed to 16:9, the game would stay visible (and bright) on the sides, so fill them with black.
            // In any other UI only screen, the scene renders to all black (clear to 0 0 0) and is always used as a background for the 16:9 UI, so we don't need black bars.
            // The map/inventory meny, draws ~30:9 black bars (so not as wide as 32:9) in the scene, before grading (hence they might get raised blacks), so that already works out of the box.
            // All UI draws with HW blending enabled.
            bool is_background_darkening_texture = false;
            com_ptr<ID3D11ShaderResourceView> srv;
            native_device_context->PSGetShaderResources(0, 1, &srv);
            if (srv.get())
            {
               com_ptr<ID3D11Resource> resource;
               srv->GetResource(&resource);
               com_ptr<ID3D11Texture2D> texture_2d;
               if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&texture_2d))))
               {
                  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
                  srv->GetDesc(&srv_desc);
                  D3D11_TEXTURE2D_DESC texture_2d_desc;
                  texture_2d->GetDesc(&texture_2d_desc);
                  if (srv_desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB && texture_2d_desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS
                     && texture_2d_desc.Width == 8 && texture_2d_desc.Height == 8
                     && texture_2d_desc.ArraySize == 1 && texture_2d_desc.MipLevels == 1)
                  {
                     is_background_darkening_texture = true;
                  }
               }
            }
            drew_pause_black_bars = !is_background_darkening_texture;

            if (!drew_pause_black_bars)
            {
               if (test_index != 19)
               {
                  DrawBlackBars(native_device_context, device_data, original_viewport, viewport);
                  Trace::Marker(native_device_context, "Menus Black Bars", nullptr, true);
               }
               drew_pause_black_bars = true;
            }
         }

         native_device_context->RSSetViewports(1, &viewport);
         if (!original_draw_dispatch_func)
            return DrawOrDispatchOverrideType::None; // Can't restore the viewport after the draw, the next game draw will set its own

         // Draw with the 16:9 viewport and restore the game's viewport, given it might not set it again for its next draws
         (*original_draw_dispatch_func)();
         native_device_context->RSSetViewports(1, &original_viewport);
         return DrawOrDispatchOverrideType::Replaced;
      }
      
      return DrawOrDispatchOverrideType::None;
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      drew_tonemap = false;
      drew_pause_black_bars = false;
#if DEVELOPMENT
      // Until tonemapping the rendering is in gamma 2.0 space ("sqrt()" encoded, even in FP16 textures, and well beyond 1).
      if (device_data.primary_command_list_data)
         device_data.primary_command_list_data->display_encoding = DisplayEncodingType::sRGB; // Just use sRGB as it's the closest approximation for now.
#endif
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      reshade::get_config_value(runtime, NAME, "RemoveCutscenesBlackBars", remove_cutscenes_black_bars);
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      ImGui::NewLine();

      if (ImGui::Checkbox("Remove Cutscenes Black Bars", &remove_cutscenes_black_bars))
      {
         reshade::set_config_value(runtime, NAME, "RemoveCutscenesBlackBars", remove_cutscenes_black_bars);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      {
         ImGui::SetTooltip("Removes the horizontal black bars of cutscenes (especially weird in ultrawide)");
      }
      DrawResetButton(remove_cutscenes_black_bars, true, "RemoveCutscenesBlackBars", runtime);
   }

   void PrintImGuiAbout() override
   {
      ImGui::Text("Strider Luma mod - about and credits section", "");
   }
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      Globals::SetGlobals(PROJECT_NAME, "Strider Luma mod");
      Globals::VERSION = 1;

      swapchain_format_upgrade_type  = TextureFormatUpgradesType::AllowedEnabled;
      swapchain_upgrade_type         = SwapchainUpgradeType::scRGB;
      texture_format_upgrades_type   = TextureFormatUpgradesType::AllowedEnabled;
      texture_upgrade_formats = {
            // Tonemap/FXAA output, until swapchain
            reshade::api::format::r8g8b8a8_typeless,
            // LUT only (there's no pre-rendered videos in the game that could accidentally use this and run into a UNORM/UNORM_SRGB views mismatch with FLOAT RT upgrades
            reshade::api::format::r8g8b8a8_unorm,
      };
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;

      // Upgrade LUTs given they are mixed
      texture_format_upgrades_lut_size = 256;
      texture_format_upgrades_lut_dimensions = LUTDimensions::_1D;

      game = new Strider();
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      // After "CoreMain()", as calling any ReShade API (e.g. logging) before the addon registered makes the registration fail.
      UnlockAspectRatio();
#if 0 // Disabled as it speeds up the game
      UncapFrameRate();
#endif
   }

   return TRUE;
}