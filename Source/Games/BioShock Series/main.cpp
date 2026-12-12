#define GAME_BIOSHOCK_SERIES 1

#define ENABLE_SMAA 1
#define ENABLE_BLOOM 1

#define LUMA_PATCH_BYTECODE_SYNC 1

#include "..\..\Core\core.hpp"

#include <type_traits>

#include "BioShockShaderPatches.h"
#include "BS2_CrashFix\BS2_CrashFix.h"

namespace
{
   ShaderHashesList pixel_shader_hashes_Bloom;
   ShaderHashesList pixel_shader_hashes_BSI_BloomPrefilter;
   ShaderHashesList pixel_shader_hashes_Tonemap;
   ShaderHashesList pixel_shader_hashes_AA;
   ShaderHashesList pixel_shader_hashes_depth_copy;
   ShaderHashesList pixel_shader_hashes_depth_input;
   ShaderHashesList pixel_shader_hashes_lens_flare;
   ShaderHashesList shader_hashes_Fog;
   ShaderHashesList compute_shader_hashes_AO_main_pass;
   ShaderHashesList compute_shader_hashes_AO_denoise_pass1;
   ShaderHashesList compute_shader_hashes_AO_denoise_pass2;

   enum class BioShockGame
   {
      BioShock_Remastered,
      BioShock_2_Remastered,
      BioShock_Infinite,
   };

   BioShockGame bioshock_game = BioShockGame::BioShock_Remastered;

   // XeGTAO
   constexpr size_t XE_GTAO_DEPTH_MIP_LEVELS = 5;
   constexpr UINT XE_GTAO_NUMTHREADS_X = 8;
   constexpr UINT XE_GTAO_NUMTHREADS_Y = 8;
   bool g_xegtao_enable = true;

   bool g_luma_bloom_enable = false; // Disabled by default as the bloom radius changes when the player is hurt and the replacement bloom fails to follow that // TODO: BSI needs more testing
   bool g_lens_flare_enable = true;
   int g_bloom_nmips;
   std::vector<float> g_bloom_sigmas;

   // User settings:
   bool enable_luts_normalization = true; // TODO: try it (in BS2 luts are written on the CPU, they might be raised? Usually not)

#if DEVELOPMENT
   bool fix_bloom_samplers = true;
#else
   constexpr bool fix_bloom_samplers = true;
#endif

   bool crash_fix_applied = false;

   // Original from pcgw. Unknown author.
   // New version from Ersh.
   const std::vector<uint8_t> bs2_weapon_fov_pattern = { 0xD9, 0x80, 0x88, 0x04, 0x00, 0x00, 0xD9, 0x5C, 0x24, 0x10 };
   std::vector<std::byte*> bs2_weapon_fov_matches;

   // Detour the code that reads the weapon FoV, and convert whatever value the game is using to Hor+ (follows gameplay changes to it)
   std::atomic<float> bs2_weapon_fov_target_aspect_ratio = 16.f / 9.f;
   DWORD bs2_weapon_fov_hook_return = 0;
   bool bs2_weapon_fov_hook_attempted = false;
   bool bs2_weapon_fov_hook_installed = false;

   // Called by the detour with the weapon (first person model) FoV the game is about to use, returns the FoV to use instead.
   // The game's weapon scaled Vert- instead of Hor+, and its FoV is often changed by gameplay (e.g. when aiming down sight),
   // so it's converted every time it's read.
   float __stdcall ScaleBS2WeaponFOV(float fov)
   {
      const float target_aspect_ratio = bs2_weapon_fov_target_aspect_ratio.load(std::memory_order_relaxed);
      // Up to 16:9 the original Vert- scaling already looks correct. Also skip garbage values (NaN included).
      if (!(target_aspect_ratio > (16.f / 9.f)) || !(fov > 0.f && fov < 180.f))
      {
         return fov;
      }

      float adjusted_fov = ScaleHorizontalFOV(fov, false, 16.f / 9.f, target_aspect_ratio);

#if DEVELOPMENT // Just for test, no need to expose this to users unless they massively increased the scene fov
      static float fov_scale = 1.f;
#else
      constexpr float fov_scale = 1.f;
#endif
      if (fov_scale != 1.f)
         adjusted_fov = ScaleHorizontalFOV(adjusted_fov, false, 1.f, fov_scale);

      return adjusted_fov;
   }

   // Replaces "fld dword ptr [eax+0x488]" + "fstp dword ptr [esp+0x10]", where eax is the object holding the weapon FoV.
   // The game function also keeps values in SSE registers, so everything the C++ function could change is preserved.
   __declspec(naked) void BS2WeaponFOVHook()
   {
      __asm
      {
         pushfd
         pushad
         sub esp, 0x80
         movups xmmword ptr [esp + 0x00], xmm0
         movups xmmword ptr [esp + 0x10], xmm1
         movups xmmword ptr [esp + 0x20], xmm2
         movups xmmword ptr [esp + 0x30], xmm3
         movups xmmword ptr [esp + 0x40], xmm4
         movups xmmword ptr [esp + 0x50], xmm5
         movups xmmword ptr [esp + 0x60], xmm6
         movups xmmword ptr [esp + 0x70], xmm7

         push dword ptr [eax + 0x488]
         call ScaleBS2WeaponFOV // "__stdcall": pops its argument and returns the value in st(0)
         fstp dword ptr [esp + 0x80 + 0x20 + 0x04 + 0x10] // The original "[esp+0x10]", offset by the XMM registers, "pushad" and "pushfd"

         movups xmm0, xmmword ptr [esp + 0x00]
         movups xmm1, xmmword ptr [esp + 0x10]
         movups xmm2, xmmword ptr [esp + 0x20]
         movups xmm3, xmmword ptr [esp + 0x30]
         movups xmm4, xmmword ptr [esp + 0x40]
         movups xmm5, xmmword ptr [esp + 0x50]
         movups xmm6, xmmword ptr [esp + 0x60]
         movups xmm7, xmmword ptr [esp + 0x70]
         add esp, 0x80
         popad
         popfd
         jmp dword ptr [bs2_weapon_fov_hook_return]
      }
   }

   // Called every frame, the detour is only written the first time
   void PatchBS2Ultrawide(float target_aspect_ratio)
   {
      bs2_weapon_fov_target_aspect_ratio.store(target_aspect_ratio, std::memory_order_relaxed);

      if (bs2_weapon_fov_hook_attempted || bs2_weapon_fov_matches.size() != 1)
      {
         return;
      }
      bs2_weapon_fov_hook_attempted = true;

      std::byte* hook_address = bs2_weapon_fov_matches[0];
      // Set before the jump is written, as the game could run it immediately
      bs2_weapon_fov_hook_return = reinterpret_cast<DWORD>(hook_address + bs2_weapon_fov_pattern.size());

      // Jump to the detour, and fill the rest of the replaced instructions (nothing branches into them)
      uint8_t jump[] = { 0xE9, 0x00, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90 };
      ASSERT_ONCE(std::size(jump) == bs2_weapon_fov_pattern.size());
      const int32_t jump_offset = static_cast<int32_t>(reinterpret_cast<intptr_t>(&BS2WeaponFOVHook) - reinterpret_cast<intptr_t>(hook_address + 5));
      std::memcpy(&jump[1], &jump_offset, sizeof(jump_offset));

      bs2_weapon_fov_hook_installed = System::PatchMemory(hook_address, jump, std::size(jump));
      ASSERT_ONCE(bs2_weapon_fov_hook_installed);
   }

   // The detour jumps into this dll, so the original code needs to be restored before it's unloaded
   void UnpatchBS2Ultrawide()
   {
      if (bs2_weapon_fov_hook_installed)
      {
         System::PatchMemory(bs2_weapon_fov_matches[0], bs2_weapon_fov_pattern.data(), bs2_weapon_fov_pattern.size());
         bs2_weapon_fov_hook_installed = false;
      }
   }

   // BioShock 1 builds the world projection from a fixed horizontal FoV (the menu value), so it's Vert- in Ultrawide,
   // while the first person models are already Hor+ (from a 4:3 base). The world FoV is converted to Hor+ from 16:9,
   // so it matches vanilla up to 16:9 and keeps the same vertical FoV beyond it.
   // Pattern: "fld dword ptr [ebp-0x24]" (world half FoV, radians), "fst dword ptr [esp+4]", "fstp dword ptr [esp]",
   // followed by the call to the function that builds the projection matrix from the X and Y half FoVs.
   const std::vector<uint8_t> bs1_world_fov_pattern = { 0xD9, 0x45, 0xDC, 0xD9, 0x54, 0x24, 0x04, 0xD9, 0x1C, 0x24, 0xE8 };
   constexpr size_t bs1_world_fov_patch_size = 10; // Excludes the call
   std::byte* bs1_world_fov_hook_address = nullptr;
   DWORD bs1_world_fov_hook_return = 0;
   bool bs1_world_fov_hook_installed = false;

   // "half_fov" is the horizontal half FoV in radians, "aspect_ratio" the one the game computed for the viewport
   float __stdcall ScaleBS1WorldHalfFOV(float half_fov, float aspect_ratio)
   {
      constexpr float reference_aspect_ratio = 16.f / 9.f;
      // Skip garbage values (NaN included)
      if (!(aspect_ratio > reference_aspect_ratio) || !(half_fov > 0.f && half_fov < 1.5707f))
      {
         return half_fov;
      }
      return std::atan(std::tan(half_fov) * (aspect_ratio / reference_aspect_ratio));
   }

   // The aspect ratio is in "[ebp-0x44]" at this point, and the x87 stack is empty
   __declspec(naked) void BS1WorldFOVHook()
   {
      __asm
      {
         pushfd
         pushad
         sub esp, 0x80
         movups xmmword ptr [esp + 0x00], xmm0
         movups xmmword ptr [esp + 0x10], xmm1
         movups xmmword ptr [esp + 0x20], xmm2
         movups xmmword ptr [esp + 0x30], xmm3
         movups xmmword ptr [esp + 0x40], xmm4
         movups xmmword ptr [esp + 0x50], xmm5
         movups xmmword ptr [esp + 0x60], xmm6
         movups xmmword ptr [esp + 0x70], xmm7

         push dword ptr [ebp - 0x44]
         push dword ptr [ebp - 0x24]
         call ScaleBS1WorldHalfFOV // "__stdcall": pops its arguments and returns the value in st(0)
         fst dword ptr [esp + 0x80 + 0x20 + 0x04 + 0x04] // The original "[esp+4]" (Y half FoV), offset by the XMM registers, "pushad" and "pushfd"
         fstp dword ptr [esp + 0x80 + 0x20 + 0x04] // The original "[esp]" (X half FoV)

         movups xmm0, xmmword ptr [esp + 0x00]
         movups xmm1, xmmword ptr [esp + 0x10]
         movups xmm2, xmmword ptr [esp + 0x20]
         movups xmm3, xmmword ptr [esp + 0x30]
         movups xmm4, xmmword ptr [esp + 0x40]
         movups xmm5, xmmword ptr [esp + 0x50]
         movups xmm6, xmmword ptr [esp + 0x60]
         movups xmm7, xmmword ptr [esp + 0x70]
         add esp, 0x80
         popad
         popfd
         jmp dword ptr [bs1_world_fov_hook_return]
      }
   }

   void PatchBS1Ultrawide()
   {
      if (bs1_world_fov_hook_installed)
      {
         return;
      }

      HMODULE module_handle = GetModuleHandle(nullptr);
      auto dos_header = reinterpret_cast<PIMAGE_DOS_HEADER>(module_handle);
      auto nt_headers = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<std::byte*>(module_handle) + dos_header->e_lfanew);
      std::vector<std::byte*> matches = System::ScanMemoryForPattern(reinterpret_cast<std::byte*>(module_handle), nt_headers->OptionalHeader.SizeOfImage, bs1_world_fov_pattern);
      if (matches.size() != 1)
      {
         reshade::log::message(reshade::log::level::warning, "BioShock Remastered Luma failed to patch the world FoV for Ultrawide compatibility");
         return;
      }

      bs1_world_fov_hook_address = matches[0];
      // Set before the jump is written, as the game could run it immediately
      bs1_world_fov_hook_return = reinterpret_cast<DWORD>(bs1_world_fov_hook_address + bs1_world_fov_patch_size);

      // Jump to the detour, and fill the rest of the replaced instructions (nothing branches into them)
      uint8_t jump[bs1_world_fov_patch_size] = { 0xE9, 0x00, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90 };
      const int32_t jump_offset = static_cast<int32_t>(reinterpret_cast<intptr_t>(&BS1WorldFOVHook) - reinterpret_cast<intptr_t>(bs1_world_fov_hook_address + 5));
      std::memcpy(&jump[1], &jump_offset, sizeof(jump_offset));

      bs1_world_fov_hook_installed = System::PatchMemory(bs1_world_fov_hook_address, jump, std::size(jump));
      ASSERT_ONCE(bs1_world_fov_hook_installed);
   }

   // The detour jumps into this dll, so the original code needs to be restored before it's unloaded
   void UnpatchBS1Ultrawide()
   {
      if (bs1_world_fov_hook_installed)
      {
         System::PatchMemory(bs1_world_fov_hook_address, bs1_world_fov_pattern.data(), bs1_world_fov_patch_size);
         bs1_world_fov_hook_installed = false;
      }
   }
}

struct GameDeviceDataBioshockSeries final : public GameDeviceData
{
   bool drew_tonemap = false;
   bool drew_fxaa = false;
   bool drew_fxaa_prev = false;

   // BS/BS2/Infinite fog
   bool copied_fog_background = false;
   com_ptr<ID3D11Texture2D> scene_texture;
   com_ptr<ID3D11ShaderResourceView> scene_texture_srv;

   SMAAOutputPassData smaa;
   bool drew_smaa = false;
   ComPtr<ID3D11RenderTargetView> depth_copy_rtv;
   ComPtr<ID3D11ShaderResourceView> srv_depth;
   ComPtr<ID3D11Buffer> cb_bloom;
};

class BioshockSeries final : public Game
{
public:
   static GameDeviceDataBioshockSeries& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<GameDeviceDataBioshockSeries*>(device_data.game);
   }

   void OnInit(bool async) override
   {
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", '1', true, false, "0 - SDR: Vanilla\n1 - SDR/HDR: Vanilla+\n2 - HDR: Untonemapped", 2},
         {"ALLOW_FXAA", '1', true, false, "Allows disabling the game's FXAA implementation", 1},
         {"ENABLE_LUMA", '1', true, false, "Allow disabling the mod's improvements to the game's look", 1},
         {"ENABLE_IMPROVED_BLOOM", '1', true, false, "BS2: Reduces pixelation when downsampling bloom.", 1},
         {"ENABLE_HDR_BOOST", '1', true, false, "Enable a faint HDR boosting effect", 1},
         {"FIX_BLOOM_BLUR", '1', true, false, "BS1/BS2: Reduces bloom in shadows and midtones while compensating through brightness to retain shadow visibility.", 1},
         {"ENABLE_LUT_EXTRAPOLATION", '1', true, false, "Use Luma's signature technique for expanding Color Grading LUTs from SDR to HDR", 1},
         {"ENABLE_COLOR_GRADING", '1', true, false, "Allows disabling the color grading LUT (some other color filters might still get applied)", 1},
         {"DISABLE_BLACK_BARS", '0', true, false,
         "Disable broken black bars in UltraWide in BioShock 2, given that they only cover an horizontal part of the screen, leaving the vertical view visible.\nThis will remove them from 16:9 too.\nIt will also remove some other black UI elements, but it may not be a significant issue", 1},
         {"LUT_SAMPLING_ERROR_EMULATION_MODE", '1', true, false,
         "BioShock 2 Remastered had a bug in the color grading shader that accidentally boosted contrast and clipped both shadow and highlight."
         "\nLuma fixes that, however without the bug shadows are fairly raised, so this attempts to emulate the error without clipping detail."
         "\nMode 2 and 3 are alternative looks, use them if you prefer.", 3},
         {"DEFAULT_GAMMA_RAMP_EMULATION_MODE", '0', true, false,
         "BioShock 2 Remastered uses a deprecated Windows XP API (the display gamma ramp) to change the display brightness, and its default gamma is not neutral but a power of 1.2, which made everything brighter."
         "\nCurrent versions of Windows 11 ignore the gamma ramp (in SDR too), so the game now looks darker than it originally did. The 2026 Legacy Patch didn't replace that default brightening either."
         "\nThe calibration menu looked calibrated with gamma set to ~1, and the mod does that by default,"
         "\nhowever it's arguable whether the default value or the calibrated value is the most accurate one, so pick what you want."
         "\nWe are only applying this correction to the game scene and not the UI, as it doesn't seem necessary there."
         "\nMode 1 and 2 are different ways or applying the gamma correction, so pick what you prefer.", 2},
      };

      if (bioshock_game == BioShockGame::BioShock_Remastered)
      {
         game_shader_defines_data.push_back({ "GAME_BIOSHOCK", '1', true, true });
      }
      else if (bioshock_game == BioShockGame::BioShock_2_Remastered)
      {
         game_shader_defines_data.push_back({ "GAME_BIOSHOCK", '2', true, true });
      }
      else // bioshock_game == BioShockGame::BioShock_Infinite
      {
         game_shader_defines_data.push_back({ "GAME_BIOSHOCK", '3', true, true });
         game_shader_defines_data.push_back({ "XE_GTAO_QUALITY", '2', true, false, "0 - Low\n1 - Medium\n2 - High\n3 - Very High\n4 - Ultra", 4 });
         game_shader_defines_data.push_back({ "DISABLE_LENS_DIRT", '0', true, false, "Disables lens dirt.", 1 });
      }

      shader_defines_data.append_range(game_shader_defines_data);

      // Other games don't need this. BS2 uses "SetDeviceGammaRamp" and defaults to 1.2 (current Windows 11 ignores it). BS1 uses "IDXGIOutput::SetGammaControl" but defaults to a neutral value. BSI doesn't seem to use either.
      if (bioshock_game != BioShockGame::BioShock_2_Remastered)
      {
         GetShaderDefineData(char_ptr_crc32("LUT_SAMPLING_ERROR_EMULATION_MODE")).SetDefaultValue('0');
         GetShaderDefineData(char_ptr_crc32("LUT_SAMPLING_ERROR_EMULATION_MODE")).SetValueFixed(true);
      }
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('2');
      GetShaderDefineData(GAMUT_MAPPING_TYPE_HASH).SetDefaultValue('1'); // Enable it, especially given the fog correction generating wild colors

      GetShaderDefineData(TEST_SDR_HDR_SPLIT_VIEW_MODE_NATIVE_IMPL_HASH).SetDefaultValue('1'); // The game just clipped, so HDR is an extension of SDR (except for some shaders that we adjust)

      if (bioshock_game == BioShockGame::BioShock_Infinite)
      {
         // XeGTAO
         native_shaders_definitions.emplace(CompileTimeStringHash("BSI XeGTAO Prefilter Depths CS"), ShaderDefinition{ "Luma_BSI_XeGTAO", reshade::api::pipeline_subobject_type::compute_shader, nullptr, "prefilter_depths16x16_cs" });
         native_shaders_definitions.emplace(CompileTimeStringHash("BSI XeGTAO Main Pass CS"), ShaderDefinition{ "Luma_BSI_XeGTAO", reshade::api::pipeline_subobject_type::compute_shader, nullptr, "main_pass_cs" });
         native_shaders_definitions.emplace(CompileTimeStringHash("BSI XeGTAO Denoise Pass 1 CS"), ShaderDefinition{ "Luma_BSI_XeGTAO", reshade::api::pipeline_subobject_type::compute_shader, nullptr, "denoise_pass_cs", { { "XE_GTAO_FINAL_APPLY", "0" } } });
         native_shaders_definitions.emplace(CompileTimeStringHash("BSI XeGTAO Denoise Pass 2 CS"), ShaderDefinition{ "Luma_BSI_XeGTAO", reshade::api::pipeline_subobject_type::compute_shader, nullptr, "denoise_pass_cs", { { "XE_GTAO_FINAL_APPLY", "1" } } });
      }

      // Luma bloom
      if (bioshock_game == BioShockGame::BioShock_Remastered)
      {
         g_bloom_nmips = 4;
         g_bloom_sigmas.resize(g_bloom_nmips);
         g_bloom_sigmas[0] = 2.0f;
         g_bloom_sigmas[1] = 2.0f;
         g_bloom_sigmas[2] = 2.0f;
         g_bloom_sigmas[3] = 2.0f;
      }
      else if (bioshock_game == BioShockGame::BioShock_2_Remastered)
      {
         g_bloom_nmips = 5;
         g_bloom_sigmas.resize(g_bloom_nmips);
         g_bloom_sigmas[0] = 2.0f;
         g_bloom_sigmas[1] = 2.0f;
         g_bloom_sigmas[2] = 2.0f;
         g_bloom_sigmas[3] = 1.0f;
         g_bloom_sigmas[4] = 1.0f;
      }
      else // bioshock_game == BioShockGame::BioShock_Infinite
      {
         g_bloom_nmips = 6;
         g_bloom_sigmas.resize(g_bloom_nmips);
         g_bloom_sigmas[0] = 1.5f;
         g_bloom_sigmas[1] = 2.0f;
         g_bloom_sigmas[2] = 2.0f;
         g_bloom_sigmas[3] = 2.0f;
         g_bloom_sigmas[4] = 1.0f;
         g_bloom_sigmas[5] = 1.0f;
      }
   }

   std::unique_ptr<std::byte[]> PatchShaderBytecodeSync(const std::byte* code, size_t& size, reshade::api::pipeline_subobject_type type, uint64_t shader_hash, const std::byte* shader_object, size_t shader_object_size) override
   {
      if ((bioshock_game != BioShockGame::BioShock_Remastered && bioshock_game != BioShockGame::BioShock_2_Remastered) || type != reshade::api::pipeline_subobject_type::pixel_shader)
         return nullptr;

      if (size == 0 || size % sizeof(uint32_t) != 0)
         return nullptr;
      std::vector<uint32_t> tokens(size / sizeof(uint32_t));
      std::memcpy(tokens.data(), code, size);
      bool patched = false;

      const BioShockShaderPatches::Reflection reflection(shader_object, shader_object_size);

      // Distortion materials, in a fixed aspect ratio
      const std::optional<uint32_t> distortion_texture = reflection.FindBindPoint(D3D_SIT_TEXTURE, "s_distortion");
      const auto distortion_buffer_scale = reflection.FindConstant("distortionBufferScale");
      if (distortion_texture && distortion_buffer_scale && distortion_buffer_scale->size == sizeof(float))
      {
         const std::optional<uint32_t> depth_texture = reflection.FindBindPoint(D3D_SIT_TEXTURE, "s_sceneDepth");
         auto distortion_patched = BioShockShaderPatches::PatchDistortion(tokens, *distortion_texture, depth_texture, distortion_buffer_scale->slot, distortion_buffer_scale->row, distortion_buffer_scale->component, 16.f / 9.f);
         // BioShock 2 materials mostly test the depth at the clamped coordinates before sampling
         if (!distortion_patched && bioshock_game == BioShockGame::BioShock_2_Remastered)
            distortion_patched = BioShockShaderPatches::PatchDistortionDepthTested(tokens, *distortion_texture, depth_texture, distortion_buffer_scale->slot, distortion_buffer_scale->row, distortion_buffer_scale->component, 16.f / 9.f);
         if (distortion_patched)
         {
            tokens = std::move(*distortion_patched);
            patched = true;
         }
      }

      // Fog in BioShock (1) lit materials, and in BioShock 2 water bodies (they draw their own fog)
      if (const auto fog_color = reflection.FindConstant("fogColor"))
      {
         // The patch reads the settings as 32 bit floats, at the positions the c++ struct has (it's copied to the buffer as it is)
         static_assert(std::is_same_v<decltype(CB::LumaGameSettings::FogCorrectionIntensity), float> && std::is_same_v<decltype(CB::LumaGameSettings::FogIntensity), float>);
         static_assert((offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, FogCorrectionIntensity)) % sizeof(float) == 0);
         static_assert((offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, FogIntensity)) % sizeof(float) == 0);
         static_assert(offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, FogCorrectionIntensity) + sizeof(float) <= sizeof(CB::LumaGlobalSettingsPadded));
         static_assert(offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, FogIntensity) + sizeof(float) <= sizeof(CB::LumaGlobalSettingsPadded));

         BioShockShaderPatches::FogSettings fog_settings;
         fog_settings.settings_slot = luma_settings_cbuffer_index;
         fog_settings.settings_size = uint32_t(sizeof(CB::LumaGlobalSettingsPadded) / 16);
         fog_settings.fog_correction_intensity_offset = uint32_t((offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, FogCorrectionIntensity)) / sizeof(float));
         fog_settings.fog_intensity_offset = uint32_t((offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, FogIntensity)) / sizeof(float));
         fog_settings.max_brightening_exponent = 2.f;
         std::optional<std::vector<uint32_t>> fog_patched;
         if (bioshock_game == BioShockGame::BioShock_Remastered)
         {
            fog_patched = BioShockShaderPatches::PatchFog(tokens, *fog_color, fog_settings);
         }
         // Most water bodies lerp to the fog color or add it, the others only output it
         else if (BioShockShaderPatches::ComputesOwnFogAmount(tokens, *fog_color))
         {
            fog_patched = BioShockShaderPatches::PatchWaterFog(tokens, *fog_color, fog_settings);
            if (!fog_patched)
               fog_patched = BioShockShaderPatches::PatchFogAmount(tokens, *fog_color, fog_settings);
         }
         if (fog_patched)
         {
            tokens = std::move(*fog_patched);
            patched = true;
         }
      }

      if (!patched)
         return nullptr;
      size = tokens.size() * sizeof(uint32_t);
      auto new_code = std::make_unique<std::byte[]>(size);
      std::memcpy(new_code.get(), tokens.data(), size);
      return new_code;
   }

   void OnLoad(std::filesystem::path& file_path, bool failed) override
   {
      if (!failed)
      {
         if (bioshock_game == BioShockGame::BioShock_2_Remastered)
         {
            HMODULE module_handle = GetModuleHandle(nullptr); // Handle to the current executable
            auto dos_header = reinterpret_cast<PIMAGE_DOS_HEADER>(module_handle);
            auto nt_headers = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<std::byte*>(module_handle) + dos_header->e_lfanew);

            std::byte* base = reinterpret_cast<std::byte*>(module_handle);
            std::size_t section_size = nt_headers->OptionalHeader.SizeOfImage;

            bs2_weapon_fov_matches = System::ScanMemoryForPattern(base, section_size, bs2_weapon_fov_pattern);

            if (bs2_weapon_fov_matches.size() != 1)
            {
               reshade::log::message(reshade::log::level::warning, "BioShock 2 Remastered Luma failed to patch for Ultrawide compatibility. If you have already patched the executable, restore the original for proper dynamic Hor+ FoV on Weapons");
            }
         }

         if (bioshock_game == BioShockGame::BioShock_Remastered)
         {
            PatchBS1Ultrawide();
         }

         if (bioshock_game == BioShockGame::BioShock_Remastered || bioshock_game == BioShockGame::BioShock_2_Remastered)
         {
            reshade::register_event<reshade::addon_event::init_resource>(BioshockSeries::OnInitResource);
         }
      }
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      reshade::get_config_value(runtime, NAME, "FogCorrectionIntensity", cb_luma_global_settings.GameSettings.FogCorrectionIntensity);
      reshade::get_config_value(runtime, NAME, "FogIntensity", cb_luma_global_settings.GameSettings.FogIntensity);
      reshade::get_config_value(runtime, NAME, "SMAAEnable", cb_luma_global_settings.GameSettings.SMAAEnabled);
      reshade::get_config_value(runtime, NAME, "BloomIntensity", cb_luma_global_settings.GameSettings.BloomIntensity);
      reshade::get_config_value(runtime, NAME, "BloomRadius", cb_luma_global_settings.GameSettings.BloomRadius);
      reshade::get_config_value(runtime, NAME, "LumaBloomEnable", g_luma_bloom_enable);

      if (bioshock_game == BioShockGame::BioShock_Infinite)
      {
         reshade::get_config_value(runtime, NAME, "XeGTAOEnable", g_xegtao_enable);
         reshade::get_config_value(runtime, NAME, "LensFlareEnable", g_lens_flare_enable);
      }

      // "device_data.cb_luma_global_settings_dirty" should already be true at this point
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      ImGui::NewLine();

      if (ImGui::SliderFloat("Fog Correction Intensity", &cb_luma_global_settings.GameSettings.FogCorrectionIntensity, 0.f, 1.f))
         reshade::set_config_value(runtime, NAME, "FogCorrectionIntensity", cb_luma_global_settings.GameSettings.FogCorrectionIntensity);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("The fog has an additive look that can severely raise blacks. This correction preserves the feel of the fog while keeping contrast, making the game more atmospheric.\nIn BioShock 2, this also applies to underwater sections.\nSet to 0 for the vanilla look. The raised blacks are especially noticeable on OLED.");
      DrawResetButton(cb_luma_global_settings.GameSettings.FogCorrectionIntensity, default_luma_global_game_settings.FogCorrectionIntensity, "FogCorrectionIntensity", runtime);

      if (ImGui::SliderFloat("Fog Intensity", &cb_luma_global_settings.GameSettings.FogIntensity, 0.f, 2.f))
         reshade::set_config_value(runtime, NAME, "FogIntensity", cb_luma_global_settings.GameSettings.FogIntensity);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("You can decrease or increase fog to your liking.");
      DrawResetButton(cb_luma_global_settings.GameSettings.FogIntensity, default_luma_global_game_settings.FogIntensity, "FogIntensity", runtime);

      if (bioshock_game == BioShockGame::BioShock_Infinite)
      {
         if (ImGui::Checkbox("XeGTAO", &g_xegtao_enable))
           reshade::set_config_value(runtime, NAME, "XeGTAOEnable", g_xegtao_enable);

         if (ImGui::Checkbox("Lens Flare", &g_lens_flare_enable))
           reshade::set_config_value(runtime, NAME, "LensFlareEnable", g_lens_flare_enable);
      }

      if (ImGui::Checkbox("SMAA", &cb_luma_global_settings.GameSettings.SMAAEnabled))
         reshade::set_config_value(runtime, NAME, "SMAAEnable", cb_luma_global_settings.GameSettings.SMAAEnabled);

      if (ImGui::Checkbox("Luma Bloom", &g_luma_bloom_enable))
         reshade::set_config_value(runtime, NAME, "LumaBloomEnable", g_luma_bloom_enable);

#if DEVELOPMENT
      if (g_luma_bloom_enable && ImGui::TreeNode("Bloom kernel tuning"))
      {
         if (ImGui::SliderInt("Luma Bloom mips at 1440p", &g_bloom_nmips, 1, 10, "%d", ImGuiSliderFlags_AlwaysClamp))
            g_bloom_sigmas.resize(g_bloom_nmips, g_bloom_sigmas.back());

         for (int i = 0; i < g_bloom_nmips; ++i)
         {
            const std::string name = "Blur sigma, mip " + std::to_string(i);
            ImGui::SliderFloat(name.c_str(), &g_bloom_sigmas[i], 0.0f, 15.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
         }
         ImGui::TreePop();
      }
#endif

      if (ImGui::SliderFloat("Bloom Intensity", &cb_luma_global_settings.GameSettings.BloomIntensity, 0.f, 2.f))
         reshade::set_config_value(runtime, NAME, "BloomIntensity", cb_luma_global_settings.GameSettings.BloomIntensity);
      DrawResetButton(cb_luma_global_settings.GameSettings.BloomIntensity, default_luma_global_game_settings.BloomIntensity, "BloomIntensity", runtime);

      if ((bioshock_game == BioShockGame::BioShock_Remastered || bioshock_game == BioShockGame::BioShock_2_Remastered) && !g_luma_bloom_enable)
      {
         if (ImGui::SliderFloat("Bloom Radius", &cb_luma_global_settings.GameSettings.BloomRadius, 0.f, 1.f))
            reshade::set_config_value(runtime, NAME, "BloomRadius", cb_luma_global_settings.GameSettings.BloomRadius);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("The bloom radius is arguably too wide for modern resolutions, customize it to your liking. 1 is the Vanilla value.");
         DrawResetButton(cb_luma_global_settings.GameSettings.BloomRadius, default_luma_global_game_settings.BloomRadius, "BloomRadius", runtime);
      }

#if 0 // TODO
      ImGui::NewLine();

      // This isn't serialized because it could cause issues/confusion if it's enabled on boot
      ImGui::Checkbox("Hide Gameplay UI", &hide_gameplay_ui);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      {
         ImGui::SetTooltip("Hides the whole UI outside of the main menu\nWARNING: this can cause confusion and isn't perfect (everything is hidden, even some non gameplay UI and Menus)");
      }
      DrawResetButton<decltype(hide_gameplay_ui), false>(hide_gameplay_ui, false, "Hide Gameplay UI", runtime);

      ImGui::NewLine();

      if (ImGui::TreeNode("Camera Mode"))
      {
         ImGui::Checkbox("Enable", &enable_camera_mode);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         {
            ImGui::SetTooltip("Basic Camera Mode. Pause the game and enable it to be able to move the camera around and take screenshots. Works during in engine cutscenes too.\nWARNING: if you rotate the camera backwards, some geometry might not render");
         }
         DrawResetButton<decltype(enable_camera_mode), false>(enable_camera_mode, false, "Enable Camera Mode", runtime);

         ImGui::BeginDisabled(!enable_camera_mode);

         ImGui::SliderFloat3("Translation", &camera_mode_translation.x, -1.f, 1.f);
         DrawResetButton<decltype(camera_mode_translation), false>(camera_mode_translation, {}, "Translation", runtime);
         ImGui::SliderFloat3("Rotation", &camera_mode_rotation.x, -M_PI, M_PI);
         DrawResetButton<decltype(camera_mode_rotation), false>(camera_mode_rotation, {}, "Rotation", runtime);
         ImGui::SliderFloat("FoV Scale", &camera_mode_fov_scale, 0.1f, 10.f);
         DrawResetButton<decltype(camera_mode_fov_scale), false>(camera_mode_fov_scale, 1.f, "FoV Scale", runtime);

         ImGui::EndDisabled();

         ImGui::TreePop();
      }
#endif
   }

#if DEVELOPMENT
   void DrawImGuiDevSettings(DeviceData& device_data) override
   {
      if (ImGui::Checkbox("Fix Bloom Samplers", &fix_bloom_samplers));
   }
#endif

   void PrintImGuiAbout() override
   {
      ImGui::Text("Luma for \"BioShock Remastered\", \"BioShock 2 Remastered\" and \"BioShock Infinite\" is developed by Pumbo and is open source and free.\nIf you enjoy it, consider donating.\n"
         "The \"BioShock 2 Remastered\" mod comes bundled with the \"Crash Fix\" mod by \"gir489\", which fixes multiple crashes with the game, and with an Ultrawide FoV fix for the first person models.", "");

      const auto button_color = ImGui::GetStyleColorVec4(ImGuiCol_Button);
      const auto button_hovered_color = ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered);
      const auto button_active_color = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(70, 134, 0, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(70 + 9, 134 + 9, 0, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(70 + 18, 134 + 18, 0, 255));
      static const std::string donation_link_pumbo = std::string("Buy Pumbo a Coffee on buymeacoffee ") + std::string(ICON_FK_OK);
      if (ImGui::Button(donation_link_pumbo.c_str()))
      {
         system("start https://buymeacoffee.com/realfiloppi");
      }
      static const std::string donation_link_pumbo_2 = std::string("Buy Pumbo a Coffee on ko-fi ") + std::string(ICON_FK_OK);
      if (ImGui::Button(donation_link_pumbo_2.c_str()))
      {
         system("start https://ko-fi.com/realpumbo");
      }
      ImGui::PopStyleColor(3);

      ImGui::NewLine();
      // Restore the previous color, otherwise the state we set would persist even if we popped it
      ImGui::PushStyleColor(ImGuiCol_Button, button_color);
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_hovered_color);
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_active_color);
#if 0
      static const std::string mod_link = std::string("Nexus Mods Page ") + std::string(ICON_FK_SEARCH);
      if (ImGui::Button(mod_link.c_str()))
      {
         system("start https://www.nexusmods.com/prey2017/mods/149");
      }
#endif
      static const std::string social_link = std::string("Join our \"HDR Den\" Discord ") + std::string(ICON_FK_SEARCH);
      if (ImGui::Button(social_link.c_str()))
      {
         // Unique link for Luma by Pumbo (to track the origin of people joining), do not share for other purposes
         static const std::string obfuscated_link = std::string("start https://discord.gg/J9fM") + std::string("3EVuEZ");
         system(obfuscated_link.c_str());
      }
      static const std::string contributing_link = std::string("Contribute on Github ") + std::string(ICON_FK_FILE_CODE);
      if (ImGui::Button(contributing_link.c_str()))
      {
         system("start https://github.com/Filoppi/Luma-Framework");
      }
      ImGui::PopStyleColor(3);

      ImGui::NewLine();
      ImGui::Text("Credits:"
         "\n\nMain:"
         "\nPumbo"

         "\n\nContributors:"
         "\nErsh"
         "\nGaramond"

         "\n\nThird Party:"
         "\nReShade"
         "\nImGui"
         "\nRenoDX"
         "\n3Dmigoto"
         "\nDXVK"
         "\ngir489 (BioShock 2 Remastered Crash Fix)"
         "\nOklab"
         "\nDICE (HDR tonemapper)"
         "\nGTAO (Intel)"
         "\nSMAA"
         , "");
   }

   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new GameDeviceDataBioshockSeries;
   }

   void OnInitSwapchain(reshade::api::swapchain* swapchain) override
   {
      auto& device_data = *swapchain->get_device()->get_private_data<DeviceData>();

      cb_luma_global_settings.GameSettings.OutputRes.x = device_data.output_resolution.x;
      cb_luma_global_settings.GameSettings.OutputRes.y = device_data.output_resolution.y;
      cb_luma_global_settings.GameSettings.InvOutputRes.x = 1.f / device_data.output_resolution.x;
      cb_luma_global_settings.GameSettings.InvOutputRes.y = 1.f / device_data.output_resolution.y;
      device_data.cb_luma_global_settings_dirty = true;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      if (cb_luma_global_settings.GameSettings.SMAAEnabled && original_shader_hashes.Contains(pixel_shader_hashes_depth_input))
         native_device_context->PSGetShaderResources(0, 1, game_device_data.srv_depth.put());

      if (cb_luma_global_settings.GameSettings.SMAAEnabled && original_shader_hashes.Contains(pixel_shader_hashes_depth_copy))
      {
         ComPtr<ID3D11RenderTargetView> rtv;
         native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
         if (rtv && rtv.get() != game_device_data.depth_copy_rtv.get())
         {
            ComPtr<ID3D11Resource> resource;
            rtv->GetResource(resource.put());
            if (SUCCEEDED(native_device->CreateShaderResourceView(resource.get(), nullptr, game_device_data.srv_depth.put())))
               game_device_data.depth_copy_rtv = std::move(rtv);
            else
               game_device_data.depth_copy_rtv.reset();
         }
      }

      if (original_shader_hashes.Contains(compute_shader_hashes_AO_main_pass))
      {
         if (g_xegtao_enable)
         {
            // Original binds:
            // t0 - depth - r32f
            // t1 - normal - rgba8unorm
            // u0 - out - rgba8unorm
            // s0 - point wrap

            // Backup the Out UAV and the Normal SRV since we will overide them,
            // before we will need them. 
            ComPtr<ID3D11UnorderedAccessView> uav_original;
            native_device_context->CSGetUnorderedAccessViews(0, 1, uav_original.put());
            ComPtr<ID3D11ShaderResourceView> srv_normal;
            native_device_context->CSGetShaderResources(1, 1, srv_normal.put());

            // XeGTAOPrefilterDepths16x16 pass
            //

            D3D11_TEXTURE2D_DESC tex_desc = {};
            tex_desc.Width = device_data.output_resolution.x;
            tex_desc.Height = device_data.output_resolution.y;
            tex_desc.MipLevels = XE_GTAO_DEPTH_MIP_LEVELS;
            tex_desc.ArraySize = 1;
            tex_desc.Format = DXGI_FORMAT_R32_FLOAT;
            tex_desc.SampleDesc.Count = 1;
            tex_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;

            // Create prefilter depths views.
            ComPtr<ID3D11Texture2D> tex;
            ensure(native_device->CreateTexture2D(&tex_desc, nullptr, tex.put()), >= 0);
            std::array<ID3D11UnorderedAccessView*, XE_GTAO_DEPTH_MIP_LEVELS> uav_prefilter_depths;
            D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
            uav_desc.Format = tex_desc.Format;
            uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            for (int i = 0; i < uav_prefilter_depths.size(); ++i)
            {
               uav_desc.Texture2D.MipSlice = i;
               ensure(native_device->CreateUnorderedAccessView(tex.get(), &uav_desc, &uav_prefilter_depths[i]), >= 0);
            }
            ComPtr<ID3D11ShaderResourceView> srv_prefilter_depths;
            ensure(native_device->CreateShaderResourceView(tex.get(), nullptr, srv_prefilter_depths.put()), >= 0);

            // Bindings.
            native_device_context->CSSetUnorderedAccessViews(0, uav_prefilter_depths.size(), uav_prefilter_depths.data(), nullptr);
            native_device_context->CSSetShader(device_data.native_compute_shaders.at(CompileTimeStringHash("BSI XeGTAO Prefilter Depths CS")).get(), nullptr, 0);

            native_device_context->Dispatch((tex_desc.Width + 16 - 1) / 16, (tex_desc.Height + 16 - 1) / 16, 1);

            // Unbind UAVs and release uav_prefilter_depths.
            static constexpr std::array<ID3D11UnorderedAccessView*, uav_prefilter_depths.size()> uav_nulls_prefilter_depths_pass = {};
            native_device_context->CSSetUnorderedAccessViews(0, uav_nulls_prefilter_depths_pass.size(), uav_nulls_prefilter_depths_pass.data(), nullptr);
            for (int i = 0; i < uav_prefilter_depths.size(); ++i)
            {
               uav_prefilter_depths[i]->Release();
            }

            //

            // XeGTAOMainPass pass
            //

            // Create AO term and Edges views.
            tex_desc.Format = DXGI_FORMAT_R8G8_UNORM;
            tex_desc.MipLevels = 1;
            ensure(native_device->CreateTexture2D(&tex_desc, nullptr, tex.put()), >= 0);
            ComPtr<ID3D11UnorderedAccessView> uav_main_pass;
            ensure(native_device->CreateUnorderedAccessView(tex.get(), nullptr, uav_main_pass.put()), >= 0);
            ComPtr<ID3D11ShaderResourceView> srv_main_pass;
            ensure(native_device->CreateShaderResourceView(tex.get(), nullptr, srv_main_pass.put()), >= 0);

            // Bindings.
            native_device_context->CSSetUnorderedAccessViews(0, 1, &uav_main_pass, nullptr);
            native_device_context->CSSetShader(device_data.native_compute_shaders.at(CompileTimeStringHash("BSI XeGTAO Main Pass CS")).get(), nullptr, 0);
            const std::array srvs_main_pass = { srv_prefilter_depths.get(), srv_normal.get() };
            native_device_context->CSSetShaderResources(0, srvs_main_pass.size(), srvs_main_pass.data());

            native_device_context->Dispatch((tex_desc.Width + XE_GTAO_NUMTHREADS_X - 1) / XE_GTAO_NUMTHREADS_X, (tex_desc.Height + XE_GTAO_NUMTHREADS_Y - 1) / XE_GTAO_NUMTHREADS_Y, 1);

            //

            // Doing 2 XeGTAODenoisePass passes correspond to "Denoising level: Medium" from the XeGTAO demo.

            // XeGTAODenoisePass1 pass
            //

            // Create AO term and Edges views.
            ensure(native_device->CreateTexture2D(&tex_desc, nullptr, tex.put()), >= 0);
            ComPtr<ID3D11UnorderedAccessView> uav_denoise_pass1;
            ensure(native_device->CreateUnorderedAccessView(tex.get(), nullptr, uav_denoise_pass1.put()), >= 0);
            ComPtr<ID3D11ShaderResourceView> srv_denoise_pass1;
            ensure(native_device->CreateShaderResourceView(tex.get(), nullptr, srv_denoise_pass1.put()), >= 0);

            // Bindings.
            native_device_context->CSSetUnorderedAccessViews(0, 1, &uav_denoise_pass1, nullptr);
            native_device_context->CSSetShader(device_data.native_compute_shaders.at(CompileTimeStringHash("BSI XeGTAO Denoise Pass 1 CS")).get(), nullptr, 0);
            native_device_context->CSSetShaderResources(0, 1, &srv_main_pass);

            native_device_context->Dispatch((tex_desc.Width + (XE_GTAO_NUMTHREADS_X * 2) - 1) / (XE_GTAO_NUMTHREADS_X * 2), (tex_desc.Height + XE_GTAO_NUMTHREADS_Y - 1) / XE_GTAO_NUMTHREADS_Y,1);

            //

            // XeGTAODenoisePass2 pass
            //

            // Bindings.
            native_device_context->CSSetUnorderedAccessViews(0, 1, &uav_original, nullptr);
            native_device_context->CSSetShader(device_data.native_compute_shaders.at(CompileTimeStringHash("BSI XeGTAO Denoise Pass 2 CS")).get(), nullptr, 0);
            native_device_context->CSSetShaderResources(0, 1, &srv_denoise_pass1);

            native_device_context->Dispatch((tex_desc.Width + (XE_GTAO_NUMTHREADS_X * 2) - 1) / (XE_GTAO_NUMTHREADS_X * 2), (tex_desc.Height + XE_GTAO_NUMTHREADS_Y - 1) / XE_GTAO_NUMTHREADS_Y, 1);

            //

            return DrawOrDispatchOverrideType::Replaced;
         }

         return DrawOrDispatchOverrideType::None;
      }

      if (g_xegtao_enable && original_shader_hashes.Contains(compute_shader_hashes_AO_denoise_pass1))
      {
         return DrawOrDispatchOverrideType::Skip;
      }

      if (g_xegtao_enable && original_shader_hashes.Contains(compute_shader_hashes_AO_denoise_pass2))
      {
         return DrawOrDispatchOverrideType::Skip;
      }

      // Copy the scene and feed it to the additive fog shader, so we can pre-blend with the background in the customized shader, without raising blacks etc
      if (is_custom_pass && original_shader_hashes.Contains(shader_hashes_Fog))
      {
         const auto use_original_fog = [&]()
         {
            Shader::UsePipelineVariant(cmd_list_data, native_device_context, reshade::api::shader_stage::pixel, Shader::PipelineVariant::Original);
            return DrawOrDispatchOverrideType::None;
         };

         if (game_device_data.drew_tonemap)
            return use_original_fog();

         // Use the original shader if we have vanilla settings, it's faster
         if (cb_luma_global_settings.GameSettings.FogCorrectionIntensity == 0.f && cb_luma_global_settings.GameSettings.FogIntensity == 1.f)
         {
            // An original shader patched in place can still need the Luma settings, so keep the replacement bound in that case.
            bool patched_in_place = false;
            {
               const std::shared_lock lock(s_mutex_generic);
               const auto pipeline = device_data.pipeline_cache_by_pipeline_handle.find(cmd_list_data.pipeline_state_original_pixel_shader.handle);
               patched_in_place = pipeline != device_data.pipeline_cache_by_pipeline_handle.end() && pipeline->second && pipeline->second->patch_application_mode != Shader::PatchApplicationMode::None;
            }
            if (!patched_in_place)
               return use_original_fog();
         }

         const bool is_infinite = bioshock_game == BioShockGame::BioShock_Infinite;
         if (is_infinite)
         {
            // Infinite blends premultiplied fog with the scene attenuated by transmission and ambient shadow.
            com_ptr<ID3D11BlendState> blend;
            native_device_context->OMGetBlendState(&blend, nullptr, nullptr);
            if (!blend)
               return use_original_fog();
            D3D11_BLEND_DESC desc;
            blend->GetDesc(&desc);
            const auto& rt = desc.RenderTarget[0];
            if (!rt.BlendEnable || rt.BlendOp != D3D11_BLEND_OP_ADD || rt.SrcBlend != D3D11_BLEND_ONE || rt.DestBlend != D3D11_BLEND_SRC_ALPHA) // TODO: likely useless?
               return use_original_fog();

            // No need to copy the scene background if we won't be correcting it
            if (cb_luma_global_settings.GameSettings.FogCorrectionIntensity == 0.f || cb_luma_global_settings.GameSettings.FogIntensity == 0.f || !GetShaderDefineCompiledNumericalValue(char_ptr_crc32("ENABLE_LUMA")))
               return DrawOrDispatchOverrideType::None;
         }
         else if (cb_luma_global_settings.GameSettings.FogCorrectionIntensity == 0.f)
            return DrawOrDispatchOverrideType::None;

         com_ptr<ID3D11RenderTargetView> rtv;
         native_device_context->OMGetRenderTargets(1, &rtv, nullptr);
         if (!rtv)
            return use_original_fog();

         com_ptr<ID3D11Resource> rtr;
         rtv->GetResource(&rtr);
         uint4 size_a, size_b;
         DXGI_FORMAT format_a, format_b;
         GetResourceInfo(game_device_data.scene_texture.get(), size_a, format_a);
         GetResourceInfo(rtr.get(), size_b, format_b);
         if (!game_device_data.scene_texture_srv || size_a != size_b || format_a != format_b)
         {
            game_device_data.scene_texture_srv = nullptr;
            game_device_data.scene_texture = CloneTexture<ID3D11Texture2D>(native_device, rtr.get(), DXGI_FORMAT_UNKNOWN, D3D11_BIND_SHADER_RESOURCE, D3D11_BIND_UNORDERED_ACCESS, false, false);
            if (!game_device_data.scene_texture || FAILED(native_device->CreateShaderResourceView(game_device_data.scene_texture.get(), nullptr, &game_device_data.scene_texture_srv)))
               return use_original_fog();
         }

         native_device_context->CopyResource(game_device_data.scene_texture.get(), rtr.get());
         game_device_data.copied_fog_background = true;
         Trace::Marker(native_device_context, "Copy Fog Background", game_device_data.scene_texture.get());

         // Infinite already uses t1 for scene depth.
         ID3D11ShaderResourceView* const scene_srv = game_device_data.scene_texture_srv.get();
         native_device_context->PSSetShaderResources(is_infinite ? 2 : 1, 1, &scene_srv);

         return DrawOrDispatchOverrideType::None;
      }

      if (!g_lens_flare_enable && original_shader_hashes.Contains(pixel_shader_hashes_lens_flare))
      {
         return DrawOrDispatchOverrideType::Skip;
      }

      if (original_shader_hashes.Contains(pixel_shader_hashes_BSI_BloomPrefilter))
      {
         if (!game_device_data.cb_bloom)
         {
            native_device_context->PSGetConstantBuffers(0, 1, game_device_data.cb_bloom.put());
         }
      }

      // Bloom
      if (is_custom_pass && !game_device_data.drew_tonemap && original_shader_hashes.Contains(pixel_shader_hashes_Bloom))
      {
         if (g_luma_bloom_enable)
         {
            // Bloom prefilter should always run first.
            if (!game_device_data.cb_bloom)
            {
               native_device_context->PSGetConstantBuffers(0, 1, game_device_data.cb_bloom.put());
            }

            // Just skip all bloom passes, there's no use for them
            return DrawOrDispatchOverrideType::Skip;
         }

         if (fix_bloom_samplers && bioshock_game == BioShockGame::BioShock_2_Remastered)
         {
            // Bloom used a nearest neighbor sampler, which made no sense and made it pixelated
            ID3D11SamplerState* const sampler_state_linear = device_data.sampler_state_linear.get();
            native_device_context->PSSetSamplers(0, 1, &sampler_state_linear);
         }

         return DrawOrDispatchOverrideType::None;
      }

      // Tonemapper
      if (!game_device_data.drew_tonemap && original_shader_hashes.Contains(pixel_shader_hashes_Tonemap))
      {
         ComPtr<ID3D11ShaderResourceView> scene;
         if (cb_luma_global_settings.GameSettings.SMAAEnabled || g_luma_bloom_enable)
            native_device_context->PSGetShaderResources(0, 1, scene.put());

         if (g_luma_bloom_enable && scene)
         {
            ComPtr<ID3D11Buffer> cb_original;
            native_device_context->PSGetConstantBuffers(0, 1, cb_original.put());
            native_device_context->PSSetConstantBuffers(0, 1, &game_device_data.cb_bloom);

            ComPtr<ID3D11ShaderResourceView> srv_bloom;
            DrawBloom(native_device, native_device_context, device_data, scene.get(), g_bloom_nmips, g_bloom_sigmas.data(), srv_bloom.put(), 1440);

            // Restore the og state:
            native_device_context->PSSetConstantBuffers(0, 1, &cb_original);
            if (bioshock_game == BioShockGame::BioShock_Infinite)
            {
               native_device_context->PSSetShaderResources(3, 1, &srv_bloom);
            }
            else
            {
               native_device_context->PSSetShaderResources(1, 1, &srv_bloom);
            }

            Trace::Marker(native_device_context, "Luma Bloom");
         }

         ID3D11ShaderResourceView* smaa_output = nullptr;
         if (cb_luma_global_settings.GameSettings.SMAAEnabled)
         {
            smaa_output = DrawSMAAToTexture(native_device, native_device_context, device_data, game_device_data.smaa, scene.get(), game_device_data.srv_depth.get());
            if (smaa_output)
            {
               native_device_context->PSSetShaderResources(0, 1, &smaa_output);
               game_device_data.drew_smaa = true;
               Trace::Marker(native_device_context, "SMAA");
            }
         }

         game_device_data.drew_tonemap = true;
      }

      // FXAA (run at the end after DoF too, which is questionable, but whatever) (automatically skipped with SMAA)
      if (!game_device_data.drew_fxaa && original_shader_hashes.Contains(pixel_shader_hashes_AA))
      {
         game_device_data.drew_fxaa = true;
      }

      return DrawOrDispatchOverrideType::None;
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      if (!game_device_data.copied_fog_background && game_device_data.scene_texture)
      {
         game_device_data.scene_texture_srv = nullptr;
         game_device_data.scene_texture = nullptr;
      }
      game_device_data.copied_fog_background = false;

      if (!game_device_data.drew_smaa || !cb_luma_global_settings.GameSettings.SMAAEnabled)
      {
         if (game_device_data.smaa.srv)
         {
            game_device_data.smaa = {};
            ReleaseSMAAResources(device_data);
         }
         game_device_data.depth_copy_rtv.reset();
         game_device_data.srv_depth.reset();
      }
      if ((!g_luma_bloom_enable || !game_device_data.drew_tonemap) && device_data.bloom.mip_count)
         device_data.bloom = {};

      if (game_device_data.drew_fxaa != game_device_data.drew_fxaa_prev)
      {
         cb_luma_global_settings.GameSettings.FXAAActive = game_device_data.drew_fxaa;
         device_data.cb_luma_global_settings_dirty = true;
      }

      game_device_data.drew_smaa = false;
      game_device_data.drew_tonemap = false;
      game_device_data.drew_fxaa_prev = game_device_data.drew_fxaa;
      game_device_data.drew_fxaa = false;
      game_device_data.cb_bloom.reset();

      if (bioshock_game == BioShockGame::BioShock_2_Remastered)
      {
         // Do it on present as this is almost guaranteed to be a place where the render thread has stopped and isn't reading that code,
         // which presumably was only related to projection matrices so read while building the command lists.
         // ReShade addons are loaded and unloaded multiple times on boot by the game, but present is only called after the final load.
         float target_aspect_ratio = device_data.output_resolution.x / device_data.output_resolution.y;
         PatchBS2Ultrawide(target_aspect_ratio);
      }

      if (!crash_fix_applied)
      {
         crash_fix_applied = true; // Apply, or try to apply, once

         // The patched code is found by pattern, so this works on any store or game version whose code matches (patches that don't match are skipped and logged)
         if (bioshock_game == BioShockGame::BioShock_2_Remastered)
         {
            bool skip_crash_fix = false;
            reshade::get_config_value(nullptr, NAME, "SkipCrashFix", skip_crash_fix);
            // In case it ever caused issues, allow skipping it
            if (!skip_crash_fix)
            {
               // We load this a bit late, in the first present, as that's guaranteed to happen after the DXGI dll was loaded and unloaded multiple times (or anyway, ReShade reloaded our Addon multiple times),
               // the main reason is that the patches can't be uninstalled and keep game functions pointing a memory that would then have been unloaded, so it'd crash if the game called any between an addon unload and load.
               ApplyCrashFix([](bool warning, const char* message)
                  {
                     reshade::log::message(warning ? reshade::log::level::warning : reshade::log::level::info, message);
                  });
            }
         }
      }
   }

   static void OnInitResource(reshade::api::device* device, const reshade::api::resource_desc& desc, const reshade::api::subresource_data* initial_data, reshade::api::resource_usage initial_state, reshade::api::resource resource)
   {
      if (cb_luma_global_settings.GameSettings.SMAAEnabled && desc.type == reshade::api::resource_type::texture_2d && desc.texture.format == reshade::api::format::r24_unorm_x8_uint)
      {
         auto& device_data = *device->get_private_data<DeviceData>();
         auto& game_device_data = GetGameDeviceData(device_data);
         auto native_device = (ID3D11Device*)device->get_native();
         game_device_data.srv_depth.reset();
         ensure(native_device->CreateShaderResourceView((ID3D11Resource*)resource.handle, nullptr, game_device_data.srv_depth.put()), >= 0);
      }
   }
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      Globals::SetGlobals(PROJECT_NAME, "BioShock Remastered + BioShock 2 Remastered + BioShock Infinite Luma mod");
      Globals::VERSION = 1;

      const std::string executable_name = System::GetProcessExecutableName();
      if (executable_name == "BioshockHD.exe")
      {
         bioshock_game = BioShockGame::BioShock_Remastered;
         sub_game_shaders_appendix = "BS";
      }
      else if (executable_name == "Bioshock2HD.exe")
      {
         bioshock_game = BioShockGame::BioShock_2_Remastered;
         sub_game_shaders_appendix = "BS2";
      }
      // Steam and Epic Store versions respectively
      else if (executable_name == "BioShockInfinite.exe" || executable_name == "ShippingPC-XGame.exe")
      {
         bioshock_game = BioShockGame::BioShock_Infinite;
         sub_game_shaders_appendix = "BSI";
         Globals::DEVELOPMENT_STATE = Globals::ModDevelopmentState::WorkInProgress;
      }
      else
      {
         // TODO: handle case and serialzie the answer next to the exe name to avoid re-showing it?
         MessageBoxA(NULL, "Unknown BioShock game", NAME, MB_SETFOREGROUND);
#if 0 // Won't work with either dynamic or static loading
         //#pragma comment(lib, "Comctl32.lib") // Makes ReShade fail to load the addon
         TASKDIALOG_BUTTON buttons[] =
         {
             { 1, L"BioShock Remastered" },
             { 2, L"BioShock 2 Remastered" },
             { 3, L"BioShock Infinite" }
         };

         TASKDIALOGCONFIG config = { 0 };
         config.cbSize = sizeof(config);
         config.hwndParent = nullptr;
         config.dwFlags = TDF_USE_COMMAND_LINKS;
         config.dwCommonButtons = 0;
         config.pszWindowTitle = L"Select BioShock Game";
         config.pszMainInstruction = L"Luma could not identify the BioShock game, please pick the your BioShock game:";
         config.pButtons = buttons;
         config.cButtons = ARRAYSIZE(buttons);

         int pressed_button = 0;
         if (SUCCEEDED(TaskDialogIndirect(&config, &pressed_button, nullptr, nullptr)))
         {
            switch (pressed_button)
            {
            case 1: bioshock_game = BioShockGame::BioShock_Remastered; break;
            case 2: bioshock_game = BioShockGame::BioShock_2_Remastered; break;
            case 3: bioshock_game = BioShockGame::BioShock_Infinite; break;
            }
         }
#endif
      }

      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12;

      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
      swapchain_upgrade_type = SwapchainUpgradeType::scRGB;
      texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
      // TODO: check if BSI need R11G11B10F to R16G16B16A16F upgrades. BS(1) needs 8bit etc?. Mix the mods in BFI? UseLowPrecisionColorBuffer=False FloatingPointRenderTargets=True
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

            reshade::api::format::r11g11b10_float, // Used by Bloom and maybe lens flare stuff, possibly by the whole game in BS1

            reshade::api::format::r32g32b32a32_float, // BSI uses 32bpc render targets for the scene and it's insane! So we restore them to 16bpc // TODO: verify it's not due to config edits
      };
      if (bioshock_game == BioShockGame::BioShock_Infinite)
      {
         enable_indirect_texture_format_upgrades = true; // TODO: try
         enable_chain_indirect_texture_format_upgrades = ChainTextureFormatUpgradesType::DirectDependencies;
         // The 256x16 grading atlas falls outside the swapchain-size filters.
         auto_texture_format_upgrade_shader_hashes.try_emplace(0xD7DD02C1, std::vector<uint8_t>{0}, std::vector<uint8_t>{});
      }
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;
      enable_upgraded_texture_resource_copy_redirection = true; // TODO: investigate more if it happens (thus disabled in dev mode)

      // The game does very funky stuff when trying to go FSE, even if we block it (it re-creates a lot of shaders and textures)
      force_borderless = true;

      // Default values
      default_luma_global_game_settings.FogCorrectionIntensity = 1.f; // 0 is vanilla. Values between 0.75 and 1 as great defaults.
      default_luma_global_game_settings.FogIntensity = 1.f;
      default_luma_global_game_settings.BloomIntensity = 1.0;
      default_luma_global_game_settings.BloomRadius = 0.75f; // 1 is vanilla, however it was too big and looks too blurry
      default_luma_global_game_settings.SMAAEnabled = true; // Enabled by default (Luma feature)
      default_luma_global_game_settings.FXAAActive = false; // Assume it's off by default (Game feature)
      cb_luma_global_settings.GameSettings = default_luma_global_game_settings;

#if DEVELOPMENT
      forced_shader_names.emplace(std::stoul("752E4518", nullptr, 16), "Clear");
      forced_shader_names.emplace(std::stoul("CDC5E7F5", nullptr, 16), "BS2_Bloom"); // Defined here as we don't override the PS
#endif

      if (bioshock_game == BioShockGame::BioShock_Remastered)
      {
         pixel_shader_hashes_Bloom.pixel_shaders = { 0x7B7BEAFE, 0x79056D59, 0x7254CDB5, 0x36BF9602 };
         pixel_shader_hashes_Tonemap.pixel_shaders = { 0xD374DAEE };
         pixel_shader_hashes_depth_input.pixel_shaders = { 0x94BA1D5C };
         shader_hashes_Fog.pixel_shaders.emplace(std::stoul("7E57A0FD", nullptr, 16));
      }
      else if (bioshock_game == BioShockGame::BioShock_2_Remastered)
      {
         pixel_shader_hashes_Bloom.pixel_shaders = { Shader::Hash_StrToNum("E90CDB15"), Shader::Hash_StrToNum("45250713"), Shader::Hash_StrToNum("6AEAF802"), Shader::Hash_StrToNum("CDC5E7F5") };
         pixel_shader_hashes_Tonemap.pixel_shaders = { Shader::Hash_StrToNum("5F65C25F") };
         pixel_shader_hashes_depth_input.pixel_shaders = { 0xDC625C72, 0x2CDCC7FA };
         shader_hashes_Fog.pixel_shaders.emplace(std::stoul("DC625C72", nullptr, 16));
      }
      else if (bioshock_game == BioShockGame::BioShock_Infinite)
      {
         pixel_shader_hashes_BSI_BloomPrefilter.pixel_shaders = { 0xC39285AF, 0x6F4F1E8F, 0x9113DE68, 0xAD03A911 };
         shader_hashes_Fog.pixel_shaders.emplace(Shader::Hash_StrToNum("D2491D49"));
         pixel_shader_hashes_Tonemap.pixel_shaders = { Shader::Hash_StrToNum("29D570D8") };
         pixel_shader_hashes_AA.pixel_shaders = { Shader::Hash_StrToNum("27BD2A2E"), Shader::Hash_StrToNum("5CDD5AB1") }; // Different qualities
         pixel_shader_hashes_depth_copy.pixel_shaders = { Shader::Hash_StrToNum("496E549B") };
         pixel_shader_hashes_lens_flare.pixel_shaders = { 0xE5427265 };
         compute_shader_hashes_AO_main_pass.compute_shaders = { Shader::Hash_StrToNum("1E7B9941"), Shader::Hash_StrToNum("348372D0") }; // High and Ultra quality
         compute_shader_hashes_AO_denoise_pass1.compute_shaders = { Shader::Hash_StrToNum("F6ED18D8") };
         compute_shader_hashes_AO_denoise_pass2.compute_shaders = { Shader::Hash_StrToNum("BA9A4DB1") };
      }

      // Shared between games
      if (bioshock_game == BioShockGame::BioShock_Remastered || bioshock_game == BioShockGame::BioShock_2_Remastered)
      {
         pixel_shader_hashes_AA.pixel_shaders = { 0x7C5EB9E5 };
      }

      game = new BioshockSeries();
   }
   else if (ul_reason_for_call == DLL_PROCESS_DETACH)
   {
      if (crash_fix_applied)
      {
         CloseCrashFix();
      }

      UnpatchBS2Ultrawide();
      UnpatchBS1Ultrawide();

      if (bioshock_game == BioShockGame::BioShock_Remastered || bioshock_game == BioShockGame::BioShock_2_Remastered)
      {
         reshade::unregister_event<reshade::addon_event::init_resource>(BioshockSeries::OnInitResource);
      }
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
