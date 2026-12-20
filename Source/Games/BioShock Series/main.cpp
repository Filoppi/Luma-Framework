#define GAME_BIOSHOCK_SERIES 1

#define ENABLE_SMAA 1
#define ENABLE_BLOOM 1

#define LUMA_PATCH_BYTECODE_SYNC 1
#define LUMA_PATCH_SYNC_MODE_CLONE DEVELOPMENT

#include "..\..\Core\core.hpp"

#include <type_traits>

#include "BioShockShaderPatches.h"
#include "BS2_CrashFix\BS2_CrashFix.h"

namespace
{
   ShaderHashesList pixel_shader_hashes_Bloom;
   ShaderHashesList pixel_shader_hashes_BSI_BloomPrefilter;
   ShaderHashesList pixel_shader_hashes_BSI_LUTBuilder;
   ShaderHashesList pixel_shader_hashes_Tonemap;
#if DEVELOPMENT || TEST
   ShaderHashesList pixel_shader_hashes_UnhandledTonemap;
#endif
   ShaderHashesList pixel_shader_hashes_AA;
   ShaderHashesList pixel_shader_hashes_depth_copy;
   ShaderHashesList pixel_shader_hashes_depth_input;
   ShaderHashesList pixel_shader_hashes_lens_flare;
   ShaderHashesList shader_hashes_Fog;
   ShaderHashesList vertex_shader_hashes_BSI_occlusion_query;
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

   bool g_luma_bloom_enable = false; // Disabled by default as the bloom radius changes when the player is hurt and the replacement bloom fails to follow that // TODO: link the bloom radius with the game param in BS1 and enable it by default
   bool g_lens_flare_enable = true;
   int g_bloom_nmips;
   std::vector<float> g_bloom_sigmas;

   PUBLISHING_CONSTEXPR bool fix_bloom_samplers = true;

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

   // BioShock Infinite scales its Scaleform UIs from a 1280x720 base, but most of them (the HUD, subtitles, etc) can only grow up to "1 + MaxResolutionUpScale" (from "XUI.ini", 0 by default),
   // so they stay at their 720p pixel size and get smaller on screen as the resolution goes up. Menus ignore the limit and always fit the screen.
   // The limit is a global float, that we set from the vertical resolution, so the limited UIs keep the same size on screen at any resolution and aspect ratio (the one they had at 1080p, where they were drawn at their base size).
   // The game's own fit to the screen still applies on top of the limit, so the UI can't grow past the screen edges (e.g. at 4:3 with a high scale).
   // Pattern: "addss xmm0, dword ptr [1.0]", "movss dword ptr [limit], xmm0", "mov dword ptr [edi+0x340], 1", right after the config value is read.
   const std::vector<System::BytePattern> bsi_ui_max_scale_pattern = {
      0xF3, 0x0F, 0x58, 0x05, System::ANY, System::ANY, System::ANY, System::ANY,
      0xF3, 0x0F, 0x11, 0x05, System::ANY, System::ANY, System::ANY, System::ANY,
      0xC7, 0x87, 0x40, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 };
   constexpr size_t bsi_ui_max_scale_address_offset = 12;
   float* bsi_ui_max_scale = nullptr;
   bool bsi_ui_max_scale_search_attempted = false;
   float bsi_ui_scale = 1.f; // User setting, 1 is the size the UI had on screen at 1080p, 1.5 the one at 720p
   bool bsi_ui_max_scale_initialized = false;

   float GetBSIUIMaxScale(float height)
   {
      // The UI is drawn at its base pixel size when the limit is 1, so this matches the screen proportion it had at the reference vertical resolution
      constexpr float reference_height = 1080.f;
      return (height / reference_height) * bsi_ui_scale;
   }

   // The limit is only read when the game updates the viewports of its UIs, which sets their pixel to stage units scale ("Viewport.Scale").
   // UIs that anchor their elements to the screen edges ("gfx.layout.StagePanel", e.g. the HUD) do it from a safe rect that is set separately, converted from pixels with the limit of that moment,
   // so a limit that changes in between (or a resize the safe rect isn't updated for) moves the anchored elements away from the screen edges, or out of the screen.
   // The limit is thus updated on the game thread right before the viewports are, and the last safe rect of each UI is set again right after, with their new scale.
   // Pattern: the start of the function that updates the viewport of every UI from the render target size ("thiscall" on the UI manager, with one argument).
   const std::vector<System::BytePattern> bsi_update_viewports_pattern = {
      0x81, 0xEC, 0x84, 0x00, 0x00, 0x00, // "sub esp, 0x84"
      0x56, // "push esi"
      0x8B, 0xF1, // "mov esi, ecx"
      0x89, 0x74, 0x24, 0x7C, // "mov dword ptr [esp+0x7C], esi"
      0x83, 0xBE, 0x18, 0x01, 0x00, 0x00, 0x00, // "cmp dword ptr [esi+0x118], 0" (render target)
      0x0F, 0x84, System::ANY, System::ANY, System::ANY, System::ANY, // "je"
      0xA1, System::ANY, System::ANY, System::ANY, System::ANY, // "mov eax, dword ptr [UI manager]"
      0x85, 0xC0, // "test eax, eax"
      0x0F, 0x84, System::ANY, System::ANY, System::ANY, System::ANY, // "je"
      0x83, 0xB8, 0x40, 0x03, 0x00, 0x00, 0x00 }; // "cmp dword ptr [eax+0x340], 0" (initialized)
   constexpr size_t bsi_update_viewports_patch_size = 6; // "sub esp, 0x84"
   constexpr size_t bsi_ui_manager_address_offset = 27;
   // Pattern: the start of the function that sets the safe rect of a UI from pixels, converted to stage units with the scale of the UI's current viewport
   // ("thiscall" with the left, top, right and bottom floats, the object only holds the UI).
   const std::vector<System::BytePattern> bsi_set_safe_rect_pattern = {
      0x83, 0xEC, 0x44, // "sub esp, 0x44"
      0x56, // "push esi"
      0x57, // "push edi"
      0x8B, 0xF9, // "mov edi, ecx"
      0x8B, 0x77, 0x28, // "mov esi, dword ptr [edi+0x28]" (UI)
      0x85, 0xF6, // "test esi, esi"
      0x0F, 0x84, System::ANY, System::ANY, System::ANY, System::ANY, // "je"
      0x8D, 0x4C, 0x24, 0x08, // "lea ecx, [esp+8]"
      0xE8, System::ANY, System::ANY, System::ANY, System::ANY, // "call" (viewport constructor)
      0x8B, 0x4E, 0x34, // "mov ecx, dword ptr [esi+0x34]" (Scaleform movie)
      0x8D, 0x54, 0x24, 0x08, // "lea edx, [esp+8]"
      0x52, // "push edx"
      0x8B, 0x01, // "mov eax, dword ptr [ecx]"
      0xFF, 0x50, 0x68 }; // "call dword ptr [eax+0x68]" (get viewport)
   constexpr size_t bsi_set_safe_rect_patch_size = 7; // "sub esp, 0x44", "push esi", "push edi", "mov edi, ecx"
   // The game only updates the viewports on some events (e.g. when a new UI opens), so they are also updated from the per frame UI tick whenever the limit (e.g. the user setting) or the render target size changes.
   // Pattern: the start of the UI manager tick ("thiscall" with the delta time).
   const std::vector<System::BytePattern> bsi_ui_tick_pattern = {
      0x83, 0xEC, 0x10, // "sub esp, 0x10"
      0x53, // "push ebx"
      0x8B, 0xD9, // "mov ebx, ecx"
      0x0F, 0x57, 0xC0, // "xorps xmm0, xmm0"
      0x55, // "push ebp"
      0x56, // "push esi"
      0x57, // "push edi"
      0x83, 0x7B, 0x18, 0x00, // "cmp dword ptr [ebx+0x18], 0"
      0xF3, 0x0F, 0x11, 0x44, 0x24, 0x10, // "movss dword ptr [esp+0x10], xmm0"
      0x75, System::ANY, // "jne"
      0x8B, 0x0D, System::ANY, System::ANY, System::ANY, System::ANY, // "mov ecx, dword ptr [...]"
      0x85, 0xC9, // "test ecx, ecx"
      0x74, System::ANY, // "je"
      0xE8 }; // "call"
   constexpr size_t bsi_ui_tick_patch_size = 6; // "sub esp, 0x10", "push ebx", "mov ebx, ecx"

   // Every frame, right before drawing them, the game sets every UI except the HUD (and a few others drawn with it) to fit the screen ("showAll"), overriding their own scripts, which ask for no scaling ("noScale").
   // These UIs are drawn over gameplay, so they are kept at no scaling, to be drawn at the same limited scale as the HUD (their safe rect is already converted with it).
   // They are matched by the name of their movie info.
   // Pattern: the game's function that sets the scale mode of a UI ("thiscall" on its movie player, with the mode), which calls the Scaleform movie's own virtual.
   const std::vector<System::BytePattern> bsi_set_view_scale_mode_pattern = {
      0x8B, 0x49, 0x28, // "mov ecx, dword ptr [ecx+0x28]" (UI)
      0x85, 0xC9, // "test ecx, ecx"
      0x74, System::ANY, // "je"
      0x8B, 0x49, 0x34, // "mov ecx, dword ptr [ecx+0x34]" (Scaleform movie)
      0x0F, 0xB6, 0x44, 0x24, 0x04, // "movzx eax, byte ptr [esp+4]" (scale mode)
      0x89, 0x44, 0x24, 0x04, // "mov dword ptr [esp+4], eax"
      0x8B, 0x11, // "mov edx, dword ptr [ecx]"
      0xFF, 0x62, 0x6C }; // "jmp dword ptr [edx+0x6C]" (set view scale mode)
   constexpr size_t bsi_set_view_scale_mode_patch_size = 5; // "mov ecx, dword ptr [ecx+0x28]", "test ecx, ecx"
   const wchar_t* const bsi_no_scale_uis[] = {
      L"XContainerSearchScreen", // Looting
      L"GearPickupScreen",
      L"ModalTrainingTextScreen", // Tutorial popups
   };

   // Offsets in the game's UI structures
   constexpr size_t bsi_ui_manager_render_target_offset = 0x118;
   constexpr size_t bsi_ui_manager_uis_offset = 0x124;
   constexpr size_t bsi_ui_manager_uis_count_offset = 0x128;
   constexpr size_t bsi_ui_manager_initialized_offset = 0x340;
   constexpr size_t bsi_ui_name_offset = 0x0; // The movie info name string
   constexpr size_t bsi_ui_movie_offset = 0x34;
   constexpr size_t bsi_safe_rect_owner_ui_offset = 0x28;
   constexpr size_t bsi_movie_player_ui_offset = 0x28;
   constexpr uint32_t bsi_view_scale_mode_no_scale = 0;

   std::byte* bsi_update_viewports_address = nullptr;
   std::byte* bsi_set_safe_rect_address = nullptr;
   uint8_t bsi_update_viewports_original_bytes[bsi_update_viewports_patch_size] = {};
   uint8_t bsi_set_safe_rect_original_bytes[bsi_set_safe_rect_patch_size] = {};
   DWORD bsi_update_viewports_resume = 0;
   DWORD bsi_set_safe_rect_resume = 0;
   std::byte* bsi_ui_tick_address = nullptr;
   uint8_t bsi_ui_tick_original_bytes[bsi_ui_tick_patch_size] = {};
   DWORD bsi_ui_tick_resume = 0;
   std::byte* bsi_set_view_scale_mode_address = nullptr;
   uint8_t bsi_set_view_scale_mode_original_bytes[bsi_set_view_scale_mode_patch_size] = {};
   DWORD bsi_set_view_scale_mode_resume = 0;
   void** bsi_ui_manager = nullptr; // The address of the global UI manager pointer
   bool bsi_update_viewports_hook_installed = false;
   bool bsi_set_safe_rect_hook_installed = false;
   bool bsi_ui_tick_hook_installed = false;
   bool bsi_set_view_scale_mode_hook_installed = false;
   bool bsi_ui_hooks_attempted = false;
   int bsi_ui_viewports_render_target_size[2] = {}; // The render target size the viewports were last updated for

   // The last safe rect set for a UI. Both detours run on the game thread.
   struct BSISafeRect
   {
      void* ui = nullptr;
      void* movie = nullptr;
      float rect[4] = {}; // Left, top, right and bottom, in pixels
      int render_target_size[2] = {}; // At the time the safe rect was set, 0 if unknown
   };
   std::vector<BSISafeRect> bsi_safe_rects;

   template <typename T>
   T& GetBSIMember(void* object, size_t offset)
   {
      return *reinterpret_cast<T*>(static_cast<std::byte*>(object) + offset);
   }

   bool GetBSIRenderTargetSize(void* manager, int (&size)[2])
   {
      void* render_target = manager ? GetBSIMember<void*>(manager, bsi_ui_manager_render_target_offset) : nullptr;
      if (!render_target)
      {
         return false;
      }
      // "GetSizeX()" and "GetSizeY()" virtuals ("thiscall", with a dummy "edx")
      using GetSizeFn = int(__fastcall*)(void* render_target, void* edx);
      void** vtable = *static_cast<void***>(render_target);
      size[0] = reinterpret_cast<GetSizeFn>(vtable[2])(render_target, nullptr);
      size[1] = reinterpret_cast<GetSizeFn>(vtable[3])(render_target, nullptr);
      return size[0] > 0 && size[1] > 0;
   }

   bool IsBSINoScaleUI(void* ui)
   {
      const wchar_t* name = GetBSIMember<const wchar_t*>(ui, bsi_ui_name_offset);
      if (!name)
      {
         return false;
      }
      const std::wstring_view name_view(name);
      return std::any_of(std::begin(bsi_no_scale_uis), std::end(bsi_no_scale_uis), [&name_view](const wchar_t* no_scale_ui) { return name_view.find(no_scale_ui) != std::wstring_view::npos; });
   }

   // Run the instructions replaced by the detours, then continue in the original functions
   __declspec(naked) void BSIUpdateViewportsOriginal()
   {
      __asm
      {
         sub esp, 0x84
         jmp dword ptr [bsi_update_viewports_resume]
      }
   }

   __declspec(naked) void BSISetSafeRectOriginal()
   {
      __asm
      {
         sub esp, 0x44
         push esi
         push edi
         mov edi, ecx
         jmp dword ptr [bsi_set_safe_rect_resume]
      }
   }

   __declspec(naked) void BSIUITickOriginal()
   {
      __asm
      {
         sub esp, 0x10
         push ebx
         mov ebx, ecx
         jmp dword ptr [bsi_ui_tick_resume]
      }
   }

   __declspec(naked) void BSISetViewScaleModeOriginal()
   {
      __asm
      {
         mov ecx, dword ptr [ecx + 0x28]
         test ecx, ecx
         jmp dword ptr [bsi_set_view_scale_mode_resume]
      }
   }

   // "fastcall" with a dummy "edx" matches "thiscall"
   using BSIUpdateViewportsFn = void(__fastcall*)(void* manager, void* edx, int argument);
   using BSISetSafeRectFn = void(__fastcall*)(void* owner, void* edx, float left, float top, float right, float bottom);
   using BSIUITickFn = void(__fastcall*)(void* manager, void* edx, float delta_time);
   using BSISetViewScaleModeFn = void(__fastcall*)(void* movie_player, void* edx, uint32_t scale_mode);

   void __fastcall BSISetViewScaleModeHook(void* movie_player, void* edx, uint32_t scale_mode)
   {
      void* ui = GetBSIMember<void*>(movie_player, bsi_movie_player_ui_offset);
      if (ui && IsBSINoScaleUI(ui))
      {
         scale_mode = bsi_view_scale_mode_no_scale;
      }
      reinterpret_cast<BSISetViewScaleModeFn>(&BSISetViewScaleModeOriginal)(movie_player, edx, scale_mode);
   }

   void __fastcall BSISetSafeRectHook(void* owner, void* edx, float left, float top, float right, float bottom)
   {
      if (void* ui = GetBSIMember<void*>(owner, bsi_safe_rect_owner_ui_offset))
      {
         auto it = std::find_if(bsi_safe_rects.begin(), bsi_safe_rects.end(), [ui](const BSISafeRect& safe_rect) { return safe_rect.ui == ui; });
         BSISafeRect& safe_rect = it != bsi_safe_rects.end() ? *it : bsi_safe_rects.emplace_back();
         safe_rect.ui = ui;
         safe_rect.movie = GetBSIMember<void*>(ui, bsi_ui_movie_offset);
         safe_rect.rect[0] = left;
         safe_rect.rect[1] = top;
         safe_rect.rect[2] = right;
         safe_rect.rect[3] = bottom;
         if (!GetBSIRenderTargetSize(*bsi_ui_manager, safe_rect.render_target_size))
         {
            safe_rect.render_target_size[0] = 0;
            safe_rect.render_target_size[1] = 0;
         }
      }
      reinterpret_cast<BSISetSafeRectFn>(&BSISetSafeRectOriginal)(owner, edx, left, top, right, bottom);
   }

   void __fastcall BSIUpdateViewportsHook(void* manager, void* edx, int argument)
   {
      int render_target_size[2] = {};
      const bool has_render_target = GetBSIRenderTargetSize(manager, render_target_size);
      if (has_render_target)
      {
         *bsi_ui_max_scale = GetBSIUIMaxScale(static_cast<float>(render_target_size[1]));
      }
      // The original function doesn't update any viewport otherwise
      void* global_manager = *bsi_ui_manager;
      const bool updates_viewports = has_render_target && global_manager && GetBSIMember<int>(global_manager, bsi_ui_manager_initialized_offset) != 0;
      if (updates_viewports)
      {
         bsi_ui_viewports_render_target_size[0] = render_target_size[0];
         bsi_ui_viewports_render_target_size[1] = render_target_size[1];
      }

      reinterpret_cast<BSIUpdateViewportsFn>(&BSIUpdateViewportsOriginal)(manager, edx, argument);

      if (!bsi_set_safe_rect_hook_installed || bsi_safe_rects.empty())
      {
         return;
      }

      // Forget the UIs that were closed, as their memory could be re-used
      void** uis = GetBSIMember<void**>(manager, bsi_ui_manager_uis_offset);
      const int uis_count = GetBSIMember<int>(manager, bsi_ui_manager_uis_count_offset);
      void** uis_end = uis + (uis && uis_count > 0 ? uis_count : 0);
      std::erase_if(bsi_safe_rects, [uis, uis_end](const BSISafeRect& safe_rect) { return std::find(uis, uis_end, safe_rect.ui) == uis_end; });

      if (!updates_viewports)
      {
         return;
      }

      for (const BSISafeRect& safe_rect : bsi_safe_rects)
      {
         if (GetBSIMember<void*>(safe_rect.ui, bsi_ui_movie_offset) != safe_rect.movie)
         {
            continue;
         }

         float rect[4] = { safe_rect.rect[0], safe_rect.rect[1], safe_rect.rect[2], safe_rect.rect[3] };
         // Keep the safe rect at the same place relative to the screen if the game didn't set it again after a resize (e.g. after moving to a display with a different aspect ratio)
         if (safe_rect.render_target_size[0] > 0 && safe_rect.render_target_size[1] > 0
            && (safe_rect.render_target_size[0] != render_target_size[0] || safe_rect.render_target_size[1] != render_target_size[1]))
         {
            const float x_scale = static_cast<float>(render_target_size[0]) / static_cast<float>(safe_rect.render_target_size[0]);
            const float y_scale = static_cast<float>(render_target_size[1]) / static_cast<float>(safe_rect.render_target_size[1]);
            rect[0] *= x_scale;
            rect[1] *= y_scale;
            rect[2] *= x_scale;
            rect[3] *= y_scale;
         }

         // The function only reads the UI from its object
         void* owner[bsi_safe_rect_owner_ui_offset / sizeof(void*) + 1] = {};
         owner[bsi_safe_rect_owner_ui_offset / sizeof(void*)] = safe_rect.ui;
         reinterpret_cast<BSISetSafeRectFn>(&BSISetSafeRectOriginal)(owner, nullptr, rect[0], rect[1], rect[2], rect[3]);
      }
   }

   void __fastcall BSIUITickHook(void* manager, void* edx, float delta_time)
   {
      int render_target_size[2] = {};
      if (manager == *bsi_ui_manager && GetBSIMember<int>(manager, bsi_ui_manager_initialized_offset) != 0 && GetBSIRenderTargetSize(manager, render_target_size))
      {
         const float max_scale = GetBSIUIMaxScale(static_cast<float>(render_target_size[1]));
         if (std::abs(*bsi_ui_max_scale - max_scale) > max_scale * 0.0001f
            || render_target_size[0] != bsi_ui_viewports_render_target_size[0] || render_target_size[1] != bsi_ui_viewports_render_target_size[1])
         {
            BSIUpdateViewportsHook(manager, nullptr, 0); // The same argument the game uses when the render target is set
         }
      }
      reinterpret_cast<BSIUITickFn>(&BSIUITickOriginal)(manager, edx, delta_time);
   }

   bool WriteBSIJump(std::byte* address, const void* target, size_t size)
   {
      // Jump to the detour, and fill the rest of the replaced instructions (nothing branches into them)
      uint8_t jump[8] = { 0xE9, 0x00, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90 };
      ASSERT_ONCE(size >= 5 && size <= std::size(jump));
      const int32_t jump_offset = static_cast<int32_t>(reinterpret_cast<intptr_t>(target) - reinterpret_cast<intptr_t>(address + 5));
      std::memcpy(&jump[1], &jump_offset, sizeof(jump_offset));
      return System::PatchMemory(address, jump, size);
   }

   void PatchBSIUIScale()
   {
      if (bsi_ui_hooks_attempted)
      {
         return;
      }
      bsi_ui_hooks_attempted = true;

      const std::vector<std::byte*> set_view_scale_mode_matches = System::ScanModuleForPattern(bsi_set_view_scale_mode_pattern);
      if (set_view_scale_mode_matches.size() == 1)
      {
         bsi_set_view_scale_mode_address = set_view_scale_mode_matches[0];
         std::memcpy(bsi_set_view_scale_mode_original_bytes, bsi_set_view_scale_mode_address, bsi_set_view_scale_mode_patch_size);
         bsi_set_view_scale_mode_resume = reinterpret_cast<DWORD>(bsi_set_view_scale_mode_address + bsi_set_view_scale_mode_patch_size);
         bsi_set_view_scale_mode_hook_installed = WriteBSIJump(bsi_set_view_scale_mode_address, reinterpret_cast<const void*>(&BSISetViewScaleModeHook), bsi_set_view_scale_mode_patch_size);
         ASSERT_ONCE(bsi_set_view_scale_mode_hook_installed);
      }
      else
      {
         reshade::log::message(reshade::log::level::warning, "BioShock Infinite Luma failed to find the UI scale mode function, the looting menu won't follow the UI Scale");
      }

      const std::vector<std::byte*> update_viewports_matches = System::ScanModuleForPattern(bsi_update_viewports_pattern);
      const std::vector<std::byte*> set_safe_rect_matches = System::ScanModuleForPattern(bsi_set_safe_rect_pattern);
      if (update_viewports_matches.size() != 1)
      {
         reshade::log::message(reshade::log::level::warning, "BioShock Infinite Luma failed to find the UI viewports update, UI Scale changes might misplace the HUD");
         return;
      }
      bsi_update_viewports_address = update_viewports_matches[0];
      std::memcpy(&bsi_ui_manager, bsi_update_viewports_address + bsi_ui_manager_address_offset, sizeof(bsi_ui_manager));
      std::memcpy(bsi_update_viewports_original_bytes, bsi_update_viewports_address, bsi_update_viewports_patch_size);
      // Set before the jumps are written, as the game could run them immediately
      bsi_update_viewports_resume = reinterpret_cast<DWORD>(bsi_update_viewports_address + bsi_update_viewports_patch_size);

      // Installed first, as the viewports detour re-applies the safe rects it collects
      if (set_safe_rect_matches.size() == 1)
      {
         bsi_set_safe_rect_address = set_safe_rect_matches[0];
         std::memcpy(bsi_set_safe_rect_original_bytes, bsi_set_safe_rect_address, bsi_set_safe_rect_patch_size);
         bsi_set_safe_rect_resume = reinterpret_cast<DWORD>(bsi_set_safe_rect_address + bsi_set_safe_rect_patch_size);
         bsi_set_safe_rect_hook_installed = WriteBSIJump(bsi_set_safe_rect_address, reinterpret_cast<const void*>(&BSISetSafeRectHook), bsi_set_safe_rect_patch_size);
         ASSERT_ONCE(bsi_set_safe_rect_hook_installed);
      }
      else
      {
         reshade::log::message(reshade::log::level::warning, "BioShock Infinite Luma failed to find the UI safe rect function, UI Scale changes might misplace the HUD");
      }

      bsi_update_viewports_hook_installed = WriteBSIJump(bsi_update_viewports_address, reinterpret_cast<const void*>(&BSIUpdateViewportsHook), bsi_update_viewports_patch_size);
      ASSERT_ONCE(bsi_update_viewports_hook_installed);
      if (!bsi_update_viewports_hook_installed)
      {
         return;
      }

      const std::vector<std::byte*> ui_tick_matches = System::ScanModuleForPattern(bsi_ui_tick_pattern);
      if (ui_tick_matches.size() == 1)
      {
         bsi_ui_tick_address = ui_tick_matches[0];
         std::memcpy(bsi_ui_tick_original_bytes, bsi_ui_tick_address, bsi_ui_tick_patch_size);
         bsi_ui_tick_resume = reinterpret_cast<DWORD>(bsi_ui_tick_address + bsi_ui_tick_patch_size);
         bsi_ui_tick_hook_installed = WriteBSIJump(bsi_ui_tick_address, reinterpret_cast<const void*>(&BSIUITickHook), bsi_ui_tick_patch_size);
         ASSERT_ONCE(bsi_ui_tick_hook_installed);
      }
      else
      {
         reshade::log::message(reshade::log::level::warning, "BioShock Infinite Luma failed to find the UI tick, UI Scale changes will only apply when the game updates its UI layout");
      }
   }

   // The detours jump into this dll, so the original code needs to be restored before it's unloaded
   void UnpatchBSIUIScale()
   {
      if (bsi_set_view_scale_mode_hook_installed)
      {
         System::PatchMemory(bsi_set_view_scale_mode_address, bsi_set_view_scale_mode_original_bytes, bsi_set_view_scale_mode_patch_size);
         bsi_set_view_scale_mode_hook_installed = false;
      }
      if (bsi_ui_tick_hook_installed)
      {
         System::PatchMemory(bsi_ui_tick_address, bsi_ui_tick_original_bytes, bsi_ui_tick_patch_size);
         bsi_ui_tick_hook_installed = false;
      }
      if (bsi_update_viewports_hook_installed)
      {
         System::PatchMemory(bsi_update_viewports_address, bsi_update_viewports_original_bytes, bsi_update_viewports_patch_size);
         bsi_update_viewports_hook_installed = false;
      }
      if (bsi_set_safe_rect_hook_installed)
      {
         System::PatchMemory(bsi_set_safe_rect_address, bsi_set_safe_rect_original_bytes, bsi_set_safe_rect_patch_size);
         bsi_set_safe_rect_hook_installed = false;
      }
   }

   // Called on present
   void UpdateBSIUIScale(float height)
   {
      if (!bsi_ui_max_scale_search_attempted)
      {
         bsi_ui_max_scale_search_attempted = true;
         const std::vector<std::byte*> matches = System::ScanModuleForPattern(bsi_ui_max_scale_pattern);
         if (matches.size() == 1)
         {
            std::memcpy(&bsi_ui_max_scale, matches[0] + bsi_ui_max_scale_address_offset, sizeof(bsi_ui_max_scale));
            PatchBSIUIScale();
         }
         else
         {
            reshade::log::message(reshade::log::level::warning, "BioShock Infinite Luma failed to find the UI scale limit, the UI won't scale with the resolution");
         }
      }
      if (!bsi_ui_max_scale || !(height > 0.f))
      {
         return;
      }

      // With the viewports detour, the limit is only set here once, for the UIs that start before the viewports are next updated
      if (bsi_update_viewports_hook_installed && bsi_ui_max_scale_initialized)
      {
         return;
      }
      bsi_ui_max_scale_initialized = true;
      *bsi_ui_max_scale = GetBSIUIMaxScale(height);
   }
}

// Target roughly 1080 AO rows at 4K and 8K, independently of aspect ratio.
static UINT XeGTAOScale(UINT height)
{
   return height >= 4320 ? 4u : height >= 2160 ? 2u : 1u;
}

// XeGTAO's intermediate textures, kept across frames
struct XeGTAOPassData
{
   std::array<ComPtr<ID3D11UnorderedAccessView>, XE_GTAO_DEPTH_MIP_LEVELS> prefilter_depths_uavs;
   ComPtr<ID3D11ShaderResourceView> prefilter_depths_srv;
   ComPtr<ID3D11UnorderedAccessView> main_pass_uav;
   ComPtr<ID3D11ShaderResourceView> main_pass_srv;
   ComPtr<ID3D11UnorderedAccessView> denoise_pass1_uav;
   ComPtr<ID3D11ShaderResourceView> denoise_pass1_srv;
   ComPtr<ID3D11BlendState> apply_blend_state;
   UINT width = 0;
   UINT height = 0;
};

// (Re)creates the textures if their size changed. Returns false if they couldn't be created.
bool UpdateXeGTAOResources(ID3D11Device* device, XeGTAOPassData& data, UINT width, UINT height)
{
   if (data.width == width && data.height == height)
      return true;

   XeGTAOPassData next;
   D3D11_TEXTURE2D_DESC tex_desc = {};
   tex_desc.Width = width;
   tex_desc.Height = height;
   tex_desc.MipLevels = XE_GTAO_DEPTH_MIP_LEVELS;
   tex_desc.ArraySize = 1;
   tex_desc.Format = DXGI_FORMAT_R32_FLOAT;
   tex_desc.SampleDesc.Count = 1;
   tex_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;

   // Prefiltered depth mips
   ComPtr<ID3D11Texture2D> tex;
   if (FAILED(device->CreateTexture2D(&tex_desc, nullptr, tex.put())) || FAILED(device->CreateShaderResourceView(tex.get(), nullptr, next.prefilter_depths_srv.put())))
      return false;
   D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
   uav_desc.Format = tex_desc.Format;
   uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
   for (size_t i = 0; i < next.prefilter_depths_uavs.size(); ++i)
   {
      uav_desc.Texture2D.MipSlice = UINT(i);
      if (FAILED(device->CreateUnorderedAccessView(tex.get(), &uav_desc, next.prefilter_depths_uavs[i].put())))
         return false;
   }

   // AO term and edges, of the main pass and of the first denoise pass (the second one writes into the game's AO texture)
   tex_desc.Format = DXGI_FORMAT_R8G8_UNORM;
   tex_desc.MipLevels = 1;
   if (FAILED(device->CreateTexture2D(&tex_desc, nullptr, tex.put())) ||
       FAILED(device->CreateUnorderedAccessView(tex.get(), nullptr, next.main_pass_uav.put())) ||
       FAILED(device->CreateShaderResourceView(tex.get(), nullptr, next.main_pass_srv.put())))
      return false;
   if (FAILED(device->CreateTexture2D(&tex_desc, nullptr, tex.put())) ||
       FAILED(device->CreateUnorderedAccessView(tex.get(), nullptr, next.denoise_pass1_uav.put())) ||
       FAILED(device->CreateShaderResourceView(tex.get(), nullptr, next.denoise_pass1_srv.put())))
      return false;

   next.width = width;
   next.height = height;
   data = std::move(next);
   return true;
}

struct GameDeviceDataBioshockSeries final : public GameDeviceData
{
   bool set_luma_settings_cbuffer = false; // This frame
   bool drew_tonemap = false;
   bool drew_fxaa = false;
   bool drew_fxaa_prev = false;

   // BS/BS2/Infinite fog
   bool copied_fog_background = false;
   com_ptr<ID3D11Texture2D> scene_texture;
   com_ptr<ID3D11ShaderResourceView> scene_texture_srv;

   XeGTAOPassData xegtao;
   ComPtr<ID3D11Buffer> xegtao_view_projection;
   bool copied_xegtao_view_projection = false;
   bool drew_xegtao = false;
   bool xegtao_lacked_view_projection = false; // This frame
   bool xegtao_view_projection_missing = false; // In the last frame that drew the tonemapper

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

   static bool DrawRemasteredXeGTAO(ID3D11Device* device, ID3D11DeviceContext* context, CommandListData& cmd_list_data, DeviceData& device_data)
   {
      if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 || !device_data.sampler_state_point)
         return false;

      // Hold references across a shader reload, without holding the lock while tracing the passes.
      std::shared_lock lock(s_mutex_shader_objects);
      const auto get_shader = [](const auto& shaders, uint32_t hash)
      {
         const auto it = shaders.find(hash);
         return it != shaders.end() ? it->second : decltype(it->second){};
      };
      const auto prefilter = get_shader(device_data.native_compute_shaders, CompileTimeStringHash("BS XeGTAO Prefilter Depths CS"));
      const auto main_pass = get_shader(device_data.native_compute_shaders, CompileTimeStringHash("BS XeGTAO Main Pass CS"));
      const auto denoise1 = get_shader(device_data.native_compute_shaders, CompileTimeStringHash("BS XeGTAO Denoise Pass 1 CS"));
      const auto denoise2 = get_shader(device_data.native_compute_shaders, CompileTimeStringHash("BS XeGTAO Denoise Pass 2 CS"));
      const auto vs = get_shader(device_data.native_vertex_shaders, CompileTimeStringHash("Copy VS"));
      const auto ps = get_shader(device_data.native_pixel_shaders, CompileTimeStringHash("BS XeGTAO Apply PS"));
      lock.unlock();
      if (!prefilter || !main_pass || !denoise1 || !denoise2 || !vs || !ps)
         return false;

      // Luma: The fog draw already has scene depth at t0 and the camera reconstruction constants at b0.
      ComPtr<ID3D11ShaderResourceView> depth;
      ComPtr<ID3D11RenderTargetView> scene;
      ComPtr<ID3D11Buffer> fog;
      context->PSGetShaderResources(0, 1, depth.put());
      context->OMGetRenderTargets(1, scene.put(), nullptr);
      com_ptr<ID3D11DeviceContext1> context1;
      UINT first_constant = 0, constant_count = 0;
      if (SUCCEEDED(context->QueryInterface(&context1)))
         context1->PSGetConstantBuffers1(0, 1, fog.put(), &first_constant, &constant_count);
      else
         context->PSGetConstantBuffers(0, 1, fog.put());
      if (!depth || !scene || !fog)
         return false;

      D3D11_SHADER_RESOURCE_VIEW_DESC depth_desc;
      D3D11_RENDER_TARGET_VIEW_DESC scene_desc;
      depth->GetDesc(&depth_desc);
      scene->GetDesc(&scene_desc);
      if (depth_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || depth_desc.Texture2D.MostDetailedMip != 0 ||
          scene_desc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || scene_desc.Texture2D.MipSlice != 0)
         return false;

      // Skip reflections and partial views. The final pass resolves visibility at scene resolution.
      uint4 depth_size, scene_size;
      DXGI_FORMAT format;
      GetResourceInfo(depth.get(), depth_size, format);
      GetResourceInfo(scene.get(), scene_size, format);
      const UINT width = scene_size.x;
      const UINT height = scene_size.y;
      D3D11_VIEWPORT viewport = {};
      UINT viewport_count = 1;
      context->RSGetViewports(&viewport_count, &viewport);
      if (width != depth_size.x || height != depth_size.y || width != device_data.output_resolution.x || height != device_data.output_resolution.y ||
          viewport_count != 1 || viewport.TopLeftX != 0 || viewport.TopLeftY != 0 || viewport.Width != width || viewport.Height != height)
         return false;

      auto& ao = GetGameDeviceData(device_data).xegtao;
      const UINT scale = XeGTAOScale(height);
      if (!UpdateXeGTAOResources(device, ao, (width + scale - 1) / scale, (height + scale - 1) / scale))
         return false;
      if (!ao.apply_blend_state)
      {
         D3D11_BLEND_DESC desc = {};
         auto& rt = desc.RenderTarget[0];
         rt.BlendEnable = TRUE;
         rt.SrcBlend = D3D11_BLEND_ZERO;
         rt.DestBlend = D3D11_BLEND_SRC_COLOR;
         rt.BlendOp = D3D11_BLEND_OP_ADD;
         rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
         rt.DestBlendAlpha = D3D11_BLEND_ONE;
         rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
         rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
         if (FAILED(device->CreateBlendState(&desc, ao.apply_blend_state.put())))
            return false;
      }

      DrawStateStack<DrawStateStackType::FullGraphics> graphics_state;
      graphics_state.Cache(context, device_data.uav_max_count);
      DrawStateStack<DrawStateStackType::Compute> compute_state;
      compute_state.Cache(context, device_data.uav_max_count);
      ID3D11Buffer* const fog_cb = fog.get();
      ID3D11SamplerState* const sampler = device_data.sampler_state_point.get();
      if (first_constant)
         context1->CSSetConstantBuffers1(0, 1, &fog_cb, &first_constant, &constant_count);
      else
         context->CSSetConstantBuffers(0, 1, &fog_cb);
      context->CSSetSamplers(0, 1, &sampler);
      SetLumaConstantBuffers(context, cmd_list_data, device_data, reshade::api::shader_stage::pixel | reshade::api::shader_stage::compute, LumaConstantBufferType::LumaSettings);

      const auto dispatch = [&](ID3D11ComputeShader* cs, const char* name, ID3D11ShaderResourceView* input, ID3D11UnorderedAccessView* const* outputs, UINT count, UINT tile_width, UINT tile_height)
      {
         const UINT groups_x = (ao.width + tile_width - 1) / tile_width;
         const UINT groups_y = (ao.height + tile_height - 1) / tile_height;
         context->CSSetShader(cs, nullptr, 0);
         context->CSSetShaderResources(0, 1, &input);
         context->CSSetUnorderedAccessViews(0, count, outputs, nullptr);
         context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(context, name, groups_x, groups_y, 1);
#endif
         static constexpr ID3D11UnorderedAccessView* null_uavs[XE_GTAO_DEPTH_MIP_LEVELS] = {};
         context->CSSetUnorderedAccessViews(0, count, null_uavs, nullptr);
      };

      ID3D11UnorderedAccessView* mips[XE_GTAO_DEPTH_MIP_LEVELS];
      for (size_t i = 0; i < XE_GTAO_DEPTH_MIP_LEVELS; ++i)
         mips[i] = ao.prefilter_depths_uavs[i].get();
      ID3D11UnorderedAccessView* const main_uav = ao.main_pass_uav.get();
      ID3D11UnorderedAccessView* const denoise_uav = ao.denoise_pass1_uav.get();
      dispatch(prefilter.get(), "XeGTAO Prefilter Depths", depth.get(), mips, XE_GTAO_DEPTH_MIP_LEVELS, 16, 16);
      // The main pass measures occluders in scene pixels
      ID3D11ShaderResourceView* const scene_depth = depth.get();
      context->CSSetShaderResources(1, 1, &scene_depth);
      dispatch(main_pass.get(), "XeGTAO Main", ao.prefilter_depths_srv.get(), &main_uav, 1, XE_GTAO_NUMTHREADS_X, XE_GTAO_NUMTHREADS_Y);
      dispatch(denoise1.get(), "XeGTAO Denoise 1", ao.main_pass_srv.get(), &denoise_uav, 1, XE_GTAO_NUMTHREADS_X * 2, XE_GTAO_NUMTHREADS_Y);
      // Luma: The remasters have no native AO target. Reuse the main pass texture for the final visibility.
      dispatch(denoise2.get(), "XeGTAO Denoise 2", ao.denoise_pass1_srv.get(), &main_uav, 1, XE_GTAO_NUMTHREADS_X * 2, XE_GTAO_NUMTHREADS_Y);
      compute_state.Restore(context);

      const std::array depth_srvs = { depth.get(), ao.prefilter_depths_srv.get() };
      context->PSSetShaderResources(1, 2, depth_srvs.data());
      DrawCustomPixelShader(context, device_data.default_depth_stencil_state.get(), ao.apply_blend_state.get(), sampler, vs.get(), ps.get(),
         ao.main_pass_srv.get(), scene.get(), width, height, false, "XeGTAO Apply");
      graphics_state.Restore(context);
      return true;
   }

   void OnInit(bool async) override
   {
      // OnInit runs on every addon reload. Register the game defines only once.
      const bool has_bioshock_defines = std::any_of(shader_defines_data.begin(), shader_defines_data.end(), [](const ShaderDefineData& data) {
         return std::strcmp(data.default_data.GetName(), "GAME_BIOSHOCK") == 0;
      });
      if (!has_bioshock_defines)
      {
         // Other games don't need these. BS2 uses "SetDeviceGammaRamp" and defaults to 1.2 (current Windows 11 ignores it). BS1 uses "IDXGIOutput::SetGammaControl" but defaults to a neutral value. BSI doesn't seem to use either.
         const bool is_bs2 = bioshock_game == BioShockGame::BioShock_2_Remastered;
         std::vector<ShaderDefineData> game_shader_defines_data = {
            {"TONEMAP_TYPE", '1', true, false, "0 - SDR: Vanilla\n1 - SDR/HDR: Vanilla+\n2 - HDR: Untonemapped", 2},
            {"ALLOW_FXAA", '1', true, false, "Allows disabling the game's FXAA implementation", 1},
            {"ENABLE_LUMA", '1', true, false, "Allow disabling the mod's improvements to the game's look", 1},
            {"ENABLE_IMPROVED_BLOOM", '1', true, false, "BS2: Reduces pixelation when downsampling bloom.", 1},
            {"ENABLE_HDR_BOOST", '1', true, false, "Enable a faint HDR boosting effect", 1},
            {"FIX_BLOOM_BLUR", '1', true, false, "BS1/BS2: Reduces bloom in shadows and midtones while compensating through brightness to retain shadow visibility.", 1},
            {"ENABLE_COLOR_GRADING", '1', true, false, "Allows disabling the color grading LUT (some other color filters might still get applied)", 1},
            {"DISABLE_BLACK_BARS", '1', true, false,
            "Disable broken black bars in UltraWide in BioShock 2, given that they only cover an horizontal part of the screen, leaving the vertical view visible.\nThis will remove them from 16:9 too.\nIt will also remove some other black UI elements, but it may not be a significant issue", 1},
            {"LUT_SAMPLING_ERROR_EMULATION_MODE", '1', true, !is_bs2,
            "BioShock 2 Remastered had a bug in the color grading shader that accidentally boosted contrast and clipped both shadow and highlight."
            "\nLuma fixes that, however without the bug shadows are fairly raised, so this attempts to emulate the error without clipping detail."
            "\nThe emulation matches the original contrast in gamma space, softening it near black.", 1},
            {"DEFAULT_GAMMA_RAMP_EMULATION_MODE", '0', true, !is_bs2,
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
         }
         game_shader_defines_data.push_back({ "XE_GTAO_QUALITY", '2', true, false, "0 - Low\n1 - Medium\n2 - High\n3 - Very High\n4 - Ultra", 4 });
         game_shader_defines_data.push_back({ "VISIBILITY_BITMASK", '1', true, false, "Use finite thickness for XeGTAO occluders to reduce dark halos behind railings and pipes. Set to 0 for the original GTAO horizons.", 1 });
         if (bioshock_game == BioShockGame::BioShock_Infinite)
         {
            game_shader_defines_data.push_back({ "DISABLE_LENS_DIRT", '0', true, false, "Disables lens dirt.", 1 });
         }

         shader_defines_data.append_range(game_shader_defines_data);
      }
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('2');
      GetShaderDefineData(GAMUT_MAPPING_TYPE_HASH).SetDefaultValue('1'); // Enable it, especially given the fog correction generating wild colors

      GetShaderDefineData(TEST_SDR_HDR_SPLIT_VIEW_MODE_NATIVE_IMPL_HASH).SetDefaultValue('1'); // The game just clipped, so HDR is an extension of SDR (except for some shaders that we adjust)

      // XeGTAO
      {
         const char* source = bioshock_game == BioShockGame::BioShock_Infinite ? "Luma_BSI_XeGTAO" : "Luma_BS_XeGTAO";
         if (bioshock_game != BioShockGame::BioShock_Infinite)
            native_shaders_definitions.emplace(CompileTimeStringHash("BS XeGTAO Apply PS"), ShaderDefinition{ source, reshade::api::pipeline_subobject_type::pixel_shader, nullptr, "apply_ps", { { "XE_GTAO_APPLY_PS", "1" } } });
         native_shaders_definitions.emplace(CompileTimeStringHash("BS XeGTAO Prefilter Depths CS"), ShaderDefinition{ source, reshade::api::pipeline_subobject_type::compute_shader, nullptr, "prefilter_depths16x16_cs" });
         native_shaders_definitions.emplace(CompileTimeStringHash("BS XeGTAO Main Pass CS"), ShaderDefinition{ source, reshade::api::pipeline_subobject_type::compute_shader, nullptr, "main_pass_cs" });
         native_shaders_definitions.emplace(CompileTimeStringHash("BS XeGTAO Denoise Pass 1 CS"), ShaderDefinition{ source, reshade::api::pipeline_subobject_type::compute_shader, nullptr, "denoise_pass_cs", { { "XE_GTAO_FINAL_APPLY", "0" } } });
         native_shaders_definitions.emplace(CompileTimeStringHash("BS XeGTAO Denoise Pass 2 CS"), ShaderDefinition{ source, reshade::api::pipeline_subobject_type::compute_shader, nullptr, "denoise_pass_cs", { { "XE_GTAO_FINAL_APPLY", "1" } } });
         if (bioshock_game == BioShockGame::BioShock_Infinite)
         {
            native_shaders_definitions.emplace(CompileTimeStringHash("BSI XeGTAO Reduced Denoise CS"), ShaderDefinition{ source, reshade::api::pipeline_subobject_type::compute_shader, nullptr, "denoise_pass_cs", { { "XE_GTAO_FINAL_APPLY", "2" } } });
            native_shaders_definitions.emplace(CompileTimeStringHash("BSI XeGTAO Upsample CS"), ShaderDefinition{ source, reshade::api::pipeline_subobject_type::compute_shader, nullptr, "upsample_cs", { { "XE_GTAO_FINAL_APPLY", "1" } } });
         }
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
         // Luma: Keep mip 0 narrow so small highlights survive the threshold. Start the glow at mip 1 (sigma 6 at 1440p).
         g_bloom_sigmas[0] = 1.5f;
         g_bloom_sigmas[1] = 3.0f;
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
      bool smaa_enabled;
      if (reshade::get_config_value(runtime, NAME, "SMAAEnable", smaa_enabled))
         cb_luma_global_settings.GameSettings.SMAAEnabled = smaa_enabled;
      reshade::get_config_value(runtime, NAME, "BloomIntensity", cb_luma_global_settings.GameSettings.BloomIntensity);
      reshade::get_config_value(runtime, NAME, "BloomRadius", cb_luma_global_settings.GameSettings.BloomRadius);
      reshade::get_config_value(runtime, NAME, "LumaBloomEnable", g_luma_bloom_enable);

      reshade::get_config_value(runtime, NAME, "XeGTAOEnable", g_xegtao_enable);
      if (bioshock_game != BioShockGame::BioShock_Infinite)
      {
         reshade::get_config_value(runtime, NAME, "XeGTAOIntensity", cb_luma_global_settings.GameSettings.XeGTAOIntensity);
         reshade::get_config_value(runtime, NAME, "XeGTAORadius", cb_luma_global_settings.GameSettings.XeGTAORadius);
      }
      else
      {
         reshade::get_config_value(runtime, NAME, "LensFlareEnable", g_lens_flare_enable);
         reshade::get_config_value(runtime, NAME, "UIScale", bsi_ui_scale);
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

      if (ImGui::CheckboxFlags("SMAA", &cb_luma_global_settings.GameSettings.SMAAEnabled, 1u))
         reshade::set_config_value(runtime, NAME, "SMAAEnable", cb_luma_global_settings.GameSettings.SMAAEnabled);
      DrawResetButton(cb_luma_global_settings.GameSettings.SMAAEnabled, default_luma_global_game_settings.SMAAEnabled, "SMAAEnable", runtime);

      if (ImGui::Checkbox("Luma Bloom", &g_luma_bloom_enable))
         reshade::set_config_value(runtime, NAME, "LumaBloomEnable", g_luma_bloom_enable);
      DrawResetButton(g_luma_bloom_enable, false, "LumaBloomEnable", runtime);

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

      const bool is_infinite = bioshock_game == BioShockGame::BioShock_Infinite;
      if (ImGui::Checkbox("XeGTAO", &g_xegtao_enable))
         reshade::set_config_value(runtime, NAME, "XeGTAOEnable", g_xegtao_enable);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip(is_infinite ? "Requires the game's Ambient Occlusion enabled." :
            "Experimental. Applies ambient occlusion to the lit scene before fog. It can also darken particles drawn earlier.\nRequires a fog draw, even if fog intensity is set to zero.");
      if (is_infinite && g_xegtao_enable && GetGameDeviceData(device_data).xegtao_view_projection_missing)
      {
         ImGui::SameLine();
         ImGui::PushID("XeGTAO View Projection Warning");
         ImGui::BeginDisabled();
         ImGui::SmallButton(ICON_FK_WARNING);
         ImGui::EndDisabled();
         ImGui::PopID();
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("XeGTAO couldn't find the camera projection this frame, so it estimated the field of view from the game's AO parameters.\nAO might be slightly off, especially towards the screen edges.");
      }
      DrawResetButton(g_xegtao_enable, false, "XeGTAOEnable", runtime);

      if (!is_infinite && g_xegtao_enable)
      {
         auto& settings = cb_luma_global_settings.GameSettings;
         if (ImGui::SliderFloat("XeGTAO Intensity", &settings.XeGTAOIntensity, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
            reshade::set_config_value(runtime, NAME, "XeGTAOIntensity", settings.XeGTAOIntensity);
         DrawResetButton(settings.XeGTAOIntensity, default_luma_global_game_settings.XeGTAOIntensity, "XeGTAOIntensity", runtime);
         if (ImGui::SliderFloat("XeGTAO Radius", &settings.XeGTAORadius, 1.f, 150.f, "%.1f", ImGuiSliderFlags_AlwaysClamp))
            reshade::set_config_value(runtime, NAME, "XeGTAORadius", settings.XeGTAORadius);
         DrawResetButton(settings.XeGTAORadius, default_luma_global_game_settings.XeGTAORadius, "XeGTAORadius", runtime);
      }

      if (is_infinite)
      {
         if (ImGui::Checkbox("Lens Flare", &g_lens_flare_enable))
           reshade::set_config_value(runtime, NAME, "LensFlareEnable", g_lens_flare_enable);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Allows disabling the game's lens flare effect.");
         DrawResetButton(g_lens_flare_enable, true, "LensFlareEnable", runtime);

         if (ImGui::SliderFloat("UI Scale", &bsi_ui_scale, 0.5f, 1.5f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
            reshade::set_config_value(runtime, NAME, "UIScale", bsi_ui_scale);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("The game's HUD and subtitles were drawn at a fixed pixel size, so they got smaller on screen as the resolution went up.\nLuma scales them with the vertical resolution instead, so they keep the same size on screen at any resolution.\nThe looting menu, which the game scaled to fit the screen, follows the same scale.\n1 is the size they had at 1080p, 1.5 the one they had at 720p (the same proportion as the other menus).");
         DrawResetButton(bsi_ui_scale, 1.f, "UIScale", runtime);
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

#if DEVELOPMENT || TEST
      ASSERT_ONCE_MSG(!original_shader_hashes.Contains(pixel_shader_hashes_UnhandledTonemap), "An unhandled tone map permutation was drawn, dump and add it");
#endif

      // Shaders patched in place (e.g. fog) read the Luma settings, but only custom passes set them, so set them on the first draw of each frame.
      // The game doesn't use their slot, so they stay bound for the following draws.
      if (!game_device_data.set_luma_settings_cbuffer && cmd_list_data.is_primary)
      {
         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);
         game_device_data.set_luma_settings_cbuffer = true;

#if DEVELOPMENT
         cmd_list_data.display_encoding = DisplayEncodingType::Linear;
#endif
      }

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

      // The occlusion queries use the scene's view-projection matrix. UE3 overwrites VS b1 before AO runs.
      if (g_xegtao_enable && !game_device_data.copied_xegtao_view_projection && original_shader_hashes.Contains(vertex_shader_hashes_BSI_occlusion_query))
      {
         ComPtr<ID3D11Buffer> view_projection;
         native_device_context->VSGetConstantBuffers(1, 1, view_projection.put());
         if (view_projection)
         {
            auto& copy = game_device_data.xegtao_view_projection;
            D3D11_BUFFER_DESC desc = {}, copy_desc = {};
            view_projection->GetDesc(&desc);
            if (copy)
               copy->GetDesc(&copy_desc);
            if (desc.ByteWidth != copy_desc.ByteWidth)
            {
               copy_desc = {};
               copy_desc.ByteWidth = desc.ByteWidth;
               copy_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
               native_device->CreateBuffer(&copy_desc, nullptr, copy.put());
            }
            if (copy)
            {
               native_device_context->CopyResource(copy.get(), view_projection.get());
               game_device_data.copied_xegtao_view_projection = true;
            }
         }
      }

      if (original_shader_hashes.Contains(compute_shader_hashes_AO_main_pass))
      {
         if (g_xegtao_enable && custom_shaders_enabled)
         {
            const auto get_compute_shader = [&](uint32_t hash) -> ID3D11ComputeShader*
            {
               const auto it = device_data.native_compute_shaders.find(hash);
               return it != device_data.native_compute_shaders.end() ? it->second.get() : nullptr;
            };
            ID3D11ComputeShader* const cs_prefilter_depths = get_compute_shader(CompileTimeStringHash("BS XeGTAO Prefilter Depths CS"));
            ID3D11ComputeShader* const cs_main_pass = get_compute_shader(CompileTimeStringHash("BS XeGTAO Main Pass CS"));
            ID3D11ComputeShader* const cs_denoise_pass1 = get_compute_shader(CompileTimeStringHash("BS XeGTAO Denoise Pass 1 CS"));
            const UINT output_width = UINT(device_data.output_resolution.x);
            const UINT output_height = UINT(device_data.output_resolution.y);
            const UINT scale = XeGTAOScale(output_height);
            const UINT width = (output_width + scale - 1) / scale;
            const UINT height = (output_height + scale - 1) / scale;
            ID3D11ComputeShader* const cs_denoise_pass2 = get_compute_shader(scale > 1 ? CompileTimeStringHash("BSI XeGTAO Reduced Denoise CS") : CompileTimeStringHash("BS XeGTAO Denoise Pass 2 CS"));
            ID3D11ComputeShader* const cs_upsample = scale > 1 ? get_compute_shader(CompileTimeStringHash("BSI XeGTAO Upsample CS")) : nullptr;
            auto& xegtao = game_device_data.xegtao;
            // The shaders compile asynchronously: until they are ready (or if the textures can't be created), the vanilla AO runs, its denoise passes included
            if (cs_prefilter_depths && cs_main_pass && cs_denoise_pass1 && cs_denoise_pass2 && (scale == 1 || cs_upsample) && device_data.sampler_state_point && UpdateXeGTAOResources(native_device, xegtao, width, height))
            {
               // Original binds:
               // t0 - depth - r32f
               // t1 - normal - rgba8unorm
               // u0 - out - rgba8unorm
               // s0 - point wrap

               // Backup the Out UAV and the Normal SRV since we will override them,
               // before we will need them.
               ComPtr<ID3D11UnorderedAccessView> uav_original;
               native_device_context->CSGetUnorderedAccessViews(0, 1, uav_original.put());
               ComPtr<ID3D11ShaderResourceView> srv_normal;
               native_device_context->CSGetShaderResources(1, 1, srv_normal.put());

               ComPtr<ID3D11ShaderResourceView> scene_depth, original_srv2;
               if (scale > 1)
               {
                  native_device_context->CSGetShaderResources(0, 1, scene_depth.put());
                  native_device_context->CSGetShaderResources(2, 1, original_srv2.put());
               }

               // Luma: Clamp the depth taps at screen edges without interpolating across depth discontinuities.
               ComPtr<ID3D11SamplerState> original_sampler;
               native_device_context->CSGetSamplers(0, 1, original_sampler.put());
               ID3D11SamplerState* const point_clamp = device_data.sampler_state_point.get();
               native_device_context->CSSetSamplers(0, 1, &point_clamp);

               // XeGTAOPrefilterDepths16x16 pass
               //

               std::array<ID3D11UnorderedAccessView*, XE_GTAO_DEPTH_MIP_LEVELS> uav_prefilter_depths;
               for (size_t i = 0; i < uav_prefilter_depths.size(); ++i)
               {
                  uav_prefilter_depths[i] = xegtao.prefilter_depths_uavs[i].get();
               }
               native_device_context->CSSetUnorderedAccessViews(0, uav_prefilter_depths.size(), uav_prefilter_depths.data(), nullptr);
               native_device_context->CSSetShader(cs_prefilter_depths, nullptr, 0);

               native_device_context->Dispatch((width + 16 - 1) / 16, (height + 16 - 1) / 16, 1);

               // Unbind the depth mips, as the next pass reads them.
               static constexpr std::array<ID3D11UnorderedAccessView*, XE_GTAO_DEPTH_MIP_LEVELS> uav_nulls_prefilter_depths_pass = {};
               native_device_context->CSSetUnorderedAccessViews(0, uav_nulls_prefilter_depths_pass.size(), uav_nulls_prefilter_depths_pass.data(), nullptr);

               //

               // XeGTAOMainPass pass
               //

               // Bindings.
               ID3D11UnorderedAccessView* const uav_main_pass = xegtao.main_pass_uav.get();
               native_device_context->CSSetUnorderedAccessViews(0, 1, &uav_main_pass, nullptr);
               native_device_context->CSSetShader(cs_main_pass, nullptr, 0);
               ComPtr<ID3D11Buffer> original_cb1;
               native_device_context->CSGetConstantBuffers(1, 1, original_cb1.put());
               ID3D11Buffer* const view_projection = game_device_data.copied_xegtao_view_projection ? game_device_data.xegtao_view_projection.get() : nullptr;
               native_device_context->CSSetConstantBuffers(1, 1, &view_projection);
               const std::array srvs_main_pass = { xegtao.prefilter_depths_srv.get(), srv_normal.get() };
               native_device_context->CSSetShaderResources(0, srvs_main_pass.size(), srvs_main_pass.data());

               native_device_context->Dispatch((width + XE_GTAO_NUMTHREADS_X - 1) / XE_GTAO_NUMTHREADS_X, (height + XE_GTAO_NUMTHREADS_Y - 1) / XE_GTAO_NUMTHREADS_Y, 1);

               //

               // Doing 2 XeGTAODenoisePass passes correspond to "Denoising level: Medium" from the XeGTAO demo.

               // XeGTAODenoisePass1 pass
               //

               // Bindings.
               ID3D11UnorderedAccessView* const uav_denoise_pass1 = xegtao.denoise_pass1_uav.get();
               native_device_context->CSSetUnorderedAccessViews(0, 1, &uav_denoise_pass1, nullptr);
               native_device_context->CSSetShader(cs_denoise_pass1, nullptr, 0);
               ID3D11ShaderResourceView* const srv_main_pass = xegtao.main_pass_srv.get();
               native_device_context->CSSetShaderResources(0, 1, &srv_main_pass);

               native_device_context->Dispatch((width + (XE_GTAO_NUMTHREADS_X * 2) - 1) / (XE_GTAO_NUMTHREADS_X * 2), (height + XE_GTAO_NUMTHREADS_Y - 1) / XE_GTAO_NUMTHREADS_Y, 1);

               //

               // XeGTAODenoisePass2 pass
               //

               // Bindings.
               // At reduced resolution, reuse the main AO texture and resolve into the game's UAV afterwards.
               ID3D11ShaderResourceView* const null_srv = nullptr;
               native_device_context->CSSetShaderResources(0, 1, &null_srv);
               ID3D11UnorderedAccessView* const denoise_output = scale > 1 ? uav_main_pass : uav_original.get();
               native_device_context->CSSetUnorderedAccessViews(0, 1, &denoise_output, nullptr);
               native_device_context->CSSetShader(cs_denoise_pass2, nullptr, 0);
               ID3D11ShaderResourceView* const srv_denoise_pass1 = xegtao.denoise_pass1_srv.get();
               native_device_context->CSSetShaderResources(0, 1, &srv_denoise_pass1);

               native_device_context->Dispatch((width + (XE_GTAO_NUMTHREADS_X * 2) - 1) / (XE_GTAO_NUMTHREADS_X * 2), (height + XE_GTAO_NUMTHREADS_Y - 1) / XE_GTAO_NUMTHREADS_Y, 1);

               //

               if (scale > 1)
               {
                  native_device_context->CSSetUnorderedAccessViews(0, 1, &uav_original, nullptr);
                  native_device_context->CSSetShader(cs_upsample, nullptr, 0);
                  const std::array inputs = { srv_main_pass, scene_depth.get(), xegtao.prefilter_depths_srv.get() };
                  native_device_context->CSSetShaderResources(0, 3, inputs.data());
                  native_device_context->Dispatch((output_width + 7) / 8, (output_height + 7) / 8, 1);
                  const std::array restore = { srv_denoise_pass1, srv_normal.get(), original_srv2.get() };
                  native_device_context->CSSetShaderResources(0, 3, restore.data());
               }
               native_device_context->CSSetConstantBuffers(1, 1, &original_cb1);
               native_device_context->CSSetSamplers(0, 1, &original_sampler);

               Trace::Marker(native_device_context, "GTAO");

               game_device_data.drew_xegtao = true;
               game_device_data.xegtao_lacked_view_projection |= !game_device_data.copied_xegtao_view_projection;
               return DrawOrDispatchOverrideType::Replaced;
            }
         }

         return DrawOrDispatchOverrideType::None;
      }

      // The vanilla denoise passes are replaced by XeGTAO's, unless the vanilla AO ran
      if (game_device_data.drew_xegtao && (original_shader_hashes.Contains(compute_shader_hashes_AO_denoise_pass1) || original_shader_hashes.Contains(compute_shader_hashes_AO_denoise_pass2)))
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

         // Luma: Apply AO once before the fog background copy, even when fog correction or fog itself is off.
         if (bioshock_game != BioShockGame::BioShock_Infinite && g_xegtao_enable && !game_device_data.drew_xegtao &&
             cb_luma_global_settings.GameSettings.XeGTAOIntensity > 0.f && GetShaderDefineCompiledNumericalValue(char_ptr_crc32("ENABLE_LUMA")))
            game_device_data.drew_xegtao = DrawRemasteredXeGTAO(native_device, native_device_context, cmd_list_data, device_data);

         // Use the original shader if we have vanilla settings, it's faster
         if (cb_luma_global_settings.GameSettings.FogCorrectionIntensity == 0.f && cb_luma_global_settings.GameSettings.FogIntensity == 1.f)
         {
            // An original shader patched in place can still need the Luma settings, so keep the replacement bound in that case.
            bool patched_in_place = false;
            {
               const std::shared_lock lock(s_mutex_generic);
               const auto pipeline = device_data.pipeline_cache_by_pipeline_handle.find(cmd_list_data.pipeline_state_original_pixel_shader.handle);
               patched_in_place = pipeline != device_data.pipeline_cache_by_pipeline_handle.end() && pipeline->second && pipeline->second->patch_application_mode == Shader::PatchApplicationMode::Inplace;
            }
            if (!patched_in_place)
               return use_original_fog();
         }

         // No need to copy the scene background if we won't be correcting it
         if (cb_luma_global_settings.GameSettings.FogCorrectionIntensity == 0.f ||
             cb_luma_global_settings.GameSettings.FogIntensity == 0.f ||
             !GetShaderDefineCompiledNumericalValue(char_ptr_crc32("ENABLE_LUMA")))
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
         const bool is_infinite = bioshock_game == BioShockGame::BioShock_Infinite;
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
         const bool do_luma_bloom = g_luma_bloom_enable && (custom_shaders_enabled || bioshock_game == BioShockGame::BioShock_Infinite);
         if (do_luma_bloom)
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
         // Skip SMAA if there's no custom shaders unless FXAA is disabled (otherwise we'd apply AA twice)
         const bool do_smaa = cb_luma_global_settings.GameSettings.SMAAEnabled && (custom_shaders_enabled || !cb_luma_global_settings.GameSettings.FXAAActive);
         // BS1/2 don't tonemap so our enhanced bloom would clip, skip it if we have no custom shaders with tonemapping
         const bool do_luma_bloom = g_luma_bloom_enable && (custom_shaders_enabled || bioshock_game == BioShockGame::BioShock_Infinite);

         ComPtr<ID3D11ShaderResourceView> scene;
         if (do_smaa || do_luma_bloom)
            native_device_context->PSGetShaderResources(0, 1, scene.put());

         if (do_luma_bloom && scene)
         {
            ComPtr<ID3D11Buffer> cb_original;
            native_device_context->PSGetConstantBuffers(0, 1, cb_original.put());
            native_device_context->PSSetConstantBuffers(0, 1, &game_device_data.cb_bloom);

            ComPtr<ID3D11ShaderResourceView> srv_bloom;
            const int output_mip = bioshock_game == BioShockGame::BioShock_Infinite ? 1 : 0;
            DrawBloom(native_device, native_device_context, device_data, scene.get(), g_bloom_nmips, g_bloom_sigmas.data(), srv_bloom.put(), 1440, output_mip);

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
         if (do_smaa)
         {
            smaa_output = DrawSMAAToTexture(native_device, native_device_context, device_data, game_device_data.smaa, scene.get(), game_device_data.srv_depth.get());
            if (smaa_output)
            {
               native_device_context->PSSetShaderResources(0, 1, &smaa_output);
               game_device_data.drew_smaa = true;
               Trace::Marker(native_device_context, "SMAA");
            }
         }

#if DEVELOPMENT
         cmd_list_data.display_encoding = DisplayEncodingType::sRGB;
#endif

         game_device_data.drew_tonemap = true;
      }

      // FXAA (run at the end after DoF too, which is questionable, but whatever) (automatically skipped with SMAA)
      if (!game_device_data.drew_fxaa && original_shader_hashes.Contains(pixel_shader_hashes_AA))
      {
         game_device_data.drew_fxaa = true;

#if DEVELOPMENT
         // Just in case tonemapping was skipped for some reason
         cmd_list_data.display_encoding = DisplayEncodingType::sRGB;
#endif
      }

      return DrawOrDispatchOverrideType::None;
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      game_device_data.set_luma_settings_cbuffer = false;

      if (!game_device_data.copied_fog_background && game_device_data.scene_texture)
      {
         game_device_data.scene_texture_srv = nullptr;
         game_device_data.scene_texture = nullptr;
      }
      game_device_data.copied_fog_background = false;

      // Drop XeGTAO's textures once AO stops being drawn (e.g. in menus, or if disabled). They are recreated on the next draw.
      if (!game_device_data.drew_xegtao && (game_device_data.xegtao.width || game_device_data.xegtao_view_projection))
      {
         game_device_data.xegtao = {};
         game_device_data.xegtao_view_projection.reset();
      }
      game_device_data.copied_xegtao_view_projection = false;
      // Only judged in gameplay frames, as menus and loading screens might not draw the scene
      if (game_device_data.drew_tonemap)
         game_device_data.xegtao_view_projection_missing = game_device_data.drew_xegtao && game_device_data.xegtao_lacked_view_projection;
      game_device_data.xegtao_lacked_view_projection = false;

      if (!cb_luma_global_settings.GameSettings.SMAAEnabled)
      {
         if (game_device_data.smaa.srv)
         {
            game_device_data.smaa = {};
            ReleaseSMAAResources(device_data);
         }
         game_device_data.depth_copy_rtv.reset();
         game_device_data.srv_depth.reset();
      }
      if (!g_luma_bloom_enable && device_data.bloom.mip_count)
         device_data.bloom = {};

      if (game_device_data.drew_fxaa != game_device_data.drew_fxaa_prev)
      {
         cb_luma_global_settings.GameSettings.FXAAActive = game_device_data.drew_fxaa;
         device_data.cb_luma_global_settings_dirty = true;
      }

      game_device_data.drew_xegtao = false;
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
      else if (bioshock_game == BioShockGame::BioShock_Infinite)
      {
         UpdateBSIUIScale(device_data.output_resolution.y);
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

            reshade::api::format::r11g11b10_float, // Used by Bloom and maybe lens flare stuff, possibly by the whole game in BS1. Used by default in everything in BSI (see UseLowPrecisionColorBuffer=False FloatingPointRenderTargets=True to change them through config but it's useless)

            reshade::api::format::r32g32b32a32_float, // BSI uses 32bpc render targets for the scene and it's insane! So we restore them to 16bpc (note: this was likely due to config changes, it doesn't happen out of the box)

            reshade::api::format::r16g16b16a16_unorm, // BSI, like Thief 2014, use it for light shafts to avoid quantization, however they are linear space so they should be upgraded too
      };
      if (bioshock_game == BioShockGame::BioShock_Infinite)
      {
         enable_indirect_texture_format_upgrades = true; // Indirect is probably unnecessary but generally safer in BSI
         enable_chain_indirect_texture_format_upgrades = ChainTextureFormatUpgradesType::DirectDependencies;
         // The 256x16 grading atlas falls outside the swapchain-size filters, though we could use the classic 2D size filters for it, which might be faster. This is safer though.
         for (const uint32_t lut_builder_hash : { 0xD7DD02C1u, 0x11D99DB6u, 0x8589CB63u, 0x8BAF7857u, 0x293B954Du }) // See "pixel_shader_hashes_BSI_LUTBuilder"
         {
            auto_texture_format_upgrade_shader_hashes.try_emplace(lut_builder_hash, std::vector<uint8_t>{0}, std::vector<uint8_t>{});
         }

         // See "BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS" in shaders. Set it to off if we exclusively moved to upgrades by hash (e.g. the tonemapping shader would be the only required one, with bloom and light shafts as optional quality boosts)
         //
         // R8G8B8A8_TYPELESS textures are used on some GBuffers for light attenuation and toggle between SRGB and non SRGB views, if we upgrade them to FLOAT, we can't replicate the same behaviour,
         // so unless we patch ~100 lighting shaders from the game to manually do sRGB conversions, this is just easier (8bit is enough for shadow!).
         texture_upgrade_formats.erase(reshade::api::format::r8g8b8a8_typeless);
      }
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;
      enable_upgraded_texture_resource_copy_redirection = true; // Re-applied the default value. Not sure this is needed anyway.

      // The game does very funky stuff when trying to go FSE, even if we block it (it re-creates a lot of shaders and textures)
      force_borderless = true;

      // Default values
      default_luma_global_game_settings.FogCorrectionIntensity = (bioshock_game == BioShockGame::BioShock_Infinite) ? 0.5f : 1.f; // 0 is vanilla. Values between 0.75 and 1 as great defaults.
      default_luma_global_game_settings.FogIntensity = 1.f;
      g_xegtao_enable = bioshock_game == BioShockGame::BioShock_Infinite;
      default_luma_global_game_settings.XeGTAOIntensity = 0.6f;
      default_luma_global_game_settings.XeGTAORadius = 80.f; // Game units
      default_luma_global_game_settings.BloomIntensity = 1.0;
      default_luma_global_game_settings.BloomRadius = 0.75f; // 1 is vanilla, however it was too big and looks too blurry
      default_luma_global_game_settings.SMAAEnabled = true; // Enabled by default (Luma feature)
      default_luma_global_game_settings.FXAAActive = false; // Assume it's off by default (Game feature)
      cb_luma_global_settings.GameSettings = default_luma_global_game_settings;

#if DEVELOPMENT
      forced_shader_names.emplace(std::stoul("752E4518", nullptr, 16), "BS2_Clear");
      forced_shader_names.emplace(std::stoul("CDC5E7F5", nullptr, 16), "BS2_Bloom"); // Defined here as we don't override the PS
      forced_shader_names.emplace(std::stoul("97C3A15A", nullptr, 16), "BSI_LowHealthDarkFog");
      forced_shader_names.emplace(std::stoul("A7C57B99", nullptr, 16), "BSI_AdditiveOverlay");
      forced_shader_names.emplace(std::stoul("128F7767", nullptr, 16), "BSI_LowHealthOverlay");
      forced_shader_names.emplace(std::stoul("2AB84C9C", nullptr, 16), "BSI_ShieldOverlay");
      forced_shader_names.emplace(std::stoul("31335CB2", nullptr, 16), "BSI_ShieldOverlay");
      forced_shader_names.emplace(std::stoul("3F591B1A", nullptr, 16), "BSI_Vignette");
      forced_shader_names.emplace(std::stoul("AB4720F9", nullptr, 16), "BSI_Sepia");
      forced_shader_names.emplace(std::stoul("8C214B5B", nullptr, 16), "BSI_FullscreenSprite"); // Lens dirt and fake bloom
      forced_shader_names.emplace(std::stoul("14916827", nullptr, 16), "BSI_Cloud");
      forced_shader_names.emplace(std::stoul("3C1B9C22", nullptr, 16), "BSI_Cloud");
      forced_shader_names.emplace(std::stoul("030A954E", nullptr, 16), "BSI_UI_FixedColor");
      forced_shader_names.emplace(std::stoul("1DDEC583", nullptr, 16), "BSI_DecodeGBuffer");
      forced_shader_names.emplace(std::stoul("82625F73", nullptr, 16), "BSI_DirectionalLight");
      forced_shader_names.emplace(std::stoul("AD6F3F78", nullptr, 16), "BSI_SpotLight");
      forced_shader_names.emplace(std::stoul("669F2232", nullptr, 16), "BSI_SpotLight_LightFunction");
      forced_shader_names.emplace(std::stoul("6E30FF1B", nullptr, 16), "BSI_SpotLight_Unshadowed");
      forced_shader_names.emplace(std::stoul("D0DC2E58", nullptr, 16), "BSI_Bloom_Downscale1");
      forced_shader_names.emplace(std::stoul("C39285AF", nullptr, 16), "BSI_Bloom_Downscale2");
      forced_shader_names.emplace(std::stoul("6F4F1E8F", nullptr, 16), "BSI_Bloom_Downscale2");
      forced_shader_names.emplace(std::stoul("9113DE68", nullptr, 16), "BSI_Bloom_Downscale2");
      forced_shader_names.emplace(std::stoul("AD03A911", nullptr, 16), "BSI_Bloom_Downscale2");
#endif

      if (bioshock_game == BioShockGame::BioShock_Remastered)
      {
         pixel_shader_hashes_Bloom.pixel_shaders = { 0x7B7BEAFE, 0x79056D59, 0x7254CDB5, 0x36BF9602 };
         pixel_shader_hashes_Tonemap.pixel_shaders = { 0xD374DAEE };
#if DEVELOPMENT || TEST
         // The other tone map permutations in the shader cache (auto exposure, tone control map and other flags). No level seems to enable them.
         pixel_shader_hashes_UnhandledTonemap.pixel_shaders = {
            0x0039E7F5, 0x05CC4C0A, 0x0AEA0412, 0x0DCC0EB6, 0x169C78ED, 0x1BC2264A, 0x1C5BF52D, 0x1F0066FD,
            0x1F7AAEFD, 0x20807A42, 0x2588D65C, 0x27C49D90, 0x2CD04015, 0x2DE60F60, 0x2FD272F3, 0x30189B9A,
            0x38F991F2, 0x4010A1AC, 0x43C0E391, 0x45C6BF67, 0x46926794, 0x46AEC737, 0x46F476A1, 0x49401620,
            0x4F2FB2C8, 0x59168F32, 0x5A4685FB, 0x5ECCC243, 0x6870D76E, 0x6BB5B59C, 0x770A05F8, 0x7C5E0A10,
            0x7E629D35, 0x7F691F5A, 0x8050D6FA, 0x80FDD49A, 0x8DE144DB, 0x8EECF5C0, 0x915E9D60, 0x99EEC86F,
            0xA9D3A7B9, 0xB11FEAB5, 0xB486CE5D, 0xB4A6F90B, 0xB4CF1EBD, 0xBC0A76B2, 0xBCB48FD3, 0xCDA9BF3D,
            0xCF3FC875, 0xD38178A2, 0xDE6CE098, 0xDEEF716C, 0xE3D5519B, 0xE47EC5B0, 0xEA1C7935, 0xECC0DFAC,
            0xED029474, 0xEDA26480, 0xF44F24FF, 0xF48F8081, 0xF4F15E74, 0xF8DFB07C, 0xFF907F2C };
#endif
         pixel_shader_hashes_depth_input.pixel_shaders = { 0x94BA1D5C };
         shader_hashes_Fog.pixel_shaders.emplace(std::stoul("7E57A0FD", nullptr, 16));
      }
      else if (bioshock_game == BioShockGame::BioShock_2_Remastered)
      {
         pixel_shader_hashes_Bloom.pixel_shaders = { Shader::Hash_StrToNum("E90CDB15"), Shader::Hash_StrToNum("45250713"), Shader::Hash_StrToNum("6AEAF802"), Shader::Hash_StrToNum("CDC5E7F5") };
         pixel_shader_hashes_Tonemap.pixel_shaders = { Shader::Hash_StrToNum("5F65C25F") };
         pixel_shader_hashes_depth_input.pixel_shaders = { 0xDC625C72, 0x91DC76F6, 0x2CDCC7FA };
         shader_hashes_Fog.pixel_shaders.emplace(std::stoul("DC625C72", nullptr, 16));
         shader_hashes_Fog.pixel_shaders.emplace(std::stoul("91DC76F6", nullptr, 16)); // Identical code
      }
      else if (bioshock_game == BioShockGame::BioShock_Infinite)
      {
         pixel_shader_hashes_BSI_BloomPrefilter.pixel_shaders = { 0xC39285AF, 0x6F4F1E8F, 0x9113DE68, 0xAD03A911 };
         // Blending 0 to 4 LUT textures (from post process volumes) on top of the neutral LUT
         // Note: these run in 16 draw calls as it draws slice by slice.
         pixel_shader_hashes_BSI_LUTBuilder.pixel_shaders = { 0xD7DD02C1, 0x11D99DB6, 0x8589CB63, 0x8BAF7857, 0x293B954D };
         shader_hashes_Fog.pixel_shaders.emplace(Shader::Hash_StrToNum("D2491D49"));
         pixel_shader_hashes_Tonemap.pixel_shaders = { Shader::Hash_StrToNum("29D570D8"), Shader::Hash_StrToNum("B60484B2") }; // With and without grading LUT
         pixel_shader_hashes_AA.pixel_shaders = { Shader::Hash_StrToNum("27BD2A2E"), Shader::Hash_StrToNum("5CDD5AB1") }; // Different qualities
         pixel_shader_hashes_depth_copy.pixel_shaders = { Shader::Hash_StrToNum("496E549B") };
         pixel_shader_hashes_lens_flare.pixel_shaders = { 0xE5427265 };
         vertex_shader_hashes_BSI_occlusion_query.vertex_shaders = { 0x963A773F };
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
      UnpatchBSIUIScale();

      if (bioshock_game == BioShockGame::BioShock_Remastered || bioshock_game == BioShockGame::BioShock_2_Remastered)
      {
         reshade::unregister_event<reshade::addon_event::init_resource>(BioshockSeries::OnInitResource);
      }
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
