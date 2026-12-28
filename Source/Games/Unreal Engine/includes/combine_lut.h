#pragma once

#include "game_id.h"
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <d3d11TokenizedProgramFormat.hpp>

namespace UE::CombineLUT
{
   enum class Stage : uint8_t { Pixel, Compute };
   enum class Dimensions : uint8_t { Unwrapped2D, Volume3D };
   enum class Method : uint8_t { Filmic, ACESInnerLUT };
   enum class CallType : uint8_t { Original, Luma, LumaForceCompute };

   inline constexpr Dimensions DefaultDimensions = Dimensions::Volume3D; // Always true in SM5 DX11/DX12

   // Combined LUT upgrades. Each one changes both the LUT builders (Luma's ones through shader defines, the game's ones through patches) and the tonemappers that sample the LUTs (through patches),
   // in pairs, so they are decided on boot and can't change after.
   enum class Upgrades : uint32_t
   {
      None = 0,
      FixEarlyLog = 1 << 0, // UE 4.8-4.15: add the (4.16) black offset to the LUT input log encoding, it clipped near black detail
      ImprovePrecision = 1 << 1, // UE 4.8+: bigger LUTs than the default 32x, through patches up to 5.1 and through "r.LUT.Size" after.
      FixOutputScale = 1 << 2, // UE 4.8-5.7: drop the 1/1.05 LUT output scale (and the tonemappers 1.05 multiplication), it wasted part of the LUT range
      ExtendLogRange = 1 << 3, // UE 4.8-5.7: encode more stops in the LUT input log encoding than the hard-coded 14 (which clipped highlights at ~44 linear), see "GetLogRange()"
      All = FixEarlyLog | ImprovePrecision | FixOutputScale | ExtendLogRange,
   };
   constexpr Upgrades operator|(Upgrades a, Upgrades b) { return Upgrades(uint32_t(a) | uint32_t(b)); }
   constexpr Upgrades operator&(Upgrades a, Upgrades b) { return Upgrades(uint32_t(a) & uint32_t(b)); }
   constexpr bool HasUpgrade(Upgrades upgrades, Upgrades upgrade) { return (uint32_t(upgrades) & uint32_t(upgrade)) != 0; }
   // UE 4.8-5.1 hard-coded the combined LUT size to 32 (texels per channel), both in the LUT builders and in the tonemappers that sample it.
   // 5.2+ made it variable ("r.LUT.Size", passed to the shaders through their constant buffers), so it's changed through the console variable at runtime instead.
   constexpr bool IsShaderLUTSizeVariable(uint32_t version) { return version >= 502; }
   inline constexpr uint32_t OriginalLUTSize = 32;
   inline constexpr uint32_t ImprovedLUTSize = 48;
   constexpr uint32_t GetLUTSize(Upgrades upgrades) { return HasUpgrade(upgrades, Upgrades::ImprovePrecision) ? ImprovedLUTSize : OriginalLUTSize; }
   // UE 4.8-5.7 hard-coded the LUT input log encoding to 14 stops around mid grey (0.18 maps to 444/1023), both in the LUT builders and in the tonemappers.
   // We extend it by as much as the LUT size allows without having less precision per stop than the vanilla LUTs.
   inline constexpr float OriginalLogRange = 14.f;
   inline constexpr float ExtendedLogRange = 18.f; // ~210 linear at the top (with the improved LUT size: 0.38 stops per texel, vanilla was 0.45)
   inline constexpr float ExtendedLogRangeOriginalLUTSize = 16.f; // ~96 linear at the top (0.52 stops per texel)
   constexpr float GetLogRange(Upgrades upgrades) { return HasUpgrade(upgrades, Upgrades::ExtendLogRange) ? (HasUpgrade(upgrades, Upgrades::ImprovePrecision) ? ExtendedLogRange : ExtendedLogRangeOriginalLUTSize) : OriginalLogRange; }
   constexpr uint8_t MaxGradingLUTCount = 4;  // Unreal Engine supports up to 4 LUTs, but the boot set only uses 1.

   constexpr bool IsSupportedVersion(uint32_t version)
   {
      return version == 300 || (version >= 400 && version <= 427) || (version >= 500 && version <= 509);
   }

   // Up to 4.7, the combined LUT only mixed SDR grading LUTs (16^3, 8 bit), tonemapping was done per pixel later.
   // Its shader, draw and globals didn't change from 4.0 to 4.7.
   constexpr bool IsGradingOnlyLegacyVersion(uint32_t version) { return version != 0 && version <= 407; }

   struct Permutation
   {
      uint16_t version = 0; // UE 4.27 = 427, UE 5.9 = 509.
      uint8_t grading_luts = 0;
      Dimensions dimensions = Dimensions::Volume3D;
      Stage stage = Stage::Pixel;
      Method method = Method::Filmic;
      bool output_srgb = false; // Since UE 5.x
      // Extra UE4 $Globals registers declared before the stock parameters, shifting the whole cbuffer layout.
      // 1 for UE 4.11-4.21 projects with "vr.InstancedStereo" (its "bIsInstancedStereo" global), more for engines that added globals to common includes.
      // These come from headers included before the tonemapping ones, so they aren't meant for the LUT, and we assume it never reads them (they are only padding to us).
      // If one was read, the detected offset would be wrong and the stock layout check would reject the shader, falling back to Legacy HDR.
      uint8_t leading_registers = 0;

      // Luma specific
      CallType call_type = CallType::Original;
      bool luma_edits = true; // Controls ENABLE_LUMA in the shader.
      bool skip_temperature = false; // Stock UE 4.27 can omit neutral white balance.

      static constexpr uint8_t parameters_number = 9;
      static constexpr uint8_t max_leading_registers = 15;

      static constexpr bool CanHaveInstancedStereo(uint16_t version) { return version >= 411 && version <= 421; }
      static constexpr bool CanHaveLeadingRegisters(uint16_t version) { return version >= 400 && version <= 427; }

      constexpr bool IsValid() const
      {
         if (!IsSupportedVersion(version) || grading_luts > MaxGradingLUTCount)
            return false;
         if (stage != Stage::Pixel && stage != Stage::Compute)
            return false;
         if (call_type > CallType::LumaForceCompute)
            return false;
         if (call_type == CallType::LumaForceCompute && stage != Stage::Compute)
            return false;
         if (method != Method::Filmic && method != Method::ACESInnerLUT) // TODO: clean this stuff, we likely don't care for it
            return false;
         if (method == Method::ACESInnerLUT && version < 508)
            return false;
         if (skip_temperature && version != 427)
            return false;
         // The LUT mixer is only replaced in place of the original draw (it's a pixel shader writing to a 16^3 SDR texture)
         if (IsGradingOnlyLegacyVersion(version) && (stage != Stage::Pixel || call_type != CallType::Original))
            return false;
         if (leading_registers > max_leading_registers || (leading_registers != 0 && !CanHaveLeadingRegisters(version)))
            return false;
         return true;
      }

      constexpr uint32_t Key() const
      {
         // Bit 0 is the ACES method in UE 5.8+ and the skip-temperature permutation in UE 4.27.
         // Bits 4–5: call type; bit 6: baseline variant; bit 7 and bits 21–23: leading registers (low bit, then the upper three).
         return 0xCE000000u |
            (uint32_t(leading_registers >> 1) << 21) |
            (uint32_t(version) << 12) |
            (uint32_t(grading_luts) << 8) |
            (uint32_t(leading_registers & 1) << 7) |
            (uint32_t(!luma_edits) << 6) |
            (uint32_t(call_type) << 4) |
            (uint32_t(output_srgb) << 3) |
            (uint32_t(dimensions) << 2) |
            (uint32_t(stage) << 1) | uint32_t(method) | uint32_t(skip_temperature);
      }

      // 5.7 changed the volume compute group from 8^3 to 4^3. Keep the game's dispatch counts intact by compiling exactly that group into our shader.
      constexpr uint32_t ThreadGroupSize() const { return (call_type != CallType::Original || (version >= 507 && dimensions == Dimensions::Volume3D)) ? 4 : 8; }
      constexpr const char* EntryPoint() const { if (version == 300) return "main"; return stage == Stage::Compute ? "mainCS" : "mainPS"; }
      std::array<std::pair<const char*, std::string>, parameters_number + 1> Defines() const
      {
         return { {
               {"LUMA_UE_VERSION", std::to_string(version)},
               {"LUMA_UE_LUT_COUNT", std::to_string(grading_luts)},
               {"LUMA_UE_LUT_2D", dimensions == Dimensions::Unwrapped2D ? "1" : "0"},
               {"LUMA_UE_COMPUTE", stage == Stage::Compute ? "1" : "0"},
               {"CALL_TYPE", (call_type >= CallType::LumaForceCompute) ? "2" : (call_type != CallType::Original ? "1" : "0")},
               {"TONEMAPPING_METHOD", method == Method::ACESInnerLUT ? "1" : "0"},
               {"THREADGROUP_SIZE", std::to_string(ThreadGroupSize())},
               {"OUTPUT_DEVICE_SRGB", output_srgb ? "1" : "0"},
               {"ENABLE_LUMA", luma_edits ? "1" : "0"},
               {"LUMA_UE_LEADING_REGISTERS", std::to_string(leading_registers)},
            } };
      }
   };
   inline std::optional<Permutation> Select(uint32_t major, uint32_t minor, uint8_t lut_count, Dimensions dimensions, Stage stage, Method method = Method::Filmic)
   {
      if (major > 5 || minor > 99) return std::nullopt;

      Permutation p{uint16_t(major * 100 + minor), lut_count, dimensions, stage, method};
      return p.IsValid() ? std::optional{p} : std::nullopt;
   }

   // The stock layout and the instanced stereo one are always included. "extra_leading_registers" adds another layout shift,
   // which is only known once the game creates its shaders (see "DeterminePermutationFromBytecode()").
   template<class Callback>
   void ForEachPermutation(uint16_t version, Callback&& callback, Dimensions dimensions = DefaultDimensions, uint8_t extra_leading_registers = 0)
   {
      if (!IsSupportedVersion(version) || (version >= 508 && dimensions == Dimensions::Unwrapped2D)) return;

      if (version == 300)
      {
         for (uint8_t count = 0; count <= MaxGradingLUTCount; ++count)
            callback(Permutation{version, count, Dimensions::Unwrapped2D});
         return;
      }
      std::array<uint8_t, 3> leading_registers_set{0, 0, 0};
      size_t leading_registers_count = 1;
      const auto add_leading_registers = [&](uint8_t leading_registers)
      {
         if (!Permutation::CanHaveLeadingRegisters(version) || leading_registers > Permutation::max_leading_registers) return;
         for (size_t i = 0; i < leading_registers_count; ++i)
            if (leading_registers_set[i] == leading_registers) return;
         leading_registers_set[leading_registers_count++] = leading_registers;
      };
      if (Permutation::CanHaveInstancedStereo(version))
         add_leading_registers(1);
      add_leading_registers(extra_leading_registers);

      for (auto stage : {Stage::Pixel, Stage::Compute})
      {
         // Before 4.16 there was no compute shader version, and since 5.8 there is no pixel shader version.
         if ((stage == Stage::Compute && version < 416) || (stage == Stage::Pixel && version >= 508)) continue;

         for (uint8_t lut_count = 0; lut_count <= MaxGradingLUTCount; ++lut_count)
         {
            if (version >= 500)
            {
               callback(Permutation{version, lut_count, dimensions, stage, Method::Filmic});
               callback(Permutation{version, lut_count, dimensions, stage, Method::Filmic, true});
               continue;
            }
            for (size_t i = 0; i < leading_registers_count; ++i)
            {
               Permutation p{version, lut_count, dimensions, stage, Method::Filmic};
               p.leading_registers = leading_registers_set[i];
               callback(p);
               if (version == 427)
               {
                  p.skip_temperature = true;
                  callback(p);
               }
            }
         }
      }
   }
   template<class Definitions, class NativeStage>
   void RegisterPermutations(Definitions& definitions, uint16_t version, NativeStage pixel_stage, NativeStage compute_stage, Dimensions dimensions = DefaultDimensions, CallType call_type = CallType::Luma, Upgrades upgrades = Upgrades::None, uint8_t extra_leading_registers = 0)
   {
      const auto register_permutation = [&](const Permutation& p)
      {
         typename Definitions::mapped_type definition;
         definition.file_name = p.version == 300 ? "Luma_CombineLUT_UE3" : "Luma_CombineLUT";
         definition.type = p.stage == Stage::Compute ? compute_stage : pixel_stage;
         definition.function_name = p.EntryPoint();
         for (auto& [name, value] : p.Defines())
            definition.defines_data.push_back({name, std::move(value)});
         if (p.skip_temperature)
            definition.defines_data.push_back({"SKIP_TEMPERATURE", "1"});
         definition.defines_data.push_back({"LUMA_UE_FIX_EARLY_LOG", HasUpgrade(upgrades, Upgrades::FixEarlyLog) ? "1" : "0"});
         if (HasUpgrade(upgrades, Upgrades::ImprovePrecision) && !IsShaderLUTSizeVariable(p.version))
            definition.defines_data.push_back({"LUMA_UE_LUT_SIZE", std::to_string(GetLUTSize(upgrades))});
         if (HasUpgrade(upgrades, Upgrades::FixOutputScale))
            definition.defines_data.push_back({"LUMA_UE_FIX_LUT_OUTPUT_SCALE", "1"});
         if (HasUpgrade(upgrades, Upgrades::ExtendLogRange))
            definition.defines_data.push_back({"LUMA_UE_LOG_RANGE", std::to_string(GetLogRange(upgrades))});
         definitions.emplace(p.Key(), std::move(definition));
      };
      ForEachPermutation(version, [&](const Permutation& p)
      {
          auto permutation = p;
          permutation.call_type = IsGradingOnlyLegacyVersion(version) ? CallType::Original : call_type;
          if (permutation.call_type == CallType::LumaForceCompute)
          {
             // No need to set it to "CallType::LumaForceCompute" if it already was, avoids unnecessary combinations.
             if (permutation.stage == Stage::Compute)
                permutation.call_type = CallType::Luma;
             else
                permutation.stage = Stage::Compute;
          }
          register_permutation(permutation);
      }, dimensions, extra_leading_registers);
   }

   // DXBC operands with fixed indices into the packed global constant buffer.
   inline void VisitCb0Reads(const auto& word, size_t begin, size_t end, const auto& visit)
   {
      for (size_t j = begin; j + 2 < end; ++j)
      {
         const uint32_t operand = word(j);
         if (DECODE_D3D10_SB_OPERAND_TYPE(operand) != D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER
             || DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(operand) != D3D10_SB_OPERAND_INDEX_2D
             || DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, operand) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32
             || DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, operand) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
            continue;

         size_t index = j + 1;
         for (uint32_t token = operand; index < end && DECODE_IS_D3D10_SB_OPERAND_EXTENDED(token);)
            token = word(index++);
         if (index + 1 >= end || word(index) != 0)
            continue;

         uint32_t mask = 0;
         switch (DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(operand))
         {
         case D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE:
            mask = D3D10_SB_OPERAND_4_COMPONENT_MASK_X << DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(operand);
            break;
         case D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE:
            for (uint32_t channel = 0; channel < 4; ++channel)
               mask |= D3D10_SB_OPERAND_4_COMPONENT_MASK_X << DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(operand, channel);
            break;
         default:
            mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(operand);
            break;
         }
         visit(word(index + 1), mask);
      }
   }

   // "code" is Core's instruction stream, without the DXBC/program headers.
   enum class UE3PostProcessPass : uint8_t { Unknown, LUTBuilder, Tonemap };

   struct UE3PostProcess
   {
      UE3PostProcessPass pass = UE3PostProcessPass::Unknown;
      uint8_t lut_count = 0;
      uint8_t tone_mode = 0;
      bool grain = false;
      bool translucency = false;
      bool generic_tonemap_layout = false;
   };

   inline UE3PostProcess DetectUE3PostProcess(const void* code, size_t size, uint32_t game_id = GAME_UNREAL_ENGINE_GENERIC)
   {
      if (!code || size % 4 != 0)
         return {};

      auto word = [&](size_t i) { uint32_t v; std::memcpy(&v, static_cast<const uint8_t*>(code) + i * 4, 4); return v; };
      uint32_t textures = 0;
      unsigned samples = 0;
      bool has_fraction = false, has_slice_floor = false, has_power = false;
      bool lut_origin_x = false, lut_origin_y = false, lut_gamma = false, lut_floor = false;
      bool tone_slice = false, tone_offset = false, tone_luma = false, tone_bloom = false;
      bool cheap_curve_a = false, cheap_curve_b = false, depth_parameters = false;
      uint64_t constants = 0;
      for (size_t i = 0, words = size / 4; i < words;)
      {
         const auto token = word(i);
         const auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(token);
         size_t length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(token);
         if (opcode == D3D10_SB_OPCODE_CUSTOMDATA)
         {
            if (i + 1 >= words) return {};
            length = word(i + 1);
            if (length < 2 || length > words - i) return {};
            i += length;
            continue;
         }
         if (length == 0 || length > words - i) return {};

         if (opcode == D3D10_SB_OPCODE_DCL_RESOURCE)
         {
            if (length < 4 || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(token) ||
                DECODE_D3D10_SB_RESOURCE_DIMENSION(token) != D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D || word(i + 2) >= 16)
               return {};
            textures |= 1u << word(i + 2);
         }
         if (opcode == D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER && length == 4)
            depth_parameters |= word(i + 2) == 2 && word(i + 3) == 2;
         samples += opcode == D3D10_SB_OPCODE_SAMPLE || opcode == D3D10_SB_OPCODE_SAMPLE_L || opcode == D3D10_SB_OPCODE_SAMPLE_B;
         has_fraction |= opcode == D3D10_SB_OPCODE_FRC;
         has_slice_floor |= opcode == D3D10_SB_OPCODE_ROUND_NI;
         has_power |= opcode == D3D10_SB_OPCODE_EXP;
         if (opcode != D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER)
         {
            VisitCb0Reads(word, i + 1, i + length, [&](uint32_t reg, uint32_t)
            {
               if (reg < 64) constants |= uint64_t(1) << reg;
            });
         }

         for (size_t j = i + 1; j < i + length; ++j)
         {
            const auto operand = word(j);
            cheap_curve_a |= operand == std::bit_cast<uint32_t>(0.187f);
            cheap_curve_b |= operand == std::bit_cast<uint32_t>(1.035f);
            lut_origin_x |= operand == std::bit_cast<uint32_t>(-0.5f / 256.0f);
            lut_origin_y |= operand == std::bit_cast<uint32_t>(-0.5f / 16.0f);
            lut_gamma |= operand == std::bit_cast<uint32_t>(2.2f);
            lut_floor |= operand == std::bit_cast<uint32_t>(1e-8f);
            tone_slice |= operand == std::bit_cast<uint32_t>(14.9999f);
            tone_offset |= operand == std::bit_cast<uint32_t>(0.5f / 16.0f);
            if (opcode == D3D10_SB_OPCODE_DP3 && j + 2 < i + length)
            {
               tone_luma |= operand == std::bit_cast<uint32_t>(0.299f) && word(j + 1) == std::bit_cast<uint32_t>(0.587f) && word(j + 2) == std::bit_cast<uint32_t>(0.114f);
               tone_bloom |= operand == std::bit_cast<uint32_t>(0.3f) && word(j + 1) == std::bit_cast<uint32_t>(0.59f) && word(j + 2) == std::bit_cast<uint32_t>(0.11f);
            }
         }
         i += length;
      }

      const auto reads = [&](uint32_t slot) { return (constants & (uint64_t(1) << slot)) != 0; };
      const auto texture_count = uint8_t(std::popcount(textures));
      if (textures != (1u << texture_count) - 1)
         return {};
      if (game_id == GAME_SHADOWS_OF_THE_DAMNED)
      {
         // Older UE3 interface: no bloom/luma output, baked shoulder, depth-based blur.
         if (textures == 7 && samples == 4 && has_slice_floor && tone_slice && tone_offset &&
             cheap_curve_a && cheap_curve_b && depth_parameters && reads(4) && reads(7) && reads(8))
            return {UE3PostProcessPass::Tonemap, 0, 1, false, false, true};
         if (texture_count <= 4 && samples == texture_count && has_fraction && has_power &&
             lut_origin_x && lut_origin_y && reads(0) && reads(1) && reads(2) && reads(3) && reads(4) && reads(5) && reads(7))
            return {UE3PostProcessPass::LUTBuilder, texture_count};
         return {};
      }
      if (texture_count <= 4 && samples == texture_count && has_fraction && has_power &&
          lut_origin_x && lut_origin_y && lut_gamma && lut_floor && reads(5) && reads(9) && reads(10) && reads(13))
         return {UE3PostProcessPass::LUTBuilder, texture_count};
      if (game_id == GAME_GET_EVEN)
      {
         // Get Even binds scene depth at t0 and uses a different layout for the shoulder, grain and half-res composite.
         constexpr uint64_t get_even_globals = (1ull << 55) | (1ull << 56) | (1ull << 57) | (1ull << 59);
         if (textures == 0x3F && samples == 7 && depth_parameters && constants == get_even_globals &&
             has_slice_floor && tone_slice && tone_offset && tone_luma && tone_bloom)
            return {UE3PostProcessPass::Tonemap, 0, 1, true, false, true};
         return {};
      }
      if (game_id == GAME_BULLETSTORM)
      {
         // 0xF74269C4 samples the outline mask nine times and binds the grading LUT at t5.
         constexpr uint64_t bulletstorm_globals = (1ull << 50) | (1ull << 53) | (1ull << 54) | (1ull << 56) | (1ull << 57);
         if (textures == 0x7F && samples == 16 && constants == bulletstorm_globals &&
             has_slice_floor && tone_slice && tone_offset && tone_bloom && has_power)
            return {UE3PostProcessPass::Tonemap, 0, 1, false, false, true};
         return {};
      }
      if (samples >= 4 && has_slice_floor && tone_slice && tone_offset && tone_luma && tone_bloom && reads(47))
      {
         const bool grain = reads(48);
         const auto base_textures = 4 + int(grain);
         const bool generic = reads(51) && !reads(52) && (texture_count == base_textures || texture_count == base_textures + 1);
         const uint8_t mode = reads(50) ? 2 : reads(49) ? 1 : 0;
         return {UE3PostProcessPass::Tonemap, 0, mode, grain, texture_count == base_textures + 1, generic};
      }
      return {};
   }

   // UE 4.0-4.7
   inline bool IsLegacyTonemapShader(const void* code, size_t size)
   {
      if (!code || size % 4 != 0)
         return false;

      auto word = [&](size_t i) { uint32_t v; std::memcpy(&v, static_cast<const uint8_t*>(code) + i * 4, 4); return v; };
      bool has_volume = false, has_flattened_lut = false, samples_texture = false;
      bool has_curve = false, has_scale = false, has_offset = false, has_srgb = false;
      for (size_t i = 0, words = size / 4; i < words;)
      {
         const auto token = word(i);
         const auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(token);
         size_t length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(token);
         if (opcode == D3D10_SB_OPCODE_CUSTOMDATA) { if (i + 1 >= words) return false; length = word(i + 1); }
         if (length == 0 || length > words - i) return false;

         if (opcode == D3D10_SB_OPCODE_DCL_RESOURCE)
            has_volume |= DECODE_D3D10_SB_RESOURCE_DIMENSION(token) == D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D;
         samples_texture |= opcode == D3D10_SB_OPCODE_SAMPLE || opcode == D3D10_SB_OPCODE_SAMPLE_B || opcode == D3D10_SB_OPCODE_SAMPLE_L;
         has_curve |= opcode == D3D11_SB_OPCODE_RCP;
         if (opcode == D3D10_SB_OPCODE_DIV)
            for (size_t j = i + 1; j < i + length; ++j)
               has_curve |= word(j) == std::bit_cast<uint32_t>(1.0f);

         if (opcode == D3D10_SB_OPCODE_MAD || opcode == D3D10_SB_OPCODE_MUL || opcode == D3D10_SB_OPCODE_ADD)
         {
            for (size_t j = i + 1; j < i + length; ++j)
            {
               const uint32_t operand = word(j);
               has_scale |= operand == std::bit_cast<uint32_t>(15.0f / 16.0f);
               has_offset |= operand == std::bit_cast<uint32_t>(0.5f / 16.0f);
               has_flattened_lut |= operand == std::bit_cast<uint32_t>(14.9999f);
               has_srgb |= operand == std::bit_cast<uint32_t>(12.92f);
            }
         }
         i += length;
      }

      // UE 4.0-4.7 evaluates the film curve before sRGB and a 16-step grading LUT.
      return (has_volume || has_flattened_lut) && samples_texture && has_curve && has_scale && has_offset && has_srgb;
   }

   // UE 4.8+
   inline bool IsModernTonemapShader(const void* code, size_t size)
   {
      if (!code || size % 4 != 0)
         return false;

      auto word = [&](size_t i) { uint32_t v; std::memcpy(&v, static_cast<const uint8_t*>(code) + i * 4, 4); return v; };
      bool has_volume = false, reads_shaper = false, reads_max = false;
      uint32_t lut_mapping_mask = 0;
      for (size_t i = 0, words = size / 4; i < words;)
      {
         const auto token = word(i);
         const auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(token);
         size_t length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(token);
         if (opcode == D3D10_SB_OPCODE_CUSTOMDATA) { if (i + 1 >= words) return false; length = word(i + 1); }
         if (length == 0 || length > words - i) return false;
         if (opcode == D3D10_SB_OPCODE_DCL_RESOURCE)
            has_volume |= DECODE_D3D10_SB_RESOURCE_DIMENSION(token) == D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D;
         if (has_volume && opcode != D3D10_SB_OPCODE_CUSTOMDATA)
         {
            // UE 5.8-5.9 FTonemapParameters. Gamma-only permutations don't read the LUT.
            VisitCb0Reads(word, i + 1, i + length, [&](uint32_t reg, uint32_t mask)
            {
               if (reg == 9) reads_shaper |= (mask & D3D10_SB_OPERAND_4_COMPONENT_MASK_Z) != 0; // LUTShaper
               if (reg == 62) reads_max |= (mask & D3D10_SB_OPERAND_4_COMPONENT_MASK_Z) != 0; // LUTMax
               if (reg == 63) lut_mapping_mask |= mask; // LUTScale (y), LUTOffset (z)
            });
         }
         i += length;
      }

      constexpr uint32_t scale_and_offset = D3D10_SB_OPERAND_4_COMPONENT_MASK_Y | D3D10_SB_OPERAND_4_COMPONENT_MASK_Z;
      return has_volume && reads_shaper && reads_max && (lut_mapping_mask & scale_and_offset) == scale_and_offset;
   }

   // Stock UE4 register and component mask for "WhiteTemp" and "OutputDevice".
   // Parameters added in between the stock ones shift them, so if they aren't where expected, the game modified the LUT builder.
   struct StockLUTAnchors { uint32_t white_temp_register, white_temp_mask, output_device_register, output_device_mask; };
   constexpr std::optional<StockLUTAnchors> GetStockLUTAnchors(uint16_t version)
   {
      constexpr uint32_t x = D3D10_SB_OPERAND_4_COMPONENT_MASK_X, y = D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
      constexpr uint32_t z = D3D10_SB_OPERAND_4_COMPONENT_MASK_Z, w = D3D10_SB_OPERAND_4_COMPONENT_MASK_W;
      if (version < 408 || version > 427) return std::nullopt;
      if (version <= 413) return StockLUTAnchors{35, x, 40, w};
      if (version <= 418) return StockLUTAnchors{35, x, 56, z};
      if (version == 419) return StockLUTAnchors{36, x, 57, z};
      if (version <= 423) return StockLUTAnchors{44, x, 65, z};
      if (version <= 426) return StockLUTAnchors{44, y, 65, z};
      return StockLUTAnchors{44, z, 65, z};
   }

   // Legacy versions use the producer literal heuristic before selecting a permutation.
   // "check_stock_layout" verifies the UE4 parameters past the leading registers are in their stock places (disable it for games with a custom layout branch),
   // and "modified_layout" is set if they aren't, meaning the game modified its LUT builder.
   inline std::optional<Permutation> DeterminePermutationFromBytecode(uint16_t version, Stage stage, const void* code, size_t size, bool check_stock_layout = true, bool* modified_layout = nullptr, uint32_t game_id = GAME_UNREAL_ENGINE_GENERIC)
   {
      if (modified_layout) *modified_layout = false;
      if (version == 300)
      {
         const auto ue3 = DetectUE3PostProcess(code, size);
         if (stage != Stage::Pixel || ue3.pass != UE3PostProcessPass::LUTBuilder) return std::nullopt;
         return Permutation{version, ue3.lut_count, Dimensions::Unwrapped2D};
      }
      if (!IsSupportedVersion(version) || !code || size % 4 != 0)
         return std::nullopt;

      auto word = [&](size_t i) { uint32_t v; std::memcpy(&v, static_cast<const uint8_t*>(code) + i * 4, 4); return v; };
      uint32_t textures_2d = 0, textures_3d = 0, output_dimension = 0;
      std::array<uint32_t, 3> threads{};
      bool volume_input = false;
      const bool uses_stable_parameters = version >= 500;
      const uint32_t output_device_register = version == 500 ? 34 : version <= 505 ? 40 : 42;
      const bool uses_modern_parameters = version >= 508;
      bool reads_output_device = false;
      bool reads_lut_inv_max = false, reads_shaper = false, reads_inv_lut_size_minus_one = false;
      // In UE4, "MappingPolynomial" is the first $Globals parameter the LUT builder reads (its x is always read),
      // so the lowest register read minus its stock position gives how many registers were declared before the stock parameters.
      const bool may_have_leading_registers = Permutation::CanHaveLeadingRegisters(version);
      const uint32_t mapping_polynomial_register = version >= 420 ? 26 : version >= 419 ? 18 : 17;
      uint32_t lowest_read_register = UINT32_MAX;
      uint32_t lowest_read_register_mask = 0;
      uint32_t cb0_register_count = 0;
      std::array<uint32_t, 128> read_masks{};
      const bool grounded_raster = game_id == GAME_GROUNDED && version == 427 && stage == Stage::Pixel;
      bool tests_grounded_output_device = false;
      // White balance multiplies "WhiteTemp" by 1.4388 / 1.438 (~1.000556), so the cbuffer read in that instruction is "WhiteTemp"
      uint32_t white_temp_register = UINT32_MAX, white_temp_mask = 0;
      for (size_t i = 0, words = size / 4; i < words;)
      {
         const auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(word(i));
         size_t length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(word(i));
         if (opcode == D3D10_SB_OPCODE_CUSTOMDATA) { if (i + 1 >= words) return std::nullopt; length = word(i + 1); }
         if (length == 0 || length > words - i) return std::nullopt;
         if (opcode == D3D10_SB_OPCODE_DCL_RESOURCE || opcode == D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED)
         {
            if (length < 3 || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(word(i))) return std::nullopt;
            const auto dimension = DECODE_D3D10_SB_RESOURCE_DIMENSION(word(i));
            const auto slot = word(i + 2);
            if (slot >= 16) return std::nullopt;
            if (opcode == D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED)
            {
               if (slot != 0) return std::nullopt;
               output_dimension = dimension;
            }
            else if (dimension == D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D) textures_2d |= 1u << slot;
            else if (dimension == D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D) textures_3d |= 1u << slot;
            else return std::nullopt;
         }
         // The declaration needs at least 4 DWORDs (opcode, operand, register index and system value). SV_RenderTargetArrayIndex identifies a volume LUT.
         else if (opcode == D3D10_SB_OPCODE_DCL_INPUT_PS_SIV && length >= 4)
            volume_input |= DECODE_D3D10_SB_NAME(word(i + length - 1)) == D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX;
         else if (opcode == D3D11_SB_OPCODE_DCL_THREAD_GROUP && length == 4)
            threads = {word(i + 1), word(i + 2), word(i + 3)};
         else if (opcode == D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER && length == 4 && word(i + 2) == 0)
            cb0_register_count = word(i + 3);
         // Stock UE5's sRGB specialization does not bind OutputDevice.
         if ((uses_modern_parameters || (uses_stable_parameters && !reads_output_device)) && opcode != D3D10_SB_OPCODE_CUSTOMDATA)
         {
            VisitCb0Reads(word, i + 1, i + length, [&](uint32_t reg, uint32_t mask)
            {
               if (reg == output_device_register) reads_output_device |= (mask & D3D10_SB_OPERAND_4_COMPONENT_MASK_W) != 0;
               if (uses_modern_parameters)
               {
                  if (reg == 36) reads_lut_inv_max |= (mask & D3D10_SB_OPERAND_4_COMPONENT_MASK_X) != 0;
                  if (reg == 43) reads_shaper |= (mask & D3D10_SB_OPERAND_4_COMPONENT_MASK_Z) != 0;
                  if (reg == 44) reads_inv_lut_size_minus_one |= (mask & D3D10_SB_OPERAND_4_COMPONENT_MASK_X) != 0;
               }
            });
         }
         if (may_have_leading_registers && opcode != D3D10_SB_OPCODE_CUSTOMDATA && opcode != D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER)
         {
            bool white_balance_scale = false;
            for (size_t j = i + 1; j < i + length; ++j)
            {
               const float value = std::bit_cast<float>(word(j));
               white_balance_scale |= value > 1.00055f && value < 1.00056f;
            }
            VisitCb0Reads(word, i + 1, i + length, [&](uint32_t reg, uint32_t mask)
            {
               if (reg < lowest_read_register) { lowest_read_register = reg; lowest_read_register_mask = 0; }
               if (reg == lowest_read_register) lowest_read_register_mask |= mask;
               if (reg < read_masks.size()) read_masks[reg] |= mask;
               tests_grounded_output_device |= grounded_raster && opcode == D3D10_SB_OPCODE_UGE &&
                  reg == 66 && mask == D3D10_SB_OPERAND_4_COMPONENT_MASK_Z;
               if (white_balance_scale && white_temp_register == UINT32_MAX) { white_temp_register = reg; white_temp_mask = mask; }
            });
         }
         i += length;
      }

      const auto lut_count = uint8_t(std::popcount(textures_2d));
      const auto dimensions = stage == Stage::Compute ?
         (output_dimension == D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D ? Dimensions::Volume3D : Dimensions::Unwrapped2D) :
         (volume_input ? Dimensions::Volume3D : Dimensions::Unwrapped2D);
      // A stock ACES outer pass can use our no-grading Filmic permutation. It doesn't need the inner LUT.
      if (textures_3d && (!uses_modern_parameters || textures_2d))
         return std::nullopt;
      Permutation p{version, lut_count, dimensions, stage, Method::Filmic, uses_stable_parameters && !reads_output_device};
      if (may_have_leading_registers)
      {
         // A layout that starts before the stock one, or never reads "MappingPolynomial.x" first, isn't a shifted stock layout.
         if (lowest_read_register == UINT32_MAX || lowest_read_register < mapping_polynomial_register || (lowest_read_register_mask & D3D10_SB_OPERAND_4_COMPONENT_MASK_X) == 0)
            return std::nullopt;
         const uint32_t leading_registers = lowest_read_register - mapping_polynomial_register;
         if (leading_registers > Permutation::max_leading_registers)
            return std::nullopt;
         p.leading_registers = uint8_t(leading_registers);

         // The LUT mixer reads "LUTWeights[0].x" (c27) and "OverlayColor.w" (c32), which come after all the stock globals
         if (IsGradingOnlyLegacyVersion(version) && check_stock_layout && ((read_masks[27 + leading_registers] & D3D10_SB_OPERAND_4_COMPONENT_MASK_X) == 0 || (read_masks[32 + leading_registers] & D3D10_SB_OPERAND_4_COMPONENT_MASK_W) == 0))
         {
            if (modified_layout) *modified_layout = true;
            return std::nullopt;
         }
         if (const auto anchors = GetStockLUTAnchors(version); anchors && check_stock_layout)
         {
            const uint32_t white_temp_register_shifted = anchors->white_temp_register + leading_registers;
            const uint32_t output_device_register_shifted = anchors->output_device_register + leading_registers;
            const bool stock_white_temp = white_temp_register == white_temp_register_shifted && (white_temp_mask & anchors->white_temp_mask) != 0;
            bool compatible_output_device = output_device_register_shifted < read_masks.size() && (read_masks[output_device_register_shifted] & anchors->output_device_mask) != 0;

            // UE 4.27 skips white balance at neutral settings. Only bUseMobileTonemapper (.y) is read from this register then.
            constexpr uint32_t white_balance_lanes = D3D10_SB_OPERAND_4_COMPONENT_MASK_X | D3D10_SB_OPERAND_4_COMPONENT_MASK_Z | D3D10_SB_OPERAND_4_COMPONENT_MASK_W;
            p.skip_temperature = version == 427 && white_temp_register == UINT32_MAX && (read_masks[white_temp_register_shifted] & white_balance_lanes) == 0;

            // Use the full stock declaration as an upper bound. FXC can trim unused registers from the end of b0.
            uint32_t stock_register_count = 67;
            if (version <= 412) stock_register_count = 41;
            else if (version == 413) stock_register_count = 42;
            else if (version == 414) stock_register_count = 58; // Includes ACESInversion.
            else if (version <= 418) stock_register_count = 57;
            else if (version == 419) stock_register_count = 59;
            // The compute coordinates in 4.24-4.25 fit in the last pixel register.
            if (stage == Stage::Compute && version >= 416 && version != 424 && version != 425)
               ++stock_register_count;
            bool compatible_buffer = cb0_register_count <= leading_registers + stock_register_count;
            if (version == 420 && (game_id == GAME_BORDERLANDS_3 || game_id == GAME_TINY_TINAS_WONDERLANDS))
            {
               // Oak inserts HDR parameters at c66 and leaves the stock color scale and overlay unused.
               constexpr uint32_t xy = D3D10_SB_OPERAND_4_COMPONENT_MASK_X | D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
               constexpr uint32_t zw = D3D10_SB_OPERAND_4_COMPONENT_MASK_Z | D3D10_SB_OPERAND_4_COMPONENT_MASK_W;
               constexpr uint32_t yzw = D3D10_SB_OPERAND_4_COMPONENT_MASK_Y | zw;
               // Extra registers after the known layout do not affect the fields we read.
               compatible_buffer = stage == Stage::Compute && cb0_register_count >= leading_registers + 69 &&
                  (read_masks[67 + leading_registers] & xy) == xy && (read_masks[68 + leading_registers] & zw) == zw &&
                  (read_masks[42 + leading_registers] & yzw) == 0 && read_masks[43 + leading_registers] == 0;
            }
            if (grounded_raster)
            {
               // Grounded moves OutputDevice to c66.z. Match the raster layout used by the replacement.
               compatible_output_device = tests_grounded_output_device;
               compatible_buffer = leading_registers == 0 && cb0_register_count == 68;
            }

            // Ghostwire Tokyo adds a register before the compute coordinates. We derive coordinates from the dispatch ID.
            constexpr uint32_t xy = D3D10_SB_OPERAND_4_COMPONENT_MASK_X | D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
            if (version == 427 && stage == Stage::Compute && leading_registers == 0 &&
                cb0_register_count == 69 && read_masks[67] == 0 && read_masks[68] == xy)
               compatible_buffer = true;
            if ((!stock_white_temp && !p.skip_temperature) || !compatible_output_device || !compatible_buffer)
            {
               if (modified_layout) *modified_layout = true;
               return std::nullopt;
            }
         }
      }

      // The current DX11 boot set is volume-only. Unsupported/forked interfaces
      // keep the legacy path; add their small boot set here when needed.
      if (!p.IsValid() || dimensions != DefaultDimensions || (version >= 508 && stage != Stage::Compute) || textures_2d != ((1u << lut_count) - 1) || lut_count > MaxGradingLUTCount || (textures_3d && textures_3d != 1))
         return std::nullopt;
      if (stage == Stage::Compute && threads != std::array<uint32_t, 3>{p.ThreadGroupSize(), p.ThreadGroupSize(), p.ThreadGroupSize()})
         return std::nullopt;

      // The separate ACES inner LUT builder does not use these CombineLUT parameters.
      if (uses_modern_parameters && !(reads_lut_inv_max && reads_shaper && reads_inv_lut_size_minus_one))
         return std::nullopt;

      return p;
   }
}