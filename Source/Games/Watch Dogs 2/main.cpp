#define GAME_WATCH_DOGS_2 1

// Hooking a debugger is forbidden
#define DISABLE_AUTO_DEBUGGER 1
#define DEBUG_LOG 0
#define HDR_ENABLED 1
#define DISABLE_FOCUS_LOSS_SUPPRESSION 1
#define CHECK_GRAPHICS_API_COMPATIBILITY 1
#define AVOID_INPUT_LOSS 1
#define DISABLE_SWAPCHAIN_FLIP_MODEL 1

#define LUMA_PATCH_BYTECODE_SYNC 1

#include "..\..\Core\core.hpp"
#include "includes\shader_patches.h"
#include "includes\hooks.hpp"
#include <map>
#include <safetyhook.hpp>
#include "includes\hooks.cpp"
#include "includes\stretchy_buffer.hpp"

// Each stage can retain sampler bindings across draws and partial updates. Only undo
// bias actually introduced by Luma, preserving the game's own bias and filter choices.
struct ReflectionSamplers
{
   using Corrections = std::array<float, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT>;
   std::mutex mutex;
   std::map<Corrections, ComPtr<ID3D11Buffer>> buffers;

   void Bind(ID3D11Device* device, ID3D11DeviceContext* context, const DeviceData& device_data, uint32_t slots, bool compute)
   {
      Corrections corrections = {};
      for (uint32_t slot = 0; slots; ++slot, slots >>= 1)
      {
         if (!(slots & 1))
            continue;

         ComPtr<ID3D11SamplerState> bound;
         if (compute)
            context->CSGetSamplers(slot, 1, bound.put());
         else
            context->PSGetSamplers(slot, 1, bound.put());
         if (!bound)
            continue;

         // A negative bias alone doesn't identify a replacement. Match the actual state, including
         // samplers left bound across a change in the SR setting.
         std::shared_lock lock(s_mutex_samplers);
         for (const auto& [original, replacements] : device_data.custom_sampler_by_original_sampler)
         {
            const auto match = std::find_if(replacements.begin(), replacements.end(), [&](const auto& entry) { return entry.second.get() == bound.get(); });
            if (match == replacements.end())
               continue;

            D3D11_SAMPLER_DESC source, replacement;
            reinterpret_cast<ID3D11SamplerState*>(original)->GetDesc(&source);
            bound->GetDesc(&replacement);
            corrections[slot] = max(source.MipLODBias - replacement.MipLODBias, 0.f);
            break;
         }
      }

      // Immutable buffers can be bound on several deferred contexts without sharing mapped data.
      ID3D11Buffer* cb = nullptr;
      {
         std::lock_guard lock(mutex);
         auto& buffer = buffers[corrections];
         if (!buffer)
         {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = sizeof(corrections);
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            D3D11_SUBRESOURCE_DATA data = { corrections.data() };
            if (FAILED(device->CreateBuffer(&desc, &data, buffer.put())))
               return;
         }
         cb = buffer.get();
      }
      if (compute)
         context->CSSetConstantBuffers(reflection_bias_slot, 1, &cb);
      else
         context->PSSetConstantBuffers(reflection_bias_slot, 1, &cb);
   }
};

struct PreviousSkinCache
{
   uint offset;
   uint stride;
};

struct SkinCacheEntry
{
   uint32_t offset;
   uint32_t stride;
};

struct CachedRenderTargetResource
{
   ComPtr<ID3D11Texture2D> texture;
   ComPtr<ID3D11RenderTargetView> rtv;
   ComPtr<ID3D11ShaderResourceView> srv;
   D3D11_TEXTURE2D_DESC desc{};
};

struct __declspec(uuid("0209D65C-08B8-4E0F-ACAE-99B44ACC0B98")) WD2CmdListCache
{
   std::unordered_set<uint64_t> known_viewport_cbuffers;
   std::unordered_set<uint64_t> known_non_viewport_cbuffers;
};

#if DEVELOPMENT
struct WD2DebugInfo
{
   int2 render_resolution;
   float2 jitters;
   AAOptions aa_quality;
   bool source_color;
   bool depth_texture;
   bool motion_vector;
   bool split_cmd_list;
   bool execute_cmd_list;
   bool deferred_context;
   bool dlss_drawn;
   bool zero_time_delta;
   bool deferred_fx_antialiasing_on;
   bool net_hacking_on;
   bool deferred_fx_antialiasing_hook;
   bool net_hacking_hook;
   bool get_shared_texture;
   bool reset;
   
   void Reset()
   {
      render_resolution.x = 0;
      render_resolution.y = 0;
      jitters.x = jitters.y = 0;
      aa_quality = OPTION_NO_AA;
      source_color = false;
      depth_texture = false;
      motion_vector = false;
      split_cmd_list = false;
      execute_cmd_list = false;
      deferred_context = false;
      dlss_drawn = false;
      zero_time_delta = false;
      deferred_fx_antialiasing_on = false;
      net_hacking_on = false;
      deferred_fx_antialiasing_hook = false;
      net_hacking_hook = false;
      get_shared_texture = false;
      reset = true;
   }
};

WD2DebugInfo wd2_debug_info;

#endif

namespace
{
   union word_t
   {
      float f;
      int32_t i;
      uint32_t u;
      std::byte b[4];
   };
   
   float2 jit[2] = {
      {0, 0}, {0, 0}
   };

   void JitterUpdate(bool sr_active)
   {
      if (sr_active)
      {
         auto index = cb_luma_global_settings.FrameIndex % 8;
         jit[0].x = SR::HaltonSequence(index + 1, 2);
         jit[0].y = SR::HaltonSequence(index + 1, 3);
         jit[1].x = jit[0].x;
         jit[1].y = jit[0].y;
      }
      else
      {
         jit[0].x = 0.25f;
         jit[0].y = -0.25f;
         jit[1].x = -0.25f;
         jit[1].y = 0.25f;
      }
      std::memcpy((void*)JitterTableOffset, &jit, sizeof(jit));
   }
   
   ShaderHashesList shader_hashes_SMAA_Reprojection;
   ShaderHashesList shader_hashes_SMAA_EdgeDectction;
   ShaderHashesList shader_hashes_TemporalResolve;
   ShaderHashesList shader_hashes_TemporalAA;
   ShaderHashesList shader_hashes_WaterGridVectorMap;
   //ShaderHashesList shader_hashes_Materials;
   ShaderHashesList shader_hashes_ClothPreTransformed;
   ShaderHashesList shader_hashes_PostFXMask;
   ShaderHashesList shader_hashes_TemporalFiltering;
   ShaderHashesList shader_hashes_SkyMoon;
#if HDR_ENABLED
   ShaderHashesList shader_hashes_ColorGradingLUT;
#endif
}

struct GameDeviceDataWatchDogs2 final : public GameDeviceData
{
   ReflectionSamplers reflection_samplers;

   // resources used to identify the deferred context used for scene drawing
   std::atomic<ID3D11CommandList*> remainder_command_list;
   std::atomic<ID3D11DeviceContext*> draw_device_context = nullptr;

   // textures we got from the game
   //ComPtr<ID3D11Texture2D> source_color;
   //ComPtr<ID3D11ShaderResourceView> source_color_srv;
   ComPtr<ID3D11RenderTargetView> source_color_rtv;
   
   //ComPtr<ID3D11Texture2D> motion_vectors;
   //ComPtr<ID3D11ShaderResourceView> motion_vectors_srv;
   ComPtr<ID3D11RenderTargetView> motion_vectors_rtv;
   
   CachedRenderTargetResource cached_source_color;
   CachedRenderTargetResource cached_motion_vectors;
   
   ComPtr<ID3D11Buffer> viewport_cbv;
   
   ComPtr<ID3D11Texture2D> resolve_texture;
   ComPtr<ID3D11UnorderedAccessView> resolve_texture_uav;
   
   ComPtr<ID3D11Texture2D> decoded_motion_vectors;
   ComPtr<ID3D11ShaderResourceView> decoded_motion_vectors_srv;
   ComPtr<ID3D11UnorderedAccessView> decoded_motion_vectors_uav;
   
   ComPtr<ID3D11Texture2D> unjittered_depth;
   ComPtr<ID3D11ShaderResourceView> unjittered_depth_srv;
   ComPtr<ID3D11UnorderedAccessView> unjittered_depth_uav;
   
   ComPtr<ID3D11Texture2D> unjittered_postfx_mask;
   ComPtr<ID3D11ShaderResourceView> unjittered_postfx_mask_srv;
   ComPtr<ID3D11UnorderedAccessView> unjittered_postfx_mask_uav;
   
   ComPtr<ID3D11RenderTargetView> postfx_mask_rtv;
   
   ComPtr<ID3D11SamplerState> depth_sampler;
   ComPtr<ID3D11DepthStencilState> depth_stencil_state;

   // the command list we split to interject dlss
   ComPtr<ID3D11CommandList> partial_command_list;

   bool has_previous_frame_history = false;
   bool has_drawn_upscaling = false;
   
   ComPtr<ID3D11Buffer> cbuffer_skin_cache;
   std::unique_ptr<StretchyBuffer> prev_skin_buffer;
   std::unique_ptr<StretchyBuffer> skin_buffer;
   std::unordered_map<ID3D11Buffer*, SkinCacheEntry> prev_skin_lookup;
   std::unordered_map<ID3D11Buffer*, SkinCacheEntry> skin_lookup;
   
   void CleanMVResources()
   {
      decoded_motion_vectors.reset();
      decoded_motion_vectors_srv.reset();
      decoded_motion_vectors_uav.reset();
      
      unjittered_depth.reset();
      unjittered_depth_srv.reset();
      unjittered_depth_uav.reset();
      
      unjittered_postfx_mask.reset();
      unjittered_postfx_mask_srv.reset();
      unjittered_postfx_mask_uav.reset();
   }
};

class WatchDogs2 final : public Game
{
   std::shared_mutex reflection_slots_mutex;
   std::unordered_map<uint32_t, uint32_t> reflection_slots;

   std::unique_ptr<std::byte[]> PatchReflections(uint32_t hash, const std::byte* code, size_t& size, const std::byte* shader_object, size_t shader_object_size)
   {
      uint32_t slots = 0;
      auto patched = PatchReflectionMipBias(code, size, shader_object, shader_object_size, slots);
      if (patched)
      {
         const std::unique_lock lock(reflection_slots_mutex);
         reflection_slots[hash] = slots;
      }
      return patched;
   }

   uint32_t GetReflectionSlots(uint32_t hash)
   {
      const std::shared_lock lock(reflection_slots_mutex);
      const auto it = reflection_slots.find(hash);
      return it != reflection_slots.end() ? it->second : 0;
   }

   static GameDeviceDataWatchDogs2& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<GameDeviceDataWatchDogs2*>(device_data.game);
   }

   static const GameDeviceDataWatchDogs2& GetGameDeviceData(const DeviceData& device_data)
   {
      return *static_cast<const GameDeviceDataWatchDogs2*>(device_data.game);
   }

public:
   void OnInit(bool async) override
   {
      // ReShade inits the addon once per device the game creates, without unloading this dll, and nothing here needs to run twice:
      // the game's shader defines would be added again every time (the hooks and the maps below were already safe)
      static bool initialized = false;
      if (std::exchange(initialized, true))
         return;

      HMODULE engine_module = nullptr;
      while (!engine_module)
      {
         engine_module = GetModuleHandleA("Disrupt_64.dll");
         Sleep(100);
      }
      auto base_addr = (uintptr_t)engine_module;
      auto dos_header = reinterpret_cast<PIMAGE_DOS_HEADER>(engine_module);
      auto nt_headers = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<std::byte*>(engine_module) + dos_header->e_lfanew);
      std::size_t section_size = nt_headers->OptionalHeader.SizeOfImage;
      
      JitterTableOffset = base_addr + 0x3E3B5C8;

      auto WILDCARD = System::BytePattern(System::BytePattern::WildcardType::Wildcard);

      std::vector<System::BytePattern> pattern = {
         0x48, 0x89, 0x05,
         WILDCARD, WILDCARD, WILDCARD, WILDCARD,
         0x48, 0x8B, 0x87
      };

      auto results = System::ScanMemoryForPattern(
         reinterpret_cast<std::byte*>(engine_module),
         section_size,
         pattern
         );

      if (!results.empty())
      {
         AAOptionBase = ResolveRipRelative<uintptr_t>(results[0], 3, 7);
      }
      
      pattern = {
         0x48, 0x89, 0x5C, 0x24, WILDCARD,
         0x48, 0x89, 0x74, 0x24, WILDCARD,
         0x89, 0x54, 0x24, WILDCARD,
         0x57,
         0x48, 0x83, 0xEC, WILDCARD,
         0x48, 0x89, 0xCE,
         0x48, 0x81, 0xC1, WILDCARD, WILDCARD, WILDCARD, WILDCARD,
         0xE8,
      };

      results = System::ScanMemoryForPattern(
         reinterpret_cast<std::byte*>(engine_module),
         section_size,
         pattern
         );

      if (!results.empty())
      {
         GetExistingSharedTexture = reinterpret_cast<fnGetExistingSharedTexture>(results[0]);
         reshade::log::message(reshade::log::level::info, "Found GetExistingSharedTexture()");
      }

      pattern = {
         0x49, 0x89, 0xE3, 0x55, 0x56, 0x57, 0x41, 0x56, 0x48, 0x8D, 0x6C, 0x24
      };

      results = System::ScanMemoryForPattern(
         reinterpret_cast<std::byte*>(engine_module),
         section_size,
         pattern
         );
#if DEBUG_LOG
      for (auto addr : results)
      {
         std::stringstream s;
         s << "Candidate: 0x" << std::hex << (uintptr_t)addr;
         reshade::log::message(reshade::log::level::info, s.str().c_str());
      }
#endif
      if (!results.empty() && !g_deferred_fx_antialias_renderer_hook)
      {
         void* fn = reinterpret_cast<void*>(results[0]);

         g_deferred_fx_antialias_renderer_hook = safetyhook::create_inline(
            fn,
            Hooked_CDeferredFxAntialiasRendererPrepare
            );

         if (g_deferred_fx_antialias_renderer_hook)
         {
            reshade::log::message(reshade::log::level::info, "Hook installed successfully");
         }
         else
         {
            reshade::log::message(reshade::log::level::error, "Failed to create inline hook");
         }
      }
      
      pattern = {
         0x4C, 0x89, 0x4C, 0x24, WILDCARD,
         0x4C, 0x89, 0x44, 0x24, WILDCARD,
         0x55,
         0x53,
         0x56,
         0x57,
         0x41, 0x54,
         0x41, 0x55,
         0x41, 0x56,
         0x41, 0x57,
         0x48, 0x8D, 0x6C, 0x24, WILDCARD,
         0x48, 0x81, 0xEC, WILDCARD, WILDCARD, WILDCARD, WILDCARD,
         0x48, 0x8B, 0xB5,
      };
      
      
      results = System::ScanMemoryForPattern(
         reinterpret_cast<std::byte*>(engine_module),
         section_size,
         pattern
         );

      if (!results.empty() && !g_net_hacking_renderer_hook)
      {
         void* fn = reinterpret_cast<void*>(results[0]);

         g_net_hacking_renderer_hook = safetyhook::create_inline(
            fn,
            Hooked_CNetHackingRendererPrepare
            );

         if (g_net_hacking_renderer_hook)
         {
            reshade::log::message(reshade::log::level::info, "Hook installed successfully");
         }
         else
         {
            reshade::log::message(reshade::log::level::error, "Failed to create inline hook");
         }
      }

      native_shaders_definitions.emplace(CompileTimeStringHash("Unjitter Depth"), ShaderDefinition{"Luma_CopyDepth", reshade::api::pipeline_subobject_type::pixel_shader});
      native_shaders_definitions.emplace(CompileTimeStringHash("Copy Luminance"), ShaderDefinition{"Luma_CopyLuminance", reshade::api::pipeline_subobject_type::compute_shader});
      
      native_shaders_definitions.emplace(CompileTimeStringHash("Decode Motion Vector"),
               ShaderDefinition{"Luma_DecodeMotionVector", reshade::api::pipeline_subobject_type::compute_shader});
      
      native_shaders_definitions.emplace(CompileTimeStringHash("Decode Motion Vector ZTD"),
      ShaderDefinition{"Luma_DecodeMotionVector", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, 
         {{"ZERO_TIME_DELTA", "1"}}});

      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"ENABLE_LUMA", '1', true, false, "Allows disabling the mod's improvements to the game's look", 1},
         {"HIGH_QUALITY_LUT", '2', true, false, "How the color grading LUT is extended for HDR\n0 - Blend with the untonemapped color above mid grey\n1 - Continue the LUT above mid grey with the slope of its grey diagonal\n2 - Extract the grading from the LUT and re-apply it on the HDR extended ACES tonemapper (best)", 2},
         {"REDUCE_RAISED_BLACKS", '1', true, false, "Reduces the raised blacks the color grading added", 1},
         {"IMPROVE_SDR_TONEMAPPING", '1', true, false, "Improves the tonemapping in SDR too", 1},
         {"ENABLE_HIGHLIGHTS_SOFTENING", '1', true, false, "Fixes visible steps around strong lights that burn through bloom. It will soften the scene highlights before adding bloom to smooth it all (e.g. light bulbs, neons, particles).\nThis problem never appeared in SDR as it'd clip before you could see it.", 1},
         {"ENABLE_DITHER", '0', true, false, "Allows disabling the game's 8 bit dithering effect (luma disables it by default as it's all HDR)", 1},
         {"HDR_ENABLED", HDR_ENABLED ? '1' : '0', true, true, "", 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue(HDR_ENABLED ? '0' : '1'); // Game was all linear, rendering is R16G16B16A16_FLOAT and post processing ends with a store on a R8G8B8A8_UNORM_SRGB swapchain, but the final screen UI used a R8G8B8A8_UNORM view of it (writing in gamma space).
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('0'); // Game seemengly looks better (less crush, less unnatural shadow) in sRGB than 2.2
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('2');
   }

   void OnLoad(std::filesystem::path& file_path, bool failed) override
   {
      if (!failed)
      {
         reshade::register_event<reshade::addon_event::execute_secondary_command_list>(WatchDogs2::OnExecuteSecondaryCommandList);
         reshade::register_event<reshade::addon_event::clear_render_target_view>(WatchDogs2::OnClearRenderTargetView);
         reshade::register_event<reshade::addon_event::push_descriptors>(WatchDogs2::OnPushDescriptors);
         reshade::register_event<reshade::addon_event::init_command_list>(WatchDogs2::OnInitCommandList);
         reshade::register_event<reshade::addon_event::destroy_command_list>(WatchDogs2::OnDestroyCommandList);
#if DEVELOPMENT
         reshade::log::message(reshade::log::level::info, "OnLoad: OnExecuteSecondaryCommandList()");
#endif
      }
   }

   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new GameDeviceDataWatchDogs2;
   }

   // "GameDeviceData" has no virtual destructor, so delete it as our type, or its resources (e.g. the skinning buffers) would leak with every device the game destroys
   void OnDestroyDeviceData(DeviceData& device_data) override
   {
      delete static_cast<GameDeviceDataWatchDogs2*>(device_data.game);
      device_data.game = nullptr;
   }
   
   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      {
         D3D11_BUFFER_DESC bd;
         bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         bd.ByteWidth = 16;
         bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
         bd.MiscFlags = 0;
         bd.StructureByteStride = 0;
         bd.Usage = D3D11_USAGE_DYNAMIC;
         native_device->CreateBuffer(&bd, nullptr, game_device_data.cbuffer_skin_cache.put());
      }

      ComPtr<ID3D11DeviceContext> context;
      native_device->GetImmediateContext(context.put());
      // 32MB is untested
      game_device_data.skin_buffer = std::make_unique<StretchyBuffer>(native_device, context.get(), 32 * 1024 * 1024);
      game_device_data.prev_skin_buffer = std::make_unique<StretchyBuffer>(native_device, context.get(), 32 * 1024 * 1024);
      
      CreateSamplers(native_device, game_device_data);
#if 0
      if (!g_clear_state_hook)
      {
         void** vtable = *reinterpret_cast<void***>(context.get());

         void* clearState = vtable[110];

         g_clear_state_hook = safetyhook::create_inline(
             clearState,
             Hooked_ClearState
         );

         ClearState = g_clear_state_hook.original<fnClearState>();
      }
#endif
   }
   
   static void OnInitCommandList(reshade::api::command_list *cmd_list)
   {
      cmd_list->create_private_data<WD2CmdListCache>();
   }

   static void OnDestroyCommandList(reshade::api::command_list *cmd_list)
   {
      cmd_list->destroy_private_data<WD2CmdListCache>();
   }
   
   std::unique_ptr<std::byte[]> PatchShaderBytecodeSync(const std::byte* code, size_t& size, reshade::api::pipeline_subobject_type type, uint64_t shader_hash, const std::byte* shader_object, size_t shader_object_size) override
   {
      if (type == reshade::api::pipeline_subobject_type::vertex_shader)
      {
         if (shader_hashes_ClothPreTransformed.Contains(shader_hash, reshade::api::shader_stage::vertex))
            return nullptr;
         
         std::unique_ptr<std::byte[]> new_code = nullptr;
         
         using namespace System;
         static const std::vector<System::BytePattern> pattern = {
            0x36, 0x00, 0x00, 0x05, 0x82, 0x00, 0x10, 0x00, ANY, ANY, ANY, ANY, 0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3F,  //mov r1.w, l(1.000000)
            0x11, 0x00, 0x00, 0x08, ANY, ANY, ANY, ANY, ANY, ANY, ANY, ANY, 0x46, 0x0E, 0x10, 0x00, ANY, ANY, ANY, ANY, 0x46, 0x8E, 0x20, 0x00, ANY, ANY, ANY, ANY, 0x14, 0x00, 0x00, 0x00, //dp4 r0.x, r1.xyzw, cb0[20].xyzw
            0x11, 0x00, 0x00, 0x08, ANY, ANY, ANY, ANY, ANY, ANY, ANY, ANY, 0x46, 0x0E, 0x10, 0x00, ANY, ANY, ANY, ANY, 0x46, 0x8E, 0x20, 0x00, ANY, ANY, ANY, ANY, 0x15, 0x00, 0x00, 0x00, //dp4 r0.y, r1.xyzw, cb0[21].xyzw
            0x11, 0x00, 0x00, 0x08, ANY, ANY, ANY, ANY, ANY, ANY, ANY, ANY, 0x46, 0x0E, 0x10, 0x00, ANY, ANY, ANY, ANY, 0x46, 0x8E, 0x20, 0x00, ANY, ANY, ANY, ANY, 0x17, 0x00, 0x00, 0x00  //dp4 o4.z, r1.xyzw, cb0[23].xyzw
         };
         
         static const std::vector<System::BytePattern> dcl_cb_pattern = {
            0x59, 0x00, 0x00, 0x04, 0x46, 0x8E, 0x20, 0x00, ANY, ANY, ANY, ANY, ANY, ANY, ANY, ANY, //dcl_constantbuffer cb0[181], immediateIndexed
         };
         
         word_t instruction_operand_register; // we don't know register so use wildcard byte pattern
         
         static constexpr uint32_t luma_data_cb_prev_vrp_register = (offsetof(CB::LumaInstanceData, GameData) + offsetof(CB::LumaGameData, PreviousViewRotProjectionMatrix)) / sizeof(float4);
         static constexpr uint32_t luma_data_cb_prev_camera_register = (offsetof(CB::LumaInstanceData, GameData) + offsetof(CB::LumaGameData, PreviousCameraPosition)) / sizeof(float4);
         static constexpr uint32_t luma_data_cb_registers_count = sizeof(CB::LumaInstanceDataPadded) / sizeof(float4);

         std::vector<uint8_t> appended_patch = {
            0x00, 0x00, 0x00, 0x09, // length(9)
            0x72, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, //add r0.xyz
            0x46, 0x02, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, //r0.xyzx
            0x46, 0x82, 0x20, 0x80, 0x41, 0x00, 0x00, 0x00, //-cb__index__.xyzx
            static_cast<uint8_t>(luma_data_cbuffer_index), 0x00, 0x00, 0x00, //cb11
            static_cast<uint8_t>(luma_data_cb_prev_camera_register), 0x00, 0x00, 0x00, //[12] (GameData.PreviousCameraPosition)
         };
         
         std::vector<uint8_t> appended_patch_cb = {
            0x59, 0x00, 0x00, 0x04, 0x46, 0x8E, 0x20, 0x00,
            static_cast<uint8_t>(luma_data_cbuffer_index), 0x00, 0x00, 0x00,
            static_cast<uint8_t>(luma_data_cb_registers_count), 0x00, 0x00, 0x00, //dcl_constantbuffer cb11[17], immediateIndexed
         };
         
         std::vector<std::byte*> matches;
         matches = ScanMemoryForPattern(reinterpret_cast<const std::byte*>(code), size, pattern , true);
         
         if (!matches.empty())
         {
            {
               //const std::unique_lock lock(materials_mutex);
               //shader_hashes_Materials.vertex_shaders.emplace(uint32_t(shader_hash));
            }
            
            reshade::log::message(reshade::log::level::info, "Found motion vector shader.");
            std::byte* match_address = matches[0];
            instruction_operand_register.u = *reinterpret_cast<uint32_t*>(match_address+8);
            for (int i = 0; i < 4; i++)
            {
               appended_patch[8 + i]  = static_cast<uint8_t>(instruction_operand_register.b[i]);
               appended_patch[16 + i] = static_cast<uint8_t>(instruction_operand_register.b[i]);
            }
            
            new_code = std::make_unique<std::byte[]>(size + appended_patch.size() + appended_patch_cb.size());
            
         
            std::vector<std::byte*> matches_cb;
            matches_cb = ScanMemoryForPattern(reinterpret_cast<const std::byte*>(code), size, dcl_cb_pattern , true);
            
            if (!matches_cb.empty())
            {
               size_t insert_pos_cb = matches_cb[0] - code;
               // Copy everything before pattern
               std::memcpy(new_code.get(), code, insert_pos_cb);
               // Insert the patch
               std::memcpy(new_code.get() + insert_pos_cb, appended_patch_cb.data(), appended_patch_cb.size());
               
               size_t new_base = appended_patch_cb.size() + insert_pos_cb;
               
               size_t insert_pos = match_address - code;
               // Copy everything from pattern cb to pattern
               std::memcpy(new_code.get() + new_base, code + insert_pos_cb, insert_pos - insert_pos_cb);
               // Insert the patch
               std::memcpy(new_code.get() + appended_patch_cb.size() + insert_pos, appended_patch.data(), appended_patch.size());
               // Copy the rest (including the return instruction)
               std::memcpy(new_code.get() + appended_patch_cb.size() + insert_pos + appended_patch.size(), code + insert_pos, size - insert_pos);

               const uint8_t cb_prev_vrp_row_0[8] = {
                  static_cast<uint8_t>(luma_data_cbuffer_index), 0x00, 0x00, 0x00,   // cb11
                  static_cast<uint8_t>(luma_data_cb_prev_vrp_register + 0), 0x00, 0x00, 0x00
               };
               const uint8_t cb_prev_vrp_row_1[8] = {
                  static_cast<uint8_t>(luma_data_cbuffer_index), 0x00, 0x00, 0x00,   // cb11
                  static_cast<uint8_t>(luma_data_cb_prev_vrp_register + 1), 0x00, 0x00, 0x00
               };
               const uint8_t cb_prev_vrp_row_3[8] = {
                  static_cast<uint8_t>(luma_data_cbuffer_index), 0x00, 0x00, 0x00,   // cb11
                  static_cast<uint8_t>(luma_data_cb_prev_vrp_register + 3), 0x00, 0x00, 0x00
               };
               
               std::memcpy(new_code.get() + appended_patch_cb.size() + insert_pos + appended_patch.size() + 44, cb_prev_vrp_row_0, 8);
               std::memcpy(new_code.get() + appended_patch_cb.size() + insert_pos + appended_patch.size() + 76, cb_prev_vrp_row_1, 8);
               std::memcpy(new_code.get() + appended_patch_cb.size() + insert_pos + appended_patch.size() + 108, cb_prev_vrp_row_3, 8);
               
               size += appended_patch.size() + appended_patch_cb.size();
            }
         }
         
         return new_code;
      }
      
      if (type == reshade::api::pipeline_subobject_type::pixel_shader)
      {
#if HDR_ENABLED
         if (auto decal = PatchDecalOutputs(code, size, shader_hash))
            return decal;
#endif
         return PatchReflections(static_cast<uint32_t>(shader_hash), code, size, shader_object, shader_object_size);
      }
      if (type != reshade::api::pipeline_subobject_type::compute_shader)
         return nullptr;

      std::unique_ptr<std::byte[]> new_code = nullptr;

      // This compute shader was unsafe, it was reading and writing to the same coordinates of the same resources, from different threads at the same time, hence it needs some barriers to be added
      // Credits to Nukem, Blisto, doitsujin and pendingchaos for helping figure it out.
      if (shader_hash != 0x28BA3808)
         return PatchReflections(static_cast<uint32_t>(shader_hash), code, size, shader_object, shader_object_size);

      std::vector<uint8_t> appended_patch;
      std::vector<const std::byte*> appended_patches_addresses;

      // Matches "AllMemoryBarrierWithGroupSync()" ("sync_uglobal_g_t" in asm)
      constexpr uint32_t flags =
         D3D11_SB_SYNC_THREADS_IN_GROUP |
         D3D11_SB_SYNC_THREAD_GROUP_SHARED_MEMORY |
         D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GROUP |
         D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GLOBAL;
      uint32_t opcode_token =
         ENCODE_D3D10_SB_OPCODE_TYPE(D3D11_SB_OPCODE_SYNC) |
         ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) |
         ENCODE_D3D11_SB_SYNC_FLAGS(flags);
#if 1 // TODOFT: test... we got "sync_sat_uglobal_g_t" otherwise?
      // make 100% sure SAT is off (paranoia, but harmless)
      opcode_token &= ~D3D10_SB_INSTRUCTION_SATURATE_MASK;
#endif
      std::vector<uint32_t> opcode_token_patch = std::vector<uint32_t>{opcode_token};

      appended_patch.insert(appended_patch.end(), reinterpret_cast<uint8_t*>(opcode_token_patch.data()), reinterpret_cast<uint8_t*>(opcode_token_patch.data()) + opcode_token_patch.size() * sizeof(uint32_t));

      size_t size_u32 = size / sizeof(uint32_t);
      const uint32_t* code_u32 = reinterpret_cast<const uint32_t*>(code);
      size_t i = 0;
      while (i < size_u32)
      {
         uint32_t opcode_token = code_u32[i];
         D3D10_SB_OPCODE_TYPE opcode_type = DECODE_D3D10_SB_OPCODE_TYPE(opcode_token);
         size_t instruction_size = opcode_type == D3D10_SB_OPCODE_CUSTOMDATA ? code_u32[i + 1] : DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(opcode_token); // Includes itself

         if (opcode_type == D3D10_SB_OPCODE_IF)
         {
            // Add the patch before every single branch value.
            // Shift it by how much the data would have been shifted by prior patches we already added.
            size_t i_add = appended_patches_addresses.size() * appended_patch.size() / sizeof(uint32_t); // Patches should always be a multiple of DWORD
            appended_patches_addresses.emplace_back(reinterpret_cast<const std::byte*>(&code_u32[i + i_add]));
         }

         i += instruction_size;
         if (instruction_size == 0)
            break;
      }

      // Insert the patch for each address
      if (!appended_patches_addresses.empty())
      {
         new_code = std::make_unique<std::byte[]>(size + appended_patch.size() * appended_patches_addresses.size());

         std::memcpy(new_code.get(), code, size);

         size_t valid_size = size;

         std::unique_ptr<std::byte[]> scratch_buffer = std::make_unique<std::byte[]>(size + appended_patch.size() * appended_patches_addresses.size());

         for (const auto appended_patches_address : appended_patches_addresses)
         {
            size_t insert_pos = appended_patches_address - code; // These are already shifted to account for the previously inserted patches

            // Copy from the address we'll insert the patch at, until the end, into a temporary buffer
            std::memcpy(scratch_buffer.get(), new_code.get() + insert_pos, valid_size - insert_pos);
            // Insert the patch
            std::memcpy(new_code.get() + insert_pos, appended_patch.data(), appended_patch.size());
            // Fill back the previous data, shifted
            std::memcpy(new_code.get() + insert_pos + appended_patch.size(), scratch_buffer.get(), valid_size - insert_pos);

            valid_size += appended_patch.size();
         }

         size = valid_size;
      }
      
      return new_code;
      
   }
   
   static bool CreateSamplers(ID3D11Device* native_device, GameDeviceDataWatchDogs2& game_device_data)
   {
      // Return early if resources already exist with correct dimensions
      if (game_device_data.depth_sampler.get())
      {
         return true;
      }
      
      HRESULT hr;
      D3D11_SAMPLER_DESC sampler_desc = {};

      // linear for fake depth
      sampler_desc.Filter = D3D11_FILTER::D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_MODE::D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_MODE::D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_MODE::D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.MipLODBias = 0.0f;
      sampler_desc.MaxAnisotropy = 0;
      sampler_desc.ComparisonFunc = D3D11_COMPARISON_FUNC::D3D11_COMPARISON_NEVER;
      sampler_desc.BorderColor[0] = 0.0f;
      sampler_desc.BorderColor[1] = 0.0f;
      sampler_desc.BorderColor[2] = 0.0f;
      sampler_desc.BorderColor[3] = 0.0f;
      sampler_desc.MinLOD = 0.0f;
      sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
      
      hr = native_device->CreateSamplerState(&sampler_desc, game_device_data.depth_sampler.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "Depth sampler: Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      if (!game_device_data.depth_stencil_state.get())
      {
         CD3D11_DEPTH_STENCIL_DESC ds_desc(D3D11_DEFAULT);
         ds_desc.DepthEnable = TRUE;
         ds_desc.DepthFunc = D3D11_COMPARISON_ALWAYS;

         HRESULT hr = native_device->CreateDepthStencilState(&ds_desc, game_device_data.depth_stencil_state.put());
         if (FAILED(hr))
         {
            std::stringstream s;
            s << "DS: DS State Creation Failed";
            reshade::log::message(reshade::log::level::info, s.str().c_str());
            return false;
         }
      }
      return true;
   }
   
   static bool CreateMVResources(ID3D11Device* native_device, GameDeviceDataWatchDogs2& game_device_data)
   {
      if (game_device_data.decoded_motion_vectors.get())
      {
         D3D11_TEXTURE2D_DESC desc;
         game_device_data.decoded_motion_vectors.get()->GetDesc(&desc);
         // Return early if resources already exist with correct dimensions
         bool output_changed = desc.Width != g_perFrame.RenderResolutionInt.x
         || desc.Height != g_perFrame.RenderResolutionInt.y;
         if (!output_changed)
         {
            return true;
         }
         game_device_data.CleanMVResources();
      }
      
      HRESULT hr;
      
      D3D11_TEXTURE2D_DESC tex_desc;
      tex_desc.Width = g_perFrame.RenderResolutionInt.x;
      tex_desc.Height = g_perFrame.RenderResolutionInt.y;
      tex_desc.Usage = D3D11_USAGE_DEFAULT;
      tex_desc.ArraySize = 1;
      tex_desc.Format = DXGI_FORMAT_R16G16_FLOAT;
      tex_desc.SampleDesc.Count = 1;
      tex_desc.SampleDesc.Quality = 0;
      tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      tex_desc.CPUAccessFlags = 0;
      tex_desc.MiscFlags = 0;
      tex_desc.MipLevels = 1;
      
      hr = native_device->CreateTexture2D(&tex_desc, nullptr, game_device_data.decoded_motion_vectors.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "MV: Texture Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      tex_desc.Format = DXGI_FORMAT_R32_TYPELESS;
      hr = native_device->CreateTexture2D(&tex_desc, nullptr, game_device_data.unjittered_depth.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "Depth: Texture Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      tex_desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
      hr = native_device->CreateTexture2D(&tex_desc, nullptr, game_device_data.unjittered_postfx_mask.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "Post FX Mask: Texture Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
      uav_desc.Format = DXGI_FORMAT_R16G16_FLOAT;
      uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
      uav_desc.Texture2D.MipSlice = 0;
      hr = native_device->CreateUnorderedAccessView(game_device_data.decoded_motion_vectors.get(), &uav_desc, game_device_data.decoded_motion_vectors_uav.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "MV: UAV Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      uav_desc.Format = DXGI_FORMAT_R32_FLOAT;
      hr = native_device->CreateUnorderedAccessView(game_device_data.unjittered_depth.get(), &uav_desc, game_device_data.unjittered_depth_uav.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "Depth: UAV Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      uav_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      hr = native_device->CreateUnorderedAccessView(game_device_data.unjittered_postfx_mask.get(), &uav_desc, game_device_data.unjittered_postfx_mask_uav.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "Post FX Mask: UAV Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
      srv_desc.Format = DXGI_FORMAT_R16G16_FLOAT;
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv_desc.Texture2D.MostDetailedMip = 0;
      srv_desc.Texture2D.MipLevels = 1;
      hr = native_device->CreateShaderResourceView(game_device_data.decoded_motion_vectors.get(), &srv_desc, game_device_data.decoded_motion_vectors_srv.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "MV: SRV Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      srv_desc.Format = DXGI_FORMAT_R32_FLOAT;
      hr = native_device->CreateShaderResourceView(game_device_data.unjittered_depth.get(), &srv_desc, game_device_data.unjittered_depth_srv.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "Depth: SRV Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      srv_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      hr = native_device->CreateShaderResourceView(game_device_data.unjittered_postfx_mask.get(), &srv_desc, game_device_data.unjittered_postfx_mask_srv.put());
      if (FAILED(hr))
      {
         std::stringstream s;
         s << "Post FX Mask: SRV Creation Failed";
         reshade::log::message(reshade::log::level::info, s.str().c_str());
         return false;
      }
      
      {
         D3D11_TEXTURE2D_DESC desc;
         desc.Width = g_perFrame.RenderResolutionInt.x;
         desc.Height = g_perFrame.RenderResolutionInt.y;
         desc.Usage = D3D11_USAGE_DEFAULT;
         desc.ArraySize = 1;
         desc.Format = DXGI_FORMAT_R16G16B16A16_TYPELESS;
         desc.SampleDesc.Count = 1;
         desc.SampleDesc.Quality = 0;
         desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         desc.CPUAccessFlags = 0;
         desc.MiscFlags = 0;
         desc.MipLevels = 1;

         native_device->CreateTexture2D(&desc, nullptr, game_device_data.resolve_texture.put());
      }
      
      {
         D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc;
         uav_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
         uav_desc.Texture2D.MipSlice = 0;
         native_device->CreateUnorderedAccessView(game_device_data.resolve_texture.get(), &uav_desc, game_device_data.resolve_texture_uav.put());
      }

      return true;
   }
   
   static bool OnClearRenderTargetView(reshade::api::command_list* cmd_list, reshade::api::resource_view rtv, const float color[4], uint32_t rect_count, const reshade::api::rect* rects)
   {
      if (!IsSupportedGraphicsAPI(cmd_list->get_device()->get_api()))
         return false;
      
      if (rtv.handle == 0)
         return false;
      
      auto& device_data = *cmd_list->get_device()->get_private_data<DeviceData>();
      auto& game_device_data = GetGameDeviceData(device_data);
      
      if (device_data.sr_type == SR::Type::None)
         return false;  
      
      if (game_device_data.motion_vectors_rtv)
         return false;
      
      if (color[0] != 0.0f || color[1] != 0.0f || color[2] != 0.0f || color[3] != 0.0f)
         return false;
      
      {
         auto* device = cmd_list->get_device();
         auto current_rtv_resource = device->get_resource_from_view(rtv);
         auto current_rtv = device->get_resource_desc(current_rtv_resource);

         // specifically float, not typeless
         if (current_rtv.texture.format == reshade::api::format::r16g16_float)
         {
            if (current_rtv.texture.width != g_perFrame.RenderResolutionInt.x || current_rtv.texture.height != g_perFrame.RenderResolutionInt.y)
               return false;
            
            ID3D11RenderTargetView* native_rtv = reinterpret_cast<ID3D11RenderTargetView*>(rtv.handle);
            game_device_data.motion_vectors_rtv = native_rtv;
         }
      }
      
      return false;
   }

   static void OnPushDescriptors(reshade::api::command_list *cmd_list, reshade::api::shader_stage stages, reshade::api::pipeline_layout layout, uint32_t layout_param, const reshade::api::descriptor_table_update &update)
   {
      if (test_index == 14)
         return;

      if ((stages & reshade::api::shader_stage::vertex) == 0)
         return;

      if (update.type != reshade::api::descriptor_type::constant_buffer)
         return;

      auto *native_device_context = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
      if (native_device_context == nullptr)
         return;

      CommandListData *cmd_list_data = cmd_list->get_private_data<CommandListData>();
      DeviceData *device_data = cmd_list->get_device()->get_private_data<DeviceData>();
      WD2CmdListCache *luma_cache = cmd_list->get_private_data<WD2CmdListCache>();

      if (cmd_list_data == nullptr || device_data == nullptr || luma_cache == nullptr)
         return;

      const auto *ranges = static_cast<const reshade::api::buffer_range *>(update.descriptors);

      for (uint32_t i = 0; i < update.count; ++i)
      {
         const reshade::api::buffer_range &range = ranges[i];
         if (range.buffer.handle == 0)
            continue;

         if (luma_cache->known_viewport_cbuffers.contains(range.buffer.handle))
         {
            SetLumaConstantBuffers(native_device_context, *cmd_list_data, *device_data, reshade::api::shader_stage::vertex, LumaConstantBufferType::LumaData);
            return;
         }
         if (luma_cache->known_non_viewport_cbuffers.contains(range.buffer.handle))
            continue;

         auto *native_buffer = reinterpret_cast<ID3D11Buffer *>(range.buffer.handle);
         bool is_viewport = false;

         if (native_buffer != nullptr)
         {
            D3D11_BUFFER_DESC desc{};
            native_buffer->GetDesc(&desc);
            is_viewport = (desc.ByteWidth == 3008);
         }

         if (is_viewport)
         {
            luma_cache->known_viewport_cbuffers.insert(range.buffer.handle);
            SetLumaConstantBuffers(native_device_context, *cmd_list_data, *device_data, reshade::api::shader_stage::vertex, LumaConstantBufferType::LumaData);
            return;
         }
         else
         {
            luma_cache->known_non_viewport_cbuffers.insert(range.buffer.handle);
         }
      }
   }

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      // Decals are also patched in place, but don't use the reflection bias buffer.
      const bool compute = (stages & reshade::api::shader_stage::compute) != 0;
      const auto hash = compute ? original_shader_hashes.compute_shaders[0] : original_shader_hashes.pixel_shaders[0];
      if (const uint32_t slots = GetReflectionSlots(static_cast<uint32_t>(hash)))
         GetGameDeviceData(device_data).reflection_samplers.Bind(native_device, native_device_context, device_data, slots, compute);

#if 0 // Useless for now
      // Make sure the swapchain copy shader always and only targets the swapchain RT, otherwise we'd need to branch in it!
      if ((stages & reshade::api::shader_stage::pixel) != 0 && original_shader_hashes.Contains(shader_hashes_UI_excluded))
      {
         device_data.has_drawn_main_post_processing = true;
      }
#endif

      if (is_custom_pass && compute && original_shader_hashes.Contains(shader_hashes_ColorGradingLUT))
      {
         // We need access to a linear sampler in the customized version of this CS, so add it (and make sure it's not overlapping with any other used slot, so we don't pollute the state)
         ID3D11SamplerState* const sampler_state_linear = device_data.sampler_state_linear.get();
         native_device_context->CSSetSamplers(D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT - 1, 1, &sampler_state_linear);

         return DrawOrDispatchOverrideType::None;
      }

#if DEVELOPMENT
      if (!wd2_debug_info.reset)
      {
         wd2_debug_info.Reset();
      }
#endif
      
      if (compute && original_shader_hashes.Contains(shader_hashes_TemporalFiltering))
      {
         static bool has_sent_tf_warning = false;
         if (!has_sent_tf_warning && MessageBoxA(NULL, "Temporal Filtering is broken in Watch Dogs 2 depending on your GPU, Luma suggests against using it.", "Temporal Filtering detected", MB_OK | MB_SETFOREGROUND) == IDOK)
         {
            has_sent_tf_warning = true;
         }
         return DrawOrDispatchOverrideType::None;
      }
      
      auto& game_device_data = GetGameDeviceData(device_data);
#if 0
      {
         //const std::shared_lock lock(materials_mutex);
         if (original_shader_hashes.Contains(shader_hashes_Materials))
         {

            if (!g_finnish_commandlist_hook)
            {
               void** vtable = *reinterpret_cast<void***>(native_device_context);

               g_finnish_commandlist_hook = safetyhook::create_inline(
                   vtable[114],
                   Hooked_FinishCommandList
               );
      
               FinishCommandList = g_finnish_commandlist_hook.original<fnFinishCommandList>();
            }
            
            // Tried tracking binding manually but game freezes
            ComPtr<ID3D11Buffer> cbv;
            native_device_context->VSGetConstantBuffers(luma_data_cbuffer_index, 1, cbv.put());
            if (cbv == nullptr)
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::vertex, LumaConstantBufferType::LumaData);
               //motion_vector_contexts.emplace(native_device_context);
            }
            return DrawOrDispatchOverrideType::None;
         }
      }
#endif

      if (original_shader_hashes.Contains(shader_hashes_ClothPreTransformed))
      {
#if 0
         ComPtr<ID3D11Buffer> cbv;
         native_device_context->VSGetConstantBuffers(luma_data_cbuffer_index, 1, cbv.put());
         if (cbv == nullptr)
         {
            SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::vertex, LumaConstantBufferType::LumaData);
            //motion_vector_contexts.emplace(native_device_context);
         }
#endif
         ID3D11ShaderResourceView* srv = game_device_data.prev_skin_buffer->srv.get();
         native_device_context->VSSetConstantBuffers(9, 1, &game_device_data.cbuffer_skin_cache);
         native_device_context->VSSetShaderResources(1, 1, &srv);
            
         ComPtr<ID3D11Buffer> vertex_buffer;
         uint32_t stride;
         uint32_t offset;
         // positions are stored buffer 1 instead of 0
         native_device_context->IAGetVertexBuffers(1, 1, vertex_buffer.put(), &stride, &offset);

         D3D11_BUFFER_DESC bd;
         vertex_buffer->GetDesc(&bd);
            
         if (game_device_data.skin_lookup.find(vertex_buffer.get()) == game_device_data.skin_lookup.cend())
         {
            SkinCacheEntry cache_entry = {};
            cache_entry.offset = game_device_data.skin_buffer->size + offset;
            cache_entry.stride = stride;

            game_device_data.skin_buffer->CopyFromBuffer(native_device_context, vertex_buffer.get(), bd.ByteWidth);

            game_device_data.skin_lookup[vertex_buffer.get()] = cache_entry;
         }
            
         bool previous_skin_set = false;
            
         auto cache_it = game_device_data.prev_skin_lookup.find(vertex_buffer.get());
            
         if (cache_it != game_device_data.prev_skin_lookup.cend())
         {
            D3D11_MAPPED_SUBRESOURCE mapped_cbuffer;
            native_device_context->Map(game_device_data.cbuffer_skin_cache.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped_cbuffer);
            PreviousSkinCache* vs_consts_skin = (PreviousSkinCache*)mapped_cbuffer.pData;
            vs_consts_skin->offset = cache_it->second.offset;
            vs_consts_skin->stride = cache_it->second.stride;
            native_device_context->Unmap(game_device_data.cbuffer_skin_cache.get(), 0);

            previous_skin_set = true;
         }
         return DrawOrDispatchOverrideType::None;
      }

      if (m_viewportPrivateData && CDeferredFxAntialiasRenderer && !bIsNetHackingRendering && GetAAOption() == OPTION_SMAA_T2X)
      {
         if (original_shader_hashes.Contains(shader_hashes_WaterGridVectorMap))
         {
            if (device_data.sr_type != SR::Type::None)
            {
               native_device_context->Draw(4, 0);
               // split the command list since DLSS must be executed on an immediate context
               if (native_device_context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED)
               {
#if DEVELOPMENT
                  if (Trace::running)
                     Trace::Annotate(cmd_list_data, std::format("{} scheduled", SR::GetTypeName(device_data.sr_type)));
#endif
                  native_device_context->FinishCommandList(TRUE, game_device_data.partial_command_list.put());
                  game_device_data.draw_device_context = native_device_context;
               }
               else
               {
                  DrawSR(device_data, game_device_data, cmd_list_data, native_device, native_device_context);
               }
#if DEVELOPMENT
               wd2_debug_info.split_cmd_list = true;
               wd2_debug_info.deferred_context = native_device_context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED;
#endif
               return DrawOrDispatchOverrideType::Replaced;
            }
         }
         
         // This doesnt work with unjittered matrices because depth will reject
         if (original_shader_hashes.Contains(shader_hashes_PostFXMask))
         {
            if (!game_device_data.postfx_mask_rtv.get())
            {
               native_device_context->OMGetRenderTargets(1, game_device_data.postfx_mask_rtv.put(), nullptr);
            }
            return DrawOrDispatchOverrideType::None;
         }

         if (original_shader_hashes.Contains(shader_hashes_TemporalAA))
         {
            if (device_data.sr_type != SR::Type::None)
            {
               return DrawOrDispatchOverrideType::Skip;
            }
            return DrawOrDispatchOverrideType::None;
         }
         
         if (original_shader_hashes.Contains(shader_hashes_SkyMoon))
         {
            if (device_data.sr_type != SR::Type::None)
            {
               native_device_context->OMGetRenderTargets(1, game_device_data.source_color_rtv.put(), nullptr);
               native_device_context->PSGetConstantBuffers(0, 1, game_device_data.viewport_cbv.put());
            }
            return DrawOrDispatchOverrideType::None;
         }
      }
      return DrawOrDispatchOverrideType::None;
   }
   
   static void DrawSR(
      DeviceData& device_data,
      GameDeviceDataWatchDogs2& game_device_data,
      CommandListData& cmd_list_data,
      ID3D11Device* native_device,
      ID3D11DeviceContext* native_device_context)
   {
      const auto* linearDepth = g_perFrame.LinearDepthTexture;

      const bool dlss_inputs_valid = game_device_data.source_color_rtv.get() != nullptr &&
                                     game_device_data.motion_vectors_rtv.get() != nullptr &&
                                     linearDepth &&
                                     linearDepth->m_texture &&
                                     linearDepth->m_texture->m_shaderResourceView &&
                                     linearDepth->m_texture->m_depthStencilViews;

#if DEVELOPMENT
      wd2_debug_info.execute_cmd_list = true;
      wd2_debug_info.source_color = (game_device_data.source_color_rtv.get() != nullptr);
      wd2_debug_info.motion_vector = (game_device_data.motion_vectors_rtv.get() != nullptr);
      wd2_debug_info.depth_texture = linearDepth &&
                                     linearDepth->m_texture &&
                                     linearDepth->m_texture->m_shaderResourceView &&
                                     linearDepth->m_texture->m_depthStencilViews;
#endif

      if (!dlss_inputs_valid)
      {
         return;
      }

      DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
      DrawStateStack<DrawStateStackType::Compute> compute_state_stack;
      draw_state_stack.Cache(native_device_context, device_data.uav_max_count);
      compute_state_stack.Cache(native_device_context, device_data.uav_max_count);
      
      if (game_device_data.source_color_rtv.get() != game_device_data.cached_source_color.rtv.get())
      {
         ComPtr<ID3D11Resource> color_resource;
         game_device_data.source_color_rtv->GetResource(color_resource.put());
         if (color_resource)
         {
            color_resource->QueryInterface(game_device_data.cached_source_color.texture.put());
            game_device_data.cached_source_color.texture->GetDesc(&game_device_data.cached_source_color.desc);
            
            D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
            srv_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;  // requires float format view
            srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srv_desc.Texture2D.MostDetailedMip = 0;
            srv_desc.Texture2D.MipLevels = 1;
            native_device->CreateShaderResourceView(game_device_data.cached_source_color.texture.get(), &srv_desc, game_device_data.cached_source_color.srv.put());
         }
      }
      
      if (game_device_data.motion_vectors_rtv.get() != game_device_data.cached_motion_vectors.rtv.get())
      {
         ComPtr<ID3D11Resource> motion_vector_resource;
         game_device_data.motion_vectors_rtv->GetResource(motion_vector_resource.put());
         if (motion_vector_resource)
         {
            motion_vector_resource->QueryInterface(game_device_data.cached_motion_vectors.texture.put());
            game_device_data.cached_motion_vectors.texture->GetDesc(&game_device_data.cached_motion_vectors.desc);
            
            D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
            srv_desc.Format = game_device_data.cached_motion_vectors.desc.Format;   // the format is float not typeless
            srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srv_desc.Texture2D.MostDetailedMip = 0;
            srv_desc.Texture2D.MipLevels = 1;
            native_device->CreateShaderResourceView(game_device_data.cached_motion_vectors.texture.get(), &srv_desc, game_device_data.cached_motion_vectors.srv.put());
         }
      }

      if (device_data.sr_type != SR::Type::None && !game_device_data.has_drawn_upscaling)
      {
         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::compute, LumaConstantBufferType::LumaSettings);

         auto* sr_instance_data = device_data.GetSRInstanceData();
         {
            SR::SettingsData settings_data;
            // TODO: LUMA_SUPER_RESOLUTION_PLACEMENT - when SR output is larger than the render resolution:
            // 1 (before DoF and bloom): keep depth, CoC, DoF and bloom at their original sizes initially.
            // - 907F3877 reads depth pixels and writes half-res CoC. Dispatch for the depth size and de-jitter in render pixels.
            //   B55CC9CA and 5B8316FB dilate by five CoC texels per axis. Adjust the radius if CoC is resized.
            // - 5B8316FB/85F9562B: check SourceSize.xy against the DoF target for directional blur. 6722EA49 uses UVs.
            //   E6F5A362/FCABAF90 load rows 2*y and 2*y+1. Remap them if the source layout changes.
            // - Revisit DoF downsampling and the 4x/2x taps in E352C914 when reading the larger scene.
            //   63E141D3/0FF52D23 use pixel loads and need matching bloom input and output sizes.
            // - If resizing bloom, update TexturesSizes.zw and the blur radius per mip. Dispatch 6E60FCE7 with
            //   (ceil(W/80), H) and E516A8A8 with (W, ceil(H/80)). Set TargetSizes.xy for each E1396EE9/0C305BEB merge.
            // - Exposure (2241D06C/8DB8E769): keep render-res input or update ViewportSize, the 32x32 tile counts,
            //   the tile texture and both dispatches.
            // 1 and 2 (before tonemapping): bind the resolved scene separately. Motion blur reuses the original scene target.
            // - Remap pixel loads for render-res MSAA depth, PostFxMask and motion blur. Sample stable DoF and bloom by UV
            //   without reapplying jitter. Check the camera filter and sharpening pixel steps against the output size.
            settings_data.output_width = g_perFrame.RenderResolutionInt.x;
            settings_data.output_height = g_perFrame.RenderResolutionInt.y;
            settings_data.render_width = g_perFrame.RenderResolutionInt.x;
            settings_data.render_height = g_perFrame.RenderResolutionInt.y;
            settings_data.dynamic_resolution = false;
            settings_data.hdr = true;
            settings_data.inverted_depth = true;
            settings_data.mvs_jittered = false;
            settings_data.auto_exposure = device_data.sr_type != SR::Type::FSR && device_data.sr_type != SR::Type::FSR_4;
            settings_data.mvs_x_scale = -g_perFrame.RenderResolution.x;
            settings_data.mvs_y_scale = -g_perFrame.RenderResolution.y;
            settings_data.render_preset = dlss_render_preset;
            sr_implementations[device_data.sr_type]->UpdateSettings(sr_instance_data, native_device_context, settings_data);
         }

         const D3D11_TEXTURE2D_DESC& taa_output_texture_desc = game_device_data.cached_source_color.desc;

         bool skip_dlss = taa_output_texture_desc.Width < sr_instance_data->min_resolution || taa_output_texture_desc.Height < sr_instance_data->min_resolution;
         bool dlss_output_changed = false;

         {
            if (CreateMVResources(native_device, game_device_data))
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::compute, LumaConstantBufferType::LumaData);
               
               ID3D11ShaderResourceView* srvs[] = {game_device_data.cached_motion_vectors.srv.get(), g_perFrame.LinearDepthTexture->m_texture->m_shaderResourceView};
               ID3D11UnorderedAccessView* uavs[] = {game_device_data.decoded_motion_vectors_uav.get(), game_device_data.unjittered_depth_uav.get()};
               ID3D11Buffer* buffers[] = {game_device_data.viewport_cbv.get()};
               ID3D11SamplerState* samplers[] = {game_device_data.depth_sampler.get()};

               const auto cs = ZeroTimeDelta ? 
                                          device_data.native_compute_shaders[CompileTimeStringHash("Decode Motion Vector ZTD")].get() : 
                                          device_data.native_compute_shaders[CompileTimeStringHash("Decode Motion Vector")].get();
               
               native_device_context->CSSetShader(cs, nullptr, 0);
               native_device_context->CSSetShaderResources(0, 2, srvs);
               native_device_context->CSSetConstantBuffers(0, 1, buffers);
               native_device_context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
               native_device_context->CSSetSamplers(0, 1, samplers);

               native_device_context->Dispatch((g_perFrame.RenderResolutionInt.x + 7) / 8, (g_perFrame.RenderResolutionInt.y + 7) / 8, 1);

               uavs[0] = nullptr;
               uavs[1] = nullptr;
               srvs[0] = nullptr;
               srvs[1] = nullptr;
               buffers[0] = nullptr;
               native_device_context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
               native_device_context->CSSetShaderResources(0, 2, srvs);
               native_device_context->CSSetConstantBuffers(0, 1, buffers);
            }
            else
            {
               skip_dlss = true;
            }
         }

         if (!skip_dlss)
         {
            SR::SuperResolutionImpl::DrawData draw_data;
            draw_data.source_color = game_device_data.cached_source_color.texture.get();
            draw_data.output_color = game_device_data.resolve_texture.get();
            draw_data.motion_vectors = game_device_data.decoded_motion_vectors.get();
            draw_data.depth_buffer = g_perFrame.LinearDepthTexture->m_texture->m_nativeTexture; //game_device_data.depth_texture.get();
            draw_data.pre_exposure = g_perFrame.ExposureScale;
            draw_data.render_width = g_perFrame.RenderResolutionInt.x;
            draw_data.render_height = g_perFrame.RenderResolutionInt.y;
            draw_data.jitter_x = g_perFrame.CurrJitters.x;
            draw_data.jitter_y = -g_perFrame.CurrJitters.y;
            draw_data.vert_fov = m_viewportPrivateData->m_motionBlur.m_lastCurrentCamera.m_camera.m_FOV;
            draw_data.far_plane = m_viewportPrivateData->m_motionBlur.m_lastCurrentCamera.m_camera.m_farClipDistance;
            draw_data.near_plane = m_viewportPrivateData->m_motionBlur.m_lastCurrentCamera.m_camera.m_nearClipDistance;
            draw_data.reset = !game_device_data.has_previous_frame_history || g_perFrame.IsCameraCut;
            draw_data.frame_index = m_viewportPrivateData->m_renderCounter;
            draw_data.time_delta = m_viewportPrivateData->m_motionBlur.m_lastGameDeltaTime;

            bool dlss_succeeded = sr_implementations[device_data.sr_type]->Draw(sr_instance_data, native_device_context, draw_data);
            game_device_data.has_drawn_upscaling = dlss_succeeded;
            
#if DEVELOPMENT
            wd2_debug_info.dlss_drawn = dlss_succeeded;
#endif
         }

         if (game_device_data.has_drawn_upscaling)
         {
            if (game_device_data.postfx_mask_rtv.get())
            {
               ComPtr<ID3D11Resource> mask_resource;
               game_device_data.postfx_mask_rtv->GetResource(mask_resource.put());
               native_device_context->CopyResource(game_device_data.unjittered_postfx_mask.get(), mask_resource.get());
            }
            SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaData);

            native_device_context->IAGetVertexBuffers(0, 1, 0, 0, 0);
            constexpr FLOAT blend_factor_alpha[4] = {1.f, 1.f, 1.f, 1.f};
            constexpr FLOAT blend_factor[4] = {1.f, 1.f, 1.f, 0.f}; // TODO: this makes no sense as the blend state is unlikely to use it, use write mask instead
            native_device_context->OMSetBlendState(nullptr, false ? blend_factor_alpha : blend_factor, 0xFFFFFFFF);
            native_device_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            native_device_context->RSSetScissorRects(0, nullptr);
            D3D11_VIEWPORT viewport;
            viewport.TopLeftX = 0;
            viewport.TopLeftY = 0;
            viewport.Width = g_perFrame.RenderResolution.x;
            viewport.Height = g_perFrame.RenderResolution.y;
            viewport.MinDepth = 0;
            viewport.MaxDepth = 1;
            native_device_context->RSSetViewports(1, &viewport); // Viewport is always needed
            ID3D11ShaderResourceView* srvs[] = {game_device_data.unjittered_depth_srv.get(), game_device_data.decoded_motion_vectors_srv.get(), game_device_data.unjittered_postfx_mask_srv.get()};
            ID3D11RenderTargetView* rtvs[] = {game_device_data.motion_vectors_rtv.get(), game_device_data.postfx_mask_rtv.get()};
            ID3D11Buffer* buffers[] = {game_device_data.viewport_cbv.get()};
            ID3D11SamplerState* samplers[] = {game_device_data.depth_sampler.get()};
            native_device_context->PSSetConstantBuffers(0, 1, buffers);
            native_device_context->PSSetShaderResources(0, 3, srvs);
            native_device_context->PSSetSamplers(0, 1, samplers);
            native_device_context->OMSetDepthStencilState(game_device_data.depth_stencil_state.get(), 0);
            native_device_context->OMSetRenderTargets(2, rtvs, g_perFrame.LinearDepthTexture->m_texture->m_depthStencilViews[0][0].get());

            auto vs = device_data.native_vertex_shaders[CompileTimeStringHash("Copy VS")].get();
            auto ps = device_data.native_pixel_shaders[CompileTimeStringHash("Unjitter Depth")].get();
            native_device_context->VSSetShader(vs, nullptr, 0);
            native_device_context->PSSetShader(ps, nullptr, 0);
            native_device_context->IASetInputLayout(nullptr);
            native_device_context->RSSetState(nullptr);

            // Finally draw:
            native_device_context->Draw(4, 0);

            //TODO: write luminance to alpha as required for exposure + post effects
            {
               ID3D11ShaderResourceView* srvs[] = {game_device_data.cached_source_color.srv.get()};
               ID3D11UnorderedAccessView* uavs[] = {game_device_data.resolve_texture_uav.get()};
               ID3D11Buffer* buffers[] = {game_device_data.viewport_cbv.get()};
               native_device_context->CSSetShader(device_data.native_compute_shaders[CompileTimeStringHash("Copy Luminance")].get(), nullptr, 0);
               native_device_context->CSSetConstantBuffers(0, 1, buffers);
               native_device_context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
               native_device_context->CSSetShaderResources(0, 1, srvs);

               native_device_context->Dispatch((g_perFrame.RenderResolutionInt.x + 7) / 8, (g_perFrame.RenderResolutionInt.y + 7) / 8, 1);
            }

            native_device_context->CopyResource(game_device_data.cached_source_color.texture.get(), game_device_data.resolve_texture.get());
         }
         draw_state_stack.Restore(native_device_context);
         compute_state_stack.Restore(native_device_context);
      }
      else
      {
         draw_state_stack.Restore(native_device_context);
         compute_state_stack.Restore(native_device_context);
      }
   }
   
   static void OnExecuteSecondaryCommandList(reshade::api::command_list* cmd_list, reshade::api::command_list* secondary_cmd_list)
   {
      SKIP_UNSUPPORTED_DEVICE_API(cmd_list->get_device()->get_api());
      
      ComPtr<ID3D11DeviceContext> native_device_context;
      ID3D11DeviceChild* device_child = (ID3D11DeviceChild*)(cmd_list->get_native());
      HRESULT hr = device_child->QueryInterface(native_device_context.put());

      auto& device_data = *cmd_list->get_device()->get_private_data<DeviceData>();
      auto& game_device_data = GetGameDeviceData(device_data);

      if (native_device_context)
      {
         ComPtr<ID3D11CommandList> native_command_list;
         ID3D11DeviceChild* device_child = (ID3D11DeviceChild*)(secondary_cmd_list->get_native());
         HRESULT hr = device_child->QueryInterface(native_command_list.put());
         if (native_command_list.get() == game_device_data.remainder_command_list && game_device_data.partial_command_list)
         {
            native_device_context->ExecuteCommandList(game_device_data.partial_command_list.get(), FALSE);
            game_device_data.partial_command_list.reset();
            game_device_data.remainder_command_list.store(nullptr, std::memory_order_relaxed);
            
            CommandListData& cmd_list_data = *cmd_list->get_private_data<CommandListData>();
            
            ComPtr<ID3D11Device> native_device;
            native_device_context->GetDevice(native_device.put());
            
            DrawSR(device_data, game_device_data, cmd_list_data, native_device.get(), native_device_context.get());
#if DEVELOPMENT
            // The SR wrapper queues its marker on the immediate context, outside the normal draw callbacks.
            if (Trace::running)
               Trace::FlushQueued(&cmd_list_data, native_device_context.get());
#endif
         }
      }
      
      ComPtr<ID3D11CommandList> native_command_list;
      hr = device_child->QueryInterface(native_command_list.put());
      if (native_command_list)
      {
         ID3D11DeviceChild* device_child = (ID3D11DeviceChild*)(secondary_cmd_list->get_native());
         hr = device_child->QueryInterface(native_device_context.put());
         if (native_device_context.get() == game_device_data.draw_device_context)
         {
            game_device_data.remainder_command_list.store(native_command_list.get(), std::memory_order_release);
            game_device_data.draw_device_context = nullptr;
         }
      }
   }
   
   void UpdateLumaInstanceDataCB(CB::LumaInstanceDataPadded& data, CommandListData& cmd_list_data, DeviceData& device_data) override
   {
      memcpy(&data.GameData.CurrJitters, &g_perFrame.CurrJitters, sizeof(CB::LumaGameData));
   }
   
   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.has_drawn_main_post_processing = false;
      auto& game_device_data = GetGameDeviceData(device_data);
      
#if DEVELOPMENT
      wd2_debug_info.render_resolution.x = g_perFrame.RenderResolutionInt.x;
      wd2_debug_info.render_resolution.y = g_perFrame.RenderResolutionInt.y;
      
      wd2_debug_info.jitters.x = jit[0].x;
      wd2_debug_info.jitters.y = jit[0].y;
      
      wd2_debug_info.aa_quality = GetAAOption();
      
      wd2_debug_info.zero_time_delta = ZeroTimeDelta;
      
      wd2_debug_info.deferred_fx_antialiasing_on = m_deferredFxAntialiasRenderer != nullptr;
      wd2_debug_info.net_hacking_on = bIsNetHackingRendering;
      
      wd2_debug_info.deferred_fx_antialiasing_hook = static_cast<bool>(g_deferred_fx_antialias_renderer_hook);
      wd2_debug_info.net_hacking_hook = static_cast<bool>(g_net_hacking_renderer_hook);
      wd2_debug_info.get_shared_texture = GetExistingSharedTexture != nullptr;
      wd2_debug_info.reset = false;
#endif

      if (device_data.sr_type != SR::Type::None)
      {
         if (GetAAOption() != OPTION_SMAA_T2X)
         {
            static bool has_sent_smaa_warning = false;
            if (!has_sent_smaa_warning && MessageBoxA(NULL, sr_game_tooltip, "Super Resolution Requirements", MB_OK | MB_SETFOREGROUND) == IDOK)
            {
               has_sent_smaa_warning = true;
            }
         }
      }

      JitterUpdate(device_data.sr_type != SR::Type::None);
      
      if (!custom_texture_mip_lod_bias_offset && CDeferredFxAntialiasRenderer)
      {
         std::shared_lock shared_lock_samplers(s_mutex_samplers);
         if (device_data.sr_type != SR::Type::None && !device_data.sr_suppressed)
         {
            device_data.texture_mip_lod_bias_offset = SR::GetMipLODBias(g_perFrame.RenderResolution.y, g_perFrame.RenderResolution.y); // This results in -1 at output res
         }
         else
         {
            device_data.texture_mip_lod_bias_offset = 0.0f;
         }
      }

      // release all resources from the game we got this frame
      game_device_data.partial_command_list.reset();
      game_device_data.remainder_command_list.store(nullptr, std::memory_order_relaxed);
      game_device_data.draw_device_context = nullptr;
      
      {
         game_device_data.source_color_rtv.reset();
         game_device_data.motion_vectors_rtv.reset();
         game_device_data.viewport_cbv.reset();
         game_device_data.postfx_mask_rtv.reset();
         game_device_data.has_previous_frame_history = !bIsNetHackingRendering && game_device_data.has_drawn_upscaling;
         game_device_data.has_drawn_upscaling = false;
         ZeroTimeDelta = false;
         
         CDeferredFxAntialiasRenderer = 0;
         bIsNetHackingRendering = false;
         m_deferredFXRendererContext = nullptr;
         m_viewportPrivateData = nullptr;
         m_viewportParamProvider = nullptr;
         m_deferredFxAntialiasRenderer = nullptr;
         m_currDeferredFXAntialiasFrameTexture = nullptr;
         
         g_perFrame.Reset();
         
         std::swap(game_device_data.prev_skin_lookup, game_device_data.skin_lookup);
         game_device_data.skin_lookup.clear();
         std::swap(game_device_data.prev_skin_buffer, game_device_data.skin_buffer);
         game_device_data.skin_buffer->Reset();
      }
      
      device_data.cb_luma_global_settings_dirty = true;
      int32_t sr_type = static_cast<int32_t>(device_data.sr_type);
      cb_luma_global_settings.SRType = static_cast<uint32_t>(sr_type + 1);
   }
   
#if DEVELOPMENT
   void PrintImGuiInfo(const DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      ImGui::NewLine();
      if (ImGui::BeginTable("wd2_debug", 2,
          ImGuiTableFlags_BordersInnerH |
          ImGuiTableFlags_RowBg))
      {
         ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 240.0f);
         ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
         ImGui::TableHeadersRow();

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Render Resolution");
         ImGui::TableSetColumnIndex(1);
         ImGui::Text("%d x %d",
            wd2_debug_info.render_resolution.x,
            wd2_debug_info.render_resolution.y);

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Jitter");
         ImGui::TableSetColumnIndex(1);
         ImGui::Text("%.4f, %.4f",
            wd2_debug_info.jitters.x,
            wd2_debug_info.jitters.y);

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("AA Quality");
         ImGui::TableSetColumnIndex(1);
         ImGui::Text("%d", static_cast<int>(wd2_debug_info.aa_quality));

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Source Color");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.source_color ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Depth Texture");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.depth_texture ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Motion Vector");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.motion_vector ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Split Cmd List");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.split_cmd_list ? "Yes" : "No");
         
         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Execute Cmd List");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.execute_cmd_list ? "Yes" : "No");
         
         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Deferred Context");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.deferred_context ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("DLSS Drawn");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.dlss_drawn ? "Yes" : "No");
         
         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Zero Time Delta");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.zero_time_delta ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Deferred FX AA On");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.deferred_fx_antialiasing_on ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Net Hacking On");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.net_hacking_on ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Deferred FX AA Hook");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.deferred_fx_antialiasing_hook ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Net Hacking Hook");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.net_hacking_hook ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Get Shared Texture");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.get_shared_texture ? "Yes" : "No");

         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::TextUnformatted("Reset");
         ImGui::TableSetColumnIndex(1);
         ImGui::TextUnformatted(wd2_debug_info.reset ? "Yes" : "No");

         ImGui::EndTable();
      }
   }
#endif
   
   void PrintImGuiAbout() override
   {
      ImGui::Text("Luma for \"Watch Dogs 2\" is developed by Pumbo and is open source and free.\nIf you enjoy it, consider donating.", "");

      const auto button_color = ImGui::GetStyleColorVec4(ImGuiCol_Button);
      const auto button_hovered_color = ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered);
      const auto button_active_color = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(70, 134, 0, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(70 + 9, 134 + 9, 0, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(70 + 18, 134 + 18, 0, 255));
      static const std::string donation_link_pumbo = std::string("Buy Pumbo a Coffee on buymeacoffee ") + std::string(ICON_FK_OK);
      if (ImGui::Button(donation_link_pumbo.c_str()))
      {
         system("start https://buymeacoffee.com/realfiloppi");
      }
      static const std::string donation_link_pumbo_2 = std::string("Buy Pumbo a Coffee on ko-fi ") + std::string(ICON_FK_OK);
      if (ImGui::Button(donation_link_pumbo_2.c_str()))
      {
         system("start https://ko-fi.com/realpumbo");
      }
      ImGui::PopStyleColor(3);

      ImGui::NewLine();
      // Restore the previous color, otherwise the state we set would persist even if we popped it
      ImGui::PushStyleColor(ImGuiCol_Button, button_color);
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_hovered_color);
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_active_color);
#if 0
      static const std::string mod_link = std::string("Nexus Mods Page ") + std::string(ICON_FK_SEARCH);
      if (ImGui::Button(mod_link.c_str()))
      {
         system("start https://www.nexusmods.com/prey2017/mods/149");
      }
#endif
      static const std::string social_link = std::string("Join our \"HDR Den\" Discord ") + std::string(ICON_FK_SEARCH);
      if (ImGui::Button(social_link.c_str()))
      {
         // Unique link for Luma by Pumbo (to track the origin of people joining), do not share for other purposes
         static const std::string obfuscated_link = std::string("start https://discord.gg/J9fM") + std::string("3EVuEZ");
         system(obfuscated_link.c_str());
      }
      static const std::string contributing_link = std::string("Contribute on Github ") + std::string(ICON_FK_FILE_CODE);
      if (ImGui::Button(contributing_link.c_str()))
      {
         system("start https://github.com/Filoppi/Luma-Framework");
      }
      ImGui::PopStyleColor(3);

      ImGui::NewLine();
      ImGui::Text("Credits:"
         "\n\nMain:"
         "\nPumbo"
         "\nMiru"

         "\n\nThird Party:"
         "\nReShade"
         "\nDICE (HDR tonemapper)"
         , "");
   }
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      Globals::SetGlobals(PROJECT_NAME, "Watch Dogs 2 Luma mod");
      Globals::DEVELOPMENT_STATE = Globals::ModDevelopmentState::WorkInProgress;
      Globals::VERSION = 1;

      luma_settings_cbuffer_index = 12; // 13 is used
      luma_data_cbuffer_index = 11;

      enable_samplers_upgrade = true;
      // Modding SMAA 2TX is the only way because it's the only one that has jitters and no MSAA. "Temporal Filtering" forces MSAA on and doesn't have jitters. The other temporal MSAA is a mess too.
      sr_game_tooltip = "To use DLSS or FSR, turn off MSAA and select \"SMAA T2x\" in the game's graphics settings.\n";
      
#if !HDR_ENABLED && !DEVELOPMENT && !TEST // HDR needs it for the paper white scaling and UI composition
      force_disable_display_composition = true;
#endif

#if HDR_ENABLED
      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
      swapchain_upgrade_type = SwapchainUpgradeType::scRGB;
#if 0 // TODO: optionally re-enable when it's ready (remember UI_DRAW_TYPE_HASH)
      enable_ui_separation = true;
      ui_separation_format = DXGI_FORMAT_R8G8B8A8_UNORM; // It draws all in gamma space // TODO: use FP16?
      shader_hashes_UI_excluded.pixel_shaders = { 0x57A47ED1, 0x5E003A74 }; // Exclude swapchain copy
#endif
      texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
      texture_upgrade_formats = {
#if 0 // Likely not needed, we manually upgrade all the necessary passes through hashes
            reshade::api::format::r8g8b8a8_unorm,
            reshade::api::format::r8g8b8a8_unorm_srgb,
            reshade::api::format::r8g8b8a8_typeless,
#endif
#if 0 // These are probably not needed (unused) but shouldn't hurt (actually they are!!!)
            reshade::api::format::r8g8b8x8_unorm,
            reshade::api::format::r8g8b8x8_unorm_srgb,
            reshade::api::format::b8g8r8a8_unorm,
            reshade::api::format::b8g8r8a8_unorm_srgb,
            reshade::api::format::b8g8r8a8_typeless,
            reshade::api::format::b8g8r8x8_unorm,
            reshade::api::format::b8g8r8x8_unorm_srgb,
            reshade::api::format::b8g8r8x8_typeless,
#else
            reshade::api::format::r8g8b8a8_typeless,
            reshade::api::format::b8g8r8a8_typeless,
#endif
#if 1
            reshade::api::format::r11g11b10_float,
#endif
      };
      //texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;
      texture_format_upgrades_2d_size_filters = (uint32_t)TextureFormatUpgrades2DSizeFilters::None;
      //enable_indirect_texture_format_upgrades = true; // Game uses a lot of textures so direct upgrades are best if possible, for memory // Makes the game crash when we copy textures on the CPU in "OnMapTextureRegion" // TODO: crash is likely fixed
      enable_chain_indirect_texture_format_upgrades = ChainTextureFormatUpgradesType::DirectDependencies;

      // TODO: do this with live patches instead? It wouldn't be so hard. They take ages to compile on boot. Though we have now alleviated that.
      // All the tonemapper permutations ("Tonemap_0x########"), each sets its own defines in the shader.
      // The MSAA and temporal filtering (MSAA based) ones can be disabled below, they then run the vanilla code (still on upgraded render targets).
      redirected_shader_hashes["Tonemap"] =
      {
         "017A9B2A", "02E41CE9", "02FD4AA6", "030A2FA9", "03A12AAB", "03FA6301", "041D48E1", "065566CA",
         "0896F7F8", "089949C5", "091837D8", "096CB589", "09B4A85E", "0A8E9097", "0B185AFA", "0B630951",
         "0E091048", "0F5E770A", "0FAEC112", "0FE01901", "10E507D5", "10FA30C8", "1134482C", "11A31483",
         "11C6AE59", "132A6BBE", "135A8E70", "13818B98", "1433C52D", "14E13F7D", "15C6A8D4", "16087D38",
         "16BA0BF6", "170AF810", "1926EC15", "19D7CF1F", "1A905255", "1ABC798F", "1BCB05EB", "1C9A11B7",
         "1CF44462", "1D310329", "1D9385D2", "1E77374D", "1EE96834", "1F36C62E", "200FF810", "206FEFBD",
         "2081F85B", "22A015EA", "2301D084", "239DCF18", "24E53A3C", "24F4E6CA", "26678367", "26B3EB9E",
         "26E4F570", "288527B5", "2B7D66D0", "2BBB9C63", "2BBBDCFA", "2C16D1AE", "2CE838FA", "2D6436EA",
         "2F3B4B59", "2FB1B910", "2FF5E26B", "30FC8C3C", "31C21F04", "320E8956", "32E9149D", "33C529CC",
         "33FE4D77", "34CE70DD", "354A7E5F", "357BC8C5", "37B49E7E", "3DE1B86A", "3E01C3BA", "3F624F3E",
         "414CC31F", "42E96240", "437B2DB3", "43DC6044", "442E59E0", "4438D303", "451297DC", "45A61BDF",
         "4814C282", "4AA19CBF", "4AB83BD8", "4C1074E1", "4C9E7BBC", "4CF300C1", "4EABEB5A", "4EC926F6",
         "5050319B", "5147D8D2", "5148B293", "5216D0E0", "52DB42C3", "549A3003", "55B2833F", "55D17AE8",
         "56BF2D35", "57BD9854", "58338409", "58AC098B", "58B06E68", "5914077D", "59B4C442", "5A10B5A7",
         "5A3CDFFF", "5B182E1C", "5C73A23F", "5DB399F8", "5DE360D2", "5EB252E7", "5FF2E7F8", "61C81568",
         "6253C887", "625DFF3E", "62BD170A", "62F0F435", "62F1E972", "63A7EA33", "6466E325", "648FC4D2",
         "661A3C69", "661CAAC4", "66D7CB66", "67ABF499", "67FF14D4", "6878C4E4", "691AE5AF", "695D6A80",
         "6A9A095D", "6AB30FD8", "6B0B0390", "6C476C59", "6CF317F9", "6E593726", "6EC90375", "72819F5D",
         "744CFE88", "74DC4947", "7562BBE5", "764BB859", "7686B443", "76B7A4D1", "791B2FBE", "7989F181",
         "79B1B510", "7AB663FF", "7ACF0E03", "7AD05FC8", "7AD7B19D", "7B1C8206", "7B60986B", "7BA49843",
         "7C03DB8E", "7DD7073F", "7E3BFECB", "7E5F4EC2", "81432B87", "81780EFD", "81B45E42", "83D9001B",
         "86C09AA9", "874DD237", "883CF8F5", "8864E1C1", "899258E9", "89C9669D", "8BEE8304", "8BF5A957",
         "8D759656", "8E02548B", "8EB1FC57", "8EE17F46", "90269BEA", "90B5CC55", "91EEF65F", "929AE84C",
         "92B5A34D", "937C46AE", "93D4E37A", "93DF3D95", "93E168FF", "9555E6AE", "96D7F4B9", "99C275A7",
         "9A569F00", "9A5D5459", "9B9331D9", "9BA37E5A", "9BA82216", "9C80254F", "9EE69C97", "9EF981BC",
         "A07488DD", "A0EFCD86", "A190FE2E", "A1C93EBE", "A1D6F4B5", "A2660925", "A2BB1113", "A32F9863",
         "A48219CB", "A49D1FE8", "A4D4EA43", "A5568F64", "A5A88A0E", "A66F4632", "A7E23006", "A9ED840E",
         "AA8FB49A", "AA961E3F", "AC957C34", "AF234778", "AF6B0860", "AFFDE978", "B027405F", "B0FA05B5",
         "B11E3D2F", "B42D5713", "B4F3E8B3", "B61A4EEC", "B6F6B018", "B7774C7E", "B7F6EE5C", "B87AA635",
         "B885866A", "B9742BB7", "BB13FC07", "BBB295ED", "BDAFCB06", "C328F654", "C3511E29", "C3599A67",
         "C3F75361", "C47D1BD0", "C6EB379B", "C84A4ADA", "C8651827", "C94A0E28", "C98BCCA0", "CA20F27C",
         "CA727B4F", "CBD8FAC5", "CC4BD28C", "CC801244", "CD4366FA", "CD75440C", "CDD2BB0B", "CFBD793B",
         "D1B2E040", "D20997C3", "D2A46898", "D323CDCD", "D6B4598A", "D70BE797", "D91C88BA", "D94D1298",
         "DC7C5AB3", "DC980D4C", "DD081278", "DD7452E0", "DDFF754A", "DF0157A2", "DF42DE8E", "E04FF21B",
         "E07854CF", "E0C4045F", "E0EA6A10", "E206E9C1", "E2115839", "E2931FF9", "E2D468D2", "E3A789E2",
         "E404DE0D", "E4677205", "E487CB3C", "E5CE9B68", "E6179AC8", "E6C9E584", "E7950AC6", "E957F998",
         "E9C23AF2", "E9D9D62D", "EA63EF53", "EA7989C9", "EB80707D", "EBB440AA", "ECAB844A", "ED32FDEB",
         "EDABE6E5", "EDF50843", "EF3165DD", "EF4AFC8D", "EF8F7E31", "EFF72A27", "F067A538", "F094E9C1",
         "F42A6DD6", "F588060A", "F6B809D4", "F72AE12F", "F788E066", "F7D3EE32", "F89BFCC3", "F8C7E937",
         "F99F5E9F", "FA1BEFDE", "FA8E9FFA", "FC09A000", "FC423E58", "FD0A5DDC", "FD89DFAD", "FE829657",
      };
      const std::unordered_set<std::string> tonemap_msaa_hashes =
      {
         "03E03D40", "04C656B8", "0519FB06", "064D448E", "0695C9F3", "07B4D501", "07C68BAB", "0861D30F",
         "0A00152B", "0B7384D3", "0E6FE4F8", "0EBBB96C", "0EEF32EC", "0F99333A", "0FF4F1ED", "10E4417D",
         "1270D0EC", "14C26848", "165D5247", "198494A4", "19C430BE", "1B299087", "1C77312D", "1CAE6D6F",
         "1F0750AD", "20636423", "21464FC7", "21BE688D", "22DE5B73", "22F010EB", "24300CBA", "263EBE86",
         "26C4B57E", "2782EEA2", "29298218", "2964AE39", "2AB99423", "2B409D68", "2B8EE3F5", "2D11F827",
         "2D2FB973", "2D80E5D3", "2D9B6252", "2DB69A54", "2DCFD276", "2E186317", "2E498038", "2F01BFBC",
         "2F76B38D", "308FCEBF", "32ADFFD3", "3384DF05", "33E3C280", "346D3948", "34A06AA9", "362F4D68",
         "378C35C7", "37B87F90", "37DD2885", "38079733", "385FBB01", "388C79F4", "3939FB77", "3C1F7155",
         "3D7314CC", "3DCDACC7", "3E1383CA", "3F8613D3", "4199CFDF", "421A5C7B", "42F44FD0", "4508351C",
         "459869E3", "460D60D1", "46742EA8", "475CB1D1", "4907D52B", "498BD2A9", "4A429984", "4A5206E0",
         "4BC78905", "4EC092A8", "4F1932A4", "4FF468C1", "50392035", "522241EC", "532942B9", "5398C03D",
         "53DE1099", "53F01C81", "53F6891F", "54586C38", "54B10D87", "54DD1BD6", "5679FD1F", "56DDBE85",
         "57246D80", "582E2ED4", "58A00486", "5A55F2E2", "5A777967", "5AF0C0B5", "5B7CC729", "5BE9226D",
         "5BE961AA", "5C2DA465", "5E94E593", "5F3B0080", "5F4999A8", "60324BF8", "60590F45", "609CB845",
         "610771CB", "61A99971", "62254CE8", "63BDD8F9", "63C2EDC9", "641B03CC", "644201AA", "64783C77",
         "65640879", "6590529C", "67A672D7", "685F0C60", "69CBCA59", "69F2232D", "6C81B7FB", "6E84836C",
         "6F8050C1", "6FDA9348", "6FE4CF54", "727A3BB9", "7324F134", "73F4D011", "74BF10E3", "74D14F27",
         "757DEA89", "75CD3931", "77581ECD", "78933D6D", "7963F526", "79CE51FC", "7AABEF53", "7AB06739",
         "7AF55E6A", "7B1E21EA", "7B2F0940", "7CC4595D", "7DFB9957", "7DFFAE69", "7E5A26C9", "7FA3B0CF",
         "7FD78E79", "801480A8", "8044D4C7", "80DFAD26", "81AF01BF", "820BCA19", "835FA477", "83F717AA",
         "841EC27F", "85527DDB", "8568C39A", "8679BC03", "87186E3D", "87FDF8CA", "88203488", "888A947F",
         "89DFB535", "8AF251AE", "8BD2DE97", "8BE41B48", "8D69D40C", "8E15CDD5", "8F03ABFD", "90965D46",
         "93800105", "94028D02", "94975C30", "956648F8", "96DFF01E", "97C35800", "98B49722", "9908416A",
         "994C190D", "997A8E39", "9BB99C72", "9DA8A75F", "9E5D4E6A", "9F1201F3", "A0C368E6", "A0D7ECF2",
         "A0EFA384", "A1A32D4F", "A1ED4C88", "A2B4F721", "A2B92ED5", "A2BD189C", "A2E27B3A", "A30F6659",
         "A44DB5EE", "A4537C74", "A55F7CC1", "A5CF0162", "A66B117A", "A6BC8A6F", "A75185C7", "A7B57A76",
         "A7E86E7D", "AA3B30C0", "AD6E5AAF", "ADC6C18C", "ADDFA430", "AE3CDA80", "B01CF5A0", "B0A06829",
         "B138505A", "B3C762E5", "B445F8A7", "B50D5A32", "B652BF52", "B65E31C0", "B6AC5FAC", "B6F8C32B",
         "B95418CC", "B9CB3492", "BBA1D753", "BBA315CA", "BC115D67", "BD543E13", "BDD4A11F", "BEB5A049",
         "BEBDE54C", "C0A96F69", "C157DDA5", "C1887C13", "C35F9AC4", "C671A589", "C7D6C56D", "C96E4FB5",
         "C99BD7BA", "C9C150F1", "C9F11E91", "CBBD9F86", "CCB60306", "CEDF83CA", "CF1266D9", "D11D9181",
         "D1330E5D", "D158AD04", "D248F99B", "D363CBC7", "D5319C81", "D5758B67", "D580DFBC", "D5D20A6F",
         "D6709016", "D683AEAB", "D69F5FAF", "D72CB96D", "D8272ADD", "D932834C", "D99BA85E", "D9A3B329",
         "D9C2C05A", "DAD120A7", "DBE5E23D", "DD70BECC", "DD8FB133", "DE87FF96", "DF6CEB97", "DFD693CE",
         "E0B2B4BF", "E0DB0F67", "E102A32E", "E10C5B14", "E1F5F54F", "E274E502", "E280287D", "E2A14110",
         "E306091E", "E34F3AEF", "E44E2B83", "E4C240E5", "E4D9E9C1", "E548D194", "E5B9BC12", "E5EB472F",
         "E6D25D52", "E742BEF8", "E933C854", "E9418F2B", "EAB07095", "EC7795EF", "ED97A59F", "EDFA5DD6",
         "EE820F6C", "EEDA760B", "EEF81806", "F0392B8B", "F0B31C1F", "F174B63F", "F18C3D63", "F246D466",
         "F3BBED45", "F4A82327", "F4DF02E4", "F516B42E", "F6F9E810", "F6FF1D51", "F80ED43F", "F8F80BAC",
         "FAA17DE1", "FAE59C0F", "FB5761F1", "FBEE1292", "FBFACA16", "FC80B32C", "FE06283C", "FE65E656",
      };
      const std::unordered_set<std::string> tonemap_temporal_filtering_hashes =
      {
         "00166EC5", "002DDAD6", "0075D3F4", "0200BDFE", "02F094CB", "038BE478", "03B7BC01", "0528EB3B",
         "06EAC0BD", "07922DE6", "08E5CA64", "09BF9C0A", "0A7D2AB7", "0C8EEAB9", "0C996516", "0EADF19E",
         "0ED69EDC", "0EF70926", "0F6EB0AD", "0FA7F0E5", "13F264EA", "15322E92", "1633F212", "16563BE3",
         "16BF1A61", "16E3B94E", "16EA86CB", "17B73BDC", "17C3707F", "190D1576", "19141C14", "192ECEE7",
         "1A8B6A6C", "1C10FFC5", "1C8E3671", "1E29C65E", "1FC08EA7", "210F3282", "2153513B", "223C86C0",
         "249C0675", "24EEEC52", "2528310D", "257974BB", "273BEBB3", "28497125", "28578820", "2C9CEEFF",
         "2CB4C9E3", "2DA2CF57", "2DD26138", "2E86DD9C", "2EE637BE", "2F1EAFF0", "2F1F6B3D", "2F5C4BDA",
         "2FAD0D44", "30017FA4", "3019534B", "30ED371C", "31E456F8", "31ED3B95", "3249C3A9", "327F3A60",
         "330489FE", "3367E970", "33882B4C", "339BB448", "33B14E08", "33ED7D32", "34DAD421", "36A13D8C",
         "36F1CDEE", "37FD6ABF", "38A2D388", "39FA8DE2", "3AE2F5ED", "3B3B6E9B", "3B576C70", "3C86D11F",
         "3E2A3B24", "3EC82042", "3F2D1B72", "3FFE167F", "40CCF3D1", "40DD49E4", "4100D989", "413BBC18",
         "44499784", "4598B0C8", "48FC62D6", "499CF747", "4C0788C3", "4C0DDF26", "4C3BF5BB", "4D8F8DA5",
         "4E32D074", "4EAE3394", "4EF631AB", "5067A542", "53294A07", "53954C87", "549FC784", "5520BC5F",
         "56C5B6A5", "57C31245", "58A893E8", "59056720", "59273E0B", "595AC111", "59AD2E52", "59C80031",
         "5A0CF2A0", "5B5D77BE", "5B787E3B", "5DDFCB0D", "60ECD50D", "61CCD51F", "61E3FD2A", "629E2AB3",
         "63855BD4", "644ECD25", "64B2AED1", "66DBADCD", "674F1E67", "67A4CC5E", "67E762F8", "698AF283",
         "6BAD786C", "6BF5AA12", "6C3294CA", "6CDF0AD7", "6D7EC5CE", "6E4B5A43", "6EC40ABC", "6ECC46E4",
         "702426E9", "7122B6DD", "72F594E9", "7311FD7B", "74BAF00D", "7532B09A", "7603382E", "77768C34",
         "787019FE", "798898F5", "7989B903", "79B049F4", "7A6A7BDA", "7AC7E9F9", "7AFB968A", "7B463403",
         "7BAD7360", "7C1589E2", "7C31AFDC", "7F0DFB4C", "7F122A7D", "80951CF5", "80A2235E", "80DEFAB8",
         "828E5C3B", "83F1EE4B", "85CA46A7", "85CDC472", "87709CC2", "8A939482", "8D0D1543", "8D22ED31",
         "8DBCCB81", "8E8E6262", "9002EE40", "908CA16F", "91D06051", "922A2D86", "938CC13C", "939575D9",
         "9485BC3F", "954ACC09", "95DF8D51", "97E04450", "9825C5B3", "9969DF0D", "9984F1E4", "9A25A226",
         "9B14E063", "9B88E2FD", "9BB88F13", "9C56CE87", "9E072E34", "9E3AD8B5", "9F16A8A7", "A01B0B0D",
         "A1798B9E", "A2DE01A0", "A57C9FDE", "A628ECA0", "A6370A54", "A78BBE77", "A78BCA1D", "A9084770",
         "A92E76F8", "A990B922", "AB9A0990", "AC4BFB7B", "AE1EA3AD", "AE920A40", "B0ACA490", "B13AB71A",
         "B1436F94", "B14B2FD9", "B153A07B", "B19A05D3", "B29F2A49", "B51A88AD", "B52ADD74", "B784A905",
         "B7C3926E", "B7E024E5", "B969B7BC", "B9D2C253", "BADF0F1F", "BB8C6785", "BC2FEE22", "BF2D1510",
         "C01F94E8", "C08017F9", "C12A4E7F", "C1E5FBB5", "C335947E", "C389C24C", "C44EDAFD", "C6B618DF",
         "C72F8EC0", "C80B11E7", "C8593F8B", "C9139B11", "CA2881BD", "CB62E9D8", "CBE5F623", "CC803C6C",
         "CC8B83DE", "CCB19A12", "CCBFEBC6", "CD25A16F", "CF047CEF", "CF284D21", "CF65AE92", "CFF48287",
         "D146F8FF", "D24E52D8", "D26702A2", "D2778D0D", "D2911DA6", "D328DC2E", "D36727FB", "D3DB384D",
         "D3F41864", "D457EA1B", "D46EE74D", "D5EB08E3", "D6BCEED2", "D6D054FE", "D6E6F479", "D8A0DF23",
         "D8CCE44E", "D8ED0F94", "D9409FFA", "DA991B24", "DB672C06", "DB88CAF4", "DBC646A1", "DC78B31F",
         "DE11B0F8", "DF679D48", "E0543C2F", "E132D8A2", "E1ED5C9A", "E29B55D1", "E2CEAE63", "E4DE87A5",
         "E5555FC9", "E5AD0870", "E6057E0E", "E7197B2F", "E8595270", "E8DF1505", "E9C963FA", "EA44678B",
         "EA7FA4E5", "EB525269", "EB56E379", "EC37F3F4", "ED37AD68", "ED59D664", "ED7612B1", "EDF80076",
         "EF425C9C", "EF900B33", "F0849A87", "F0CD3991", "F1FAC39E", "F286FC0D", "F315224C", "F3FE5BB7",
         "F403A82B", "F4915049", "F4DA9662", "F5EFB78B", "F65B90A9", "F6F1E372", "F70B37E2", "F7E2A1E5",
         "F7E7B012", "F83F0BC3", "F9AA6324", "F9FDC3C3", "FA935106", "FA9D0DA3", "FB56669D", "FF610CE2",
      };
#if 0 // MSAA permutations. MSAA looks bad and isn't really compatibile with Luma anyway, so for now we disable it, it saves us startup times (from all the tonemapper shaders compilations, especially on first boot)
      redirected_shader_hashes["Tonemap"].insert(tonemap_msaa_hashes.begin(), tonemap_msaa_hashes.end());
#endif
#if 0 // Temporal filtering permutations. This type of TAA is broken anyway so it's not worth wasting compilation time on).
      redirected_shader_hashes["Tonemap"].insert(tonemap_temporal_filtering_hashes.begin(), tonemap_temporal_filtering_hashes.end());
#endif
#if DEVELOPMENT && 0
      // The eye tracker luminance weights debug view permutations, skip compiling them outside of debugging, they aren't needed
      redirected_shader_hashes["Tonemap"].insert(
      {
         "00ACABF8", "0380979B", "049DCC6A", "053CFB3C", "0540369E", "0554973F", "06BF1601", "07935D65",
         "096BEAD4", "0977571D", "09A717EC", "09C27468", "0AB99A9B", "0AC7029F", "0AEAD9A1", "0B05F886",
         "0B47AAC7", "0B59E08A", "0DC825D6", "0DF01031", "0E2F8605", "0E553EBD", "1008DAAA", "105C3466",
         "109405F8", "10B3E339", "11038E6D", "1161A671", "117744EC", "12B1C41C", "12C4DD5F", "1349C2C8",
         "139B586D", "13E16656", "13FCAFCD", "1402EAA0", "1480A6CD", "14FDC77C", "15D413C9", "17B484D6",
         "18C84C85", "19D9C252", "1A90D981", "1B03BB62", "1B281986", "1CBC0978", "1D0A4C23", "1E6FE703",
         "1F0D16B7", "1F4B4FA2", "1F59CC91", "1F5F76D0", "1FB80212", "20D7CC4D", "21EB9B9A", "2240BF18",
         "2243F834", "232B1206", "2357047A", "238CF6DA", "23C63AD5", "2425938D", "24A65266", "25760E5D",
         "2577AA78", "259BFCE9", "2635E739", "264BD671", "266F4882", "26E892C8", "277F965E", "27B8BCC9",
         "27BCDDB9", "2878C25D", "2B6795B0", "2BDC9F41", "2C9B7456", "2CDA65C2", "2E508276", "2E95C9FB",
         "2F0274AB", "2F2490D2", "2F2C0A78", "2F4B3DBB", "2FFE869A", "302905B0", "30C1E166", "31538E4E",
         "32AE63BC", "330D180C", "3338291A", "33FEB2EB", "35151DEB", "3527CA81", "35890C5D", "35CDAD33",
         "366CFFA2", "36AB0358", "36C2DED3", "36E996D2", "3790942E", "39B9C34E", "39CC1160", "39D1A97E",
         "3A5F15A0", "3AE1D82C", "3CF056A4", "3DC2EFDB", "3E664444", "3EF71825", "3EFA272C", "4013A8C9",
         "40146E7E", "4027ACC7", "40AD027C", "40EF1D95", "41742278", "4183C8C1", "41D487C6", "42C22EE0",
         "42F5A0B2", "43837BF9", "4434E06E", "44B65329", "44F4C940", "45B3FE18", "45B4BB1A", "4684FF21",
         "47911468", "47E78751", "4827F318", "482D8376", "49097986", "491A35CC", "491CB07C", "49975816",
         "4AC1ECB8", "4B1AD54B", "4B7E5763", "4C41BB5B", "4D575FEB", "4D814A67", "4E18EBC9", "4E5897A3",
         "4E90BD89", "4ED1EC8B", "4F1048F1", "4F9E2E47", "506D08F2", "506FF5F6", "50AA5AD1", "50DD2DBA",
         "512CAE0F", "51D1031F", "52572E1E", "528C8CE8", "54999B17", "55705F44", "56122106", "56792AF4",
         "5738A165", "574A6D2F", "58047B79", "5819D121", "5974AD1D", "5A0E8DDD", "5A1DC44D", "5A204130",
         "5A61A83B", "5DF21DEA", "5E6D0800", "5ED39F7A", "60422712", "606E3E02", "60B6E639", "612C8667",
         "61D89E00", "62038ECC", "62252C02", "63D9D217", "63EAE3F0", "65C01D79", "66C36008", "678CC489",
         "6797A102", "67E0600D", "689C34B7", "68DDB82C", "68F3D2E5", "699F26E4", "6A24F1E0", "6A3C8FA9",
         "6B272F52", "6C130E73", "6C3E7EF7", "6C8B6488", "6C98B3E3", "6CD5A41F", "6D128A0B", "6D2131A7",
         "6D276221", "6E366BBF", "6E947BA0", "6E9821B4", "6ECB612B", "6F1E4657", "7077B683", "709B89E0",
         "70EF01AC", "713335A6", "71AF7A69", "72071BC5", "7242A4EA", "72724CA7", "72AB33C1", "74C475C1",
         "75B47E56", "762BF617", "7692834A", "7725BBC0", "780EF3F1", "793C5AF6", "7B65F8DA", "7BB4B0D4",
         "7BC38290", "7CCB36E1", "7E1C52C7", "7E5A39D4", "7E6436FC", "7F3EB023", "7FC57871", "7FD4EEC4",
         "806DC290", "80A8ACB3", "80BC14F3", "812AAA1C", "81945E26", "82C648EB", "82E3E348", "8335E344",
         "8412F2C6", "849FE584", "84B00AC1", "850B3461", "857DDE89", "870B4870", "87DC3943", "8887445B",
         "88A5F2B7", "88B86DB6", "88B8D226", "88C2D9EB", "891A534A", "89FE7321", "8A115500", "8A1DB435",
         "8A3E8862", "8AAE68DF", "8B22F363", "8B2A2A7B", "8C3E53EC", "8CCD441F", "8D30C14B", "8D81BD43",
         "8E37BDDD", "8E6DD97D", "8F2E6BA2", "90FFCD02", "92E83516", "93E4CB6E", "94595FAC", "9467FB43",
         "94D90679", "954D14EA", "957B8A2E", "95EFB0B1", "9644910F", "96E3E41A", "972D8672", "97F1030A",
         "980DA1E6", "9A0BD8DF", "9A7D2C90", "9B366A99", "9BB0E493", "9C389AF6", "9C42CEEB", "9CE6F4DC",
         "9DC4F69B", "9E02F016", "9E0BD763", "9EF4FF9D", "A02C2FBC", "A0AD3EBB", "A0F356E4", "A120C54A",
         "A1463850", "A14EA345", "A1CEC454", "A25B5DBB", "A2D9E578", "A32003DB", "A32133B6", "A40778E3",
         "A445FDF0", "A47CB66C", "A4F21635", "A5272641", "A5318935", "A56668B6", "A56FE6F1", "A5BE22C4",
         "A6B24B13", "A6BCD04F", "A822A999", "A887C81D", "A88CFBFC", "A8C01852", "A8CB8048", "A92D9916",
         "A9A36ED4", "A9AA682B", "A9C91759", "ABA842CD", "ABF6E193", "AD0631DD", "ADF7C90B", "AF5A1F9D",
         "AF75E3F2", "B031A379", "B098CF11", "B2B908F4", "B2F46C92", "B31428D0", "B372E538", "B3B5DD50",
         "B4828C26", "B4A9BE95", "B4BE8845", "B730A9FD", "B85770A4", "B90094F5", "B93AAF17", "B9525E36",
         "B9572311", "BA768109", "BA782643", "BA9CEA42", "BB4A0BE8", "BC156EFE", "BF41D1CE", "BFF8CF29",
         "C0375385", "C042F6AD", "C04883C5", "C086AE0E", "C0EEE84F", "C10479AE", "C10A11D9", "C13E889F",
         "C18BE284", "C19374AF", "C2895B76", "C299D975", "C3722A26", "C37E4068", "C3CBB057", "C5602AD6",
         "C58C3214", "C70F2DB1", "C721E2BD", "C7466752", "C77D4DC5", "C7C3CF15", "C845EE68", "C8E2FB7A",
         "CA0F2AFD", "CA24AA36", "CAC561C3", "CB388AC2", "CC0B9DC7", "CC135248", "CCB3B819", "CDEE26F9",
         "CE2C835A", "CE6693FC", "CF535C02", "CF9BAC49", "CFECC4A1", "D038FF0D", "D0867D7F", "D0FC6E5C",
         "D120617F", "D1B4CDAA", "D230D8BD", "D2EE40A2", "D325C9AD", "D38B8E2F", "D3FFE112", "D407697E",
         "D4599620", "D5B15A37", "D5D9F4B2", "D6D54D55", "D7631999", "D7A3C2D9", "D8111E56", "D8CFC122",
         "D9127138", "D9655F7C", "D9864528", "D9B95C5B", "D9BFAC7E", "DA76F785", "DB2FC852", "DB3DB049",
         "DBB4F058", "DD5A6A72", "DD666620", "DDCF0EB0", "DE2B3DA7", "DEBC80CC", "DEF121A1", "DF4DD427",
         "E01F4AB0", "E055A813", "E073CEB7", "E0A4B16C", "E20328F6", "E317A30A", "E47C2F07", "E48D4D9E",
         "E54DB73C", "E5EC0AB4", "E69552C1", "E8001AE3", "E87E8568", "E973BC03", "EA9B1BA4", "EAFA25FF",
         "EB415DD9", "EC48D07E", "ED644BE8", "ED7B27C7", "ED8F3074", "EE216523", "EE2D987C", "EE6C4270",
         "EED45703", "EF4FE052", "EFC49F42", "EFD6F970", "EFE1938C", "F2860486", "F3789446", "F3B21321",
         "F41AA49B", "F44C4DBE", "F48BE927", "F50A81B9", "F5885F48", "F5E21A3C", "F602C6F9", "F6866784",
         "F6FD3B3D", "F7822FAD", "F897C62C", "F99766DF", "FAB7E84A", "FB97FF78", "FBA0A61C", "FBD1618F",
         "FC0EB203", "FC1E4F19", "FC429755", "FC7261B8", "FC869C71", "FE53FFBF", "FE979F57", "FEC3C908",
      });
#endif

#if 1
      // Upgrade post process textures only, the rest is not needed, it damages performance and potentially causes artifacts
      auto_texture_format_upgrade_shader_hashes = {
         {0x35B62AAF, {{0}, {}}}, // Upscale (Temporal Filtering)
         {0x6C8FE673, {{0}, {}}}, // FXAA
         {0x5554278D, {{0}, {}}}, // SMAA
         {0x50FCE30F, {{0}, {}}}, // SMAA T2x
         {0x148F93C7, {{0}, {}}}, // SMAA T2x without motion vectors
         {0x8ADB0AAD, {{0}, {}}}, // PostFX
         {0x65D9186F, {{0}, {}}}, // PostFX
         {0x5EA57AF3, {{0}, {}}}, // PostFX
         {0xF584A327, {{0}, {}}}, // PostFX
         {0x86C2B514, {{0}, {}}}, // PostFX
         {0x84DB2096, {{0}, {}}}, // Blur UI
      };
      for (const auto& tonemap_hash : redirected_shader_hashes["Tonemap"])
      {
         auto_texture_format_upgrade_shader_hashes[Shader::Hash_StrToNum(tonemap_hash)] = {{0}, {}};
      }
      for (const auto& tonemap_hashes : {&tonemap_msaa_hashes, &tonemap_temporal_filtering_hashes})
      {
         for (const auto& tonemap_hash : *tonemap_hashes)
         {
            auto_texture_format_upgrade_shader_hashes[Shader::Hash_StrToNum(tonemap_hash)] = {{0}, {}};
         }
      }
#endif
      texture_format_upgrades_lut_size = 32;
      texture_format_upgrades_lut_dimensions = LUTDimensions::_3D;
      
      shader_hashes_ColorGradingLUT.compute_shaders = {
         0xAC50585B,
         0xEED9A3FF,
         0x2B8472D5,
         0x8B8BEC2A,
         0x919F1537,
         0x56F305BB,
         0x2033D7C9,
         0x0A696247,
         0x28816DF0,
         0x7336D9BE,
         0x6F668AD1,
         0x60118D8B,
         0x8F54485D,
         0xB054D156,
         0x21774BE1,
         0x69D3F6E7,
      };
      redirected_shader_hashes["ColorGradingLUT"] =
      {
         "AC50585B",
         "EED9A3FF",
         "2B8472D5",
         "8B8BEC2A",
         "919F1537",
         "56F305BB",
         "2033D7C9",
         "0A696247",
         "28816DF0",
         "7336D9BE",
         "6F668AD1",
         "60118D8B",
         "8F54485D",
         "B054D156",
         "21774BE1",
         "69D3F6E7",
      };
#else
      swapchain_format_upgrade_type = TextureFormatUpgradesType::None;
      swapchain_upgrade_type = SwapchainUpgradeType::None;
      texture_format_upgrades_type = TextureFormatUpgradesType::None;
      texture_upgrade_formats = {};
#endif // !HDR_ENABLED
      
      shader_hashes_TemporalFiltering.compute_shaders = {
         0x45FD59AC,
         0x14AA8AC5,
      };
      shader_hashes_SMAA_Reprojection.compute_shaders = {
         0x1445F2D0,
      };
      shader_hashes_SMAA_EdgeDectction.pixel_shaders = {
         0xE82D1C86,
      };
      shader_hashes_TemporalResolve.pixel_shaders = {
         0x4053E8B2,
      };
      shader_hashes_TemporalAA.pixel_shaders = {
         0x29C5D2F6, // #GENERATE#DEBUG_INVALID_COLOURS
         0x26F06565, // #GENERATE
         0xBE95E1B0, // #GENERATE#NO_PREVIOUS_FRAME#DEBUG_INVALID_COLOURS
         0x0C42DC57, // #GENERATE#NO_PREVIOUS_FRAME
         0xCB7D9EAE, // #GENERATE#ZERO_TIME_DELTA#DEBUG_INVALID_COLOURS
         0x390E9FBC, // #GENERATE#ZERO_TIME_DELTA
         0x3BF6F7A1, // #GENERATE#ZERO_TIME_DELTA#NO_PREVIOUS_FRAME#DEBUG_INVALID_COLOURS
         0x47C700DB, // #GENERATE#ZERO_TIME_DELTA#NO_PREVIOUS_FRAME
         0x4053E8B2, // #LUMINANCE_COPY
      };
      
      shader_hashes_WaterGridVectorMap.pixel_shaders = {
         0xC8873B8F,
      };
      shader_hashes_ClothPreTransformed.vertex_shaders = {
         0xD298ACCF,
      };
      shader_hashes_PostFXMask.vertex_shaders = {
         0x39F7EEDF,
         0x99D12381,
         0x297B5CB6,
         0x686B8EF6,
         0x0696DFD6,
         0x1149EBDB,
         0x4179C60A,
         0x08724038,
         0x56152901,
         0xA4928DD1,
         0xB10DDE47,
         0xBA36576C,
         0xC1B9F2FD,
         0xC22FB3D8,
         0xC34C5FE0,
         0xE0A1C257,
         0xF323E6FC,
         0xFF5713A0,
         0x2C3F4493,
         0x33C5E45E
      };
      
      shader_hashes_SkyMoon.pixel_shaders = {
         0xA16E9FBD,
         0xDA6D8AA0, // temporal filtering version
      };

#if !DEVELOPMENT
      // Merged into "AmbientOcclusionVolume_0x570E07E7_0xC43EE4EC"
      old_shader_file_names.emplace("AmbientOcclusionVolume_0x570E07E7.ps_5_0.hlsl");
      old_shader_file_names.emplace("AmbientOcclusionVolume_0xC43EE4EC.ps_5_0.hlsl");
#endif

#if DEVELOPMENT
      forced_shader_names.emplace(Shader::Hash_StrToNum("74F79E89"), "Clean to Black");
      forced_shader_names.emplace(Shader::Hash_StrToNum("4B06125F"), "Clean to Black");
      forced_shader_names.emplace(Shader::Hash_StrToNum("765C1510"), "UPlay Overlay");
      forced_shader_names.emplace(Shader::Hash_StrToNum("C941F7C4"), "Copy Depth");
      forced_shader_names.emplace(Shader::Hash_StrToNum("E82D1C86"), "SMAA Edges Detection");
      forced_shader_names.emplace(Shader::Hash_StrToNum("B9DD88BE"), "SMAA Weights Detection");
      forced_shader_names.emplace(Shader::Hash_StrToNum("1445F2D0"), "SMAA Weights Detection + Temporal Reprojection");
      forced_shader_names.emplace(Shader::Hash_StrToNum("5554278D"), "SMAA");
      forced_shader_names.emplace(Shader::Hash_StrToNum("C8873B8F"), "Water Grid Vector Map");
      forced_shader_names.emplace(Shader::Hash_StrToNum("57A47ED1"), "Swapchain Copy");
      forced_shader_names.emplace(Shader::Hash_StrToNum("5E003A74"), "Swapchain Copy (Bilinear Upscale)");
      forced_shader_names.emplace(Shader::Hash_StrToNum("29C5D2F6"), "Deferred FX AA Temporal Accumulation");
      forced_shader_names.emplace(Shader::Hash_StrToNum("4053E8B2"), "Deferred FX AA Copy (Alpha 0.5)");
#endif

      game = new WatchDogs2();
   }
   else if (ul_reason_for_call == DLL_PROCESS_DETACH)
   {
      g_deferred_fx_antialias_renderer_hook.reset();
      g_net_hacking_renderer_hook.reset();
      reshade::unregister_event<reshade::addon_event::execute_secondary_command_list>(WatchDogs2::OnExecuteSecondaryCommandList);
      reshade::unregister_event<reshade::addon_event::clear_render_target_view>(WatchDogs2::OnClearRenderTargetView);
      reshade::unregister_event<reshade::addon_event::push_descriptors>(WatchDogs2::OnPushDescriptors);
      reshade::unregister_event<reshade::addon_event::init_command_list>(WatchDogs2::OnInitCommandList);
      reshade::unregister_event<reshade::addon_event::destroy_command_list>(WatchDogs2::OnDestroyCommandList);
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}