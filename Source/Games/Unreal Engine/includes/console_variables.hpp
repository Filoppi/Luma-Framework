#pragma once

// Overrides of console variables of the engine. They are globals ("TAutoConsoleVariable<T>"), found through the code that registers them, which references their name.
// Their values are written directly, so the game isn't notified of the change, and they are restored when the option that overrides them is turned off.
//
// Force TAA: makes the game use its temporal anti-aliasing, through the variables that pick the anti-aliasing method every frame:
// "r.AntiAliasingMethod" in UE5, "r.DefaultFeature.AntiAliasing" and "r.PostProcessAAQuality" (below 3 it falls back to FXAA) in UE4.
// Views the engine can't apply TAA to (without a view state, with post processing disabled, ...) aren't affected.
//
// Shadows scaling: cascaded shadow maps cover the view with a fixed resolution, so the wider the view is, the blurrier they get.
// "r.Shadow.MaxCSMResolution" is scaled by how much longer the diagonal of the view got compared to the reference aspect ratio, which restores their sharpness on screen.
// The engine uses a copy of that variable, which it only updates when a console variable is set through the engine, so the scaling only takes effect the next time the game does that (e.g. when it applies its settings).
//
// LUT size: r.LUT.Size controls allocation from UE 4.8. Through 5.1 it references GLUTSize and the shaders need matching size patches.
// LUT redraw: "r.LUT.UpdateEveryFrame" (UE 5.3+) makes Unreal regenerate the combined LUT every frame.
// UE4 resolution scale: set "r.ScreenPercentage" and "r.SecondaryScreenPercentage.GameViewport" to 100 where their globals are available.
// Only override the primary scale when AA is disabled.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <Windows.h>
#include "engine_version.hpp"

namespace UE::ConsoleVariables
{
   constexpr int32_t method_fxaa = 1, method_taa = 2;
   constexpr int32_t min_taa_quality = 3, forced_taa_quality = 4;

   struct Variable
   {
      std::wstring_view name;
      // Slot of the engine's pointer to the two thread copies, or GLUTSize itself for the pre-5.2 LUT size reference.
      const void* data_slot = nullptr;
      bool overridden = false;
      int32_t original_values[2] = {};
   };

   constexpr double shadows_reference_aspect_ratio = 16.0 / 9.0;
   constexpr int32_t max_shadows_resolution = 16384;
   constexpr int32_t max_lut_size = 256;

   struct State
   {
      std::atomic<bool> enabled = false; // Force TAA
      std::atomic<bool> scale_shadows = false;
      bool searched = false;
      Variable shadows_resolution = {L"r.Shadow.MaxCSMResolution"};
      int32_t shadows_original_resolution = 0;
      int32_t shadows_forced_resolution = 0;
      Variable method_ue5 = {L"r.AntiAliasingMethod"};
      Variable method_ue4 = {L"r.DefaultFeature.AntiAliasing"};
      Variable quality_ue4 = {L"r.PostProcessAAQuality"};
      Variable lut_size = {L"r.LUT.Size"};
      Variable lut_update_every_frame = {L"r.LUT.UpdateEveryFrame"};
      float original_primary_scale[2] = {};
      Variable primary_screen_percentage = {L"r.ScreenPercentage"};
      Variable secondary_screen_percentage = {L"r.SecondaryScreenPercentage.GameViewport"};
   };
   inline State state;

   // Offsets in "TAutoConsoleVariable<T>": virtual table, "IConsoleObject* Target", "TConsoleVariableData<T>* Ref"
   constexpr size_t variable_target_offset = 0x08, variable_data_offset = 0x10;

   // RegisterConsoleVariableRef(name, GLUTSize, help, flags) passes the address of GLUTSize in R8.
   // Only follow adjacent argument setup for the call that receives the matched name in RDX.
   inline const uint8_t* FindLUTSizeRef(const uint8_t* name, const uint8_t* begin, const uint8_t* end)
   {
      if (name[0] != 0x48 || name[2] != 0x15) return nullptr;
      const auto arg_lea = [](const uint8_t* p) {
         return (p[0] == 0x48 && (p[2] == 0x0D || p[2] == 0x15) ||
                 p[0] == 0x4C && (p[2] == 0x05 || p[2] == 0x0D)) && p[1] == 0x8D;
      };
      const auto flags = [](const uint8_t* p) { return std::memcmp(p, "\xC7\x44\x24\x20\x20\0\0\0", 8) == 0; };
      const uint8_t* p = name;
      while (true)
      {
         if (p - begin >= 8 && flags(p - 8)) p -= 8;
         else if (p - begin >= 7 && arg_lea(p - 7)) p -= 7;
         else break;
      }
      const uint8_t* ref = nullptr;
      for (; end - p >= 8; )
      {
         if (arg_lea(p))
         {
            if (p[0] == 0x4C && p[2] == 0x05)
            {
               int32_t disp;
               std::memcpy(&disp, p + 3, sizeof(disp));
               ref = p + 7 + disp;
            }
            p += 7;
         }
         else if (flags(p)) p += 8;
         else return p[0] == 0xE8 || (p[0] == 0xFF && (p[1] == 0x50 || p[1] == 0x90)) ? ref : nullptr;
      }
      return nullptr;
   }

   // Finds the global of each variable, from the load of its name in the code that registers it. That code either passes the global to a constructor shortly after:
   //   lea rcx, [variable] / call
   // or is the constructor itself inlined, which registers the variable with one of the first virtual functions of the console manager and stores the result in the global:
   //   call qword ptr [rax + disp8] / ... / mov [variable.Target], rax
   // Code that only looks a variable up by name calls further virtual functions, or through a register, before storing anything.
   inline void FindVariables(HMODULE module, Variable* const* variables, size_t variables_count, bool legacy_lut_size)
   {
#if defined(_M_X64)
      using namespace EngineVersionDetail;
      const auto* base = reinterpret_cast<const uint8_t*>(module);
      if (!IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return;
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return;
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
      if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
         nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->FileHeader.NumberOfSections > 96) return;
      const Image image{base, nt->OptionalHeader.SizeOfImage};
      const auto* sections = IMAGE_FIRST_SECTION(nt);
      if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
         !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return;

      constexpr size_t max_variables = 8;
      if (variables_count > max_variables) variables_count = max_variables;
      constexpr size_t max_names = 8; // The linker doesn't always merge the copies of a string
      const uint8_t* names[max_variables][max_names] = {};
      size_t names_count[max_variables] = {};
      const uint8_t* globals[max_variables] = {};
      bool ambiguous[max_variables] = {};

      // The names, as whole null terminated UTF-16 strings
      for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index)
      {
         const auto& section = sections[section_index];
         if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0 || section.VirtualAddress >= image.size) continue;
         const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
         const auto* data = base + section.VirtualAddress;
         if (!IsReadable(data, size)) continue;
         for (size_t i = 0; i < variables_count; ++i)
         {
            const auto* const name = reinterpret_cast<const uint8_t*>(variables[i]->name.data());
            const size_t name_size = (variables[i]->name.size() + 1) * sizeof(wchar_t);
            const uint8_t* found = data;
            while ((found = std::search(found, data + size, name, name + name_size)) != data + size)
            {
               if (found - data >= 2 && found[-2] == 0 && found[-1] == 0 && (found - data) % 2 == 0 && names_count[i] < max_names)
                  names[i][names_count[i]++] = found;
               ++found;
            }
         }
      }

      for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index)
      {
         const auto& section = sections[section_index];
         if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section.VirtualAddress >= image.size) continue;
         const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
         const auto* code = base + section.VirtualAddress;
         constexpr size_t margin = 64; // What is read after the name load
         if (size <= margin || !IsReadable(code, size)) continue;
         const uint8_t* const end = code + size - margin;
         for (const uint8_t* load = code; load < end; ++load)
         {
            load = static_cast<const uint8_t*>(std::memchr(load, 0x8D, end - load));
            if (!load) break;
            if (load == code || (load[-1] != 0x48 && load[-1] != 0x4C) || (load[1] & 0xC7) != 0x05) continue; // lea reg, [rip + disp32]
            int32_t displacement;
            std::memcpy(&displacement, load + 2, sizeof(displacement));
            const uint8_t* const name = load + 6 + displacement;
            size_t index = variables_count;
            for (size_t i = 0; i < variables_count && index == variables_count; ++i)
               for (size_t j = 0; j < names_count[i]; ++j)
                  if (names[i][j] == name) index = i;
            if (index == variables_count) continue;

            if (legacy_lut_size && variables[index] == &state.lut_size)
            {
               const auto* ref = FindLUTSizeRef(load - 1, code, code + size);
               MEMORY_BASIC_INFORMATION region{};
               if (image.Contains(ref, sizeof(int32_t)) && reinterpret_cast<uintptr_t>(ref) % alignof(int32_t) == 0 &&
                   VirtualQuery(ref, &region, sizeof(region)) && region.State == MEM_COMMIT &&
                   (region.Protect == PAGE_READWRITE || region.Protect == PAGE_WRITECOPY))
               {
                  if (globals[index] && globals[index] != ref) ambiguous[index] = true;
                  globals[index] = ref;
               }
               continue;
            }

            constexpr size_t max_distance = 44;
            constexpr uint8_t max_register_function_offset = 0x20;
            const uint8_t* global = nullptr;
            bool registered = false;
            for (const uint8_t* next = load + 6; next < load + 6 + max_distance; ++next)
            {
               if (next[0] == 0x48 && next[1] == 0x8D && next[2] == 0x0D && next[7] == 0xE8)
               {
                  std::memcpy(&displacement, next + 3, sizeof(displacement));
                  global = next + 7 + displacement;
                  break;
               }
               if (next[0] == 0xFF && (next[1] == 0x90 || next[1] == 0x92 || (next[1] & 0xF8) == 0xD0)) break;
               if (next[0] == 0xFF && next[1] == 0x50 && next[2] <= max_register_function_offset)
               {
                  registered = true;
                  next += 2;
               }
               else if (registered && next[0] == 0x48 && next[1] == 0x89 && next[2] == 0x05) // mov [rip + disp32], rax
               {
                  std::memcpy(&displacement, next + 3, sizeof(displacement));
                  global = next + 7 + displacement - variable_target_offset;
                  break;
               }
            }
            if (!global || !image.Contains(global, variable_data_offset + sizeof(void*)) || !IsReadable(global, variable_data_offset + sizeof(void*)) || IsExecutable(global)) continue;
            if (globals[index] && globals[index] != global) ambiguous[index] = true;
            globals[index] = global;
         }
      }

      for (size_t i = 0; i < variables_count; ++i)
      {
         if (globals[i] && !ambiguous[i])
            variables[i]->data_slot = legacy_lut_size && variables[i] == &state.lut_size ? globals[i] : globals[i] + variable_data_offset;
      }
#else
      (void)module;
      (void)variables;
      (void)variables_count;
      (void)legacy_lut_size;
#endif
   }

   // The game and render thread copies of a variable with values in the expected range.
   // The default bound is for small integer CVars. Other callers supply their own.
   template <typename T = int32_t>
   inline T* GetValues(const Variable& variable, T max_value = 64)
   {
      if (!variable.data_slot) return nullptr;
      T* values = nullptr;
      std::memcpy(&values, variable.data_slot, sizeof(values));
      if (!EngineVersionDetail::IsReadable(values, sizeof(T) * 2) ||
          !(values[0] >= T(-1) && values[0] <= max_value && values[1] >= T(-1) && values[1] <= max_value))
         return nullptr;
      return values;
   }

   // Overrides the variable while its value is in the range that needs it, and restores what it replaced when "force" is off
   inline void Override(Variable& variable, bool force, int32_t min_overridden_value, int32_t max_overridden_value, int32_t forced_value)
   {
      int32_t* const values = GetValues(variable);
      if (!values) return;
      if (force)
      {
         for (int i = 0; i < 2; ++i)
         {
            if (values[i] < min_overridden_value || values[i] > max_overridden_value) continue;
            if (!variable.overridden) std::memcpy(variable.original_values, values, sizeof(variable.original_values));
            variable.overridden = true;
            values[i] = forced_value;
         }
      }
      else if (variable.overridden)
      {
         for (int i = 0; i < 2; ++i)
            if (values[i] == forced_value) values[i] = variable.original_values[i];
         variable.overridden = false;
      }
   }

   // How much the resolution of cascaded shadow maps needs to grow for a view of the given aspect ratio to keep the sharpness they have at the reference one,
   // if the view got wider by extending its horizontal FOV
   inline double GetShadowsResolutionScale(double aspect_ratio)
   {
      if (!(aspect_ratio > shadows_reference_aspect_ratio)) return 1.0;
      return std::sqrt((aspect_ratio * aspect_ratio + 1.0) / (shadows_reference_aspect_ratio * shadows_reference_aspect_ratio + 1.0));
   }

   inline void UpdateShadowsResolution(bool scale, double aspect_ratio)
   {
      int32_t* const values = GetValues(state.shadows_resolution, max_shadows_resolution);
      if (!values) return;
      // Anything else than what was last written is the game's own value
      if (values[0] != state.shadows_forced_resolution || state.shadows_forced_resolution == 0) state.shadows_original_resolution = values[0];
      if (state.shadows_original_resolution <= 0) return;
      const int32_t resolution = scale ? (std::min)(int32_t(std::lround(state.shadows_original_resolution * GetShadowsResolutionScale(aspect_ratio))), max_shadows_resolution) : state.shadows_original_resolution;
      if (!scale && state.shadows_forced_resolution == 0) return;
      values[0] = resolution;
      values[1] = resolution;
      state.shadows_forced_resolution = scale ? resolution : 0;
   }

   inline void Search(uint16_t engine_version)
   {
      if (state.searched) return;
      state.searched = true;
      Variable* const variables[] = {&state.method_ue5, &state.method_ue4, &state.quality_ue4, &state.shadows_resolution,
         &state.lut_size, &state.lut_update_every_frame, &state.primary_screen_percentage, &state.secondary_screen_percentage};
      FindVariables(GetModuleHandleW(nullptr), variables, std::size(variables), engine_version >= 408 && engine_version < 502);
      reshade::log::message(reshade::log::level::info, state.method_ue5.data_slot || state.method_ue4.data_slot ? "UE Console Variables: anti-aliasing method found." : "UE Console Variables: anti-aliasing method not found.");
      reshade::log::message(reshade::log::level::info, state.shadows_resolution.data_slot ? "UE Console Variables: cascaded shadows resolution found." : "UE Console Variables: cascaded shadows resolution not found.");
      reshade::log::message(reshade::log::level::info, state.lut_size.data_slot ? "UE Console Variables: LUT size found." : "UE Console Variables: LUT size not found.");
      for (const Variable* variable : {&state.primary_screen_percentage, &state.secondary_screen_percentage})
      {
         const float* const values = GetValues(*variable, 1000.f);
         std::string name;
         for (const wchar_t c : variable->name) name += static_cast<char>(c); // The names are ASCII
         if (values)
            reshade::log::message(reshade::log::level::info, std::format("UE Console Variables: {} found ({}, {}).", name, values[0], values[1]).c_str());
         else
            reshade::log::message(reshade::log::level::info, std::format("UE Console Variables: {} {}.", name, variable->data_slot ? "found, but its values don't look valid" : "not found").c_str());
      }
   }

   // Returns whether the variable was found (and set)
   inline bool SetLUTSize(uint16_t engine_version, int32_t size)
   {
      if (engine_version < 408) return false;
      Search(engine_version);
      if (engine_version < 502)
      {
         // The renderer reads this single int directly. Its neighbour is unrelated.
         auto* value = static_cast<int32_t*>(const_cast<void*>(state.lut_size.data_slot));
         if (!value || *value <= 0 || *value > max_lut_size) return false; // Not a plausible LUT size, we might have found the wrong global
         *value = size;
         return true;
      }
      if (int32_t* values = GetValues(state.lut_size, max_lut_size))
      {
         values[0] = values[1] = size;
         return true;
      }
      return false;
   }

   // Call it once per frame from present, with the aspect ratio of the game's output.
   inline void Update(uint16_t engine_version, double aspect_ratio, bool has_aa)
   {
      const bool enabled = state.enabled.load(std::memory_order_relaxed);
      const bool scale_shadows = state.scale_shadows.load(std::memory_order_relaxed);
      const bool redraw_lut = engine_version >= 503;
      // UE 4.0-4.2 only register r.ScreenPercentage through the console manager.
      const bool supports_primary_scale = engine_version >= 403 && engine_version < 500;
      const bool force_secondary_scale = engine_version >= 419 && engine_version < 500;
      if (enabled || scale_shadows || redraw_lut || supports_primary_scale) Search(engine_version);
      if (!state.searched) return;

      if (redraw_lut)
         Override(state.lut_update_every_frame, true, 0, 0, 1);

      if (supports_primary_scale)
      {
         const int32_t* method = GetValues(state.method_ue4);
         const int32_t* quality = GetValues(state.quality_ue4);
         const bool aa_off = (method && method[0] == 0 && method[1] == 0) || (quality && quality[0] == 0 && quality[1] == 0);
         const bool force = aa_off && !enabled && !has_aa;
         auto& primary = state.primary_screen_percentage;
         if (float* values = GetValues(primary, 1000.f); values && (force || primary.overridden))
         {
            for (int i = 0; i < 2; ++i)
            {
               if (force)
               {
                  if (!primary.overridden || values[i] != 100.f) state.original_primary_scale[i] = values[i];
                  values[i] = 100.f;
               }
               else if (values[i] == 100.f)
                  values[i] = state.original_primary_scale[i];
            }
            primary.overridden = force;
         }
      }
      if (force_secondary_scale)
      {
         if (float* values = GetValues(state.secondary_screen_percentage, 1000.f))
            values[0] = values[1] = 100.f;
      }

      UpdateShadowsResolution(scale_shadows, aspect_ratio);

      // No anti-aliasing or FXAA become TAA; MSAA and TSR are left alone
      Override(state.method_ue5, enabled, 0, method_fxaa, method_taa);
      Override(state.method_ue4, enabled, 0, method_fxaa, method_taa);
      Override(state.quality_ue4, enabled, 0, min_taa_quality - 1, forced_taa_quality);
   }

   inline void LoadConfigs(reshade::api::effect_runtime* runtime, const char* section)
   {
      bool enabled = state.enabled, scale_shadows = state.scale_shadows;
      reshade::get_config_value(runtime, section, "ForceTAA", enabled);
      reshade::get_config_value(runtime, section, "ScaleShadowsWithAspectRatio", scale_shadows);
      state.enabled = enabled;
      state.scale_shadows = scale_shadows;
   }

   inline void DrawSettings(reshade::api::effect_runtime* runtime, const char* section)
   {
      bool enabled = state.enabled.load(std::memory_order_relaxed);
      if (ImGui::Checkbox("Force TAA", &enabled))
      {
         state.enabled = enabled;
         reshade::set_config_value(runtime, section, "ForceTAA", enabled);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("%s", "Makes the game use its temporal anti-aliasing (and so jitter the image and draw motion vectors) even if it's set to FXAA or to none.\nMSAA and TSR are left alone.");
      if (state.searched)
      {
         const Variable& method = state.method_ue5.data_slot ? state.method_ue5 : state.method_ue4;
         const int32_t* const values = GetValues(method);
         if (values)
            ImGui::Text("Force TAA: anti-aliasing method %d%s", values[0], method.overridden ? " (forced)" : "");
         else
            ImGui::TextUnformatted("Force TAA: console variable not found");
      }

      bool scale_shadows = state.scale_shadows.load(std::memory_order_relaxed);
      if (ImGui::Checkbox("Scale Shadows With Aspect Ratio", &scale_shadows))
      {
         state.scale_shadows = scale_shadows;
         reshade::set_config_value(runtime, section, "ScaleShadowsWithAspectRatio", scale_shadows);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("%s", "Raises the resolution of cascaded shadow maps on screens wider than 16:9, where they'd otherwise get blurrier.\nIt assumes the game shows more on the sides of wider screens. It only takes effect the next time the game applies its settings.");
      if (state.searched && (scale_shadows || state.shadows_forced_resolution != 0))
      {
         if (GetValues(state.shadows_resolution, max_shadows_resolution))
            ImGui::Text("Shadows: cascades resolution %d, from the game's %d", state.shadows_forced_resolution != 0 ? state.shadows_forced_resolution : state.shadows_original_resolution, state.shadows_original_resolution);
         else
            ImGui::TextUnformatted("Shadows: console variable not found");
      }
   }
}
