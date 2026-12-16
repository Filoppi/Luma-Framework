#pragma once

// Editor of any console variable of the engine, by name.
// The console manager is "IConsoleManager::Singleton", which the code that registers variables loads (either inline or in the "TAutoConsoleVariable<T>" constructor it calls).
// Its first member is the map of all the console objects by name ("TMap<FString, IConsoleObject*>"), whose elements start with the name and the object, in both the sparse and compact set layouts.
// The type of a variable comes from its "IsVariableBool/Int/Float/String" virtual functions, which are four consecutive constant "return true/false" in every engine version,
// followed by "AsVariableBool/Int/Float/String", which return the address of the value's two thread copies ("TConsoleVariableData<T>").
// Variables that reference a global ("FConsoleVariableRef<T>") return none, they end with the reference and the game thread copy of the value, which is found by matching the two.
// Values are written directly to both copies, so the game isn't notified of the change (variables the engine caches elsewhere won't update until it reads them again).
// Strings are read only.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>
#include <Windows.h>
#include "engine_version.hpp"

namespace UE::ConsoleVariables::Editor
{
   enum class Type : uint8_t
   {
      None,
      Bool,
      Int,
      Float,
      String,
   };

   struct Entry
   {
      std::string name;
      std::string lower_name;
      const uint8_t* object = nullptr;
   };

   struct Location
   {
      Type type = Type::None;
      bool is_reference = false;
      uint8_t* game_value = nullptr; // Game thread copy
      uint8_t* other_value = nullptr; // Render thread copy, or the referenced global
   };

   struct State
   {
      bool searched = false;
      const uint8_t* const* manager_slot = nullptr; // &IConsoleManager::Singleton
      size_t map_offset = 0;
      size_t element_stride = 0;
      std::vector<Entry> entries;

      char name[256] = {};
      char value[128] = {};
      const Entry* match = nullptr;
      Location location;
      std::string status;
   };
   inline State state;

   // "TMap<FString, IConsoleObject*>" element: FString {TCHAR* Data; int32 Num; int32 Max;}, then the object
   constexpr size_t element_object_offset = 0x10;
   constexpr size_t max_name_length = 512;
   constexpr size_t max_suggestions = 32;

   // Skips the queries of memory regions that are already known to be readable
   struct ReadableCache
   {
      uintptr_t begin = 0, end = 0;

      bool Check(const void* address, size_t size)
      {
         const uintptr_t first = reinterpret_cast<uintptr_t>(address);
         if (first >= begin && first + size >= first && first + size <= end) return true;
         if (!EngineVersionDetail::IsReadable(address, size)) return false;
         MEMORY_BASIC_INFORMATION region{};
         if (VirtualQuery(address, &region, sizeof(region)))
         {
            begin = reinterpret_cast<uintptr_t>(region.BaseAddress);
            end = begin + region.RegionSize;
         }
         return true;
      }
   };

   inline bool IsModuleData(const void* address)
   {
      MEMORY_BASIC_INFORMATION region{};
      if (!VirtualQuery(address, &region, sizeof(region)) || region.State != MEM_COMMIT || region.Type != MEM_IMAGE) return false;
      const DWORD access = region.Protect & 0xFF;
      return (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0 && (access == PAGE_READWRITE || access == PAGE_WRITECOPY);
   }

   // Follows incremental linking thunks, returns null if the function can't be read
   inline const uint8_t* ResolveFunction(const void* function)
   {
      const auto* code = static_cast<const uint8_t*>(function);
      for (int i = 0; i < 4; ++i)
      {
         if (!code || !EngineVersionDetail::IsExecutable(code) || !EngineVersionDetail::IsReadable(code, 16)) return nullptr;
         if (code[0] != 0xE9) return code;
         int32_t displacement;
         std::memcpy(&displacement, code + 1, sizeof(displacement));
         code += 5 + displacement;
      }
      return nullptr;
   }

   // 1 for "return true", 0 for "return false", -1 for anything else
   inline int GetConstantBool(const uint8_t* code)
   {
      if (!code) return -1;
      if (code[0] == 0xB0 && code[1] == 0x01 && code[2] == 0xC3) return 1; // mov al, 1
      if (code[0] == 0xB8 && code[1] == 0x01 && code[2] == 0 && code[3] == 0 && code[4] == 0 && code[5] == 0xC3) return 1; // mov eax, 1
      if (code[0] >= 0x30 && code[0] <= 0x33 && code[1] == 0xC0 && code[2] == 0xC3) return 0; // xor al/eax, al/eax
      return -1;
   }

   // Offset of "lea rax, [rcx + displacement]; ret", or -1 (e.g. for "return nullptr")
   inline ptrdiff_t GetReturnedMemberOffset(const uint8_t* code)
   {
      if (!code || code[0] != 0x48 || code[1] != 0x8D) return -1;
      if (code[2] == 0x41 && code[4] == 0xC3) return static_cast<int8_t>(code[3]);
      if (code[2] == 0x81 && code[7] == 0xC3)
      {
         int32_t displacement;
         std::memcpy(&displacement, code + 3, sizeof(displacement));
         return displacement;
      }
      return -1;
   }

   inline size_t GetValueSize(Type type)
   {
      switch (type)
      {
      case Type::Bool: return sizeof(bool);
      case Type::Int: return sizeof(int32_t);
      case Type::Float: return sizeof(float);
      case Type::String: return 0x10; // FString
      default: return 0;
      }
   }

   inline Location GetLocation(const uint8_t* object)
   {
      Location location;
      if (!object || !EngineVersionDetail::IsReadable(object, sizeof(void*))) return location;
      const void* const* vtable = nullptr;
      std::memcpy(&vtable, object, sizeof(vtable));

      constexpr size_t max_slots = 64;
      int constants[max_slots];
      const uint8_t* functions[max_slots] = {};
      size_t slots = 0;
      for (; slots < max_slots; ++slots)
      {
         if (!EngineVersionDetail::IsReadable(vtable + slots, sizeof(void*))) break;
         functions[slots] = ResolveFunction(vtable[slots]);
         if (!functions[slots]) break; // Past the end of the virtual table
         constants[slots] = GetConstantBool(functions[slots]);
      }

      constexpr size_t types_count = 4;
      size_t first = slots;
      int true_index = -1;
      for (size_t i = 0; i + types_count <= slots && first == slots; ++i)
      {
         int trues = 0;
         bool constant = true;
         for (size_t j = 0; j < types_count; ++j)
         {
            constant &= constants[i + j] >= 0;
            if (constants[i + j] == 1)
            {
               ++trues;
               true_index = int(j);
            }
         }
         if (constant && trues == 1) first = i;
      }
      if (first == slots) return location; // A command, or a variable of another kind
      location.type = static_cast<Type>(int(Type::Bool) + true_index);
      const size_t value_size = GetValueSize(location.type);

      const size_t as_variable_slot = first + types_count + size_t(true_index);
      const ptrdiff_t data_offset = as_variable_slot < slots ? GetReturnedMemberOffset(functions[as_variable_slot]) : -1;
      if (data_offset > 0)
      {
         auto* data = const_cast<uint8_t*>(object) + data_offset;
         if (EngineVersionDetail::IsReadable(data, value_size * 2))
         {
            location.game_value = data;
            location.other_value = data + value_size;
         }
         return location;
      }

      // "T& RefValue; T MainValue;"
      if (location.type == Type::String) return location;
      location.is_reference = true;
      constexpr size_t first_member_offset = 0x10, max_object_size = 0x200;
      for (size_t offset = first_member_offset; offset + sizeof(void*) + value_size <= max_object_size; offset += sizeof(void*))
      {
         if (!EngineVersionDetail::IsReadable(object + offset, sizeof(void*) + value_size)) break;
         uint8_t* reference = nullptr;
         std::memcpy(&reference, object + offset, sizeof(reference));
         if (!reference || reinterpret_cast<uintptr_t>(reference) % value_size != 0 || !IsModuleData(reference) ||
             !EngineVersionDetail::IsReadable(reference, value_size)) continue;
         auto* main_value = const_cast<uint8_t*>(object) + offset + sizeof(void*);
         if (std::memcmp(reference, main_value, value_size) != 0) continue;
         location.game_value = main_value;
         location.other_value = reference;
         break;
      }
      return location;
   }

   inline bool ReadElement(const uint8_t* element, ReadableCache& cache, std::wstring_view& name, const uint8_t*& object)
   {
      const wchar_t* data = nullptr;
      int32_t num = 0, max = 0;
      std::memcpy(&data, element, sizeof(data));
      std::memcpy(&num, element + sizeof(data), sizeof(num));
      std::memcpy(&max, element + sizeof(data) + sizeof(num), sizeof(max));
      if (num < 2 || size_t(num) > max_name_length || max < num || reinterpret_cast<uintptr_t>(data) % sizeof(wchar_t) != 0) return false;
      if (!cache.Check(data, size_t(num) * sizeof(wchar_t)) || data[num - 1] != 0) return false;
      std::memcpy(&object, element + element_object_offset, sizeof(object));
      if (!object || reinterpret_cast<uintptr_t>(object) % sizeof(void*) != 0) return false;
      name = {data, size_t(num - 1)};
      return true;
   }

   // Reads the elements of the map at the given offset of the manager. Sparse arrays have holes, which don't read as valid elements.
   inline bool ReadMap(const uint8_t* manager, size_t offset, size_t stride, std::vector<Entry>* entries)
   {
      const uint8_t* elements = nullptr;
      int32_t count = 0, max = 0;
      if (!EngineVersionDetail::IsReadable(manager + offset, sizeof(elements) + sizeof(count) * 2)) return false;
      std::memcpy(&elements, manager + offset, sizeof(elements));
      std::memcpy(&count, manager + offset + sizeof(elements), sizeof(count));
      std::memcpy(&max, manager + offset + sizeof(elements) + sizeof(count), sizeof(max));
      constexpr int32_t max_elements = 1 << 20;
      if (count <= 0 || max < count || max > max_elements || !EngineVersionDetail::IsReadable(elements, size_t(count) * stride)) return false;

      ReadableCache cache;
      size_t valid = 0;
      const size_t checked = entries ? size_t(count) : (std::min)(size_t(count), size_t(64));
      for (size_t i = 0; i < checked; ++i)
      {
         std::wstring_view name;
         const uint8_t* object = nullptr;
         if (!ReadElement(elements + i * stride, cache, name, object)) continue;
         ++valid;
         if (!entries) continue;
         Entry entry;
         entry.name.reserve(name.size());
         for (const wchar_t c : name) entry.name += c < 0x80 ? char(c) : '?';
         entry.lower_name = entry.name;
         for (char& c : entry.lower_name) c = char(std::tolower(static_cast<unsigned char>(c)));
         entry.object = object;
         entries->push_back(std::move(entry));
      }
      return valid * 2 >= checked;
   }

   inline const uint8_t* GetManager()
   {
      if (!state.manager_slot) return nullptr;
      const uint8_t* manager = nullptr;
      std::memcpy(&manager, state.manager_slot, sizeof(manager));
      return manager;
   }

   inline void RefreshEntries()
   {
      state.entries.clear();
      state.match = nullptr;
      state.location = {};
      if (const uint8_t* manager = GetManager())
         ReadMap(manager, state.map_offset, state.element_stride, &state.entries);
      std::sort(state.entries.begin(), state.entries.end(), [](const Entry& a, const Entry& b) { return a.lower_name < b.lower_name; });
   }

   // Checks whether the slot holds the console manager, whose map contains the given name
   inline bool TryManagerSlot(const uint8_t* slot, std::wstring_view expected_name)
   {
      if (reinterpret_cast<uintptr_t>(slot) % sizeof(void*) != 0 || !IsModuleData(slot)) return false;
      const uint8_t* manager = nullptr;
      std::memcpy(&manager, slot, sizeof(manager));
      constexpr size_t max_map_offset = 0x40;
      if (!manager || !EngineVersionDetail::IsReadable(manager, max_map_offset + 0x10)) return false;
      for (size_t offset = sizeof(void*); offset <= max_map_offset; offset += sizeof(void*))
      {
         for (const size_t stride : {size_t(0x20), size_t(0x18)}) // Sparse set element (with the hash links), compact set element
         {
            if (!ReadMap(manager, offset, stride, nullptr)) continue;
            std::vector<Entry> entries;
            ReadMap(manager, offset, stride, &entries);
            for (const Entry& entry : entries)
            {
               if (entry.name.size() != expected_name.size()) continue;
               bool equal = true;
               for (size_t i = 0; i < expected_name.size() && equal; ++i)
                  equal = std::tolower(static_cast<unsigned char>(entry.name[i])) == std::towlower(expected_name[i]);
               if (!equal) continue;
               state.manager_slot = reinterpret_cast<const uint8_t* const*>(slot);
               state.map_offset = offset;
               state.element_stride = stride;
               return true;
            }
         }
      }
      return false;
   }

   inline void Search()
   {
      if (state.searched) return;
      state.searched = true;
#if defined(_M_X64)
      using namespace EngineVersionDetail;
      const HMODULE module = GetModuleHandleW(nullptr);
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

      // Variables registered in every engine version
      constexpr std::wstring_view names[] = {L"r.ScreenPercentage", L"r.Shadow.MaxCSMResolution", L"r.PostProcessAAQuality", L"r.AntiAliasingMethod", L"r.DefaultFeature.AntiAliasing"};
      constexpr size_t max_copies = 8;
      const uint8_t* copies[std::size(names)][max_copies] = {};
      size_t copies_count[std::size(names)] = {};
      for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index)
      {
         const auto& section = sections[section_index];
         if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0 || section.VirtualAddress >= image.size) continue;
         const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
         const auto* data = base + section.VirtualAddress;
         if (!IsReadable(data, size)) continue;
         for (size_t i = 0; i < std::size(names); ++i)
         {
            const auto* const name = reinterpret_cast<const uint8_t*>(names[i].data());
            const size_t name_size = (names[i].size() + 1) * sizeof(wchar_t);
            const uint8_t* found = data;
            while ((found = std::search(found, data + size, name, name + name_size)) != data + size)
            {
               if (found - data >= 2 && found[-2] == 0 && found[-1] == 0 && (found - data) % 2 == 0 && copies_count[i] < max_copies)
                  copies[i][copies_count[i]++] = found;
               ++found;
            }
         }
      }

      std::vector<const uint8_t*> tried_slots;
      // "mov reg, [rip + displacement]" loads of a global
      const auto try_loads = [&](const uint8_t* begin, const uint8_t* end, std::wstring_view name) {
         for (const uint8_t* p = begin; p + 7 <= end; ++p)
         {
            if ((p[0] != 0x48 && p[0] != 0x4C) || p[1] != 0x8B || (p[2] & 0xC7) != 0x05) continue;
            int32_t displacement;
            std::memcpy(&displacement, p + 3, sizeof(displacement));
            const uint8_t* slot = p + 7 + displacement;
            if (!image.Contains(slot, sizeof(void*)) || std::find(tried_slots.begin(), tried_slots.end(), slot) != tried_slots.end()) continue;
            tried_slots.push_back(slot);
            if (TryManagerSlot(slot, name)) return true;
         }
         return false;
      };

      for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections && !state.manager_slot; ++section_index)
      {
         const auto& section = sections[section_index];
         if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section.VirtualAddress >= image.size) continue;
         const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
         const auto* code = base + section.VirtualAddress;
         constexpr size_t before = 96, after = 64, constructor_size = 192;
         if (size <= before + after || !IsReadable(code, size)) continue;
         const uint8_t* const end = code + size - after;
         for (const uint8_t* load = code + before; load < end && !state.manager_slot; ++load)
         {
            load = static_cast<const uint8_t*>(std::memchr(load, 0x8D, end - load));
            if (!load) break;
            if ((load[-1] != 0x48 && load[-1] != 0x4C) || (load[1] & 0xC7) != 0x05) continue; // lea reg, [rip + disp32]
            int32_t displacement;
            std::memcpy(&displacement, load + 2, sizeof(displacement));
            const uint8_t* const name = load + 6 + displacement;
            size_t index = std::size(names);
            for (size_t i = 0; i < std::size(names) && index == std::size(names); ++i)
               for (size_t j = 0; j < copies_count[i]; ++j)
                  if (copies[i][j] == name) index = i;
            if (index == std::size(names)) continue;

            // The singleton is loaded around the inlined registration, or in the constructor it calls
            if (try_loads(load - before, load + after, names[index])) break;
            for (const uint8_t* call = load + 6; call + 5 <= load + after; ++call)
            {
               const uint8_t* target = image.ResolveCall(call);
               if (target && image.Contains(target, constructor_size) && IsReadable(target, constructor_size) && try_loads(target, target + constructor_size, names[index])) break;
            }
         }
      }

      if (state.manager_slot)
      {
         RefreshEntries();
         reshade::log::message(reshade::log::level::info, std::format("UE Console Variables Editor: console manager found ({} console objects).", state.entries.size()).c_str());
      }
      else
      {
         reshade::log::message(reshade::log::level::info, "UE Console Variables Editor: console manager not found.");
      }
#endif
   }

   inline const Entry* FindEntry(std::string_view name)
   {
      std::string lower(name);
      for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
      const auto it = std::lower_bound(state.entries.begin(), state.entries.end(), lower, [](const Entry& entry, const std::string& value) { return entry.lower_name < value; });
      return it != state.entries.end() && it->lower_name == lower ? &*it : nullptr;
   }

   inline void Select(const Entry* entry)
   {
      state.match = entry;
      state.location = entry ? GetLocation(entry->object) : Location{};
      state.status.clear();
   }

   inline const char* GetTypeName(Type type)
   {
      switch (type)
      {
      case Type::Bool: return "bool";
      case Type::Int: return "int";
      case Type::Float: return "float";
      case Type::String: return "string";
      default: return "not a variable";
      }
   }

   inline std::string ReadValue(const Location& location)
   {
      const size_t size = GetValueSize(location.type);
      if (!location.game_value || !EngineVersionDetail::IsReadable(location.game_value, size)) return {};
      switch (location.type)
      {
      case Type::Bool: return *location.game_value ? "true" : "false";
      case Type::Int:
      {
         int32_t value;
         std::memcpy(&value, location.game_value, sizeof(value));
         return std::to_string(value);
      }
      case Type::Float:
      {
         float value;
         std::memcpy(&value, location.game_value, sizeof(value));
         return std::format("{}", value);
      }
      case Type::String:
      {
         const wchar_t* data = nullptr;
         int32_t num = 0;
         std::memcpy(&data, location.game_value, sizeof(data));
         std::memcpy(&num, location.game_value + sizeof(data), sizeof(num));
         if (num <= 1) return {};
         if (size_t(num) > max_name_length || !EngineVersionDetail::IsReadable(data, size_t(num) * sizeof(wchar_t))) return {};
         std::string value;
         for (int32_t i = 0; i < num - 1; ++i) value += data[i] < 0x80 ? char(data[i]) : '?';
         return value;
      }
      default: return {};
      }
   }

   inline bool ParseBool(std::string_view text, bool& value)
   {
      std::string lower(text);
      for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
      if (lower == "true" || lower == "on" || lower == "yes") value = true;
      else if (lower == "false" || lower == "off" || lower == "no") value = false;
      else
      {
         char* end = nullptr;
         const double number = std::strtod(lower.c_str(), &end);
         if (end == lower.c_str() || *end != 0) return false;
         value = number != 0.0;
      }
      return true;
   }

   // Writes both copies of the value. Call it from present.
   inline bool WriteValue(const Location& location, const char* text)
   {
      const size_t size = GetValueSize(location.type);
      if (!location.game_value || !location.other_value || location.type == Type::String ||
          !EngineVersionDetail::IsReadable(location.game_value, size) || !EngineVersionDetail::IsReadable(location.other_value, size)) return false;
      uint8_t bytes[sizeof(float)] = {};
      if (location.type == Type::Bool)
      {
         bool value;
         if (!ParseBool(text, value)) return false;
         bytes[0] = value ? 1 : 0;
      }
      else
      {
         char* end = nullptr;
         const double number = std::strtod(text, &end);
         if (end == text || *end != 0) return false;
         if (location.type == Type::Int)
         {
            const int32_t value = int32_t(std::clamp(number, double(INT32_MIN), double(INT32_MAX)));
            std::memcpy(bytes, &value, sizeof(value));
         }
         else
         {
            const float value = float(number);
            std::memcpy(bytes, &value, sizeof(value));
         }
      }
      std::memcpy(location.game_value, bytes, size);
      std::memcpy(location.other_value, bytes, size);
      return true;
   }

   // ImGui is drawn during present, so values can be written directly from here
   inline void DrawSettings()
   {
      if (!ImGui::TreeNode("Console Variables Editor")) return;
      Search();
      if (!state.manager_slot)
      {
         ImGui::TextUnformatted("The console manager wasn't found");
         ImGui::TreePop();
         return;
      }

      if (ImGui::Button("Refresh List"))
      {
         const std::string previous = state.match ? state.match->name : std::string();
         RefreshEntries();
         Select(previous.empty() ? nullptr : FindEntry(previous));
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("%s", "Reads the list of console variables again, to include the ones registered after it was first read.");
      ImGui::SameLine();
      ImGui::Text("%zu console objects", state.entries.size());

      const float spacing = ImGui::GetStyle().ItemSpacing.x;
      const float set_width = ImGui::CalcTextSize("Set").x + ImGui::GetStyle().FramePadding.x * 2.f;
      const float available = ImGui::GetContentRegionAvail().x - set_width - spacing * 3.f;

      ImGui::SetNextItemWidth(available * 0.5f);
      if (ImGui::InputTextWithHint("##CVarName", "Console variable", state.name, sizeof(state.name)))
         Select(FindEntry(state.name));

      std::string current = state.match ? ReadValue(state.location) : std::string();
      char current_buffer[256];
      std::snprintf(current_buffer, sizeof(current_buffer), "%s", current.c_str());
      ImGui::SameLine();
      ImGui::SetNextItemWidth(available * 0.25f);
      ImGui::InputText("##CVarCurrent", current_buffer, sizeof(current_buffer), ImGuiInputTextFlags_ReadOnly);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("%s", "The current (game thread) value");

      const bool can_write = state.match && state.location.game_value && state.location.type != Type::String;
      ImGui::BeginDisabled(!can_write);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(available * 0.25f);
      bool set = ImGui::InputText("##CVarValue", state.value, sizeof(state.value), ImGuiInputTextFlags_EnterReturnsTrue);
      ImGui::SameLine();
      set |= ImGui::Button("Set");
      ImGui::EndDisabled();
      if (set && can_write)
         state.status = WriteValue(state.location, state.value) ? std::string() : std::format("\"{}\" isn't a valid {} value", state.value, GetTypeName(state.location.type));

      if (state.match)
      {
         if (!state.location.game_value && state.location.type != Type::None)
            ImGui::Text("%s: %s, its value wasn't found", state.match->name.c_str(), GetTypeName(state.location.type));
         else
            ImGui::Text("%s: %s%s%s", state.match->name.c_str(), GetTypeName(state.location.type), state.location.is_reference ? " (reference)" : "",
               state.location.type == Type::String ? ", read only" : "");
         if (!state.status.empty())
            ImGui::TextUnformatted(state.status.c_str());
      }
      else if (state.name[0] != 0)
      {
         // Suggestions, by substring
         std::string lower(state.name);
         for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
         size_t shown = 0;
         if (ImGui::BeginChild("##CVarSuggestions", ImVec2(0.f, ImGui::GetTextLineHeightWithSpacing() * 10.f), true))
         {
            for (const Entry& entry : state.entries)
            {
               if (entry.lower_name.find(lower) == std::string::npos) continue;
               if (shown++ >= max_suggestions)
               {
                  ImGui::TextUnformatted("...");
                  break;
               }
               if (ImGui::Selectable(entry.name.c_str()))
               {
                  std::snprintf(state.name, sizeof(state.name), "%s", entry.name.c_str());
                  Select(&entry);
               }
            }
         }
         ImGui::EndChild();
      }
      ImGui::TreePop();
   }
}
