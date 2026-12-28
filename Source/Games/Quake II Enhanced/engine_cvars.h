#pragma once

// Runtime KEX cvar interception (SafetyHook): resolves cvars and getters dynamically from the exe.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <windows.h>

namespace Q2EngineCvars
{
   inline constexpr float kMinRenderScale = 0.33f;
   inline constexpr float kMaxRenderScale = 1.0f;

   inline float g_render_scale = 1.0f; // Persisted UI/MCP value (read atomically via g_render_scale_atomic)
   inline std::atomic<float> g_render_scale_atomic = 1.0f;
   inline std::atomic<bool> g_sr_active = false;
   inline std::atomic<bool> g_mb_active = false;
   inline bool g_nullify_game_smaa = true;
   inline bool g_nullify_game_mb = true;
   inline std::atomic<bool> g_nullify_game_smaa_atomic = true;
   inline std::atomic<bool> g_nullify_game_mb_atomic = true;

   inline uint32_t g_int_overrides = 0;
   inline uint32_t g_float_overrides = 0;
   inline uint32_t g_bool_overrides = 0;
   inline std::atomic<uint32_t> g_int_overrides_atomic = 0;
   inline std::atomic<uint32_t> g_float_overrides_atomic = 0;
   inline std::atomic<uint32_t> g_bool_overrides_atomic = 0;

   inline float GetRenderScale()
   {
      return g_render_scale_atomic.load(std::memory_order_relaxed);
   }

   inline void SetRenderScale(float scale)
   {
      const float clamped = std::isfinite(scale) ? std::clamp(scale, kMinRenderScale, kMaxRenderScale) : 1.0f;
      g_render_scale = clamped;
      g_render_scale_atomic.store(clamped, std::memory_order_relaxed);
   }

   inline void SyncFlags()
   {
      const float clamped = std::isfinite(g_render_scale) ? std::clamp(g_render_scale, kMinRenderScale, kMaxRenderScale) : 1.0f;
      g_render_scale = clamped;
      g_render_scale_atomic.store(clamped, std::memory_order_relaxed);
      g_nullify_game_smaa_atomic.store(g_nullify_game_smaa, std::memory_order_relaxed);
      g_nullify_game_mb_atomic.store(g_nullify_game_mb, std::memory_order_relaxed);
      g_int_overrides = g_int_overrides_atomic.load(std::memory_order_relaxed);
      g_float_overrides = g_float_overrides_atomic.load(std::memory_order_relaxed);
      g_bool_overrides = g_bool_overrides_atomic.load(std::memory_order_relaxed);
   }

   inline void SetActive(bool sr_active, bool mb_active)
   {
      g_sr_active.store(sr_active, std::memory_order_relaxed);
      g_mb_active.store(mb_active, std::memory_order_relaxed);
      SyncFlags();
   }

#if ENABLE_SAFETYHOOK
   namespace Detail
   {
      struct Section
      {
         const uint8_t* base = nullptr;
         uint32_t rva = 0;
         uint32_t size = 0;
      };

      inline bool g_installed = false;

      inline void* g_cvar_res_scale = nullptr;
      inline void* g_cvar_fixed_w = nullptr;
      inline void* g_cvar_fixed_h = nullptr;
      inline void* g_cvar_antialiasing = nullptr;
      inline void* g_cvar_motion_blur = nullptr;

      inline safetyhook::InlineHook g_get_int_hook;
      inline safetyhook::InlineHook g_get_float_hook;
      inline safetyhook::InlineHook g_get_bool_hook;

      inline int __fastcall HookedGetInt(void* cvar, int index)
      {
         if (cvar == g_cvar_res_scale && g_sr_active.load(std::memory_order_relaxed) && g_render_scale_atomic.load(std::memory_order_relaxed) < 0.995f)
         {
            g_int_overrides_atomic.fetch_add(1, std::memory_order_relaxed);
            return 1;
         }
         if (cvar == g_cvar_antialiasing && g_sr_active.load(std::memory_order_relaxed) && g_nullify_game_smaa_atomic.load(std::memory_order_relaxed))
         {
            g_int_overrides_atomic.fetch_add(1, std::memory_order_relaxed);
            return 0;
         }
         return g_get_int_hook.fastcall<int>(cvar, index);
      }

      inline float __fastcall HookedGetFloat(void* cvar, int index)
      {
         if ((cvar == g_cvar_fixed_w || cvar == g_cvar_fixed_h) && g_sr_active.load(std::memory_order_relaxed))
         {
            const float scale = g_render_scale_atomic.load(std::memory_order_relaxed);
            if (scale < 0.995f)
            {
               g_float_overrides_atomic.fetch_add(1, std::memory_order_relaxed);
               return scale;
            }
         }
         return g_get_float_hook.fastcall<float>(cvar, index);
      }

      inline bool __fastcall HookedGetBool(void* cvar, int index)
      {
         if (cvar == g_cvar_motion_blur && g_mb_active.load(std::memory_order_relaxed) && g_nullify_game_mb_atomic.load(std::memory_order_relaxed))
         {
            g_bool_overrides_atomic.fetch_add(1, std::memory_order_relaxed);
            return false;
         }
         return g_get_bool_hook.fastcall<bool>(cvar, index);
      }

      inline bool GetSection(const uint8_t* mod_base, const char* target_name, Section& out)
      {
         const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod_base);
         if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return false;
         const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(mod_base + dos->e_lfanew);
         if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
            return false;
         const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
         for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
         {
            char name[9] = {};
            std::memcpy(name, sec[i].Name, 8);
            if (std::strcmp(name, target_name) == 0)
            {
               out.base = mod_base + sec[i].VirtualAddress;
               out.rva = sec[i].VirtualAddress;
               out.size = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
               return true;
            }
         }
         return false;
      }

      inline uint32_t FindExactCStringRVA(const Section& rdata, const char* str)
      {
         const size_t len = std::strlen(str) + 1; // Include NUL terminator
         if (len > rdata.size)
            return 0;
         for (uint32_t i = 0; i <= rdata.size - uint32_t(len); ++i)
         {
            if (rdata.base[i] == uint8_t(str[0]) && std::memcmp(rdata.base + i, str, len) == 0)
            {
               if (i == 0 || rdata.base[i - 1] == 0)
                  return rdata.rva + i;
            }
         }
         return 0;
      }

      inline int32_t ReadRel32(const uint8_t* p)
      {
         int32_t val = 0;
         std::memcpy(&val, p, sizeof(val));
         return val;
      }

      // Matches:
      //   48 8D 15 <rel32>  (lea rdx, [str_rva])
      //   48 8D 0D <rel32>  (lea rcx, [cvar_rva])
      //   E8 <rel32>        (call ctor_rva)
      inline bool FindCvarFromCtor(const Section& text, uint32_t str_rva, uint32_t& expected_ctor_rva, uint32_t& out_cvar_rva)
      {
         if (str_rva == 0 || text.size < 19)
            return false;
         for (uint32_t i = 0; i <= text.size - 19; ++i)
         {
            const uint8_t* p = text.base + i;
            if (p[0] != 0x48 || p[1] != 0x8D || p[2] != 0x15)
               continue;
            const uint32_t instr_rva = text.rva + i;
            if (uint32_t(int64_t(instr_rva + 7) + ReadRel32(p + 3)) != str_rva)
               continue;
            if (p[7] != 0x48 || p[8] != 0x8D || p[9] != 0x0D || p[14] != 0xE8)
               continue;
            const uint32_t cvar_rva = uint32_t(int64_t(instr_rva + 14) + ReadRel32(p + 10));
            const uint32_t ctor_rva = uint32_t(int64_t(instr_rva + 19) + ReadRel32(p + 15));
            if (expected_ctor_rva == 0)
            {
               expected_ctor_rva = ctor_rva;
               out_cvar_rva = cvar_rva;
               return true;
            }
            if (ctor_rva == expected_ctor_rva)
            {
               out_cvar_rva = cvar_rva;
               return true;
            }
         }
         return false;
      }

      inline uint32_t FindGetterFromCvar(const Section& text, uint32_t cvar_rva, bool allow_jmp, uint32_t max_gap = 8)
      {
         if (cvar_rva == 0 || text.size < 12)
            return 0;
         for (uint32_t i = 0; i <= text.size - 12; ++i)
         {
            const uint32_t instr_rva = text.rva + i;
            if (instr_rva < 0x10000)
               continue;
            const uint8_t* p = text.base + i;
            if (p[0] != 0x48 || p[1] != 0x8D || p[2] != 0x0D)
               continue;
            if (uint32_t(int64_t(instr_rva + 7) + ReadRel32(p + 3)) != cvar_rva)
               continue;

            const uint32_t after = i + 7;
            const uint32_t limit = (std::min)(text.size - 5, after + max_gap);
            for (uint32_t j = after; j <= limit; ++j)
            {
               const uint8_t op = text.base[j];
               if (op == 0xC3 || op == 0xCC)
                  break;
               if (op == 0xE8 || (allow_jmp && op == 0xE9))
               {
                  const uint32_t target = uint32_t(int64_t(text.rva + j + 5) + ReadRel32(text.base + j + 1));
                  if (target >= text.rva && target + 5 <= text.rva + text.size)
                  {
                     const uint8_t* tp = text.base + (target - text.rva);
                     if (tp[0] == 0x48 && tp[1] == 0x89 && tp[2] == 0x5C && tp[3] == 0x24 && tp[4] == 0x08)
                        return target;
                  }
                  break;
               }
            }
         }
         return 0;
      }
   } // namespace Detail

   inline bool IsInstalled()
   {
      return Detail::g_installed;
   }

   inline void Uninstall()
   {
      if (!Detail::g_installed)
         return;
      Detail::g_get_bool_hook = {};
      Detail::g_get_float_hook = {};
      Detail::g_get_int_hook = {};
      Detail::g_cvar_res_scale = nullptr;
      Detail::g_cvar_fixed_w = nullptr;
      Detail::g_cvar_fixed_h = nullptr;
      Detail::g_cvar_antialiasing = nullptr;
      Detail::g_cvar_motion_blur = nullptr;
      Detail::g_installed = false;
   }

   inline bool Install()
   {
      if (Detail::g_installed)
         return true;

      const auto* mod_base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
      if (!mod_base)
         return false;

      Detail::Section rdata = {}, text = {};
      if (!Detail::GetSection(mod_base, ".rdata", rdata) || !Detail::GetSection(mod_base, ".text", text))
      {
         reshade::log::message(reshade::log::level::warning, "[Q2 Cvars] Failed to locate PE .rdata/.text sections");
         return false;
      }

      uint32_t ctor_rva = 0;
      uint32_t res_scale_rva = 0, fixed_w_rva = 0, fixed_h_rva = 0, aa_rva = 0, mb_rva = 0;
      const bool ok_cvars =
         Detail::FindCvarFromCtor(text, Detail::FindExactCStringRVA(rdata, "r_resolutionscale"), ctor_rva, res_scale_rva) &&
         Detail::FindCvarFromCtor(text, Detail::FindExactCStringRVA(rdata, "r_resolutionscale_fixedscale_w"), ctor_rva, fixed_w_rva) &&
         Detail::FindCvarFromCtor(text, Detail::FindExactCStringRVA(rdata, "r_resolutionscale_fixedscale_h"), ctor_rva, fixed_h_rva) &&
         Detail::FindCvarFromCtor(text, Detail::FindExactCStringRVA(rdata, "r_antialiasing"), ctor_rva, aa_rva) &&
         Detail::FindCvarFromCtor(text, Detail::FindExactCStringRVA(rdata, "r_motionBlur"), ctor_rva, mb_rva);

      if (!ok_cvars)
      {
         reshade::log::message(reshade::log::level::warning,
            std::format("[Q2 Cvars] Failed to resolve cvars (ctor=0x{:X} res=0x{:X} fw=0x{:X} fh=0x{:X} aa=0x{:X} mb=0x{:X})",
               ctor_rva, res_scale_rva, fixed_w_rva, fixed_h_rva, aa_rva, mb_rva)
               .c_str());
         return false;
      }

      const uint32_t get_int_rva = Detail::FindGetterFromCvar(text, res_scale_rva, false);
      const uint32_t get_float_rva = Detail::FindGetterFromCvar(text, fixed_w_rva, false);
      const uint32_t get_bool_rva = Detail::FindGetterFromCvar(text, mb_rva, true);
      if (!get_int_rva || !get_float_rva || !get_bool_rva || get_int_rva == get_float_rva || get_int_rva == get_bool_rva || get_float_rva == get_bool_rva)
      {
         reshade::log::message(reshade::log::level::warning,
            std::format("[Q2 Cvars] Failed to resolve getters (GetInt=0x{:X} GetFloat=0x{:X} GetBool=0x{:X})",
               get_int_rva, get_float_rva, get_bool_rva)
               .c_str());
         return false;
      }

      Detail::g_cvar_res_scale = const_cast<uint8_t*>(mod_base + res_scale_rva);
      Detail::g_cvar_fixed_w = const_cast<uint8_t*>(mod_base + fixed_w_rva);
      Detail::g_cvar_fixed_h = const_cast<uint8_t*>(mod_base + fixed_h_rva);
      Detail::g_cvar_antialiasing = const_cast<uint8_t*>(mod_base + aa_rva);
      Detail::g_cvar_motion_blur = const_cast<uint8_t*>(mod_base + mb_rva);

      auto h_int = safetyhook::InlineHook::create(const_cast<uint8_t*>(mod_base + get_int_rva), reinterpret_cast<void*>(&Detail::HookedGetInt), safetyhook::InlineHook::StartDisabled);
      auto h_float = safetyhook::InlineHook::create(const_cast<uint8_t*>(mod_base + get_float_rva), reinterpret_cast<void*>(&Detail::HookedGetFloat), safetyhook::InlineHook::StartDisabled);
      auto h_bool = safetyhook::InlineHook::create(const_cast<uint8_t*>(mod_base + get_bool_rva), reinterpret_cast<void*>(&Detail::HookedGetBool), safetyhook::InlineHook::StartDisabled);
      if (!h_int || !h_float || !h_bool)
      {
         reshade::log::message(reshade::log::level::warning, "[Q2 Cvars] SafetyHook InlineHook::create failed");
         return false;
      }

      Detail::g_get_int_hook = std::move(*h_int);
      Detail::g_get_float_hook = std::move(*h_float);
      Detail::g_get_bool_hook = std::move(*h_bool);

      const bool ok = Hooks::SetEnabled(Detail::g_get_int_hook, true) &&
                      Hooks::SetEnabled(Detail::g_get_float_hook, true) &&
                      Hooks::SetEnabled(Detail::g_get_bool_hook, true);
      if (!ok)
      {
         Detail::g_get_bool_hook = {};
         Detail::g_get_float_hook = {};
         Detail::g_get_int_hook = {};
         reshade::log::message(reshade::log::level::warning, "[Q2 Cvars] Failed to enable SafetyHook detours");
         return false;
      }

      Detail::g_installed = true;
      reshade::log::message(reshade::log::level::info,
         std::format("[Q2 Cvars] installed: res=0x{:X} fw=0x{:X} fh=0x{:X} aa=0x{:X} mb=0x{:X} | GetInt=0x{:X} GetFloat=0x{:X} GetBool=0x{:X}",
            res_scale_rva, fixed_w_rva, fixed_h_rva, aa_rva, mb_rva, get_int_rva, get_float_rva, get_bool_rva)
            .c_str());
      return true;
   }
#else
   inline bool IsInstalled()
   {
      return false;
   }
   inline bool Install()
   {
      return false;
   }
   inline void Uninstall()
   {
   }
#endif
} // namespace Q2EngineCvars
