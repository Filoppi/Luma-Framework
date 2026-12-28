#pragma once

#include "combine_lut.h"
#include "game_id.h"
#include <memory>

namespace UE::Tonemap
{
   enum Feature : uint16_t
   {
      ColorMatrix = 0x0002, ShadowTint = 0x0004, Contrast = 0x0008,
      GrainJitter = 0x0010, GrainIntensity = 0x0020, GrainQuantization = 0x0040,
      Bloom = 0x0080, Translucency = 0x0100, Vignette = 0x0200, ColoredVignette = 0x0400,
      Fringe = 0x2000, Grading = 0x4000,
   };

   struct Permutation
   {
      uint16_t version = 0;
      uint16_t features = 0;
      bool volume_lut = true;
      bool vertex_exposure = true;
      
      uint8_t ue3_tonemap_mode = 1;

      static constexpr bool IsSupportedVersion(uint16_t version) { return version >= 300 && version <= 407; }
      constexpr bool IsUE3() const { return version >= 300 && version < 400; }
      constexpr bool IsLegacyUE4() const { return version >= 400 && version <= 407; }
      constexpr bool IsValid() const
      {
         if (IsUE3())
            return ue3_tonemap_mode <= 2 && (features & ~(GrainIntensity | Translucency)) == 0;

         // Later tonemappers use the combined tone/grade LUT, we don't have a full replacement at the moment
         if (!IsLegacyUE4()) return false;

         // Unsupported feature
         if ((features & ~(ColorMatrix | ShadowTint | Contrast | GrainJitter | GrainIntensity | GrainQuantization | Bloom | Vignette | ColoredVignette | Fringe | Grading)) != 0) return false;

         // Unexpected features
         if (version < 403 && (features & Fringe)) return false;
         if (version < 405 && (features & Grading)) return false;

         return true;
      }
      constexpr uint32_t Key() const
      {
         const uint32_t layout = IsUE3() ? uint32_t(ue3_tonemap_mode) : (uint32_t(volume_lut) << 1) | uint32_t(vertex_exposure);
         return 0xD0000000u | (uint32_t(version) << 17) | (uint32_t(features) << 2) | layout;
      }
      constexpr const char* FileName() const { return IsLegacyUE4() ? "Luma_Tonemap_UE4_Legacy" : (IsUE3() ? "Luma_Tonemap_UE3" : nullptr); }
      std::array<std::pair<const char*, std::string>, 4> Defines() const
      {
         if (IsUE3())
            return {{
               {"LUMA_UE_VERSION", std::to_string(version)},
               {"UE3_TONEMAP_MODE", std::to_string(ue3_tonemap_mode)},
               {"UE3_NOISE", (features & GrainIntensity) ? "1" : "0"},
               {"UE3_TRANSLUCENCY", (features & Translucency) ? "1" : "0"},
            }};
         return {{
            {"LUMA_UE_VERSION", std::to_string(version)},
            {"UE4_TONEMAP_FEATURES", std::to_string(features)},
            {"UE4_VOLUME_LUT", volume_lut ? "1" : "0"},
            {"UE4_VERTEX_EXPOSURE", vertex_exposure ? "1" : "0"},
         }};
      }
   };

   template<class Callback>
   void ForEachPermutation(uint16_t version, Callback&& callback)
   {
      if (Permutation{version}.IsUE3())
      {
         for (uint8_t mode = 0; mode <= 2; ++mode)
         for (bool noise : {false, true})
         for (bool translucency : {false, true})
         {
            Permutation p{version};
            p.ue3_tonemap_mode = mode;
            p.features = uint16_t((noise ? GrainIntensity : 0) | (translucency ? Translucency : 0));
            callback(p);
         }
         return;
      }
      if (!Permutation{version}.IsLegacyUE4()) return;
      // Desktop feature combinations, excluding the gamma-only bypass.
      constexpr std::array<uint16_t, 10> masks{0x6FE, 0x2CE, 0xCE, 0xCA, 0xC8, 0x6BE, 0x28E, 0x8E, 0x8A, 0x88};
      for (auto features : masks)
      {
         if (version >= 403 && (features & Vignette)) features |= Fringe;
         for (bool grading : {false, true})
         {
            if (grading && version < 405) continue;
            for (bool volume : {false, true})
            {
               // Without grading, LUT dimensions have no effect on the shader.
               if (version >= 405 && !grading && !volume) continue;
               for (bool exposure : {false, true})
                  callback(Permutation{version, uint16_t(features | (grading ? Grading : 0)), volume, exposure});
            }
         }
      }
   }

   template<class Definitions, class NativeStage>
   void RegisterPermutations(Definitions& definitions, uint16_t version, NativeStage pixel_stage)
   {
      ForEachPermutation(version, [&](const Permutation& p)
      {
         typename Definitions::mapped_type definition;
         definition.file_name = p.FileName();
         definition.type = pixel_stage;
         definition.function_name = "main";
         for (auto& [name, value] : p.Defines())
            definition.defines_data.push_back({name, std::move(value)});
         // One game's defines are compiled per process, so game ID need not occupy key bits.
         definitions.emplace(p.Key(), std::move(definition));
      });
   }

   inline std::optional<Permutation> DeterminePermutationFromBytecode(uint16_t version, const void* code, size_t size, uint32_t game_id = GAME_UNREAL_ENGINE_GENERIC)
   {
      if (Permutation{version}.IsUE3())
      {
         const auto ue3 = CombineLUT::DetectUE3PostProcess(code, size, game_id);
         if (ue3.pass != CombineLUT::UE3PostProcessPass::Tonemap || !ue3.generic_tonemap_layout)
            return std::nullopt;
         Permutation p{version};
         p.ue3_tonemap_mode = ue3.tone_mode;
         p.features = uint16_t((ue3.grain ? GrainIntensity : 0) | (ue3.translucency ? Translucency : 0));
         return p.IsValid() ? std::optional{p} : std::nullopt;
      }
      if (!Permutation{version}.IsLegacyUE4() || !code || size % 4 != 0) return std::nullopt;
      const auto word = [&](size_t i) { uint32_t v; std::memcpy(&v, static_cast<const uint8_t*>(code) + i * 4, 4); return v; };
      std::array<uint32_t, 64> reads{};
      uint32_t textures_2d = 0, textures_3d = 0, input1_mask = 0;
      bool fringe = false, srgb = false, slice = false, quantization = false;
      for (size_t i = 0, words = size / 4; i < words;)
      {
         const auto token = word(i);
         const auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(token);
         size_t length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(token);
         if (opcode == D3D10_SB_OPCODE_CUSTOMDATA)
         {
            if (i + 1 >= words) return std::nullopt;
            length = word(i + 1);
            if (length < 2 || length > words - i) return std::nullopt;
            i += length;
            continue;
         }
         if (length == 0 || length > words - i) return std::nullopt;
         if (opcode == D3D10_SB_OPCODE_DCL_RESOURCE)
         {
            if (length < 4 || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(token) || word(i + 2) >= 16) return std::nullopt;
            const auto dimension = DECODE_D3D10_SB_RESOURCE_DIMENSION(token);
            if (dimension == D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D) textures_2d |= 1u << word(i + 2);
            else if (dimension == D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D) textures_3d |= 1u << word(i + 2);
            else return std::nullopt;
         }
         else if (opcode == D3D10_SB_OPCODE_DCL_INPUT_PS && length == 3)
         {
            if (word(i + 2) == 1) input1_mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(word(i + 1));
            fringe |= word(i + 2) == 3;
         }
         else if (opcode != D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER)
         {
            CombineLUT::VisitCb0Reads(word, i + 1, i + length, [&](uint32_t reg, uint32_t mask)
            {
               if (reg < reads.size()) reads[reg] |= mask;
            });
            for (size_t j = i + 1; j < i + length; ++j)
            {
               srgb |= word(j) == std::bit_cast<uint32_t>(12.92f);
               slice |= word(j) == std::bit_cast<uint32_t>(14.9999f);
               quantization |= word(j) == std::bit_cast<uint32_t>(1.0f / 256.0f);
            }
         }
         i += length;
      }
      constexpr uint32_t x = D3D10_SB_OPERAND_4_COMPONENT_MASK_X, y = D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
      constexpr uint32_t z = D3D10_SB_OPERAND_4_COMPONENT_MASK_Z, w = D3D10_SB_OPERAND_4_COMPONENT_MASK_W;
      constexpr uint32_t rgb = x | y | z;
      // Require the film shoulder, scene tint and gamma adjustment together.
      // Gamma-only passes and LUT builders don't use this interface.
      if (!srgb || !reads[22] || !reads[23] || !(reads[18] & y) || !(reads[27] & rgb)) return std::nullopt;
      Permutation p{version};
      const auto vignette_reg = version < 403 ? 31 : 30;
      const auto grain_reg = version < 403 ? 33 : 32;
      if ((reads[19] | reads[20]) & rgb) p.features |= ColorMatrix;
      if (reads[24] & rgb) p.features |= ShadowTint;
      if (reads[19] & w) p.features |= Contrast;
      if (reads[grain_reg] & z) p.features |= GrainJitter;
      if (reads[grain_reg] & (x | y)) p.features |= GrainIntensity;
      if (quantization) p.features |= GrainQuantization;
      if (reads[28] & rgb) p.features |= Bloom;
      if (reads[vignette_reg] & w) p.features |= Vignette;
      if (reads[vignette_reg] & rgb) p.features |= ColoredVignette;
      if (fringe) p.features |= Fringe;
      const bool grading = textures_3d != 0 || slice;
      if (grading && version >= 405) p.features |= Grading;
      if (!grading && version < 405) return std::nullopt;
      p.volume_lut = !grading || textures_3d != 0;
      p.vertex_exposure = (input1_mask & x) != 0;
      const unsigned expected_2d = 1 + ((p.features & Bloom) ? 2 : 0) + (grading && !p.volume_lut ? 1 : 0);
      if (textures_2d != (1u << expected_2d) - 1 && textures_3d == 0) return std::nullopt;
      if (unsigned(std::popcount(textures_2d)) != expected_2d || unsigned(std::popcount(textures_3d)) != unsigned(grading && p.volume_lut)) return std::nullopt;
      if (!p.IsValid()) return std::nullopt;
      bool compiled = false;
      ForEachPermutation(version, [&](const Permutation& candidate) { compiled |= candidate.Key() == p.Key(); });
      return compiled ? std::optional{p} : std::nullopt;
   }

   inline std::unique_ptr<std::byte[]> Patch(const std::byte* code, size_t& size, uint32_t game_id = GAME_UNREAL_ENGINE_GENERIC)
   {
      if (game_id == GAME_SIFU)
      {
         // Sifu runs CAS before tonemapping. Its third mul_sat clips the sharpened scene color before undoing pre-exposure.
         const auto* tokens = reinterpret_cast<const uint32_t*>(code);
         unsigned mul_sat_count = 0;
         for (size_t i = 0, length; i + 15 <= size / sizeof(uint32_t); i += length)
         {
            const auto* mul = tokens + i;
            const auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(mul[0]);
            length = opcode == D3D10_SB_OPCODE_CUSTOMDATA ? mul[1] : DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(mul[0]);
            if (!length || length > size / sizeof(uint32_t) - i) break;
            if (opcode != D3D10_SB_OPCODE_MUL || !(mul[0] & D3D10_SB_INSTRUCTION_SATURATE_MASK) || ++mul_sat_count != 3) continue;

            // mul_sat rN.xyz/yzw, ... followed by mul rN.xyz/yzw, rN, cbX[Y]
            if (length != 7 || (mul[1] != 0x00100072 && mul[1] != 0x001000E2)) break;
            const auto* exposure = mul + length;
            if (exposure[0] != 0x08000038 || exposure[1] != mul[1] || exposure[2] != mul[2] ||
                exposure[4] != mul[2] || DECODE_D3D10_SB_OPERAND_TYPE(exposure[5]) != D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) break;

            // Keep max(0, color) so negative sharpening overshoot doesn't subtract from bloom.
            const uint32_t max_zero[] = {0x07000034, mul[1], mul[2], 0x00100E46, mul[2], 0x00004001, 0};
            const size_t offset = (i + length) * sizeof(uint32_t);
            auto patched = std::make_unique<std::byte[]>(size + sizeof(max_zero));
            std::memcpy(patched.get(), tokens, offset);
            reinterpret_cast<uint32_t*>(patched.get())[i] &= ~D3D10_SB_INSTRUCTION_SATURATE_MASK;
            std::memcpy(patched.get() + offset, max_zero, sizeof(max_zero));
            std::memcpy(patched.get() + offset + sizeof(max_zero), exposure, size - offset);
            size += sizeof(max_zero);
            return patched;
         }
      }
      return nullptr;
   }
}