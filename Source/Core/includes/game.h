#pragma once

#include "patch.hpp"

using namespace Shader;

// "Sub" device data per game, subclassable.
// Make sure all variables are default initialized.
struct GameDeviceData
{
   ManagedResources managed_resources;
};

struct GameInfo
{
   std::string title; // Public title (e.g., "Prey (2017)")
   std::string internal_name; // Internal short name (e.g. "White Knuckle"->"WK"), can be used by shaders etc
   uint32_t id = 0; // Internal ID (enum like). 0 is unknown/generic
   std::string shader_define;
   std::vector<std::string> mod_authors; // List of authors, in importance or arbitrary order
};

// Macro to take the "id" variable name and store it as a shader define name (to avoid defining them twice)
#define MAKE_GAME_INFO(title, internal_name, id, mod_authors) { title, internal_name, id, #id, mod_authors }

// A Luma native shader ("native_shaders_definitions") that got a new shader object on a device, e.g. after recompiling shaders.
// Either of them can be null.
struct NativeShaderReplacementData
{
   uint32_t key; // "native_shaders_definitions" key
   reshade::api::pipeline_subobject_type type;
   ID3D11DeviceChild* old_shader;
   ID3D11DeviceChild* new_shader;
};

// Per game implementation
class Game
{
public:
   virtual ~Game() = default; // Avoids warnings. Using the destructor is not suggested if not to clear up persistently allocated memory.

   // The mod dll loaded (before init). Avoid locking mutexes in here.
   virtual void OnLoad(std::filesystem::path& file_path, bool failed = false) {}
   // The mod initialized. Avoid locking mutexes in here.
   virtual void OnInit(bool async) {}
   virtual void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) {}
   virtual void OnInitSwapchain(reshade::api::swapchain* swapchain) {}
   // You can create and "append" your custom device data here
   virtual void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data)
   {
      // Example data
      device_data.game = new GameDeviceData;
   }
   // You can destroy your custom device data here
   virtual void OnDestroyDeviceData(DeviceData& device_data)
   {
      delete device_data.game;
      device_data.game = nullptr;
   }

   // Luma (re)created some of its native shaders on the device, e.g. after recompiling them.
   // Replace any references to the old shader objects you cached (e.g. in saved draw states), otherwise they'd keep drawing with the previous version.
   // Called with "s_mutex_shader_objects" locked (exclusively), so don't lock it in here.
   virtual void OnNativeShadersRecreated(DeviceData& device_data, const std::vector<NativeShaderReplacementData>& replacements) {}

   // Called when a resource being created qualifies for a direct format upgrade. Return false to keep its original format.
   // Called with the device data mutex locked (shared), possibly from multiple threads at once.
   virtual bool FilterUpgradeResource(const reshade::api::resource_desc& original_desc, DeviceData& device_data, bool has_initial_data) { return true; }

   virtual bool OverrideCopyResource(ID3D11Device* native_device, DeviceData& device_data, uint64_t& dst_resource, uint64_t& src_resource) { return false; }
   virtual bool OverrideCopyTextureRegion(ID3D11Device* native_device, DeviceData& device_data, uint64_t& dst_resource, uint32_t dst_subresource, const D3D11_BOX* dst_box, uint64_t& src_resource, uint32_t src_subresource, const D3D11_BOX* src_box) { return false; }

   // ============================================================================
   // Shader patching providers. Select which ones a game uses with the
   // LUMA_PATCH_* macros (see patch.hpp). Both methods are available in sync
   // and async variants; a game can mix them (e.g. bytecode sync + recipe
   // async). Sync providers run either at pipeline creation time (in-place,
   // default) or at pipeline init with a pipeline clone (LUMA_PATCH_SYNC_MODE_CLONE).
   // Async providers run on a background thread; once a sync provider reaches a
   // definitive outcome (patched or no-patch-needed) for a shader, the same
   // method's async provider is skipped for it.
   // ============================================================================

   // Bytecode method: operates on the SHEX/SHDR bytecode chunk of the shader
   // ("code"/"size") with the full DXBC container available as "shader_object".
   // Return the modified bytecode; update "size" with its new size (must stay
   // DWORD-aligned). "shader_hash" is the luma hash of the original shader.
   virtual std::unique_ptr<std::byte[]> PatchShaderBytecodeSync(const std::byte* code, size_t& size, reshade::api::pipeline_subobject_type type, uint64_t shader_hash = -1, const std::byte* shader_object = nullptr, size_t shader_object_size = 0) { return nullptr; }
   virtual std::unique_ptr<std::byte[]> PatchShaderBytecodeAsync(const std::byte* code, size_t& size, reshade::api::pipeline_subobject_type type, uint64_t shader_hash = -1, const std::byte* shader_object = nullptr, size_t shader_object_size = 0) { return nullptr; }

   // Called for a draw or dispatch with a custom pipeline clone selected, after the recipes' resources were bound
   // (they come from "managed_resources", a clone missing any is swapped for its original shader for this draw).
   // Call "Shader::UsePipelineVariant()" (here or in any draw callback) to pick the original or the clone yourself.
   virtual DrawOrDispatchOverrideType OnDrawOrDispatchCustomPipeline(ID3D11DeviceContext* native_device_context,
      CommandListData& cmd_list_data, DeviceData& device_data,
      const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes,
      std::function<void()>* original_draw_dispatch_func = nullptr)
   {
      return DrawOrDispatchOverrideType::None;
   }

   // Called for every game's valid draw call (any type),
   // this is where you can override passes, add new ones, cancel other ones etc.
   // Requires "ENABLE_POST_DRAW_DISPATCH_CALLBACK" to be enabled, given it has a performance impact.
   // Return true to cancel the original call.
   // Use "original_draw_dispatch_func" to call the original draw/dispatch within your function (you have to cancel it manually if you do so, as that's not tracked). This is useful if you want to add any post draw/dispatch behaviour. "ENABLE_POST_DRAW_DISPATCH_CALLBACK" is required for the it to work. Note that some advanced debugging behaviours might conflict if you replace the draw call.
   // Not called for draws/dispatches that matched a callback in "draw_callbacks_by_shader_hashes"/"dispatch_callbacks_by_shader_hashes" (which have this same signature).
   virtual DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func = nullptr) { return DrawOrDispatchOverrideType::None; }
   // This is called every frame just before sending out the final image to the display (the swapchain).
   // You can reliable reset any per frame setting here.
   virtual void OnPresent(ID3D11Device* native_device, DeviceData& device_data) {}
   virtual void UpdateLumaInstanceDataCB(CB::LumaInstanceDataPadded& data, CommandListData& cmd_list_data, DeviceData& device_data) {}
   // Retrieves the game's "global" (main, per view, ...) cbuffer data
   virtual bool UpdateGlobalCB(const void* global_buffer_data_ptr, reshade::api::device* device) { return false; }

   // Load ReShade configs on boot
   virtual void LoadConfigs() {}
   // Triggered when the user swaps between SDR and HDR output (in the game settings, not the display state)
   virtual void OnDisplayModeChanged() {}
   // Called when users change the "advanced" settings shader defines (e.g. you can grey out certain settings based on other settings here)
   virtual void OnShaderDefinesChanged() {}
   // Draw and save your settings here
   virtual void DrawImGuiSettings(DeviceData& device_data) {}
#if DEVELOPMENT
   // Same as "DrawImGuiSettings()" but for development settings
   virtual void DrawImGuiDevSettings(DeviceData& device_data) {}
#endif // DEVELOPMENT
#if DEVELOPMENT || TEST
   // You can print game specific information here (e.g. the weapon FOV, once you got access to the projection matrix)
   virtual void PrintImGuiInfo(const DeviceData& device_data) {}
#endif
   // About and Credits section
   virtual void PrintImGuiAbout() {}

   // In case you knew, you can specify whether the game was paused here
   virtual bool IsGamePaused(const DeviceData& device_data) const { return false; }
   // Values between 0 and 0.25 are usually good
   virtual float GetTonemapUIBackgroundAmount(const DeviceData& device_data) const { return 0.f; }
   // In case your SR implementation had any extra resources, you can clean them up here
   virtual void CleanExtraSRResources(DeviceData& device_data) {}
};
