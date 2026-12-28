#pragma once

// Scales the time step of the game world, by hooking "AWorldSettings::FixupDeltaSeconds()".
// "UWorld::Tick()" calls it once per frame, after applying the game's own time dilation, and uses the result as the delta time of everything in the world,
// so scaling it slows down, speeds up or (nearly) freezes the game, while the UI and the rendering keep running in real time.
// Code that reads the game's time dilation directly doesn't see the change.
// The function is found through its code shape and the virtual table that points to it, as it has no strings nor exports in shipping builds.
// Nothing is scanned nor hooked until the feature is enabled.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <vector>
#include <Windows.h>
#include "engine_version.hpp"

#if defined(ENABLE_SAFETYHOOK) && ENABLE_SAFETYHOOK && defined(_M_X64)
#define UE_GAME_SPEED_HOOK_SUPPORTED 1
#include <safetyhook.hpp>
#else
#define UE_GAME_SPEED_HOOK_SUPPORTED 0
#endif

namespace UE::GameSpeedHook
{
   enum class Status : uint8_t
   {
      Disabled,
      Unsupported, // Build without hooking support
      NotFound,
      Ambiguous,
      HookFailed,
      Hooked,
   };

   // The engine's default lower limit for the global time dilation, low enough to look frozen without the divisions by zero of a null time step
   constexpr float pause_speed = 0.0001f;
   constexpr float min_speed = 0.01f;
   constexpr float max_speed = 4.f;

   struct Settings
   {
      std::atomic<bool> enabled = false;
      std::atomic<bool> paused = false;
      std::atomic<float> speed = 1.f;
   };
   inline Settings settings;

   inline float ScaleDeltaSeconds(float delta_seconds)
   {
      if (!std::isfinite(delta_seconds) || delta_seconds <= 0.f) return delta_seconds;
      const float speed = settings.paused.load(std::memory_order_relaxed) ? pause_speed : std::clamp(settings.speed.load(std::memory_order_relaxed), min_speed, max_speed);
      return delta_seconds * speed;
   }

   struct Target
   {
      const uint8_t* function = nullptr;
      uint32_t frame_time_limits_offset = 0; // "MinUndilatedFrameTime" in "AWorldSettings", followed by "MaxUndilatedFrameTime"
      uint32_t references = 0;               // Virtual tables pointing to the function
      Status status = Status::NotFound;      // Why "function" is null
   };

   namespace Detail
   {
      // "mulss xmm, dword ptr [reg + disp32]"
      constexpr size_t member_multiply_length = 8;
      inline bool MatchMemberMultiply(const uint8_t* code, uint8_t& base_register, uint32_t& displacement)
      {
         if (code[0] != 0xF3 || code[1] != 0x0F || code[2] != 0x59) return false;
         const uint8_t modrm = code[3];
         if ((modrm >> 6) != 2 || (modrm & 7) == 4) return false;
         base_register = modrm & 7;
         std::memcpy(&displacement, code + 4, sizeof(displacement));
         return true;
      }

      struct Match
      {
         const uint8_t* virtual_call = nullptr;
         uint32_t frame_time_limits_offset = 0;
         const uint8_t* function = nullptr;
         uint32_t references = 0;
      };

      // The function only does this:
      //   float Dilation = GetEffectiveTimeDilation(); // Virtual
      //   return Clamp(DeltaSeconds, MinUndilatedFrameTime * Dilation, MaxUndilatedFrameTime * Dilation);
      // which compiles to a virtual call, followed by the result being multiplied by two adjacent float members, with the second product going into a "minss".
      // UE4 builds return early between the two multiplies if the delta is below the minimum.
      inline void FindMatches(const uint8_t* code, size_t size, std::vector<Match>& matches)
      {
         constexpr size_t margin = 64; // Covers what is read before and after the first multiply
         constexpr size_t max_call_distance = 16;
         constexpr size_t max_multiplies_distance = 24;
         if (size <= margin * 2) return;
         const uint8_t* const end = code + size - margin;
         for (const uint8_t* first = code + margin; first < end; ++first)
         {
            first = static_cast<const uint8_t*>(std::memchr(first, 0xF3, end - first));
            if (!first) break;

            uint8_t base_register;
            uint32_t displacement;
            if (!MatchMemberMultiply(first, base_register, displacement) || displacement < 0x100 || displacement > 0x4000 || (displacement & 3) != 0) continue;

            const uint8_t* second = nullptr;
            for (const uint8_t* candidate = first + member_multiply_length; candidate <= first + member_multiply_length + max_multiplies_distance; ++candidate)
            {
               uint8_t second_base_register;
               uint32_t second_displacement;
               if (MatchMemberMultiply(candidate, second_base_register, second_displacement) && second_base_register == base_register && second_displacement == displacement + sizeof(float))
               {
                  second = candidate;
                  break;
               }
            }
            if (!second) continue;
            const uint8_t* const clamp = second + member_multiply_length;
            if (clamp[0] != 0xF3 || clamp[1] != 0x0F || clamp[2] != 0x5D) continue; // minss

            // "call qword ptr [rax + disp32]"
            const uint8_t* virtual_call = nullptr;
            for (const uint8_t* candidate = first - 6; candidate >= first - max_call_distance; --candidate)
            {
               if (candidate[0] == 0xFF && candidate[1] == 0x90 && candidate[4] == 0 && candidate[5] == 0)
               {
                  virtual_call = candidate;
                  break;
               }
            }
            if (!virtual_call) continue;

            matches.push_back({virtual_call, displacement});
         }
      }

      // The functions start on 16 byte boundaries. Of the ones right before the match, the closest one a virtual table points to is the one that holds it.
      inline void FindFunctionStarts(const uint8_t* data, size_t size, std::vector<Match>& matches)
      {
         constexpr uintptr_t max_function_start_distance = 0x50;
         uintptr_t range_min = UINTPTR_MAX, range_max = 0;
         for (const Match& match : matches)
         {
            const auto virtual_call = reinterpret_cast<uintptr_t>(match.virtual_call);
            range_min = (std::min)(range_min, virtual_call - max_function_start_distance);
            range_max = (std::max)(range_max, virtual_call);
         }

         const size_t count = size / sizeof(uintptr_t);
         for (size_t i = 0; i < count; ++i)
         {
            uintptr_t pointer;
            std::memcpy(&pointer, data + i * sizeof(uintptr_t), sizeof(pointer));
            if (pointer < range_min || pointer > range_max || (pointer & 0xF) != 0) continue;
            for (Match& match : matches)
            {
               const auto virtual_call = reinterpret_cast<uintptr_t>(match.virtual_call);
               const auto function = reinterpret_cast<uintptr_t>(match.function);
               if (pointer > virtual_call || pointer < virtual_call - max_function_start_distance || pointer < function) continue;
               if (pointer == function)
               {
                  ++match.references;
               }
               else
               {
                  match.function = reinterpret_cast<const uint8_t*>(pointer);
                  match.references = 1;
               }
            }
         }
      }
   }

   inline Target FindTarget(HMODULE module)
   {
      using namespace EngineVersionDetail;
      Target result;
#if defined(_M_X64)
      const auto* base = reinterpret_cast<const uint8_t*>(module);
      if (!IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return result;
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return result;
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
      if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
         nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->FileHeader.NumberOfSections > 96) return result;
      const Image image{base, nt->OptionalHeader.SizeOfImage};
      const auto* sections = IMAGE_FIRST_SECTION(nt);
      if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
         !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return result;

      std::vector<Detail::Match> matches;
      for (const bool executable : {true, false})
      {
         if (!executable && matches.empty()) break;
         for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index)
         {
            const auto& section = sections[section_index];
            if (((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) != executable || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const auto* contents = base + section.VirtualAddress;
            if (!IsReadable(contents, size)) continue;
            if (executable)
               Detail::FindMatches(contents, size, matches);
            else
               Detail::FindFunctionStarts(contents, size, matches);
         }
      }

      for (const Detail::Match& match : matches)
      {
         if (!match.function || match.function == result.function) continue;
         if (result.function)
         {
            result = {};
            result.status = Status::Ambiguous;
            return result;
         }
         result.function = match.function;
         result.frame_time_limits_offset = match.frame_time_limits_offset;
         result.references = match.references;
      }
#else
      (void)module;
#endif
      return result;
   }

   struct State
   {
      std::atomic<Status> status = Status::Disabled;
      std::atomic<bool> install_attempted = false;
      uintptr_t function_offset = 0; // From the executable's base
      uint32_t frame_time_limits_offset = 0;
      std::atomic<uint32_t> calls = 0;
      std::atomic<float> last_delta_seconds = 0.f; // As returned by the game
#if UE_GAME_SPEED_HOOK_SUPPORTED
      SafetyHookInline hook;
#endif
   };
   inline State state;

#if UE_GAME_SPEED_HOOK_SUPPORTED
   // float AWorldSettings::FixupDeltaSeconds(float DeltaSeconds, float RealDeltaSeconds)
   inline float Detour(void* world_settings, float delta_seconds, float real_delta_seconds)
   {
      const float result = state.hook.call<float>(world_settings, delta_seconds, real_delta_seconds);
      state.last_delta_seconds.store(result, std::memory_order_relaxed);
      state.calls.fetch_add(1, std::memory_order_relaxed);
      if (!settings.enabled.load(std::memory_order_relaxed)) return result;
      return ScaleDeltaSeconds(result);
   }
#endif

   // Finds and hooks the function the first time the feature is enabled. The hook then stays for the rest of the process, and passes through while disabled.
   // Call it once the game is running (e.g. on present), not at load time.
   inline void Update()
   {
      if (!settings.enabled.load(std::memory_order_relaxed) || state.install_attempted.exchange(true)) return;

#if UE_GAME_SPEED_HOOK_SUPPORTED
      const HMODULE module = GetModuleHandleW(nullptr);
      const Target target = FindTarget(module);
      if (!target.function)
      {
         state.status = target.status;
         reshade::log::message(reshade::log::level::warning, target.status == Status::Ambiguous ? "UE Game Speed Hook: more than one function matches." : "UE Game Speed Hook: function not found.");
         return;
      }
      state.function_offset = reinterpret_cast<uintptr_t>(target.function) - reinterpret_cast<uintptr_t>(module);
      state.frame_time_limits_offset = target.frame_time_limits_offset;

      // Enabled only once stored, as the detour calls the original through it
      auto hook = safetyhook::InlineHook::create(const_cast<uint8_t*>(target.function), reinterpret_cast<void*>(&Detour), safetyhook::InlineHook::StartDisabled);
      if (!hook)
      {
         state.status = Status::HookFailed;
         reshade::log::message(reshade::log::level::error, "UE Game Speed Hook: failed to create the hook.");
         return;
      }
      state.hook = std::move(*hook);
      state.status = Status::Hooked;
      if (!state.hook.enable())
      {
         state.status = Status::HookFailed;
         reshade::log::message(reshade::log::level::error, "UE Game Speed Hook: failed to enable the hook.");
         return;
      }
      reshade::log::message(reshade::log::level::info, std::format("UE Game Speed Hook: hooked +0x{:X} ({} virtual table references, frame time limits at +0x{:X}).", state.function_offset, target.references, target.frame_time_limits_offset).c_str());
#else
      state.status = Status::Unsupported;
#endif
   }

   inline void LoadConfigs(reshade::api::effect_runtime* runtime, const char* section)
   {
      bool enabled = settings.enabled;
      reshade::get_config_value(runtime, section, "GameSpeedHookEnabled", enabled);
      settings.enabled = enabled;
   }

   inline void DrawSettings(reshade::api::effect_runtime* runtime, const char* section)
   {
      if (!ImGui::TreeNode("Game Speed Hook (Experimental)")) return;

      bool enabled = settings.enabled.load(std::memory_order_relaxed);
      if (ImGui::Checkbox("Enable Game Speed Hook", &enabled))
      {
         settings.enabled = enabled;
         reshade::set_config_value(runtime, section, "GameSpeedHookEnabled", enabled);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("%s", "Hooks the engine function that returns the time step of the game world, to scale it.\nThe function is searched and hooked the first time this is enabled; disabling it restores the game's speed, the hook itself is only removed on restart.");

      switch (state.status.load(std::memory_order_relaxed))
      {
      case Status::Disabled: ImGui::TextUnformatted("Status: not hooked"); break;
      case Status::Unsupported: ImGui::TextUnformatted("Status: not supported by this build"); break;
      case Status::NotFound: ImGui::TextUnformatted("Status: function not found"); break;
      case Status::Ambiguous: ImGui::TextUnformatted("Status: more than one function matches"); break;
      case Status::HookFailed: ImGui::TextUnformatted("Status: failed to hook"); break;
      case Status::Hooked:
         ImGui::Text("Status: hooked +0x%llX, %u calls, game time step %.3f ms", static_cast<unsigned long long>(state.function_offset), state.calls.load(std::memory_order_relaxed), state.last_delta_seconds.load(std::memory_order_relaxed) * 1000.f);
         break;
      }

      ImGui::BeginDisabled(!enabled);

      bool paused = settings.paused.load(std::memory_order_relaxed);
      if (ImGui::Checkbox("Pause", &paused))
         settings.paused = paused;
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("%s", "Slows the game down to the point it looks frozen. The game isn't told it's paused, so the UI, the inputs and the camera hook keep working.");

      ImGui::BeginDisabled(paused);
      float speed = settings.speed.load(std::memory_order_relaxed);
      if (ImGui::SliderFloat("Speed", &speed, min_speed, max_speed, "%.2fx", ImGuiSliderFlags_Logarithmic))
         settings.speed = speed;
      ImGui::EndDisabled();
      if (ImGui::SmallButton("Reset Speed"))
      {
         settings.paused = false;
         settings.speed = 1.f;
      }

      ImGui::EndDisabled();
      ImGui::TreePop();
   }
}
