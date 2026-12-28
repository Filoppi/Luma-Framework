#pragma once

// Render target pool fixes.
//
// Giant Sparrow's "GSRenderTargetPool" (What Remains of Edith Finch, UE 4.10) replaces the engine's pool budget ("r.RenderTargetPoolMin", which it never reads)
// with its own "RenderTargetPool.Threshold" (MB, 800 by default). Every frame its tick does:
//   int32 Over = AllocatedBytes - Threshold * 1000000;
//   if (Over > 0) free the render targets released in any previous frame, oldest first, until "Over" bytes were freed;
// There's no grace period, so as soon as a frame needs more than the threshold (e.g. ~2.2GB at 7680x2160), the transient targets it released get destroyed and
// recreated the next frame, every frame (44 a frame at 7680x2160, which more than halved the frame rate). The math is int32, so the threshold can't go above 2147.
// We skip the over budget freeing branch, so the pool behaves like the stock engine one below its budget: render targets are kept around for reuse.
// The VRAM it holds is the peak working set of a frame, which any modern GPU can afford.
//
// The stock engine pool only frees render targets that weren't used for more than 2 frames when over budget, so it doesn't have this problem.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <string_view>
#include <Windows.h>
#include "engine_version.hpp"
#include "console_variables.hpp"

namespace UE::RenderTargetPool
{
   inline bool over_budget_freeing_patched = false;

   // Returns whether the patch is (or already was) applied. Only call it for games that use Giant Sparrow's pool, it verifies it's there anyway.
   inline bool DisableGSOverBudgetFreeing()
   {
      using namespace EngineVersionDetail;
      if (over_budget_freeing_patched) return true;

      const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
      if (!base || !IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return false;
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return false;
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
      if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
         nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->FileHeader.NumberOfSections > 96) return false;
      const Image image{base, nt->OptionalHeader.SizeOfImage};
      const auto* sections = IMAGE_FIRST_SECTION(nt);
      if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
         !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return false;

      const auto for_each_section = [&](bool executable, auto&& callback)
      {
         for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
         {
            const auto& section = sections[i];
            if (((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) != executable || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const auto* data = base + section.VirtualAddress;
            if (size > 64 && IsReadable(data, size)) callback(data, size);
         }
      };

      // The cvar name, as a whole null terminated UTF-16 string (the linker doesn't always merge the copies)
      constexpr std::wstring_view threshold_name = L"RenderTargetPool.Threshold";
      constexpr size_t max_names = 8;
      const uint8_t* names[max_names] = {};
      size_t names_count = 0;
      for_each_section(false, [&](const uint8_t* data, size_t size)
      {
         const auto* name = reinterpret_cast<const uint8_t*>(threshold_name.data());
         const size_t name_size = (threshold_name.size() + 1) * sizeof(wchar_t);
         for (const uint8_t* found = data; (found = std::search(found, data + size, name, name + name_size)) != data + size; ++found)
            if (found - data >= 2 && found[-2] == 0 && found[-1] == 0 && (found - data) % 2 == 0 && names_count < max_names)
               names[names_count++] = found;
      });
      if (names_count == 0)
      {
         reshade::log::message(reshade::log::level::warning, "UE: Giant Sparrow's render target pool wasn't found, its over budget freeing is left on.");
         return false;
      }

      // The int the cvar references: "RegisterConsoleVariableRef(name, Threshold, help, flags)" loads the name in RDX and the variable in R8
      const int32_t* threshold = nullptr;
      bool ambiguous = false;
      for_each_section(true, [&](const uint8_t* code, size_t size)
      {
         const uint8_t* const end = code + size - 16;
         for (const uint8_t* load = code; load < end; ++load)
         {
            if (load[0] != 0x48 || load[1] != 0x8D || load[2] != 0x15) continue; // lea rdx, [rip + disp32]
            int32_t displacement;
            std::memcpy(&displacement, load + 3, sizeof(displacement));
            const uint8_t* const name = load + 7 + displacement;
            if (std::find(names, names + names_count, name) == names + names_count) continue;
            const auto* ref = reinterpret_cast<const int32_t*>(ConsoleVariables::FindLUTSizeRef(load, code, code + size)); // Generic "Ref" argument lookup
            if (!image.Contains(ref, sizeof(int32_t)) || IsExecutable(ref)) continue;
            if (threshold && threshold != ref) ambiguous = true;
            threshold = ref;
         }
      });
      if (!threshold || ambiguous)
      {
         reshade::log::message(reshade::log::level::warning, "UE: Found Giant Sparrow's render target pool, but not its \"RenderTargetPool.Threshold\" variable, so its over budget freeing is left on.");
         return false;
      }

      // The tick reads it once:
      //   imul r32, dword ptr [rip + Threshold], 1000000
      //   ... (sub over, r32)
      //   test over, over
      //   jle skip_freeing    -> jmp skip_freeing
      uint8_t* branch = nullptr;
      size_t branch_count = 0;
      bool already_patched = false;
      for_each_section(true, [&](const uint8_t* code, size_t size)
      {
         constexpr size_t max_distance = 64;
         const uint8_t* const end = code + size - max_distance - 16;
         for (const uint8_t* imul = code; imul < end; ++imul)
         {
            if (imul[0] != 0x69 || (imul[1] & 0xC7) != 0x05 || std::memcmp(imul + 6, "\x40\x42\x0F\x00", 4) != 0) continue;
            int32_t displacement;
            std::memcpy(&displacement, imul + 2, sizeof(displacement));
            if (reinterpret_cast<const int32_t*>(imul + 10 + displacement) != threshold) continue;
            for (const uint8_t* test = imul + 10; test < imul + 10 + max_distance; ++test)
            {
               const uint8_t modrm = test[1];
               if (test[0] != 0x85 || (modrm & 0xC0) != 0xC0 || ((modrm >> 3) & 7) != (modrm & 7)) continue; // test r32, r32 (same register)
               const uint8_t* jump = test + 2;
               if (jump[0] == 0x7E || (jump[0] == 0x0F && jump[1] == 0x8E)) // jle
               {
                  branch = const_cast<uint8_t*>(jump);
                  ++branch_count;
               }
               else if (jump[0] == 0xEB || (jump[0] == 0x90 && jump[1] == 0xE9)) // Patched already (e.g. the addon was reloaded)
               {
                  branch = const_cast<uint8_t*>(jump);
                  ++branch_count;
                  already_patched = true;
               }
               break;
            }
         }
      });
      if (branch_count != 1)
      {
         reshade::log::message(reshade::log::level::warning, std::format("UE: Found Giant Sparrow's render target pool, but {} candidates for its over budget freeing branch, so it's left on.", branch_count).c_str());
         return false;
      }

      if (!already_patched)
      {
         // "jle rel8" -> "jmp rel8", "jle rel32" -> "nop; jmp rel32" (same end, so the same displacement)
         const uint8_t patch_short[] = {0xEB};
         const uint8_t patch_near[] = {0x90, 0xE9};
         const bool is_near = branch[0] == 0x0F; // "near" is a Windows macro
         if (!System::PatchMemory(branch, is_near ? patch_near : patch_short, is_near ? sizeof(patch_near) : sizeof(patch_short)))
         {
            reshade::log::message(reshade::log::level::error, "UE: Failed to patch Giant Sparrow's render target pool over budget freeing.");
            return false;
         }
      }
      over_budget_freeing_patched = true;
      reshade::log::message(reshade::log::level::info, std::format("UE: Disabled Giant Sparrow's render target pool over budget freeing (threshold was {} MB), render targets are now kept for reuse.", *threshold).c_str());
      return true;
   }
}
