#pragma once
#if !OFFLINE_PATCHER
#include "..\..\..\Core\includes\shader_patching.h"
#else
#include "..\..\..\External/WDK/includes/d3d11TokenizedProgramFormat.hpp"
#endif

struct RDEFHeader
{
   char chunk_name[4]; // 'RDEF'
   uint32_t chunk_size;
   uint32_t constant_buffer_count;
   uint32_t constant_buffer_offset;
   uint32_t resource_binding_count;
   uint32_t resource_binding_offset;
   uint8_t version_minor;
   uint8_t version_major;
   uint16_t program_type;
   uint32_t flags;
   uint32_t creator_string_offset;
};

struct ConstantBufferDesc
{
   uint32_t name_offset;
   uint32_t variable_count;
   uint32_t variable_desc_offset;
   uint32_t size;
   uint32_t flags;
   uint32_t cbuffer_type;
};

struct ResourceBindingDesc
{
   uint32_t name_offset;
   uint32_t input_type;
   uint32_t resource_return_type;
   uint32_t view_dimension;
   uint32_t sample_count;
   uint32_t bind_point;
   uint32_t bind_count;
   uint32_t flags;
};

struct VariableDesc
{
   uint32_t name_offset;
   uint32_t data_offset;
   uint32_t size;
   uint32_t flags;
   uint32_t type_offset;
   uint32_t default_value_offset;
   uint32_t start_texture;
   uint32_t texture_size;
   uint32_t start_sampler;
   uint32_t sampler_size;
};

struct VariableTypeDesc
{
   uint16_t variable_class;
   uint16_t variable_type;
   uint16_t row_count;
   uint16_t column_count;
   uint16_t element_count;
   uint16_t member_count;
   uint32_t member_offset;
   uint8_t reserved[16];
   uint32_t name_offset;
};

struct DXBCSignatureEntry
{
   uint32_t name_offset;
   uint32_t semantic_index;
   uint32_t value_type;
   uint32_t component_type;
   uint32_t reg;
   uint8_t component_mask;
   uint8_t read_write_mask;
};

struct SHEXHeader
{
   char chunk_name[4]; // 'SHEX'
   uint32_t chunk_size;
   uint8_t version;
   uint16_t type;
   uint32_t dword_count;
};

struct OutputWriteEntry
{
   uint32_t index = 255;
   uint32_t index_offset;
   uint32_t instruction_length;
   uint32_t instruction_offset;
};

#if !OFFLINE_PATCHER
static bool IsDecalShader(uint64_t shader_hash)
{
   static constexpr uint32_t hashes[] = {
      0x994DBC11, 0xC0F70AF2, 0x81934371, 0x5C2C0115, 0xEA57B63F, 0xE7495A11, 0x86D8C5DA, // Generic
      0xA908ACE3, // Single-target primitive in the decal batch
      0x86E8FC1E, 0x05499FB0, // Water decals
      0x445E52E2, 0xF1924C83, 0xC376D548, // Impact decals
   };
   return std::ranges::contains(hashes, shader_hash);
}

// FP16 albedo keeps values above 1, but negative RGB and out-of-range blend weights break decals.
static std::unique_ptr<std::byte[]> PatchDecalOutputs(const std::byte* code, size_t& size, uint64_t shader_hash)
{
   if (!IsDecalShader(shader_hash))
      return nullptr;

   // TODO: Check RT3's blend state and lighting consumers. These decals write black with either zero or albedo alpha.
   constexpr bool clamp_decal_rt3 = true;
   const auto* words = reinterpret_cast<const uint32_t*>(code);
   const size_t count = size / sizeof(uint32_t);
   constexpr uint32_t ret = ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_RET) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1);
   if (!code || !count || size % sizeof(uint32_t) || words[count - 1] != ret)
      return nullptr;

   // Redirect output writes to temps. Reading o# back can crash WARP, and modifying the source would also
   // change other targets (e.g. C376D548 reuses the raw albedo alpha for RT2).
   std::vector<uint32_t> patched(words, words + count - 1);
   uint32_t* temp_count = nullptr;
   uint32_t masks[2] = {};
   for (size_t i = 0; i < patched.size();)
   {
      auto* inst = patched.data() + i;
      const auto op = DECODE_D3D10_SB_OPCODE_TYPE(inst[0]);
      const size_t len = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(inst[0]);
      if (!len || len > patched.size() - i)
         return nullptr;
      if (op == D3D10_SB_OPCODE_DCL_TEMPS && len == 2)
         temp_count = &inst[1];
      else if ((op == D3D10_SB_OPCODE_MOV || op == D3D10_SB_OPCODE_MUL || op == D3D10_SB_OPCODE_MAD) && len >= 3
         && DECODE_D3D10_SB_OPERAND_TYPE(inst[1]) == D3D10_SB_OPERAND_TYPE_OUTPUT && (inst[2] == 0 || (clamp_decal_rt3 && inst[2] == 3)))
      {
         if (!temp_count)
            return nullptr;
         const uint32_t slot = inst[2] == 3 ? 1 : 0;
         masks[slot] |= DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(inst[1]);
         inst[1] &= ~D3D10_SB_OPERAND_TYPE_MASK; // OUTPUT -> TEMP, preserving the write mask
         inst[2] = *temp_count + slot;
      }
      i += len;
   }
   if (!temp_count || masks[0] != D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL || (masks[1] && masks[1] != D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL))
      return nullptr;

   const uint32_t temp = *temp_count;
   *temp_count += masks[1] ? 2 : 1;
   const auto clamp_output = [&](uint32_t rt, uint32_t src)
   {
      patched.insert(patched.end(), {0x07000034, 0x00102072, rt, 0x00100246, src, 0x00004001, 0}); // max o#.xyz, r#.xyzx, l(0)
      const auto alpha = ShaderPatching::GetMovInstruction(D3D10_SB_OPERAND_TYPE_OUTPUT, rt, D3D10_SB_OPERAND_TYPE_TEMP, src, true);
      patched.insert(patched.end(), alpha.begin(), alpha.end());
   };
   clamp_output(0, temp);
   if (masks[1])
      clamp_output(3, temp + 1);
   patched.push_back(ret);

   size = patched.size() * sizeof(uint32_t);
   auto result = std::make_unique<std::byte[]>(size);
   std::memcpy(result.get(), patched.data(), size);
   return result;
}

// ColorWrap and ColorClamp also sample material textures in the same draw. D3D11 adds
// the sampler bias even to SampleLevel, so compensate only the reflection LODs.
// The correction is the opposite of the bias Luma added to the samplers (all the ones these use are anisotropic, so they all get it),
// read from Luma's settings cbuffer, which the draw callback binds for the patched shaders.
static std::unique_ptr<std::byte[]> PatchReflectionMipBias(const std::byte* code, size_t& size, const std::byte* shader_object, size_t shader_object_size)
{
   constexpr uint32_t correction_offset = offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, TextureMipLODBiasCorrection);
   constexpr uint32_t correction_row = correction_offset / sizeof(float4);
   constexpr uint32_t correction_component = (correction_offset % sizeof(float4)) / sizeof(float);
   const uint32_t settings_slot = luma_settings_cbuffer_index;
   if (settings_slot >= D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT)
      return nullptr;

   if (!code || !shader_object || !Shader::d3d_reflect)
      return nullptr;

   static constexpr const char* reflection_textures[] = {
      "Viewport__DynamicCubeMapReflectionTextureArray",
      "Viewport__SkyParaboloidTexture",
      "SSR__SSRTexture__TexObj__",
      "ReflectionFiltering__CubeTexture"
   };
   const std::string_view container(reinterpret_cast<const char*>(shader_object), shader_object_size);
   ComPtr<ID3D11ShaderReflection> reflection;
   bool slots[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT] = {};
   bool found = false;
   for (const char* name : reflection_textures)
   {
      if (container.find(name) == std::string_view::npos)
         continue;
      if (!reflection && FAILED(Shader::d3d_reflect(shader_object, shader_object_size, IID_ID3D11ShaderReflection, reinterpret_cast<void**>(reflection.put()))))
         return nullptr;

      D3D11_SHADER_INPUT_BIND_DESC binding = {};
      if (SUCCEEDED(reflection->GetResourceBindingDescByName(name, &binding)) && binding.Type == D3D_SIT_TEXTURE && binding.BindPoint < std::size(slots))
      {
         slots[binding.BindPoint] = true;
         found = true;
      }
   }
   if (!found)
      return nullptr;

   const auto* words = reinterpret_cast<const uint32_t*>(code);
   const size_t count = size / sizeof(uint32_t);
   std::vector<uint32_t> patched;
   patched.reserve(count + 32);
   uint32_t temp = UINT32_MAX;
   bool changed = false;
   for (size_t i = 0; i < count;)
   {
      const auto* inst = words + i;
      const auto op = DECODE_D3D10_SB_OPCODE_TYPE(inst[0]);
      const size_t len = op == D3D10_SB_OPCODE_CUSTOMDATA && i + 1 < count ? inst[1] : DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(inst[0]);
      if (!len || len > count - i)
         return nullptr;

      if (op == D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER && len >= 3 && inst[2] == settings_slot)
         return nullptr;

      if (op == D3D10_SB_OPCODE_DCL_TEMPS && len == 2)
      {
         temp = inst[1];
         patched.insert(patched.end(), {0x04000059, 0x00208e46, settings_slot, correction_row + 1}); // dcl_constantbuffer
         patched.insert(patched.end(), {inst[0], temp + 1});
      }
      // WD2 SM5 sample_l ends in t#, s#, and a scalar temp or literal LOD.
      else if (op == D3D10_SB_OPCODE_SAMPLE_L && len == 13 && (inst[7] & 0xfffff000) == 0x00107000 && inst[9] == 0x00106000
         && inst[8] < std::size(slots) && slots[inst[8]] && ((inst[11] & ~0x30u) == 0x0010000a || inst[11] == 0x00004001))
      {
         if (temp == UINT32_MAX || inst[10] >= D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT)
            return nullptr;
         // add rTemp.x, lod, cb#[row].component
         const uint32_t component = 0x0020800a | (correction_component << 4);
         patched.insert(patched.end(), {0x08000000, 0x00100012, temp, inst[11], inst[12], component, settings_slot, correction_row});
         patched.insert(patched.end(), inst, inst + 11);
         patched.insert(patched.end(), {0x0010000a, temp});
         changed = true;
      }
      else
         patched.insert(patched.end(), inst, inst + len);

      i += len;
   }
   if (!changed)
      return nullptr;

   size = patched.size() * sizeof(uint32_t);
   auto result = std::make_unique<std::byte[]>(size);
   std::memcpy(result.get(), patched.data(), size);
   return result;
}
#endif

bool PatchVertexShader(std::vector<std::byte>& shader_code)
{
   DXBCHeader* dxbc_header = (DXBCHeader*)&shader_code[0];
   int32_t viewport_cb_index = -1;
   
   bool modified = false;

   for (uint32_t i = 0; i < dxbc_header->chunk_count; ++i)
   {
      if (strncmp((const char*)&shader_code[dxbc_header->chunk_offsets[i]], "RDEF", 4) == 0)
      {
         uint32_t rdef_offset = dxbc_header->chunk_offsets[i];
         const std::byte* rdef = &shader_code[dxbc_header->chunk_offsets[i]];
         RDEFHeader* rdef_header = (RDEFHeader*)rdef;
         uint32_t rdef_header_offset = rdef_offset + 8;
         uint32_t inserted_bytes = 0;
         ConstantBufferDesc* constant_buffers = (ConstantBufferDesc*)&shader_code[rdef_header_offset + rdef_header->constant_buffer_offset];
         ResourceBindingDesc* resource_bindings = (ResourceBindingDesc*)&shader_code[rdef_header_offset + rdef_header->resource_binding_offset];
               
         for (uint32_t j = 0; j < rdef_header->constant_buffer_count; ++j)
         {
            const char* name = (char*)&shader_code[rdef_header_offset + constant_buffers[j].name_offset];
            if (strcmp(name, "Viewport") == 0)
            {
               viewport_cb_index = j;
               break;
            }
         }
               
         if (viewport_cb_index == -1)
         {
            return false;
         }
      }
      else if (strncmp((const char*)&shader_code[dxbc_header->chunk_offsets[i]], "SHEX", 4) == 0)
      {
         std::byte* shex = &shader_code[dxbc_header->chunk_offsets[i]];
         SHEXHeader* shex_header = (SHEXHeader*)shex;
         
         uint32_t pos = 16;
         int32_t dcl_cb_insert_pos = -1;
         int32_t minus_cam_insert_pos = -1;
         uint32_t world_pos_reg_slot = 0;
         size_t insert_size = 0;
         
         D3D10_SB_OPCODE_TYPE prev_opcode_type = D3D10_SB_NUM_OPCODES;
         for (;;)
         {
            D3D10_SB_OPCODE_TYPE opcode_type = DECODE_D3D10_SB_OPCODE_TYPE(*(uint32_t*)(shex + pos));
            uint32_t len;
            if (opcode_type != D3D10_SB_OPCODE_CUSTOMDATA)
            {
               len = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(*(uint32_t*)(shex + pos));
            }
            else
            {
               len = *(uint32_t*)(shex + pos + 4);
            }
            
            if (opcode_type == D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER)
            {
               if (*(uint32_t*)(shex + pos + 8) == viewport_cb_index)
               {
                  dcl_cb_insert_pos = pos + len * 4;
               }
            }
            else if (opcode_type == D3D10_SB_OPCODE_DP4 && len == 8)
            {
               
               D3D10_SB_OPERAND_TYPE first_type = DECODE_D3D10_SB_OPERAND_TYPE(*(uint32_t*)(shex + pos + 4));
               D3D10_SB_OPERAND_NUM_COMPONENTS first_components = DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(*(uint32_t*)(shex + pos + 4));
               if ((first_type == D3D10_SB_OPERAND_TYPE_TEMP || first_type == D3D10_SB_OPERAND_TYPE_OUTPUT) && first_components == D3D10_SB_OPERAND_4_COMPONENT)
               {
                  
                  D3D10_SB_OPERAND_TYPE second_type = DECODE_D3D10_SB_OPERAND_TYPE(*(uint32_t*)(shex + pos + 12));
                  D3D10_SB_OPERAND_NUM_COMPONENTS second_components = DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(*(uint32_t*)(shex + pos + 12));
                  if (second_type == D3D10_SB_OPERAND_TYPE_TEMP && second_components == D3D10_SB_OPERAND_4_COMPONENT)
                  {
                     
                     D3D10_SB_OPERAND_TYPE third_type = DECODE_D3D10_SB_OPERAND_TYPE(*(uint32_t*)(shex + pos + 20));
                     D3D10_SB_OPERAND_NUM_COMPONENTS third_components = DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(*(uint32_t*)(shex + pos + 20));
                     if (third_type == D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER && third_components == D3D10_SB_OPERAND_4_COMPONENT)
                     {
                        
                        if (*(uint32_t*)(shex + pos + 24) == viewport_cb_index)
                        {
                           
                           if (*(uint32_t*)(shex + pos + 28) == 20)
                           {
                              minus_cam_insert_pos = pos;
                              world_pos_reg_slot = *(uint32_t*)(shex + pos + 16);
                              *(uint32_t*)(shex + pos + 24) = 11;
                              *(uint32_t*)(shex + pos + 28) = 7;
                           }
                           else if (*(uint32_t*)(shex + pos + 28) == 21)
                           {
                              *(uint32_t*)(shex + pos + 24) = 11;
                              *(uint32_t*)(shex + pos + 28) = 8;
                           }
                           else if (*(uint32_t*)(shex + pos + 28) == 23)
                           {
                              *(uint32_t*)(shex + pos + 24) = 11;
                              *(uint32_t*)(shex + pos + 28) = 10;
                           }
                        }
                     }
                  }
               }
            }
            
            if (pos + len * 4 >= shex_header->chunk_size + 8)
            {
               break;
            }
            
            prev_opcode_type = opcode_type;
            pos += len * 4;
         }
         
         if (dcl_cb_insert_pos == -1)
            return false;
         
         if (minus_cam_insert_pos == -1)
            return false;
         
         
         {
            std::vector<uint32_t> shader_patch = {
               0x04000059, 0x00208E46, 11, 0x0000000C
            };
            
            shader_code.insert(shader_code.begin() + dxbc_header->chunk_offsets[i] + dcl_cb_insert_pos, (std::byte*)&shader_patch[0], (std::byte*)(&shader_patch[0] + shader_patch.size()));
            insert_size += shader_patch.size() * sizeof(uint32_t);
            
            shex = &shader_code[dxbc_header->chunk_offsets[i]];
            shex_header = (SHEXHeader*)shex;
            shex_header->chunk_size += shader_patch.size() * sizeof(uint32_t);
            shex_header->dword_count += shader_patch.size();
            dxbc_header = (DXBCHeader*)&shader_code[0];
            for (uint32_t j = i + 1; j < dxbc_header->chunk_count; ++j)
            {
               dxbc_header->chunk_offsets[j] += shader_patch.size() * sizeof(uint32_t);
            }
         }
         
         {
            std::vector<uint32_t> shader_patch = {
               0x09000000,
               0x00100072, world_pos_reg_slot,
               0x00100246, world_pos_reg_slot,
               0x80208246, 0x00000041, 0x0000000B, 0x0000000B,
            };
            
            shader_code.insert(shader_code.begin() + dxbc_header->chunk_offsets[i] + minus_cam_insert_pos + insert_size, (std::byte*)&shader_patch[0], (std::byte*)(&shader_patch[0] + shader_patch.size()));
            insert_size += shader_patch.size() * sizeof(uint32_t);
            
            shex = &shader_code[dxbc_header->chunk_offsets[i]];
            shex_header = (SHEXHeader*)shex;
            shex_header->chunk_size += shader_patch.size() * sizeof(uint32_t);
            shex_header->dword_count += shader_patch.size();
            dxbc_header = (DXBCHeader*)&shader_code[0];
            for (uint32_t j = i + 1; j < dxbc_header->chunk_count; ++j)
            {
               dxbc_header->chunk_offsets[j] += shader_patch.size() * sizeof(uint32_t);
            }
         }
         
         modified = true;
      }
   }
   
   dxbc_header->file_size = shader_code.size();
   Hash::MD5::Digest md5_digest = CalcDXBCHash(shader_code.data(), shader_code.size());
   std::memcpy(&dxbc_header->hash, &md5_digest.data, DXBCHeader::hash_size);
   
   return modified;
}

void PatchPixelShader(std::vector<std::byte>& shader_code)
{
}

void PatchComputeShader(std::vector<std::byte>& shader_code)
{
}

uint16_t GetShaderProgramType(std::vector<std::byte>& shader_code)
{
   DXBCHeader* dxbc_header = (DXBCHeader*)&shader_code[0];

   for (uint32_t i = 0; i < dxbc_header->chunk_count; ++i)
   {
      if (strncmp((const char*)&shader_code[dxbc_header->chunk_offsets[i]], "SHEX", 4) == 0)
      {
         std::byte* shex = &shader_code[dxbc_header->chunk_offsets[i]];
         uint16_t type = *(uint16_t*)(shex + 10);
         return type;
      }
   }
   return 0xFFF0;
}