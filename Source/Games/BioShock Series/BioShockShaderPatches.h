#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <optional>
#include <vector>

#include "..\..\External\WDK\includes\d3d11TokenizedProgramFormat.hpp"

// Bytecode patches for BioShock (1) material shaders. The game has thousands of material permutations, so they are matched
// by their instruction patterns and by the names in their reflection data, instead of by hash.
namespace BioShockShaderPatches
{
   struct Operand
   {
      size_t begin = 0;
      size_t end = 0;
      size_t index_position = 0; // The first index token (only for operands with immediate indices)
      uint32_t token = 0;
      D3D10_SB_OPERAND_TYPE type = D3D10_SB_OPERAND_TYPE_NULL;
      uint32_t index_count = 0;
      uint32_t index[2] = {};
      bool modified = false; // Negated or abs
   };

   struct Instruction
   {
      size_t begin = 0;
      size_t length = 0;
      D3D10_SB_OPCODE_TYPE opcode = D3D10_SB_OPCODE_NOP;
   };

   // The component an operand reads for a destination component (lane)
   inline uint32_t SourceComponent(const Operand& operand, uint32_t lane)
   {
      switch (DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(operand.token))
      {
      case D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE: return DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(operand.token, lane);
      case D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE: return DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(operand.token);
      default: return lane;
      }
   }

   inline bool WritesComponent(const Operand& operand, D3D10_SB_OPERAND_TYPE type, uint32_t index, uint32_t component)
   {
      return operand.type == type && operand.index_count == 1 && operand.index[0] == index &&
         DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(operand.token) == D3D10_SB_OPERAND_4_COMPONENT &&
         DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(operand.token) == D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE &&
         (DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(operand.token) & (D3D10_SB_OPERAND_4_COMPONENT_MASK_X << component)) != 0;
   }

   // Only immediate indices are supported (relative ones fail, and so does the instruction)
   inline std::optional<Operand> ReadOperand(const std::vector<uint32_t>& tokens, size_t i, size_t end)
   {
      Operand operand;
      operand.begin = i;
      if (i >= end)
         return std::nullopt;
      operand.token = tokens[i++];
      bool extended = DECODE_IS_D3D10_SB_OPERAND_EXTENDED(operand.token);
      while (extended)
      {
         if (i >= end)
            return std::nullopt;
         const uint32_t extended_token = tokens[i++];
         if (DECODE_D3D10_SB_EXTENDED_OPERAND_TYPE(extended_token) == D3D10_SB_EXTENDED_OPERAND_MODIFIER && DECODE_D3D10_SB_OPERAND_MODIFIER(extended_token) != D3D10_SB_OPERAND_MODIFIER_NONE)
            operand.modified = true;
         extended = DECODE_IS_D3D10_SB_OPERAND_EXTENDED(extended_token);
      }
      operand.type = DECODE_D3D10_SB_OPERAND_TYPE(operand.token);
      if (operand.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32 || operand.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64)
      {
         size_t values = DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(operand.token) == D3D10_SB_OPERAND_4_COMPONENT ? 4 : 1;
         if (operand.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64)
            values *= 2;
         i += values;
      }
      else
      {
         operand.index_position = i;
         operand.index_count = DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(operand.token);
         if (operand.index_count > 2)
            return std::nullopt;
         for (uint32_t d = 0; d < operand.index_count; d++)
         {
            if (DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(d, operand.token) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32 || i >= end)
               return std::nullopt;
            operand.index[d] = tokens[i++];
         }
      }
      if (i > end)
         return std::nullopt;
      operand.end = i;
      return operand;
   }

   inline bool ReadOperands(const std::vector<uint32_t>& tokens, const Instruction& instruction, std::vector<Operand>& operands)
   {
      operands.clear();
      const size_t end = instruction.begin + instruction.length;
      size_t i = instruction.begin + 1;
      bool extended = DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instruction.begin]);
      while (extended)
      {
         if (i >= end)
            return false;
         extended = DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[i++]);
      }
      while (i < end)
      {
         const std::optional<Operand> operand = ReadOperand(tokens, i, end);
         if (!operand)
            return false;
         operands.push_back(*operand);
         i = operand->end;
      }
      return true;
   }

   inline bool IsFlowControl(D3D10_SB_OPCODE_TYPE opcode)
   {
      switch (opcode)
      {
      case D3D10_SB_OPCODE_IF:
      case D3D10_SB_OPCODE_ELSE:
      case D3D10_SB_OPCODE_ENDIF:
      case D3D10_SB_OPCODE_LOOP:
      case D3D10_SB_OPCODE_ENDLOOP:
      case D3D10_SB_OPCODE_SWITCH:
      case D3D10_SB_OPCODE_CASE:
      case D3D10_SB_OPCODE_DEFAULT:
      case D3D10_SB_OPCODE_ENDSWITCH:
      case D3D10_SB_OPCODE_BREAK:
      case D3D10_SB_OPCODE_BREAKC:
      case D3D10_SB_OPCODE_CONTINUE:
      case D3D10_SB_OPCODE_CONTINUEC:
      case D3D10_SB_OPCODE_RET:
      case D3D10_SB_OPCODE_RETC:
      case D3D10_SB_OPCODE_CALL:
      case D3D10_SB_OPCODE_CALLC:
      case D3D10_SB_OPCODE_LABEL:
         return true;
      default:
         return false;
      }
   }

   inline bool HasTwoDestinations(D3D10_SB_OPCODE_TYPE opcode)
   {
      return opcode == D3D10_SB_OPCODE_SINCOS || opcode == D3D10_SB_OPCODE_UDIV || opcode == D3D10_SB_OPCODE_UMUL || opcode == D3D10_SB_OPCODE_IMUL || opcode == D3D11_SB_OPCODE_SWAPC || opcode == D3D11_SB_OPCODE_UADDC || opcode == D3D11_SB_OPCODE_USUBB;
   }

   // The last instruction before "before" that writes the temp component, within the same block (gives up on flow control,
   // or on instructions it can't read). Returns the instruction index.
   inline std::optional<size_t> FindLastWriter(const std::vector<uint32_t>& tokens, const std::vector<Instruction>& instructions, size_t first_body, size_t before, uint32_t temp, uint32_t component, std::vector<Operand>& operands)
   {
      for (size_t j = before; j-- > first_body;)
      {
         if (IsFlowControl(instructions[j].opcode) || !ReadOperands(tokens, instructions[j], operands))
            return std::nullopt;
         if (operands.empty())
            continue;
         if (WritesComponent(operands[0], D3D10_SB_OPERAND_TYPE_TEMP, temp, component))
            return j;
         if (HasTwoDestinations(instructions[j].opcode) && operands.size() > 1 && WritesComponent(operands[1], D3D10_SB_OPERAND_TYPE_TEMP, temp, component))
            return std::nullopt;
      }
      return std::nullopt;
   }

   constexpr uint32_t TempOperand(D3D10_SB_OPERAND_TYPE type)
   {
      return ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) | ENCODE_D3D10_SB_OPERAND_TYPE(type) | ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) | ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   }
   constexpr uint32_t Opcode(D3D10_SB_OPCODE_TYPE type, uint32_t length)
   {
      return ENCODE_D3D10_SB_OPCODE_TYPE(type) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(length);
   }
   inline void PushDestination(std::vector<uint32_t>& out, uint32_t temp, uint32_t mask)
   {
      out.push_back(TempOperand(D3D10_SB_OPERAND_TYPE_TEMP) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(mask));
      out.push_back(temp);
   }
   // A register read with a swizzle, optionally negated
   inline void PushSource(std::vector<uint32_t>& out, D3D10_SB_OPERAND_TYPE type, uint32_t index, uint32_t x, uint32_t y, uint32_t z, uint32_t w, bool negate = false)
   {
      out.push_back(TempOperand(type) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(x, y, z, w) | ENCODE_D3D10_SB_OPERAND_EXTENDED(negate));
      if (negate)
         out.push_back(ENCODE_D3D10_SB_EXTENDED_OPERAND_MODIFIER(D3D10_SB_OPERAND_MODIFIER_NEG));
      out.push_back(index);
   }
   inline void PushSourceReplicated(std::vector<uint32_t>& out, D3D10_SB_OPERAND_TYPE type, uint32_t index, uint32_t component, bool negate = false)
   {
      PushSource(out, type, index, component, component, component, component, negate);
   }

   // Reflection data ("RDEF" chunk) of a DXBC container
   class Reflection
   {
   public:
      Reflection(const void* container, size_t size) : bytes(static_cast<const uint8_t*>(container)), size(size)
      {
         uint32_t chunk_count;
         if (size < 32 || std::memcmp(bytes, "DXBC", 4) != 0 || !Read(28, chunk_count))
            return;
         for (uint32_t i = 0; i < chunk_count; i++)
         {
            uint32_t chunk, chunk_size;
            if (Read(32 + 4 * size_t(i), chunk) && Read(size_t(chunk) + 4, chunk_size) && size_t(chunk) + 8 + chunk_size <= size && std::memcmp(bytes + chunk, "RDEF", 4) == 0)
            {
               data = size_t(chunk) + 8;
               data_end = data + chunk_size;
               return;
            }
         }
      }

      // The bind point of a resource, by type ("D3D_SHADER_INPUT_TYPE") and name
      std::optional<uint32_t> FindBindPoint(uint32_t type, const char* name) const
      {
         uint32_t count, offset;
         if (!data || !Read(data + 8, count) || !Read(data + 12, offset))
            return std::nullopt;
         // Name, type, return type, dimension, samples, bind point, bind count, flags
         constexpr size_t stride = 8 * sizeof(uint32_t);
         for (uint32_t i = 0; i < count; i++)
         {
            const size_t entry = data + offset + stride * i;
            uint32_t name_offset, entry_type, bind_point;
            if (entry + stride > data_end || !Read(entry, name_offset) || !Read(entry + 4, entry_type) || !Read(entry + 20, bind_point))
               return std::nullopt;
            if (entry_type == type && NameIs(name_offset, name))
               return bind_point;
         }
         return std::nullopt;
      }

      struct Constant
      {
         uint32_t slot;
         uint32_t row;
         uint32_t component;
         uint32_t size; // In bytes
      };
      // The location of a constant buffer variable, by name
      std::optional<Constant> FindConstant(const char* name) const
      {
         uint32_t count, offset, target;
         if (!data || !Read(data, count) || !Read(data + 4, offset) || !Read(data + 16, target))
            return std::nullopt;
         // Name, variable count, variables, size, flags, type
         constexpr size_t stride = 6 * sizeof(uint32_t);
         // Name, start offset, size, flags, type, default value (and 4 more from shader model 5)
         const size_t variable_stride = ((target >> 8) & 0xFF) >= 5 ? 10 * sizeof(uint32_t) : 6 * sizeof(uint32_t);
         for (uint32_t i = 0; i < count; i++)
         {
            const size_t entry = data + offset + stride * i;
            uint32_t buffer_name, variable_count, variables;
            if (entry + stride > data_end || !Read(entry, buffer_name) || !Read(entry + 4, variable_count) || !Read(entry + 8, variables))
               return std::nullopt;
            for (uint32_t v = 0; v < variable_count; v++)
            {
               const size_t variable = data + variables + variable_stride * v;
               uint32_t variable_name, start, variable_size;
               if (variable + variable_stride > data_end || !Read(variable, variable_name) || !Read(variable + 4, start) || !Read(variable + 8, variable_size))
                  return std::nullopt;
               if (!NameIs(variable_name, name))
                  continue;
               if (start % sizeof(float) != 0)
                  return std::nullopt;
               const size_t buffer_name_length = data + buffer_name < data_end ? strnlen(reinterpret_cast<const char*>(bytes + data + buffer_name), data_end - data - buffer_name) : 0;
               if (buffer_name_length == 0 || data + buffer_name + buffer_name_length >= data_end)
                  return std::nullopt;
               const std::optional<uint32_t> slot = FindBindPoint(0 /*D3D_SIT_CBUFFER*/, reinterpret_cast<const char*>(bytes + data + buffer_name));
               if (!slot)
                  return std::nullopt;
               return Constant{*slot, start / 16, (start % 16) / 4, variable_size};
            }
         }
         return std::nullopt;
      }

   private:
      bool Read(size_t offset, uint32_t& value) const
      {
         if (offset + sizeof(value) > size)
            return false;
         std::memcpy(&value, bytes + offset, sizeof(value));
         return true;
      }
      bool NameIs(uint32_t name_offset, const char* name) const
      {
         const size_t length = std::strlen(name);
         return data + name_offset + length < data_end && std::memcmp(bytes + data + name_offset, name, length + 1) == 0;
      }

      const uint8_t* bytes;
      size_t size;
      size_t data = 0;
      size_t data_end = 0;
   };

   // Splits the program tokens (after the version and length tokens, what Luma's bytecode patches get) in instructions.
   // "first_body" is the first instruction that isn't a declaration, "dcl_temps" the "dcl_temps" declaration.
   inline bool ReadInstructions(const std::vector<uint32_t>& tokens, std::vector<Instruction>& instructions, size_t& first_body, size_t& dcl_temps)
   {
      instructions.clear();
      first_body = SIZE_MAX;
      dcl_temps = SIZE_MAX;
      for (size_t i = 0; i < tokens.size();)
      {
         Instruction instruction;
         instruction.begin = i;
         instruction.opcode = DECODE_D3D10_SB_OPCODE_TYPE(tokens[i]);
         instruction.length = instruction.opcode == D3D10_SB_OPCODE_CUSTOMDATA ? (i + 1 < tokens.size() ? tokens[i + 1] : 0) : DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(tokens[i]);
         if (instruction.length == 0 || i + instruction.length > tokens.size())
            return false;
         if (instruction.opcode == D3D10_SB_OPCODE_DCL_TEMPS)
            dcl_temps = instructions.size();
         const bool declaration = (instruction.opcode >= D3D10_SB_OPCODE_DCL_RESOURCE && instruction.opcode <= D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS) ||
            (instruction.opcode >= D3D11_SB_OPCODE_DCL_STREAM && instruction.opcode <= D3D11_SB_OPCODE_DCL_RESOURCE_STRUCTURED) || instruction.opcode == D3D11_SB_OPCODE_DCL_GS_INSTANCE_COUNT;
         if (first_body == SIZE_MAX && instruction.opcode != D3D10_SB_OPCODE_CUSTOMDATA && !declaration)
            first_body = instructions.size();
         instructions.push_back(instruction);
         i += instruction.length;
      }
      return dcl_temps != SIZE_MAX && first_body != SIZE_MAX;
   }

   // Scales the horizontal distortion offset of the coordinates that the "min" at instruction "k" clamps to the
   // "distortionBufferScale" limit, see "PatchDistortion()". "u" is the component of the horizontal coordinate the "min" writes.
   // If "required_base_input" is set, the offset must have been added to that input.
   // Returns the patched tokens, or nothing if the code around the "min" doesn't match.
   inline std::optional<std::vector<uint32_t>> ScaleDistortionOffset(const std::vector<uint32_t>& tokens, const std::vector<Instruction>& instructions, size_t first_body, size_t dcl_temps, size_t k, uint32_t u, uint32_t texture_slot, std::optional<uint32_t> depth_texture_slot, uint32_t cb_slot, uint32_t cb_row, uint32_t cb_component, float reference_aspect_ratio, std::optional<uint32_t> required_base_input = std::nullopt)
   {
      std::vector<Operand> min_operands, operands;
      if (!ReadOperands(tokens, instructions[k], min_operands) || min_operands.size() != 3)
         return std::nullopt;

      // Which "min" source is the limit ("distortionBufferScale"), and which the coordinates
      size_t coordinates_source = 0;
      for (size_t s = 1; s <= 2 && coordinates_source == 0; s++)
      {
         const Operand& limit = min_operands[s];
         if (limit.type != D3D10_SB_OPERAND_TYPE_TEMP || limit.index_count != 1)
            continue;
         const std::optional<size_t> writer = FindLastWriter(tokens, instructions, first_body, k, limit.index[0], SourceComponent(limit, u), operands);
         if (!writer || instructions[*writer].opcode != D3D10_SB_OPCODE_MUL)
            continue;
         const uint32_t limit_component = SourceComponent(limit, u);
         for (size_t m = 1; m < operands.size(); m++)
         {
            const Operand& source = operands[m];
            if (source.type == D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER && source.index_count == 2 && source.index[0] == cb_slot && source.index[1] == cb_row && SourceComponent(source, limit_component) == cb_component)
               coordinates_source = s == 1 ? 2 : 1;
         }
      }
      if (coordinates_source == 0)
         return std::nullopt;

      // Without an offset (the coordinates are the input as it is) there's nothing to scale
      const Operand& offset_coordinates = min_operands[coordinates_source];
      if (offset_coordinates.type != D3D10_SB_OPERAND_TYPE_TEMP || offset_coordinates.index_count != 1)
         return std::nullopt;
      const uint32_t offset_temp = offset_coordinates.index[0];
      const uint32_t offset_component = SourceComponent(offset_coordinates, u);

      // The input the offset was added to
      const std::optional<size_t> writer = FindLastWriter(tokens, instructions, first_body, k, offset_temp, offset_component, operands);
      if (!writer)
         return std::nullopt;
      const Operand* base = nullptr;
      if (instructions[*writer].opcode == D3D10_SB_OPCODE_MAD && operands.size() == 4 && operands[3].type == D3D10_SB_OPERAND_TYPE_INPUT)
      {
         base = &operands[3];
      }
      else if (instructions[*writer].opcode == D3D10_SB_OPCODE_ADD && operands.size() == 3 && (operands[1].type == D3D10_SB_OPERAND_TYPE_INPUT) != (operands[2].type == D3D10_SB_OPERAND_TYPE_INPUT))
      {
         base = operands[1].type == D3D10_SB_OPERAND_TYPE_INPUT ? &operands[1] : &operands[2];
      }
      if (base == nullptr || base->modified || base->index_count != 1)
         return std::nullopt;
      const uint32_t base_input = base->index[0];
      if (required_base_input && base_input != *required_base_input)
         return std::nullopt;
      const uint32_t base_component = SourceComponent(*base, offset_component);

      // Two new temps, after the existing ones
      const uint32_t temp_count = tokens[instructions[dcl_temps].begin + 1];
      const uint32_t scratch = temp_count;
      const uint32_t copy = temp_count + 1;

      constexpr uint32_t x = D3D10_SB_4_COMPONENT_X, y = D3D10_SB_4_COMPONENT_Y, z = D3D10_SB_4_COMPONENT_Z, w = D3D10_SB_4_COMPONENT_W;
      constexpr uint32_t mask_x = D3D10_SB_OPERAND_4_COMPONENT_MASK_X, mask_y = D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
      std::vector<uint32_t> patch;
      size_t opcode_position;
      const auto begin_instruction = [&](D3D10_SB_OPCODE_TYPE opcode, uint32_t extra_bits = 0)
      {
         opcode_position = patch.size();
         patch.push_back(ENCODE_D3D10_SB_OPCODE_TYPE(opcode) | extra_bits);
      };
      const auto end_instruction = [&]()
      {
         patch[opcode_position] |= ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(uint32_t(patch.size() - opcode_position));
      };
      // "scratch.x" is the horizontal offset scale:
      // resinfo scratch.xy, l(0), tN.xyzw (width and height of mip 0, as float)
      // mul scratch.y, scratch.y, l(reference_aspect_ratio)
      // div scratch.x, scratch.y, scratch.x
      const auto emit_scale = [&]()
      {
         begin_instruction(D3D10_SB_OPCODE_RESINFO, ENCODE_D3D10_SB_RESINFO_INSTRUCTION_RETURN_TYPE(D3D10_SB_RESINFO_INSTRUCTION_RETURN_FLOAT));
         PushDestination(patch, scratch, mask_x | mask_y);
         patch.push_back(ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32));
         patch.push_back(0);
         patch.push_back(TempOperand(D3D10_SB_OPERAND_TYPE_RESOURCE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(x, y, z, w));
         patch.push_back(texture_slot);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MUL);
         PushDestination(patch, scratch, mask_y);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scratch, y);
         patch.push_back(ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32));
         uint32_t reference_aspect_ratio_bits;
         std::memcpy(&reference_aspect_ratio_bits, &reference_aspect_ratio, sizeof(reference_aspect_ratio_bits));
         patch.insert(patch.end(), 4, reference_aspect_ratio_bits);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_DIV);
         PushDestination(patch, scratch, mask_x);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scratch, y);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scratch, x);
         end_instruction();
      };
      // Scales the offset of a coordinate from the input:
      // add scratch.y, source.c, -vB.c
      // mad destination.c, scratch.y, scratch.x, vB.c
      const auto emit_offset_scale = [&](uint32_t destination, uint32_t destination_component, uint32_t source, uint32_t source_component)
      {
         begin_instruction(D3D10_SB_OPCODE_ADD);
         PushDestination(patch, scratch, mask_y);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, source, source_component);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_INPUT, base_input, base_component, true);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MAD);
         PushDestination(patch, destination, D3D10_SB_OPERAND_4_COMPONENT_MASK_X << destination_component);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scratch, y);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scratch, x);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_INPUT, base_input, base_component);
         end_instruction();
      };

      // Code to insert, by token position (ascending)
      std::vector<std::pair<size_t, std::vector<uint32_t>>> insertions;

      // Materials with depth fade first test the scene depth at the full offset ("vB - offset"), to fade the distortion out
      // where it would sample from objects in front of it, so that offset needs the same scale as the final one:
      //    add rD.xyz, -rO.xyzx, vB.xywx
      //    div rD.xy, rD.xyxx, rD.zzzz
      //    sample rZ, rD.xyxx, tZ, sZ
      std::vector<Operand> depth_div_operands, depth_sample_operands, depth_operands;
      for (size_t q = *writer; depth_texture_slot && q-- > first_body + 1;)
      {
         if (IsFlowControl(instructions[q].opcode))
            break;
         if (instructions[q].opcode != D3D10_SB_OPCODE_SAMPLE || instructions[q - 1].opcode != D3D10_SB_OPCODE_DIV)
            continue;
         if (!ReadOperands(tokens, instructions[q], depth_sample_operands) || !ReadOperands(tokens, instructions[q - 1], depth_div_operands) || depth_sample_operands.size() != 4 || depth_div_operands.size() != 3)
            continue;
         const Operand& depth_coordinates = depth_sample_operands[1];
         const Operand& depth_texture = depth_sample_operands[2];
         if (depth_texture.type != D3D10_SB_OPERAND_TYPE_RESOURCE || depth_texture.index_count != 1 || depth_texture.index[0] != *depth_texture_slot)
            continue;
         if (depth_coordinates.type != D3D10_SB_OPERAND_TYPE_TEMP || depth_coordinates.index_count != 1 || depth_coordinates.modified)
            continue;
         const uint32_t depth_u = SourceComponent(depth_coordinates, 0);
         const Operand& numerator = depth_div_operands[1];
         if (!WritesComponent(depth_div_operands[0], D3D10_SB_OPERAND_TYPE_TEMP, depth_coordinates.index[0], depth_u) || numerator.type != D3D10_SB_OPERAND_TYPE_TEMP || numerator.index_count != 1 || numerator.modified)
            continue;
         const uint32_t numerator_component = SourceComponent(numerator, depth_u);
         const std::optional<size_t> depth_writer = FindLastWriter(tokens, instructions, first_body, q - 1, numerator.index[0], numerator_component, depth_operands);
         if (!depth_writer || instructions[*depth_writer].opcode != D3D10_SB_OPCODE_ADD || depth_operands.size() != 3)
            continue;
         // One source is the same input (and component) as the final coordinates, the other one the (negated) offset
         const Operand* depth_base = nullptr;
         const Operand* depth_offset = nullptr;
         for (size_t m = 1; m <= 2; m++)
         {
            const Operand& source = depth_operands[m];
            if (source.type == D3D10_SB_OPERAND_TYPE_INPUT && !source.modified && source.index_count == 1 && source.index[0] == base_input && SourceComponent(source, numerator_component) == base_component)
               depth_base = &source;
            else if (source.type == D3D10_SB_OPERAND_TYPE_TEMP)
               depth_offset = &source;
         }
         if (depth_base == nullptr || depth_offset == nullptr)
            continue;
         patch.clear();
         emit_offset_scale(numerator.index[0], numerator_component, numerator.index[0], numerator_component);
         insertions.emplace_back(instructions[*depth_writer].begin + instructions[*depth_writer].length, patch);
      }
      std::reverse(insertions.begin(), insertions.end());

      // mov copy.xyzw, rS.xyzw
      // (scale "copy.u")
      patch.clear();
      begin_instruction(D3D10_SB_OPCODE_MOV);
      PushDestination(patch, copy, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL);
      PushSource(patch, D3D10_SB_OPERAND_TYPE_TEMP, offset_temp, x, y, z, w);
      end_instruction();
      emit_offset_scale(copy, offset_component, offset_temp, offset_component);
      insertions.emplace_back(instructions[k].begin, patch);

      // The scale is computed before its first use
      patch.clear();
      emit_scale();
      insertions.front().second.insert(insertions.front().second.begin(), patch.begin(), patch.end());

      // The "min" reads the copy, and the program declares the new temps (positions before the insertions)
      std::vector<uint32_t> patched = tokens;
      patched[offset_coordinates.index_position] = copy;
      patched[instructions[dcl_temps].begin + 1] = temp_count + 2;
      for (auto insertion = insertions.rbegin(); insertion != insertions.rend(); ++insertion)
         patched.insert(patched.begin() + insertion->first, insertion->second.begin(), insertion->second.end());
      return patched;
   }

   // BioShock (1) distortion materials (glass, water, ...) offset the coordinates they sample the scene with ("s_distortion") in
   // screen UV space, so horizontally the offset is relative to the screen width, and the distortion gets stronger (in pixels)
   // the wider the aspect ratio is (e.g. twice as strong in 32:9 than 16:9).
   // This scales the horizontal offset by "reference_aspect_ratio / texture aspect ratio" (the scene texture matches the screen),
   // so it looks like at the reference aspect ratio, on any shader permutation.
   //
   // All the permutations end with the same sequence (the registers and components change):
   //    mul rD.c, rW.w, cb0[6].w        (projective "w" times "distortionBufferScale", the UV limit)
   //    ...
   //    min rP.xy, rD.cccc, rS.xyxx     (projective coordinates, already offset, clamped to the limit)
   //    div rP.xy, rP.xyxx, rW.wwww
   //    sample rX, rP.xyxx, tN, sM
   // where "rS.x" was last written by a "mad" or "add" that adds the distortion offset to the projective coordinates of an input
   // ("vB.x"), so the offset is "rS.x - vB.x", and it's scaled in a copy of "rS" that the "min" reads instead:
   //    resinfo rU.xy, l(0), tN
   //    mul rU.y, rU.y, l(reference_aspect_ratio)
   //    div rU.x, rU.y, rU.x
   //    mov rT.xyzw, rS.xyzw
   //    add rU.y, rS.x, -vB.x
   //    mad rT.x, rU.y, rU.x, vB.x
   // Materials with depth fade also test the depth at "vB - offset" first, and that coordinate is scaled the same way, in place.
   //
   // "tokens" are the program tokens (see "ReadInstructions()").
   // "texture_slot" is the scene texture the distortion samples ("s_distortion"), "depth_texture_slot" the depth the fade
   // tests ("s_sceneDepth", if any), and "cb_slot", "cb_row" and "cb_component" locate "distortionBufferScale".
   // Returns the patched tokens, or nothing if the shader doesn't have the sequence.
   inline std::optional<std::vector<uint32_t>> PatchDistortion(const std::vector<uint32_t>& tokens, uint32_t texture_slot, std::optional<uint32_t> depth_texture_slot, uint32_t cb_slot, uint32_t cb_row, uint32_t cb_component, float reference_aspect_ratio)
   {
      std::vector<Instruction> instructions;
      size_t first_body, dcl_temps;
      if (!ReadInstructions(tokens, instructions, first_body, dcl_temps))
         return std::nullopt;

      std::vector<Operand> min_operands, div_operands, sample_operands;
      for (size_t k = first_body; k + 2 < instructions.size(); k++)
      {
         if (instructions[k].opcode != D3D10_SB_OPCODE_MIN || instructions[k + 1].opcode != D3D10_SB_OPCODE_DIV || instructions[k + 2].opcode != D3D10_SB_OPCODE_SAMPLE)
            continue;
         if (!ReadOperands(tokens, instructions[k], min_operands) || !ReadOperands(tokens, instructions[k + 1], div_operands) || !ReadOperands(tokens, instructions[k + 2], sample_operands))
            continue;
         if (min_operands.size() != 3 || div_operands.size() != 3 || sample_operands.size() != 4)
            continue;

         // The sample's horizontal coordinate, as computed by the "div" and the "min"
         const Operand& coordinates = sample_operands[1];
         const Operand& resource = sample_operands[2];
         if (coordinates.type != D3D10_SB_OPERAND_TYPE_TEMP || coordinates.index_count != 1 || coordinates.modified || resource.type != D3D10_SB_OPERAND_TYPE_RESOURCE || resource.index_count != 1 || resource.index[0] != texture_slot)
            continue;
         const uint32_t projected = coordinates.index[0];
         const uint32_t u = SourceComponent(coordinates, 0);
         if (!WritesComponent(div_operands[0], D3D10_SB_OPERAND_TYPE_TEMP, projected, u) || !WritesComponent(min_operands[0], D3D10_SB_OPERAND_TYPE_TEMP, projected, u))
            continue;
         // The "div" divides what the "min" wrote
         const Operand& divided = div_operands[1];
         if (divided.type != D3D10_SB_OPERAND_TYPE_TEMP || divided.index_count != 1 || divided.index[0] != projected || divided.modified || SourceComponent(divided, u) != u)
            continue;

         if (auto patched = ScaleDistortionOffset(tokens, instructions, first_body, dcl_temps, k, u, texture_slot, depth_texture_slot, cb_slot, cb_row, cb_component, reference_aspect_ratio))
            return patched;
      }
      return std::nullopt;
   }

   // BioShock 2 distortion materials clamp the offset coordinates the same way as "PatchDistortion()" expects, but most of them
   // then test the scene depth at the clamped coordinates, and only keep the offset where the depth is valid:
   //    min rC.xy, rL.cccc, rS.xyxx      (as in "PatchDistortion()")
   //    div rT.xy, rC.xyxx, rW.wwww
   //    add rD.xy, rC.xyxx, -vB.xyxx     (the clamped offset)
   //    sample rZ, rT.xyxx, tZ, sZ       (the depth test)
   //    ...
   //    mad rQ.xy, rM.wwww, rD.xyxx, vB.xyxx
   //    div rP.xy, rQ.xyxx, rW.wwww
   //    ...
   //    sample rX, rP.xyxx, tN, sM
   // The offset is scaled at the "min" the same way, so the depth test, the clamped offset and the final coordinates all follow.
   // Takes the same parameters as "PatchDistortion()".
   inline std::optional<std::vector<uint32_t>> PatchDistortionDepthTested(const std::vector<uint32_t>& tokens, uint32_t texture_slot, std::optional<uint32_t> depth_texture_slot, uint32_t cb_slot, uint32_t cb_row, uint32_t cb_component, float reference_aspect_ratio)
   {
      std::vector<Instruction> instructions;
      size_t first_body, dcl_temps;
      if (!ReadInstructions(tokens, instructions, first_body, dcl_temps))
         return std::nullopt;

      std::vector<Operand> sample_operands, div_operands, mad_operands, add_operands, operands;
      for (size_t s = first_body; s < instructions.size(); s++)
      {
         if (instructions[s].opcode != D3D10_SB_OPCODE_SAMPLE || !ReadOperands(tokens, instructions[s], sample_operands) || sample_operands.size() != 4)
            continue;
         const Operand& coordinates = sample_operands[1];
         const Operand& resource = sample_operands[2];
         if (coordinates.type != D3D10_SB_OPERAND_TYPE_TEMP || coordinates.index_count != 1 || coordinates.modified || resource.type != D3D10_SB_OPERAND_TYPE_RESOURCE || resource.index_count != 1 || resource.index[0] != texture_slot)
            continue;
         const uint32_t sample_u = SourceComponent(coordinates, 0);

         // The projective division of the final coordinates
         const std::optional<size_t> div = FindLastWriter(tokens, instructions, first_body, s, coordinates.index[0], sample_u, div_operands);
         if (!div || instructions[*div].opcode != D3D10_SB_OPCODE_DIV || div_operands.size() != 3)
            continue;
         const Operand& numerator = div_operands[1];
         if (numerator.type != D3D10_SB_OPERAND_TYPE_TEMP || numerator.index_count != 1 || numerator.modified)
            continue;
         const uint32_t numerator_u = SourceComponent(numerator, sample_u);

         // "vB + mask * clamped offset"
         const std::optional<size_t> mad = FindLastWriter(tokens, instructions, first_body, *div, numerator.index[0], numerator_u, mad_operands);
         if (!mad || instructions[*mad].opcode != D3D10_SB_OPCODE_MAD || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instructions[*mad].begin]) || mad_operands.size() != 4)
            continue;
         const Operand& base = mad_operands[3];
         if (base.type != D3D10_SB_OPERAND_TYPE_INPUT || base.modified || base.index_count != 1)
            continue;
         const uint32_t base_input = base.index[0];
         const uint32_t base_component = SourceComponent(base, numerator_u);

         // Either "mad" multiplicand is the clamped offset, "rC - vB", where "rC" was written by the "min"
         std::optional<size_t> min;
         uint32_t min_u = 0;
         for (size_t m = 1; m <= 2 && !min; m++)
         {
            const Operand& offset = mad_operands[m];
            if (offset.type != D3D10_SB_OPERAND_TYPE_TEMP || offset.index_count != 1 || offset.modified)
               continue;
            const uint32_t offset_u = SourceComponent(offset, numerator_u);
            const std::optional<size_t> add = FindLastWriter(tokens, instructions, first_body, *mad, offset.index[0], offset_u, add_operands);
            if (!add || instructions[*add].opcode != D3D10_SB_OPCODE_ADD || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instructions[*add].begin]) || add_operands.size() != 3)
               continue;
            for (size_t c = 1; c <= 2 && !min; c++)
            {
               const Operand& clamped = add_operands[c];
               const Operand& subtracted = add_operands[c == 1 ? 2 : 1];
               if (clamped.type != D3D10_SB_OPERAND_TYPE_TEMP || clamped.index_count != 1 || clamped.modified)
                  continue;
               if (subtracted.type != D3D10_SB_OPERAND_TYPE_INPUT || !subtracted.modified || subtracted.index_count != 1 || subtracted.index[0] != base_input || SourceComponent(subtracted, offset_u) != base_component)
                  continue;
               const uint32_t clamped_u = SourceComponent(clamped, offset_u);
               const std::optional<size_t> clamp = FindLastWriter(tokens, instructions, first_body, *add, clamped.index[0], clamped_u, operands);
               if (clamp && instructions[*clamp].opcode == D3D10_SB_OPCODE_MIN)
               {
                  min = clamp;
                  min_u = clamped_u;
               }
            }
         }
         if (!min)
            continue;

         if (auto patched = ScaleDistortionOffset(tokens, instructions, first_body, dcl_temps, *min, min_u, texture_slot, depth_texture_slot, cb_slot, cb_row, cb_component, reference_aspect_ratio, base_input))
            return patched;
      }
      return std::nullopt;
   }
   inline uint32_t ImmediateOperand()
   {
      return ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32);
   }
   inline void PushImmediate(std::vector<uint32_t>& out, float value)
   {
      uint32_t bits;
      std::memcpy(&bits, &value, sizeof(bits));
      out.push_back(ImmediateOperand());
      out.push_back(bits);
   }
   inline uint32_t ConstantBufferOperand()
   {
      return ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) | ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
         ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) | ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
   }
   inline void PushConstant(std::vector<uint32_t>& out, uint32_t slot, uint32_t row, uint32_t component)
   {
      out.push_back(ConstantBufferOperand() | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(component, component, component, component));
      out.push_back(slot);
      out.push_back(row);
   }
   // Copies an operand, replacing its swizzle with one that replicates a component (selection modes other than swizzle are copied as they are)
   inline void PushOperandReplicated(std::vector<uint32_t>& out, const std::vector<uint32_t>& tokens, const Operand& operand, uint32_t component)
   {
      uint32_t token = tokens[operand.begin];
      if (DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token) == D3D10_SB_OPERAND_4_COMPONENT && DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(token) == D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE)
         token = (token & ~D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MASK) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(component, component, component, component);
      out.push_back(token);
      out.insert(out.end(), tokens.begin() + operand.begin + 1, tokens.begin() + operand.end);
   }

   struct FogSettings
   {
      // Where the Luma settings are, and the location (in its 32 bit values) of the fog settings
      uint32_t settings_slot;
      uint32_t settings_size; // In 16 byte rows
      uint32_t fog_correction_intensity_offset;
      uint32_t fog_intensity_offset;
      // The fog brightening exponent at full fog correction intensity
      float max_brightening_exponent;
   };

   // Where to declare the Luma settings cbuffer: after the other cbuffers, or before the first declaration (that isn't the global flags).
   // Returns nothing if the program already declares a cbuffer in that slot.
   inline std::optional<size_t> FindSettingsDeclarationPosition(const std::vector<uint32_t>& tokens, const std::vector<Instruction>& instructions, size_t first_body, uint32_t settings_slot)
   {
      std::vector<Operand> operands;
      size_t last_constant_buffer_declaration = SIZE_MAX;
      for (size_t k = 0; k < first_body; k++)
      {
         if (instructions[k].opcode != D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER)
            continue;
         if (!ReadOperands(tokens, instructions[k], operands) || operands.empty() || operands[0].index_count < 1 || operands[0].index[0] == settings_slot)
            return std::nullopt;
         last_constant_buffer_declaration = k;
      }
      if (last_constant_buffer_declaration != SIZE_MAX)
         return instructions[last_constant_buffer_declaration].begin + instructions[last_constant_buffer_declaration].length;
      if (instructions[0].opcode == D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS)
         return instructions[0].length;
      return 0;
   }

   // dcl_constantbuffer cbN[size], immediateIndexed
   inline std::vector<uint32_t> SettingsDeclaration(uint32_t settings_slot, uint32_t settings_size)
   {
      std::vector<uint32_t> declaration;
      declaration.push_back(ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER) | ENCODE_D3D10_SB_D3D10_SB_CONSTANT_BUFFER_ACCESS_PATTERN(D3D10_SB_CONSTANT_BUFFER_IMMEDIATE_INDEXED) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(4));
      declaration.push_back(ConstantBufferOperand() | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y, D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W));
      declaration.push_back(settings_slot);
      declaration.push_back(settings_size);
      return declaration;
   }

   // Whether the operand reads "fogColor.rgb", in order, for the given lanes (and without modifiers)
   inline bool ReadsFogColor(const Operand& operand, const Reflection::Constant& fog_color, const uint32_t (&lanes)[3])
   {
      if (operand.type != D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER || operand.index_count != 2 || operand.modified || operand.index[0] != fog_color.slot || operand.index[1] != fog_color.row)
         return false;
      for (uint32_t i = 0; i < 3; i++)
      {
         if (SourceComponent(operand, lanes[i]) != i)
            return false;
      }
      return true;
   }

   // Whether "difference", read by instruction "k" for the given lanes, was written all at once as "fogColor - lit"
   inline bool IsFogDifference(const std::vector<uint32_t>& tokens, const std::vector<Instruction>& instructions, size_t first_body, size_t k, const Operand& difference, const uint32_t (&lanes)[3], const Reflection::Constant& fog_color)
   {
      if (difference.type != D3D10_SB_OPERAND_TYPE_TEMP || difference.index_count != 1 || difference.modified)
         return false;
      std::vector<Operand> writer_operands;
      uint32_t difference_components[3];
      std::optional<size_t> writer;
      bool same_writer = true;
      for (uint32_t i = 0; i < 3 && same_writer; i++)
      {
         difference_components[i] = SourceComponent(difference, lanes[i]);
         const std::optional<size_t> component_writer = FindLastWriter(tokens, instructions, first_body, k, difference.index[0], difference_components[i], writer_operands);
         same_writer = component_writer && (!writer || *writer == *component_writer);
         writer = component_writer;
      }
      if (!same_writer || !writer || !ReadOperands(tokens, instructions[*writer], writer_operands))
         return false;
      if (instructions[*writer].opcode == D3D10_SB_OPCODE_ADD && writer_operands.size() == 3)
         return (ReadsFogColor(writer_operands[2], fog_color, difference_components) && writer_operands[1].modified) || (ReadsFogColor(writer_operands[1], fog_color, difference_components) && writer_operands[2].modified);
      if (instructions[*writer].opcode == D3D10_SB_OPCODE_MAD && writer_operands.size() == 4)
         return ReadsFogColor(writer_operands[3], fog_color, difference_components) && (writer_operands[1].modified || writer_operands[2].modified);
      return false;
   }

   // BioShock (1) doesn't have a fog pass, every lit material blends itself to the fog color, which is often brighter than the scene,
   // so dark surfaces get raised even when they are close to the camera:
   //    add rD.xyz, -rL.xyzx, cb0[1].xyzx        ("fogColor - lit", or "mad rD.xyz, -rX, rY, cb0[1]" if "lit = rX * rY")
   //    mad rF.xyz, v2.zzzz, rD.xyzx, rL.xyzx    ("lerp(lit, fogColor, fog)", where "fog" is usually from the vertex shader)
   // This changes the fog amount of that "mad":
   // -"FogIntensity" scales it as "pow(fog, 1 / FogIntensity)", like in BioShock 2.
   // -"FogCorrectionIntensity" raises it to a power for the channels where the fog color is brighter than the lit color, so the
   //  fog darkens and tints as before, but it only brightens further away from the camera (all channels are equal again at full fog).
   //  The power goes from 1 to "max_brightening_exponent".
   // The settings are read from the Luma settings cbuffer, which gets declared.
   //    max rA.x, v2.z, l(0)
   //    log rA.x, rA.x
   //    max rA.y, cb13[i].c, l(0.0001)
   //    div rA.x, rA.x, rA.y
   //    mad rA.y, cb13[c].c, l(max_brightening_exponent - 1), l(1)
   //    mul rA.y, rA.x, rA.y
   //    exp rA.xy, rA.xyxx                        (the fog amount, and the brightening fog amount)
   //    lt rB.xyz, l(0), rD.xyzx
   //    movc rB.xyz, rB.xyzx, rA.yyyy, rA.xxxx
   //    mad rF.xyz, rB.xyzx, rD.xyzx, rL.xyzx
   // "tokens" are the program tokens (see "ReadInstructions()"), "fog_color" locates "fogColor".
   // Returns the patched tokens, or nothing if the shader doesn't blend to the fog color.
   inline std::optional<std::vector<uint32_t>> PatchFog(const std::vector<uint32_t>& tokens, const Reflection::Constant& fog_color, const FogSettings& settings)
   {
      if (fog_color.component != 0 || fog_color.size < 3 * sizeof(float))
         return std::nullopt;

      std::vector<Instruction> instructions;
      size_t first_body, dcl_temps;
      if (!ReadInstructions(tokens, instructions, first_body, dcl_temps))
         return std::nullopt;

      // The Luma settings cbuffer must be free
      const std::optional<size_t> declaration_position = FindSettingsDeclarationPosition(tokens, instructions, first_body, settings.settings_slot);
      if (!declaration_position)
         return std::nullopt;
      std::vector<Operand> operands;

      const uint32_t temp_count = tokens[instructions[dcl_temps].begin + 1];
      const uint32_t scalars = temp_count;
      const uint32_t amounts = temp_count + 1;
      constexpr uint32_t x = D3D10_SB_4_COMPONENT_X, y = D3D10_SB_4_COMPONENT_Y, z = D3D10_SB_4_COMPONENT_Z, w = D3D10_SB_4_COMPONENT_W;
      constexpr uint32_t mask_x = D3D10_SB_OPERAND_4_COMPONENT_MASK_X, mask_y = D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
      const uint32_t intensity_row = settings.fog_intensity_offset / 4, intensity_component = settings.fog_intensity_offset % 4;
      const uint32_t correction_row = settings.fog_correction_intensity_offset / 4, correction_component = settings.fog_correction_intensity_offset % 4;

      // The fog "mad"s, replaced by their patched version
      std::vector<std::pair<size_t, std::vector<uint32_t>>> replacements;
      for (size_t k = first_body; k < instructions.size(); k++)
      {
         if (instructions[k].opcode != D3D10_SB_OPCODE_MAD || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instructions[k].begin]) || !ReadOperands(tokens, instructions[k], operands) || operands.size() != 4)
            continue;
         const Operand& destination = operands[0];
         const Operand& amount = operands[1];
         const Operand& difference = operands[2];
         if (destination.type != D3D10_SB_OPERAND_TYPE_TEMP || destination.index_count != 1 || DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(destination.token) != D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE)
            continue;
         // Three lanes (the color, in any components)
         const uint32_t mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(destination.token);
         uint32_t lanes[3];
         uint32_t lane_count = 0;
         for (uint32_t c = 0; c < 4; c++)
         {
            if ((mask & (D3D10_SB_OPERAND_4_COMPONENT_MASK_X << c)) != 0 && lane_count++ < 3)
               lanes[lane_count - 1] = c;
         }
         if (lane_count != 3)
            continue;

         // The fog amount is a scalar
         const uint32_t amount_component = SourceComponent(amount, lanes[0]);
         if (amount.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32 || amount.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64 || SourceComponent(amount, lanes[1]) != amount_component || SourceComponent(amount, lanes[2]) != amount_component)
            continue;

         // The difference was written all at once, as "fogColor - lit"
         if (!IsFogDifference(tokens, instructions, first_body, k, difference, lanes, fog_color))
            continue;

         std::vector<uint32_t> patch;
         size_t opcode_position;
         const auto begin_instruction = [&](D3D10_SB_OPCODE_TYPE opcode)
         {
            opcode_position = patch.size();
            patch.push_back(ENCODE_D3D10_SB_OPCODE_TYPE(opcode));
         };
         const auto end_instruction = [&]()
         {
            patch[opcode_position] |= ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(uint32_t(patch.size() - opcode_position));
         };

         begin_instruction(D3D10_SB_OPCODE_MAX);
         PushDestination(patch, scalars, mask_x);
         PushOperandReplicated(patch, tokens, amount, amount_component);
         PushImmediate(patch, 0.f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_LOG);
         PushDestination(patch, scalars, mask_x);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MAX);
         PushDestination(patch, scalars, mask_y);
         PushConstant(patch, settings.settings_slot, intensity_row, intensity_component);
         PushImmediate(patch, 0.0001f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_DIV);
         PushDestination(patch, scalars, mask_x);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, y);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MAD);
         PushDestination(patch, scalars, mask_y);
         PushConstant(patch, settings.settings_slot, correction_row, correction_component);
         PushImmediate(patch, settings.max_brightening_exponent - 1.f);
         PushImmediate(patch, 1.f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MUL);
         PushDestination(patch, scalars, mask_y);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, y);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_EXP);
         PushDestination(patch, scalars, mask_x | mask_y);
         PushSource(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x, y, x, x);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_LT);
         PushDestination(patch, amounts, mask);
         PushImmediate(patch, 0.f);
         patch.insert(patch.end(), tokens.begin() + difference.begin, tokens.begin() + difference.end);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MOVC);
         PushDestination(patch, amounts, mask);
         PushSource(patch, D3D10_SB_OPERAND_TYPE_TEMP, amounts, x, y, z, w);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, y);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         end_instruction();

         // The original "mad", with the new fog amounts (the opcode token is rebuilt for the new length, keeping its other bits, like saturate)
         begin_instruction(D3D10_SB_OPCODE_MAD);
         patch[opcode_position] = tokens[instructions[k].begin] & ~D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_MASK;
         patch.insert(patch.end(), tokens.begin() + destination.begin, tokens.begin() + destination.end);
         PushSource(patch, D3D10_SB_OPERAND_TYPE_TEMP, amounts, x, y, z, w);
         patch.insert(patch.end(), tokens.begin() + difference.begin, tokens.begin() + instructions[k].begin + instructions[k].length);
         end_instruction();

         replacements.emplace_back(k, std::move(patch));
      }
      if (replacements.empty())
         return std::nullopt;

      const std::vector<uint32_t> declaration = SettingsDeclaration(settings.settings_slot, settings.settings_size);

      std::vector<uint32_t> patched;
      patched.reserve(tokens.size() + declaration.size() + replacements.size() * 64);
      size_t next_replacement = 0;
      for (size_t k = 0; k < instructions.size(); k++)
      {
         if (instructions[k].begin == *declaration_position)
            patched.insert(patched.end(), declaration.begin(), declaration.end());
         if (next_replacement < replacements.size() && replacements[next_replacement].first == k)
         {
            patched.insert(patched.end(), replacements[next_replacement].second.begin(), replacements[next_replacement].second.end());
            next_replacement++;
            continue;
         }
         patched.insert(patched.end(), tokens.begin() + instructions[k].begin, tokens.begin() + instructions[k].begin + instructions[k].length);
         if (k == dcl_temps)
            patched.back() = temp_count + 2;
      }
      return patched;
   }
   // BioShock 2 water bodies draw their own fog, from the distance to the camera, instead of using the fog amount of the vertex shader:
   //    exp rE.c, rE.c
   //    min rE.c, rE.c, l(1.0)
   //    mad rF.c, -cb0[1].w, rE.c, cb0[1].w       ("fogColor.w * (1 - transmittance)")
   //    mul rF.c, rF.c, cb0[2].z                  (the fog amount, times "fogTransform.z")
   // The amount is then used to lerp to the fog color (see "PatchFog()"), to add the fog color, or to output the fog color alone.
   struct OwnFogAmount
   {
      size_t mad; // The "mad" with "fogColor.w"
      size_t last; // The instruction that finishes the amount (the "mul", or the "mad" if the "mul" isn't there)
      uint32_t temp;
      uint32_t component;
   };
   inline std::vector<OwnFogAmount> FindOwnFogAmounts(const std::vector<uint32_t>& tokens, const std::vector<Instruction>& instructions, size_t first_body, const Reflection::Constant& fog_color)
   {
      std::vector<OwnFogAmount> amounts;
      if (fog_color.component != 0 || fog_color.size < 4 * sizeof(float))
         return amounts;

      // Whether the operand reads "fogColor.w" for the given lane, negated or not (and without other modifiers)
      const auto is_fog_alpha = [&](const Operand& operand, uint32_t lane, bool negated)
      {
         if (operand.type != D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER || operand.index_count != 2 || operand.index[0] != fog_color.slot || operand.index[1] != fog_color.row || SourceComponent(operand, lane) != D3D10_SB_4_COMPONENT_W)
            return false;
         D3D10_SB_OPERAND_MODIFIER modifier = D3D10_SB_OPERAND_MODIFIER_NONE;
         if (DECODE_IS_D3D10_SB_OPERAND_EXTENDED(tokens[operand.begin]) && DECODE_D3D10_SB_EXTENDED_OPERAND_TYPE(tokens[operand.begin + 1]) == D3D10_SB_EXTENDED_OPERAND_MODIFIER)
            modifier = DECODE_D3D10_SB_OPERAND_MODIFIER(tokens[operand.begin + 1]);
         return modifier == (negated ? D3D10_SB_OPERAND_MODIFIER_NEG : D3D10_SB_OPERAND_MODIFIER_NONE);
      };

      std::vector<Operand> operands, next_operands;
      for (size_t k = first_body; k < instructions.size(); k++)
      {
         if (instructions[k].opcode != D3D10_SB_OPCODE_MAD || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instructions[k].begin]) || !ReadOperands(tokens, instructions[k], operands) || operands.size() != 4)
            continue;
         const Operand& destination = operands[0];
         if (destination.type != D3D10_SB_OPERAND_TYPE_TEMP || destination.index_count != 1 || DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(destination.token) != D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE)
            continue;
         // A single component
         const uint32_t mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(destination.token);
         uint32_t component = 4;
         for (uint32_t c = 0; c < 4; c++)
         {
            if (mask == (D3D10_SB_OPERAND_4_COMPONENT_MASK_X << c))
               component = c;
         }
         if (component == 4)
            continue;
         if (!is_fog_alpha(operands[1], component, true) || !is_fog_alpha(operands[3], component, false))
            continue;
         OwnFogAmount amount{ k, k, destination.index[0], component };

         // The "fogTransform.z" scale, if it directly follows (it only writes the amount, and reads it)
         if (k + 1 < instructions.size() && instructions[k + 1].opcode == D3D10_SB_OPCODE_MUL && !DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instructions[k + 1].begin]) && ReadOperands(tokens, instructions[k + 1], next_operands) && next_operands.size() == 3)
         {
            const Operand& next_destination = next_operands[0];
            const bool writes_amount = next_destination.type == D3D10_SB_OPERAND_TYPE_TEMP && next_destination.index_count == 1 && next_destination.index[0] == amount.temp && DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(next_destination.token) == D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE && DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(next_destination.token) == mask;
            bool reads_amount = false;
            for (size_t m = 1; m <= 2; m++)
               reads_amount |= next_operands[m].type == D3D10_SB_OPERAND_TYPE_TEMP && next_operands[m].index_count == 1 && next_operands[m].index[0] == amount.temp && !next_operands[m].modified && SourceComponent(next_operands[m], component) == component;
            if (writes_amount && reads_amount)
               amount.last = k + 1;
         }
         amounts.push_back(amount);
      }
      return amounts;
   }

   // Whether the program computes its own fog amount, see "FindOwnFogAmounts()".
   inline bool ComputesOwnFogAmount(const std::vector<uint32_t>& tokens, const Reflection::Constant& fog_color)
   {
      std::vector<Instruction> instructions;
      size_t first_body, dcl_temps;
      return ReadInstructions(tokens, instructions, first_body, dcl_temps) && !FindOwnFogAmounts(tokens, instructions, first_body, fog_color).empty();
   }

   // For the fog amounts of "FindOwnFogAmounts()" that only ever brighten (the fog color is added, or output alone, so there is no lerp
   // for "PatchFog()" to correct per channel), this applies the same changes as "PatchFog()" on brightening channels, after the amount is finished:
   //    max rF.c, rF.c, l(0)
   //    log rF.c, rF.c
   //    max rA.x, cb13[i].c, l(0.0001)
   //    mad rA.y, cb13[c].c, l(max_brightening_exponent - 1), l(1)
   //    div rA.x, rA.y, rA.x
   //    mul rF.c, rF.c, rA.x
   //    exp rF.c, rF.c
   // The settings are read from the Luma settings cbuffer, which gets declared.
   // "tokens" are the program tokens (see "ReadInstructions()"), "fog_color" locates "fogColor".
   // Returns the patched tokens, or nothing if the shader doesn't compute the fog amount.
   inline std::optional<std::vector<uint32_t>> PatchFogAmount(const std::vector<uint32_t>& tokens, const Reflection::Constant& fog_color, const FogSettings& settings)
   {
      std::vector<Instruction> instructions;
      size_t first_body, dcl_temps;
      if (!ReadInstructions(tokens, instructions, first_body, dcl_temps))
         return std::nullopt;
      const std::vector<OwnFogAmount> amounts = FindOwnFogAmounts(tokens, instructions, first_body, fog_color);
      if (amounts.empty())
         return std::nullopt;

      // The Luma settings cbuffer must be free
      const std::optional<size_t> declaration_position = FindSettingsDeclarationPosition(tokens, instructions, first_body, settings.settings_slot);
      if (!declaration_position)
         return std::nullopt;

      const uint32_t temp_count = tokens[instructions[dcl_temps].begin + 1];
      const uint32_t scalars = temp_count;
      constexpr uint32_t x = D3D10_SB_4_COMPONENT_X, y = D3D10_SB_4_COMPONENT_Y;
      constexpr uint32_t mask_x = D3D10_SB_OPERAND_4_COMPONENT_MASK_X, mask_y = D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
      const uint32_t intensity_row = settings.fog_intensity_offset / 4, intensity_component = settings.fog_intensity_offset % 4;
      const uint32_t correction_row = settings.fog_correction_intensity_offset / 4, correction_component = settings.fog_correction_intensity_offset % 4;

      std::vector<std::pair<size_t, std::vector<uint32_t>>> insertions;
      for (const OwnFogAmount& amount : amounts)
      {
         const uint32_t mask = D3D10_SB_OPERAND_4_COMPONENT_MASK_X << amount.component;
         std::vector<uint32_t> patch;
         size_t opcode_position;
         const auto begin_instruction = [&](D3D10_SB_OPCODE_TYPE opcode)
         {
            opcode_position = patch.size();
            patch.push_back(ENCODE_D3D10_SB_OPCODE_TYPE(opcode));
         };
         const auto end_instruction = [&]()
         {
            patch[opcode_position] |= ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(uint32_t(patch.size() - opcode_position));
         };

         begin_instruction(D3D10_SB_OPCODE_MAX);
         PushDestination(patch, amount.temp, mask);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, amount.temp, amount.component);
         PushImmediate(patch, 0.f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_LOG);
         PushDestination(patch, amount.temp, mask);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, amount.temp, amount.component);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MAX);
         PushDestination(patch, scalars, mask_x);
         PushConstant(patch, settings.settings_slot, intensity_row, intensity_component);
         PushImmediate(patch, 0.0001f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MAD);
         PushDestination(patch, scalars, mask_y);
         PushConstant(patch, settings.settings_slot, correction_row, correction_component);
         PushImmediate(patch, settings.max_brightening_exponent - 1.f);
         PushImmediate(patch, 1.f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_DIV);
         PushDestination(patch, scalars, mask_x);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, y);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MUL);
         PushDestination(patch, amount.temp, mask);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, amount.temp, amount.component);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_EXP);
         PushDestination(patch, amount.temp, mask);
         PushSourceReplicated(patch, D3D10_SB_OPERAND_TYPE_TEMP, amount.temp, amount.component);
         end_instruction();

         insertions.emplace_back(instructions[amount.last].begin + instructions[amount.last].length, std::move(patch));
      }

      // The declaration comes before any code, so it's inserted last (positions are in the original tokens)
      std::vector<uint32_t> patched = tokens;
      for (auto insertion = insertions.rbegin(); insertion != insertions.rend(); ++insertion)
         patched.insert(patched.begin() + insertion->first, insertion->second.begin(), insertion->second.end());
      patched[instructions[dcl_temps].begin + 1] = temp_count + 1;
      const std::vector<uint32_t> declaration = SettingsDeclaration(settings.settings_slot, settings.settings_size);
      patched.insert(patched.begin() + *declaration_position, declaration.begin(), declaration.end());
      return patched;
   }

   // A 4 component immediate
   inline void PushImmediate(std::vector<uint32_t>& out, float x, float y, float z, float w)
   {
      out.push_back(ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32));
      for (const float value : { x, y, z, w })
      {
         uint32_t bits;
         std::memcpy(&bits, &value, sizeof(bits));
         out.push_back(bits);
      }
   }

   // For the fog amounts of "FindOwnFogAmounts()" in shaders that lerp to the fog color (see "PatchFog()") or add it to a color:
   //    mad rO.xyz, rF.cccc, cb0[1].xyzx, rB.xyzx     (in any three components)
   // -"FogIntensity" scales the amount as "pow(fog, 1 / FogIntensity)", like the fog pass.
   // -"FogCorrectionIntensity" restores the luminance of the color under the fog, so the fog tints but doesn't brighten (or darken),
   //  which approximates the fog pass correction (it restores the Oklab lightness of the scene, keeping the fog hue and chroma).
   //  It fades out with the fog transmittance, like the fog pass does with depth, so there's no correction at full fog.
   // The settings are read from the Luma settings cbuffer, which gets declared.
   //    mov rA.z, rE.c                             (before the amount, the transmittance it reads)
   //    ...                                        (the amount)
   //    max rF.c, rF.c, l(0)
   //    log rF.c, rF.c
   //    max rA.x, cb13[i].c, l(0.0001)
   //    div rF.c, rF.c, rA.x
   //    exp rF.c, rF.c
   //    ...
   //    dp3 rA.x, rB.xyzx, l(luminance weights)    (before the blend)
   //    mad rO.xyz, ...                            (the blend)
   //    dp3 rA.y, rO.xyzx, l(luminance weights)
   //    max rA.y, rA.y, l(0.000001)
   //    div rA.x, rA.x, rA.y
   //    add rA.x, rA.x, l(-1)
   //    mul rA.y, cb13[c].c, rA.z
   //    mad rA.x, rA.x, rA.y, l(1)
   //    mul rO.xyz, rO.xyzx, rA.xxxx
   // "tokens" are the program tokens (see "ReadInstructions()"), "fog_color" locates "fogColor".
   // Returns the patched tokens, or nothing if the shader doesn't compute the fog amount, or doesn't blend with the fog color after it.
   inline std::optional<std::vector<uint32_t>> PatchWaterFog(const std::vector<uint32_t>& tokens, const Reflection::Constant& fog_color, const FogSettings& settings)
   {
      if (fog_color.component != 0 || fog_color.size < 4 * sizeof(float))
         return std::nullopt;

      std::vector<Instruction> instructions;
      size_t first_body, dcl_temps;
      if (!ReadInstructions(tokens, instructions, first_body, dcl_temps))
         return std::nullopt;
      const std::vector<OwnFogAmount> amounts = FindOwnFogAmounts(tokens, instructions, first_body, fog_color);
      if (amounts.empty())
         return std::nullopt;

      // The Luma settings cbuffer must be free
      const std::optional<size_t> declaration_position = FindSettingsDeclarationPosition(tokens, instructions, first_body, settings.settings_slot);
      if (!declaration_position)
         return std::nullopt;

      const uint32_t temp_count = tokens[instructions[dcl_temps].begin + 1];
      const uint32_t scalars = temp_count;
      constexpr uint32_t x = D3D10_SB_4_COMPONENT_X, y = D3D10_SB_4_COMPONENT_Y, z = D3D10_SB_4_COMPONENT_Z, w = D3D10_SB_4_COMPONENT_W;
      constexpr uint32_t mask_x = D3D10_SB_OPERAND_4_COMPONENT_MASK_X, mask_y = D3D10_SB_OPERAND_4_COMPONENT_MASK_Y, mask_z = D3D10_SB_OPERAND_4_COMPONENT_MASK_Z;
      const uint32_t intensity_row = settings.fog_intensity_offset / 4, intensity_component = settings.fog_intensity_offset % 4;
      const uint32_t correction_row = settings.fog_correction_intensity_offset / 4, correction_component = settings.fog_correction_intensity_offset % 4;
      // BT.709 luminance
      constexpr float luminance_r = 0.2126f, luminance_g = 0.7152f, luminance_b = 0.0722f;

      // Code inserted before and after each instruction
      std::vector<std::vector<uint32_t>> before(instructions.size()), after(instructions.size());
      std::vector<uint32_t>* patch = nullptr;
      size_t opcode_position = 0;
      const auto begin_instruction = [&](D3D10_SB_OPCODE_TYPE opcode)
      {
         opcode_position = patch->size();
         patch->push_back(ENCODE_D3D10_SB_OPCODE_TYPE(opcode));
      };
      const auto end_instruction = [&]()
      {
         (*patch)[opcode_position] |= ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(uint32_t(patch->size() - opcode_position));
      };

      std::vector<Operand> operands;
      for (const OwnFogAmount& amount : amounts)
      {
         if (!ReadOperands(tokens, instructions[amount.mad], operands) || operands.size() != 4)
            return std::nullopt;
         const Operand& transmittance = operands[2];
         const uint32_t mask = D3D10_SB_OPERAND_4_COMPONENT_MASK_X << amount.component;

         patch = &before[amount.mad];
         begin_instruction(D3D10_SB_OPCODE_MOV);
         PushDestination(*patch, scalars, mask_z);
         PushOperandReplicated(*patch, tokens, transmittance, SourceComponent(transmittance, amount.component));
         end_instruction();

         patch = &after[amount.last];
         begin_instruction(D3D10_SB_OPCODE_MAX);
         PushDestination(*patch, amount.temp, mask);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, amount.temp, amount.component);
         PushImmediate(*patch, 0.f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_LOG);
         PushDestination(*patch, amount.temp, mask);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, amount.temp, amount.component);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MAX);
         PushDestination(*patch, scalars, mask_x);
         PushConstant(*patch, settings.settings_slot, intensity_row, intensity_component);
         PushImmediate(*patch, 0.0001f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_DIV);
         PushDestination(*patch, amount.temp, mask);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, amount.temp, amount.component);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_EXP);
         PushDestination(*patch, amount.temp, mask);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, amount.temp, amount.component);
         end_instruction();
      }

      // The fog blends: "lerp(color, fogColor, amount)" (as a "mad" with "fogColor - color"), or "color + fogColor * amount",
      // after an amount (so the transmittance is set)
      bool blended = false;
      for (size_t k = amounts.front().mad + 1; k < instructions.size(); k++)
      {
         if (instructions[k].opcode != D3D10_SB_OPCODE_MAD || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instructions[k].begin]) || !ReadOperands(tokens, instructions[k], operands) || operands.size() != 4)
            continue;
         const Operand& destination = operands[0];
         if (destination.type != D3D10_SB_OPERAND_TYPE_TEMP || destination.index_count != 1 || DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(destination.token) != D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE)
            continue;
         // Three lanes (the color, in any components)
         const uint32_t mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(destination.token);
         uint32_t lanes[3];
         uint32_t lane_count = 0;
         for (uint32_t c = 0; c < 4; c++)
         {
            if ((mask & (D3D10_SB_OPERAND_4_COMPONENT_MASK_X << c)) != 0 && lane_count++ < 3)
               lanes[lane_count - 1] = c;
         }
         if (lane_count != 3)
            continue;
         bool fog_blend = false;
         for (size_t m = 1; m <= 2 && !fog_blend; m++)
         {
            // The fog amount is a scalar
            const Operand& fog_amount = operands[m];
            const Operand& fog = operands[3 - m];
            const uint32_t amount_component = SourceComponent(fog_amount, lanes[0]);
            if (fog_amount.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32 || fog_amount.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64 || SourceComponent(fog_amount, lanes[1]) != amount_component || SourceComponent(fog_amount, lanes[2]) != amount_component)
               continue;
            fog_blend = ReadsFogColor(fog, fog_color, lanes) || IsFogDifference(tokens, instructions, first_body, k, fog, lanes, fog_color);
         }
         if (!fog_blend)
            continue;
         // The color under the fog, read for the lanes in order
         const Operand& color = operands[3];
         uint32_t color_token = tokens[color.begin];
         if (color.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32 || color.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64 || DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(color_token) != D3D10_SB_OPERAND_4_COMPONENT || DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(color_token) != D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE)
            continue;
         color_token = (color_token & ~D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MASK) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(SourceComponent(color, lanes[0]), SourceComponent(color, lanes[1]), SourceComponent(color, lanes[2]), SourceComponent(color, lanes[0]));

         patch = &before[k];
         begin_instruction(D3D10_SB_OPCODE_DP3);
         PushDestination(*patch, scalars, mask_x);
         patch->push_back(color_token);
         patch->insert(patch->end(), tokens.begin() + color.begin + 1, tokens.begin() + color.end);
         PushImmediate(*patch, luminance_r, luminance_g, luminance_b, 0.f);
         end_instruction();

         patch = &after[k];
         begin_instruction(D3D10_SB_OPCODE_DP3);
         PushDestination(*patch, scalars, mask_y);
         PushSource(*patch, D3D10_SB_OPERAND_TYPE_TEMP, destination.index[0], lanes[0], lanes[1], lanes[2], lanes[0]);
         PushImmediate(*patch, luminance_r, luminance_g, luminance_b, 0.f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MAX);
         PushDestination(*patch, scalars, mask_y);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, y);
         PushImmediate(*patch, 0.000001f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_DIV);
         PushDestination(*patch, scalars, mask_x);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, y);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_ADD);
         PushDestination(*patch, scalars, mask_x);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         PushImmediate(*patch, -1.f);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MUL);
         PushDestination(*patch, scalars, mask_y);
         PushConstant(*patch, settings.settings_slot, correction_row, correction_component);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, z);
         end_instruction();

         begin_instruction(D3D10_SB_OPCODE_MAD);
         PushDestination(*patch, scalars, mask_x);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, y);
         PushImmediate(*patch, 1.f);
         end_instruction();

         // Keeps the saturate of the blend, if any
         begin_instruction(D3D10_SB_OPCODE_MUL);
         (*patch)[opcode_position] |= tokens[instructions[k].begin] & D3D10_SB_INSTRUCTION_SATURATE_MASK;
         patch->insert(patch->end(), tokens.begin() + destination.begin, tokens.begin() + destination.end);
         PushSource(*patch, D3D10_SB_OPERAND_TYPE_TEMP, destination.index[0], x, y, z, w);
         PushSourceReplicated(*patch, D3D10_SB_OPERAND_TYPE_TEMP, scalars, x);
         end_instruction();

         blended = true;
      }
      if (!blended)
         return std::nullopt;

      const std::vector<uint32_t> declaration = SettingsDeclaration(settings.settings_slot, settings.settings_size);
      std::vector<uint32_t> patched;
      patched.reserve(tokens.size() + declaration.size() + 256);
      for (size_t k = 0; k < instructions.size(); k++)
      {
         if (instructions[k].begin == *declaration_position)
            patched.insert(patched.end(), declaration.begin(), declaration.end());
         patched.insert(patched.end(), before[k].begin(), before[k].end());
         patched.insert(patched.end(), tokens.begin() + instructions[k].begin, tokens.begin() + instructions[k].begin + instructions[k].length);
         if (k == dcl_temps)
            patched.back() = temp_count + 1;
         patched.insert(patched.end(), after[k].begin(), after[k].end());
      }
      return patched;
   }
} // namespace BioShockShaderPatches
