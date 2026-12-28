#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../../Core/includes/shader_patching.h"

// Parses SHEX/SHDR instruction streams for "light_cap_patch.h".
namespace DXBC
{
   struct Instruction
   {
      size_t begin;
      size_t length;
      D3D10_SB_OPCODE_TYPE opcode;
   };

   // Splits the SHEX/SHDR tokens after the version and length into instructions (length from the opcode token, or the second token
   // for custom data). False if the lengths don't add up.
   inline bool SplitInstructions(const std::vector<uint32_t>& tokens, std::vector<Instruction>* instructions)
   {
      if (tokens.size() < 2 || tokens[1] != tokens.size())
         return false;
      size_t i = 2;
      while (i < tokens.size())
      {
         const D3D10_SB_OPCODE_TYPE opcode = DECODE_D3D10_SB_OPCODE_TYPE(tokens[i]);
         const size_t length = (opcode == D3D10_SB_OPCODE_CUSTOMDATA ? (i + 1 < tokens.size() ? tokens[i + 1] : 0) : DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(tokens[i]));
         if (length == 0 || i + length > tokens.size())
            return false;
         instructions->push_back({.begin = i, .length = length, .opcode = opcode});
         i += length;
      }
      return true;
   }

   // WalkOperand's "first_index_position" when the first index has no immediate part (or the operand no index)
   constexpr size_t NO_INDEX = SIZE_MAX;

   // Calls "visit(operand_token_position, first_index_position)" on the operand at "i" and on its relative index operands (which
   // follow it). Returns the position after the operand, or 0 for unhandled encodings (64 bit immediates and indices).
   template <typename Visit>
   size_t WalkOperand(const std::vector<uint32_t>& tokens, size_t i, size_t end, Visit&& visit)
   {
      if (i >= end)
         return 0;
      const size_t token_position = i;
      const uint32_t token = tokens[i++];
      // Extended operand tokens (modifiers, min precision) chain via their top bit
      for (uint32_t extended = token; DECODE_IS_D3D10_SB_OPERAND_EXTENDED(extended); extended = tokens[i++])
      {
         if (i >= end)
            return 0;
      }
      const D3D10_SB_OPERAND_TYPE type = DECODE_D3D10_SB_OPERAND_TYPE(token);
      if (type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64)
         return 0;
      if (type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32)
      {
         i += (DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token) == D3D10_SB_OPERAND_4_COMPONENT ? 4 : 1);
         return (i <= end ? i : 0);
      }
      size_t first_index_position = NO_INDEX;
      const uint32_t dimensions = DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(token);
      for (uint32_t dimension = 0; dimension < dimensions; dimension++)
      {
         const D3D10_SB_OPERAND_INDEX_REPRESENTATION representation = DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(dimension, token);
         if (representation == D3D10_SB_OPERAND_INDEX_IMMEDIATE32 || representation == D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE)
         {
            if (dimension == 0)
            {
               first_index_position = i;
            }
            i++;
         }
         if (representation == D3D10_SB_OPERAND_INDEX_RELATIVE || representation == D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE)
         {
            i = WalkOperand(tokens, i, end, visit);
            if (i == 0)
               return 0;
         }
         else if (representation != D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
         {
            return 0;
         }
         if (i > end)
            return 0;
      }
      if (!visit(token_position, first_index_position))
         return 0;
      return i;
   }
} // namespace DXBC
